// SPDX-License-Identifier: AGPL-3.0-or-later
#include "juce/builtin_host.hpp"
#include "adi/dsp/midi_notes.hpp"
#include "adi/json_reader.hpp"
#include "juce/builtin_values.hpp"
#include "juce/mix_function_host.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/ops.hpp"
#include "adi/engine/mpe_output.hpp"
#include "juce/pd_declarations.hpp"
#include "juce/builtin_samples.hpp"
#include <map>
#if ADI_WITH_PD
#include "adi/dsp/redux.hpp"
#include "adi/dsp/shifter.hpp"
#include "adi/pd_builtins/native_devices.hpp"
#include "adi/pd_builtins/sample_bridge.hpp"
#include "adi/sampler_declarations.hpp"
#include "juce/pd_device.hpp"
#endif
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
namespace adi::device {
namespace {
#if ADI_WITH_PD
// The value mapping lives in builtin_values (DF-E37 c), where it is tested
// under two declarations.
using builtin_values::natural;
using builtin_values::normalized;
// The Sampler's native is chosen by its uid: its declarations are not a canvas
// (DEV-21), so no canvas text can select it.
std::unique_ptr<NativePdDevice> nativeFor(const BuiltinInfo& info) {
    if (info.uid == samplerUid) {
        return makeSamplerNative(builtinDeclarations(info.uid));
    }
    return makeNativePdDevice(builtinCanvas(info.uid), info.inputs, 2);
}
// Keep v1 wire positions (including envelopes and macro endpoints) in
// their original domains. Only the two coupled band edges need translating
// on the way to the DSP, after both lanes have been evaluated.
void reverbV1(std::vector<PdParamDecl>& params) {
    auto& low = params.at(1);
    low.name = "LowCut"; low.max = 2000; low.def = 100;
    auto& high = params.at(3);
    high.name = "HighCut"; high.min = 1000; high.max = 20000; high.def = 12000;
    high.curve = PdCurve::Log; high.unit = "Hz";
    params.at(15).min = .5; params.at(15).max = 2;
    params.at(21).min = 10; params.at(21).max = 400;
    params.at(22).max = 20;
    params.at(28).min = params.at(29).min = -60;
}
// A disabled edge may lie on the wrong side of the active one. Keep
// the audible cutoff fixed even when Width hits either end of its range.
std::pair<double,double> reverbBand(double low, double high, bool lowOn, bool highOn) {
    const double width = std::clamp(std::log2(high / low), .1, 10.);
    const double spread = std::exp2(.5 * width);
    const double centre = highOn && !lowOn ? high / spread : low * spread;
    return {centre, width};
}
bool echoNoteTime(const BuiltinInfo& info, const PdParamDecl& declaration) noexcept {
    return info.uid == "org.adidaw.builtin.echo" && declaration.unit == "qn";
}
bool echoInput(const BuiltinInfo& info, const PdParamDecl& declaration) noexcept {
    return info.uid == "org.adidaw.builtin.echo" && declaration.id == 13;
}
bool negativeInfinity(std::string_view text) {
    std::string compact;
    for (const char c : text)
        if (c != ' ' && c != '\t')
            compact.push_back(c);
    return compact == "-inf" || compact == "-infdB" || compact == "-infdb";
}
std::optional<double> echoNoteNumber(std::string_view text) {
    const auto slash = text.find('/');
    if (slash == std::string_view::npos) return parameterNumber(text, "qn");
    const auto numerator = parameterNumber(text.substr(0, slash), {});
    const auto denominator = parameterNumber(text.substr(slash + 1), {});
    if (!numerator || !denominator || *numerator <= 0 || *denominator <= 0) return {};
    const double quarters = *numerator / *denominator * 4;
    return std::isfinite(quarters) ? std::optional{quarters} : std::nullopt;
}
std::string echoNoteFraction(double quarters) {
    if (!(quarters > 0)) return {};
    const double whole = quarters / 4;
    // Prefer the simplest short division that survives the stored float position.
    // Free dial values keep their quarter-note readout when no division matches.
    constexpr int maxDenominator = 256;
    constexpr double relativeTolerance = 4 * std::numeric_limits<float>::epsilon();
    for (int denominator = 1; denominator <= maxDenominator; ++denominator) {
        const double scaled = whole * denominator;
        const double numerator = std::round(scaled);
        if (numerator >= 1 && numerator <= std::numeric_limits<int>::max() &&
            std::abs(numerator - scaled) <= scaled * relativeTolerance)
            return std::to_string(static_cast<int>(numerator)) + "/" + std::to_string(denominator);
    }
    return {};
}
std::string_view trimSpaces(std::string_view text) noexcept {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}
bool equalsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}
std::string formatFixed(double value, int decimals, const char* unit) {
    if (std::abs(value) < 0.5 * std::pow(10.0, -decimals)) value = 0.0;
    std::ostringstream text;
    text << std::fixed << std::setprecision(decimals) << value << unit;
    return text.str();
}
std::string formatShifterHz(double hz) {
    if (std::abs(hz) >= 999.95) return formatFixed(hz / 1000.0, 2, " kHz");
    return formatFixed(hz, 1, " Hz");
}
std::optional<double> parseShifterHz(std::string_view text) {
    text = trimSpaces(text);
    if (text.size() >= 3 && equalsIgnoreCase(text.substr(text.size() - 3), "khz")) {
        if (const auto khz = parameterNumber(text.substr(0, text.size() - 3), {}))
            return *khz * 1000.0;
        return std::nullopt;
    }
    return parameterNumber(text, "Hz");
}
std::string formatReduxRate(double hz) {
    if (adi::dsp::Redux::isRateOff(hz)) return "Off";
    const double active = adi::dsp::Redux::activeRateHz(hz);
    if (active >= 999.95) return formatFixed(active / 1000.0, 2, " kHz");
    return formatFixed(active, 1, " Hz");
}
std::string formatReduxBits(double bits) {
    if (adi::dsp::Redux::isBitsOff(bits)) return "Off";
    return formatFixed(adi::dsp::Redux::activeBits(bits), 1, " bits");
}
std::optional<double> parseReduxRate(std::string_view text) {
    text = trimSpaces(text);
    if (equalsIgnoreCase(text, "off")) return adi::dsp::Redux::kRateOffValue;
    if (text.size() >= 3 && equalsIgnoreCase(text.substr(text.size() - 3), "khz")) {
        if (const auto khz = parameterNumber(text.substr(0, text.size() - 3), {}))
            return adi::dsp::Redux::activeRateHz(*khz * 1000.0);
        return std::nullopt;
    }
    if (const auto hz = parameterNumber(text, "Hz"))
        return adi::dsp::Redux::activeRateHz(*hz);
    return std::nullopt;
}
std::optional<double> parseReduxBits(std::string_view text) {
    text = trimSpaces(text);
    if (equalsIgnoreCase(text, "off")) return adi::dsp::Redux::kBitsOffValue;
    if (const auto bits = parameterNumber(text, "bits"))
        return adi::dsp::Redux::activeBits(*bits);
    if (const auto bit = parameterNumber(text, "bit"))
        return adi::dsp::Redux::activeBits(*bit);
    return std::nullopt;
}
bool migrateLegacyShifterState(Payload& value) {
    if (value.contains("mappingVersion") && value.at("mappingVersion").is_number_integer() &&
        value.at("mappingVersion").get<int>() >= 2) {
        return true;
    }
    auto& params = value.at("params");
    Payload* real = value.contains("real") && value.at("real").is_object() ? &value.at("real") : nullptr;
    Payload* units = value.contains("units") && value.at("units").is_object() ? &value.at("units") : nullptr;
    for (auto it = params.begin(); it != params.end(); ++it) {
        if (!it->is_number()) return false;
        const double pos = it->get<double>();
        if (!std::isfinite(pos) || pos < 0.0 || pos > 1.0) return false;
    }
    auto legacyReal = [&](const char* id, auto fromNorm) -> std::optional<double> {
        if (real != nullptr && real->contains(id)) {
            const auto& v = real->at(id);
            if (!v.is_number()) return std::nullopt;
            const double r = v.get<double>();
            if (!std::isfinite(r)) return std::nullopt;
            return r;
        }
        if (params.contains(id)) return fromNorm(params.at(id).get<double>());
        return std::nullopt;
    };
    auto setMigrated = [&](const char* id, double newReal, double newNorm, const char* unit) {
        params[id] = std::clamp(newNorm, 0.0, 1.0);
        if (real != nullptr) (*real)[id] = newReal;
        if (units != nullptr) (*units)[id] = unit;
    };
    int mode = 0;
    if ((real != nullptr && real->contains("1")) || params.contains("1")) {
        const auto m = legacyReal("1", [](double u) { return std::round(2.0 * u); });
        if (!m) return false;
        mode = static_cast<int>(std::clamp(std::round(*m), 0.0, 2.0));
    }
    if ((real != nullptr && real->contains("2")) || params.contains("2")) {
        const auto old = legacyReal("2", [](double u) { return -48.0 + 96.0 * u; });
        if (!old) return false;
        double mapped = std::clamp(*old, -24.0, 24.0);
        if (mode == 1) mapped = adi::dsp::Shifter::freqCoarseFromHz(*old * 1000.0);
        else if (mode == 2) mapped = adi::dsp::Shifter::ringCoarseFromHz(*old * 1000.0);
        setMigrated("2", mapped, (mapped + 24.0) / 48.0, "");
    }
    if ((real != nullptr && real->contains("3")) || params.contains("3")) {
        const auto old = legacyReal("3", [](double u) { return -100.0 + 200.0 * u; });
        if (!old) return false;
        const double mapped = mode == 0 ? std::clamp(*old, -50.0, 50.0)
                                        : adi::dsp::Shifter::fineFromHz(*old);
        setMigrated("3", mapped, (mapped + 50.0) / 100.0, "");
    }
    if ((real != nullptr && real->contains("9")) || params.contains("9")) {
        const bool alreadyMs = units != nullptr && units->contains("9") &&
                               units->at("9").is_string() &&
                               units->at("9").get_ref<const std::string&>() == "ms";
        if (!alreadyMs) {
            const auto oldHz = legacyReal("9", [](double u) { return 0.1 * std::pow(10000.0, u); });
            if (!oldHz || !(*oldHz > 0.0)) return false;
            const double ms = std::clamp(1000.0 / *oldHz, 1.0, 1000.0);
            setMigrated("9", ms, std::log(ms) / std::log(1000.0), "ms");
        }
    }
    if (mode != 0 && ((real != nullptr && real->contains("23")) || params.contains("23"))) {
        const auto old = legacyReal("23", [](double u) { return 24.0 * u; });
        if (!old) return false;
        const double mapped = adi::dsp::Shifter::freqLfoAmountFromHz(*old * 1000.0);
        setMigrated("23", mapped, mapped / 24.0, "");
    }
    if (mode != 0 && ((real != nullptr && real->contains("27")) || params.contains("27"))) {
        const auto old = legacyReal("27", [](double u) { return -24.0 + 48.0 * u; });
        if (!old) return false;
        const double mapped = adi::dsp::Shifter::freqEnvAmountFromHz(*old * 1000.0);
        setMigrated("27", mapped, (mapped + 24.0) / 48.0, "");
    }
    value["mappingVersion"] = 2;
    return true;
}
bool migrateLegacyReduxState(Payload& value) {
    if (value.contains("mappingVersion") && value.at("mappingVersion").is_number_integer() &&
        value.at("mappingVersion").get<int>() >= 2) {
        return true;
    }
    auto& params = value.at("params");
    Payload* real = value.contains("real") && value.at("real").is_object() ? &value.at("real") : nullptr;
    Payload* units = value.contains("units") && value.at("units").is_object() ? &value.at("units") : nullptr;
    for (auto it = params.begin(); it != params.end(); ++it) {
        if (!it->is_number()) return false;
        const double pos = it->get<double>();
        if (!std::isfinite(pos) || pos < 0.0 || pos > 1.0) return false;
    }
    auto legacyReal = [&](const char* id, auto fromNorm) -> std::optional<double> {
        if (real != nullptr && real->contains(id)) {
            const auto& v = real->at(id);
            if (!v.is_number()) return std::nullopt;
            const double r = v.get<double>();
            if (!std::isfinite(r)) return std::nullopt;
            return r;
        }
        if (params.contains(id)) return fromNorm(params.at(id).get<double>());
        return std::nullopt;
    };
    auto setMigrated = [&](const char* id, double newReal, double newNorm, const char* unit) {
        params[id] = std::clamp(newNorm, 0.0, 1.0);
        if (real != nullptr) (*real)[id] = newReal;
        if (units != nullptr) (*units)[id] = unit;
    };
    // id 1: Rate (old 20..48000 Hz log -> 20..41000 Hz log where >40500 is Off)
    if ((real != nullptr && real->contains("1")) || params.contains("1")) {
        const auto old = legacyReal("1", [](double u) { return 20.0 * std::pow(48000.0 / 20.0, u); });
        if (!old || !(*old > 0.0)) return false;
        const double mapped = *old > adi::dsp::Redux::kRateOffThreshold
            ? adi::dsp::Redux::kRateOffValue
            : adi::dsp::Redux::activeRateHz(*old);
        const double norm = std::log(mapped / adi::dsp::Redux::kRateMinHz) /
                            std::log(adi::dsp::Redux::kRateOffValue / adi::dsp::Redux::kRateMinHz);
        setMigrated("1", mapped, norm, "Hz");
    }
    // id 3: Bits (old 1..24 lin -> 1..17 lin where >16.5 is Off)
    if ((real != nullptr && real->contains("3")) || params.contains("3")) {
        const auto old = legacyReal("3", [](double u) { return 1.0 + 23.0 * u; });
        if (!old) return false;
        const double mapped = *old > adi::dsp::Redux::kBitsOffThreshold
            ? adi::dsp::Redux::kBitsOffValue
            : adi::dsp::Redux::activeBits(*old);
        const double norm = (mapped - adi::dsp::Redux::kBitsMin) /
                            (adi::dsp::Redux::kBitsOffValue - adi::dsp::Redux::kBitsMin);
        setMigrated("3", mapped, norm, "bits");
    }
    value["mappingVersion"] = 2;
    return true;
}
bool migrateLegacyEchoState(Payload& value) {
    if (value.contains("mappingVersion") && value.at("mappingVersion").is_number_integer() &&
        value.at("mappingVersion").get<int>() >= 2) {
        return true;
    }
    auto& params = value.at("params");
    Payload* real = value.contains("real") && value.at("real").is_object() ? &value.at("real") : nullptr;
    Payload* units = value.contains("units") && value.at("units").is_object() ? &value.at("units") : nullptr;
    for (auto it = params.begin(); it != params.end(); ++it) {
        if (!it->is_number()) return false;
        const double pos = it->get<double>();
        if (!std::isfinite(pos) || pos < 0.0 || pos > 1.0) return false;
    }
    auto legacyReal = [&](const char* id, const char* expectedUnit, auto fromNorm) -> std::optional<double> {
        if (real != nullptr && real->contains(id)) {
            const auto& v = real->at(id);
            if (!v.is_number()) return std::nullopt;
            const double r = v.get<double>();
            if (!std::isfinite(r)) return std::nullopt;
            const bool sameUnit = units == nullptr || !units->contains(id) ||
                                  (units->at(id).is_string() &&
                                   units->at(id).get_ref<const std::string&>() == expectedUnit);
            if (sameUnit) return r;
        }
        if (params.contains(id)) return fromNorm(params.at(id).get<double>());
        return std::nullopt;
    };
    auto setMigrated = [&](const char* id, double newReal, double newNorm, const char* unit) {
        params[id] = std::clamp(newNorm, 0.0, 1.0);
        if (real != nullptr) (*real)[id] = newReal;
        if (units != nullptr) (*units)[id] = unit;
    };
    // id 13: Input (old -24..+24 dB lin -> -100..+39 dB lin)
    if ((real != nullptr && real->contains("13")) || params.contains("13")) {
        const auto old = legacyReal("13", "dB", [](double u) { return -24.0 + 48.0 * u; });
        if (!old) return false;
        const double clamped = std::clamp(*old, -100.0, 39.0);
        setMigrated("13", clamped, (clamped + 100.0) / 139.0, "dB");
    }
    // id 15: Feedback (old 0..95 % lin -> 0..150 % lin)
    if ((real != nullptr && real->contains("15")) || params.contains("15")) {
        const auto old = legacyReal("15", "%", [](double u) { return 95.0 * u; });
        if (!old) return false;
        const double clamped = std::clamp(*old, 0.0, 150.0);
        setMigrated("15", clamped, clamped / 150.0, "%");
    }
    // id 24: LfoRate (old 0.01..20 Hz log -> 0.01..40 Hz log)
    if ((real != nullptr && real->contains("24")) || params.contains("24")) {
        const auto old = legacyReal("24", "Hz", [](double u) { return 0.01 * std::pow(2000.0, u); });
        if (!old || !(*old > 0.0)) return false;
        const double clamped = std::clamp(*old, 0.01, 40.0);
        setMigrated("24", clamped, std::log(clamped / 0.01) / std::log(4000.0), "Hz");
    }
    value["mappingVersion"] = 2;
    return true;
}
class BuiltinDevice final:public DeviceInstance {
public:
    BuiltinDevice(const BuiltinInfo& info,const rows::PluginRef& reference)
        :info_(info),declarations_(parsePdDeclarations(builtinDeclarations(info.uid))),
         native_(nativeFor(info)) {
        if(!native_)throw std::runtime_error("canonical built-in factory did not create "+std::string(info.name));
        identity_={reference.format,reference.uid,reference.name,reference.vendor,reference.version};
        // A missing version predates v2, as in upgradeBuiltinRanges. Leave the stored ref alone.
        if (info.parameterVersion != "1" && identity_.version.empty()) identity_.version = "1";
        // V1 envelopes and macro ranges address four slope positions and a
        // band-pass sidechain. Decode those positions only at the DSP boundary.
        legacyAutoFilter_ = info.uid == "org.adidaw.builtin.auto-filter" && identity_.version == "1";
        if (legacyAutoFilter_) {
            auto& slope = declarations_.params.at(1);
            slope.max = 3; slope.def = 2;
            slope.items = {"6","12","24","48"};
            declarations_.params.at(37).items.at(4) = "BP";
        }
        legacyUtility_ = info.uid == "org.adidaw.builtin.utility" && identity_.version == "1";
        if (legacyUtility_) {
            auto& channel = declarations_.params.at(2);
            channel.def = 3;
            channel.items = {"Left", "Right", "Swap", "Stereo"};
        }
        legacyReverb_ = info.uid == "org.adidaw.builtin.reverb" && identity_.version == "1";
        if (legacyReverb_) reverbV1(declarations_.params);
        targets_=std::make_unique<std::atomic<float>[]>(declarations_.params.size());
        edits_=std::make_unique<std::atomic<std::uint64_t>[]>(declarations_.params.size());
        appliedEdits_.assign(declarations_.params.size(),0);
        descriptors_.reserve(declarations_.params.size());
        for(std::size_t i=0;i<declarations_.params.size();++i) {
            const auto& declaration=declarations_.params[i];
            ParamDescriptor descriptor;descriptor.id=std::to_string(declaration.id);descriptor.name=declaration.name;
            descriptor.unit=declaration.unit;descriptor.domain=ParamDomain::Real;
            descriptor.minReal=declaration.min;descriptor.maxReal=declaration.max;descriptor.hasRealRange=true;
            descriptor.defaultValue=ParamValue::withReal(normalized(declaration,declaration.def),declaration.def);
            if(declaration.curve==PdCurve::Toggle) {descriptor.shape=ParamShape::Switch;descriptor.stepCount=2;descriptor.domain=ParamDomain::Enum;}
            else if(declaration.curve==PdCurve::Menu || declaration.curve==PdCurve::Int) {
                descriptor.stepCount=static_cast<std::int32_t>(declaration.max-declaration.min+1);
                descriptor.shape=descriptor.stepCount==2?ParamShape::Switch:ParamShape::Menu;descriptor.domain=ParamDomain::Enum;
                if (info.uid == "org.adidaw.builtin.auto-filter" && declaration.id == 2)
                    descriptor.shape = ParamShape::Menu;
                if (descriptor.shape == ParamShape::Menu && declaration.curve == PdCurve::Menu) {
                    descriptor.choiceLabels = declaration.items;
                } else if (descriptor.shape == ParamShape::Menu && declaration.curve == PdCurve::Int &&
                           descriptor.stepCount > 2 && descriptor.stepCount <= 256) {
                    descriptor.choiceLabels.reserve(static_cast<std::size_t>(descriptor.stepCount));
                    const auto first = static_cast<std::int64_t>(std::llround(declaration.min));
                    for (std::int32_t step = 0; step < descriptor.stepCount; ++step) {
                        auto label = std::to_string(first + step);
                        if (!declaration.unit.empty()) {
                            label.push_back(' ');
                            label += declaration.unit;
                        }
                        descriptor.choiceLabels.push_back(std::move(label));
                    }
                }
            }
            targets_[i].store(static_cast<float>(descriptor.defaultValue.normalized),std::memory_order_relaxed);
            descriptors_.push_back(std::move(descriptor));
        }
        current_.assign(descriptors_.size(),0.0);offset_.assign(descriptors_.size(),0.0);
        parameterSnapshot_.reserve(descriptors_.size());
        linkParamIndex_=info.uid=="org.adidaw.builtin.delay"?findIndex("9"):info.uid=="org.adidaw.builtin.echo"?findIndex("10"):descriptors_.size();
        samples_.declare(declarations_.samples);sampleBlock_.declare(declarations_.samples);
        if(info_.midi && !native_->usesTypedMidi())midi_.resize(4096);
    }
    const DeviceIdentity& identity()const noexcept override{return identity_;}
    // DEV-21: an instrument consumes the notes it is given; an effect passes them.
    engine::EventFlow eventFlow()const noexcept override{
        return info_.instrument?engine::EventFlow::Consume:engine::EventFlow::Through;
    }
    bool wantsDeviceTransport()const noexcept override{return info_.usesTransportPosition;}
    std::int32_t sidechainInputChannels() const noexcept override {
        // Compressor, Multiband Dynamics, Glue Compressor, and Gate read a stereo key
        // after their stereo program. Auto Filter and Vocoder have four inputs without a device key yet.
        return info_.inputs == 4 &&
                       (info_.uid == "org.adidaw.builtin.compressor" ||
                        info_.uid == "org.adidaw.builtin.multiband-dynamics" ||
                        info_.uid == "org.adidaw.builtin.glue-compressor" ||
                        info_.uid == "org.adidaw.builtin.gate")
                   ? 2
                   : 0;
    }
    bool loaded()const noexcept override{return native_!=nullptr;}
    std::int32_t paramCount()const noexcept override{return static_cast<std::int32_t>(descriptors_.size());}
    const ParamDescriptor* paramAt(std::int32_t index)const noexcept override {
        return index>=0 && static_cast<std::size_t>(index)<descriptors_.size()?&descriptors_[static_cast<std::size_t>(index)]:nullptr;
    }
    ParamValue getParam(const std::string& id)const noexcept override {
        const auto index=findIndex(id);
        if(index==descriptors_.size())return {};
        const double value=targets_[index].load(std::memory_order_relaxed);
        return ParamValue::withReal(value,natural(declarations_.params[index],value));
    }
    bool setParam(const std::string& id,const ParamValue& value) override {
        const auto index=findIndex(id);
        if(index==descriptors_.size())return false;
        // DF-E37 (c): a value's real part is honoured where the engine's real
        // is the true one (see builtin_values.hpp).
        const auto position=builtin_values::positionFor(declarations_.params[index],value);
        if(!position)return false;
        store(index,static_cast<float>(*position));
        parameterRevision_.fetch_add(1,std::memory_order_release);
        return true;
    }
    bool supportsParameterPair(const ParameterPair& pair) const noexcept override {
        return canPair(findIndex(pair[0].first),findIndex(pair[1].first));
    }
    bool setParameterPair(const ParameterPair& pair) override {
        const auto first = findIndex(pair[0].first);
        const auto second = findIndex(pair[1].first);
        if (!canPair(first,second)) return false;
        const auto position = [&](std::size_t index, double value) {
            return builtin_values::positionFor(declarations_.params[index],ParamValue::fromNormalized(value));
        };
        const auto firstPosition = position(first,pair[0].second);
        const auto secondPosition = position(second,pair[1].second);
        if (!firstPosition || !secondPosition) return false;

        // Message thread. An overlapping audio snapshot sees either the previous
        // pair or the whole replacement; an in-flight publish is never waited on.
        pairRevision_.fetch_add(1,std::memory_order_acq_rel);
        store(first,static_cast<float>(*firstPosition));
        store(second,static_cast<float>(*secondPosition));
        pairRevision_.fetch_add(1,std::memory_order_release);
        parameterRevision_.fetch_add(1,std::memory_order_release);
        return true;
    }
    std::string paramText(const std::string& id,double value)const override {
        const auto index=findIndex(id);if(index==descriptors_.size() || !std::isfinite(value))return {};
        const auto& declaration=declarations_.params[index];const double real=natural(declaration,value);
        if (info_.uid == "org.adidaw.builtin.multiband-dynamics" && declaration.id >= 23 && declaration.id <= 28) {
            // Above and Below store opposite signed departures from unity slope.
            const double slope = declaration.id < 26 ? 1 + real : 1 - real;
            return slope <= 0 ? "1 : inf" : "1 : " + formatFixed(1 / slope, 2, "");
        }
        if (info_.uid == "org.adidaw.builtin.utility") {
            if (id == "11" && real <= -120) return "-inf dB";
            if (id == "12" || id == "6") {
                const bool pan = id == "12";
                const auto amount = std::lround(pan ? real * .5 : real);
                if (!amount) return pan ? "C" : "0";
                return std::to_string(std::abs(amount)) + (pan ? (amount < 0 ? "L" : "R") : (amount < 0 ? "M" : "S"));
            }
        }
        if (info_.uid == "org.adidaw.builtin.shifter") {
            const auto modeIndex = findIndex("1");
            const int mode = modeIndex < descriptors_.size()
                ? static_cast<int>(std::clamp(std::round(natural(
                    declarations_.params[modeIndex],
                    targets_[modeIndex].load(std::memory_order_relaxed))), 0.0, 2.0))
                : 0;
            if (declaration.id == 2) {
                if (mode == 0) return formatFixed(real, 1, " st");
                if (mode == 1) return formatShifterHz(adi::dsp::Shifter::freqCoarseHz(real));
                return formatShifterHz(adi::dsp::Shifter::ringCoarseHz(real));
            }
            if (declaration.id == 3)
                return mode == 0 ? formatFixed(real, 0, " ct")
                                 : formatShifterHz(adi::dsp::Shifter::fineHz(real));
            if (declaration.id == 4)
                return mode == 0 ? formatFixed(real, 0, " ct") : formatShifterHz(real);
            if (declaration.id == 9) return formatFixed(real, 1, " ms");
            if (declaration.id == 23)
                return mode == 0 ? formatFixed(real, 1, " st")
                                 : formatShifterHz(adi::dsp::Shifter::freqLfoAmountHz(real));
            if (declaration.id == 27)
                return mode == 0 ? formatFixed(real, 1, " st")
                                 : formatShifterHz(adi::dsp::Shifter::freqEnvAmountHz(real));
        }
        if (info_.uid == "org.adidaw.builtin.redux") {
            if (declaration.id == 1) return formatReduxRate(real);
            if (declaration.id == 3) return formatReduxBits(real);
        }
        if (info_.uid == "org.adidaw.builtin.reverb" && (id == "29" || id == "30") && real <= -120)
            return "-inf dB";
        if (echoNoteTime(info_, declaration)) {
            if (auto division = echoNoteFraction(real); !division.empty())
                return division;
        }
        if (echoInput(info_, declaration) && real <= declaration.min) return "-inf dB";
        if(declaration.curve==PdCurve::Menu) {
            const auto item=static_cast<std::size_t>(real);
            if(item<declaration.items.size())return declaration.items[item];
        }
        std::ostringstream text;text<<real;if(!declaration.unit.empty())text<<' '<<declaration.unit;return text.str();
    }
    ParameterTextValue paramValueFromText(const std::string& id, const std::string& text) const override {
        const auto index = findIndex(id);
        if (index == descriptors_.size())
            return {};
        const auto& declaration = declarations_.params[index];
        if (info_.uid == "org.adidaw.builtin.multiband-dynamics" && declaration.id >= 23 && declaration.id <= 28) {
            const bool above = declaration.id < 26;
            // Live uses 1 : ratio for both directions. Bare numbers edit the right side.
            auto number = trimSpaces(text);
            if (const auto colon = number.find(':'); colon != std::string_view::npos) {
                if (parameterNumber(number.substr(0, colon), {}) != 1.) return {true, std::nullopt};
                number = trimSpaces(number.substr(colon + 1));
            }
            if (equalsIgnoreCase(number, "inf")) return {true, above ? 0. : 1.};
            const auto ratio = parameterNumber(number, {});
            if (!ratio || *ratio <= 0) return {true, std::nullopt};
            const double slope = 1 / *ratio;
            const double real = above ? slope - 1 : 1 - slope;
            if (real < declaration.min || real > declaration.max) return {true, std::nullopt};
            return {true, normalized(declaration, real)};
        }
        if (info_.uid == "org.adidaw.builtin.utility") {
            if (id == "11" && (text == "-inf dB" || text == "-inf")) return {true, 0.};
            if (id == "12" && text == "C") return {true, .5};
            if ((id == "12" || id == "6") && !text.empty()) {
                const bool pan = id == "12";
                const char suffix = text.back();
                const bool negative = suffix == (pan ? 'L' : 'M');
                if (negative || suffix == (pan ? 'R' : 'S')) {
                    const auto amount = parameterNumber(std::string_view(text).substr(0, text.size()-1), {});
                    if (!amount || *amount < 0 || *amount > (pan ? 50 : 100)) return {true, std::nullopt};
                    const double real = *amount * (pan ? 2 : 1) * (negative ? -1 : 1);
                    return {true, normalized(declaration, real)};
                }
            }
        }
        if (info_.uid == "org.adidaw.builtin.shifter") {
            const auto modeIndex = findIndex("1");
            const int mode = modeIndex < descriptors_.size()
                ? static_cast<int>(std::clamp(std::round(natural(
                    declarations_.params[modeIndex],
                    targets_[modeIndex].load(std::memory_order_relaxed))), 0.0, 2.0))
                : 0;
            if (declaration.id == 2) {
                if (mode == 0) {
                    const auto st = parameterNumber(text, "st");
                    return {true, st ? std::optional{normalized(declaration, *st)} : std::nullopt};
                }
                const auto hz = parseShifterHz(text);
                if (!hz) return {true, std::nullopt};
                const double raw = mode == 1 ? adi::dsp::Shifter::freqCoarseFromHz(*hz)
                                             : adi::dsp::Shifter::ringCoarseFromHz(*hz);
                return {true, normalized(declaration, raw)};
            }
            if (declaration.id == 3) {
                if (mode == 0) {
                    const auto ct = parameterNumber(text, "ct");
                    return {true, ct ? std::optional{normalized(declaration, *ct)} : std::nullopt};
                }
                const auto hz = parseShifterHz(text);
                return {true, hz ? std::optional{normalized(declaration, adi::dsp::Shifter::fineFromHz(*hz))}
                                 : std::nullopt};
            }
            if (declaration.id == 4) {
                const auto parsed = mode == 0 ? parameterNumber(text, "ct") : parseShifterHz(text);
                return {true, parsed ? std::optional{normalized(declaration, *parsed)} : std::nullopt};
            }
            if (declaration.id == 23) {
                if (mode == 0) {
                    const auto st = parameterNumber(text, "st");
                    return {true, st ? std::optional{normalized(declaration, *st)} : std::nullopt};
                }
                const auto hz = parseShifterHz(text);
                return {true, hz ? std::optional{normalized(declaration, adi::dsp::Shifter::freqLfoAmountFromHz(*hz))}
                                 : std::nullopt};
            }
            if (declaration.id == 27) {
                if (mode == 0) {
                    const auto st = parameterNumber(text, "st");
                    return {true, st ? std::optional{normalized(declaration, *st)} : std::nullopt};
                }
                const auto hz = parseShifterHz(text);
                return {true, hz ? std::optional{normalized(declaration, adi::dsp::Shifter::freqEnvAmountFromHz(*hz))}
                                 : std::nullopt};
            }
        }
        if (info_.uid == "org.adidaw.builtin.redux") {
            if (declaration.id == 1) {
                const auto parsed = parseReduxRate(text);
                return {true, parsed ? std::optional{normalized(declaration, *parsed)} : std::nullopt};
            }
            if (declaration.id == 3) {
                const auto parsed = parseReduxBits(text);
                return {true, parsed ? std::optional{normalized(declaration, *parsed)} : std::nullopt};
            }
        }
        if (info_.uid == "org.adidaw.builtin.reverb" && declaration.min == -120 &&
            (id == "29" || id == "30") && (text == "-inf" || text == "-inf dB")) return {true, 0.};
        std::optional<double> value;
        if (echoInput(info_, declaration) && negativeInfinity(text))
            value = declaration.min;
        else if (echoNoteTime(info_, declaration))
            value = echoNoteNumber(text);
        else
            value = parameterNumber(text, declaration.unit);
        return {true, value ? std::optional{normalized(declaration, *value)} : std::nullopt};
    }
    auto multibandMonitor() const noexcept { return native_->multibandMonitor(); }
    auto vocoderMeters() const noexcept { return native_->vocoderMeters(); }
    ReactivationGate& gateForTesting()noexcept{return gate_;}
    void prepare(double rate,std::int32_t frames)override {
        if(prepared_ && rate==rate_ && frames==frames_)return;
        if(!std::isfinite(rate) || rate<=0 || rate>768000 || frames<=0)throw std::runtime_error("invalid built-in format");
        const ReactivationGate::Hold hold(gate_);
        // Prepare every potentially throwing sample first; the old live slot remains
        // intact if a new rate cannot be prepared.
        std::vector<std::pair<std::int32_t,std::unique_ptr<PdSampleBuffer>>> preparedSamples;
        for(const auto& [slot,state]:sampleStates_)preparedSamples.emplace_back(slot,restoreBuiltinSample(state,rate));
        native_->prepare(rate,frames);
        if(native_->usesTypedMidi())
            typedMidi_.resize(static_cast<std::size_t>(std::max(
                engine::Graph::deriveEventCapacity(rate,frames,32),512)));
        for(auto& [slot,sample]:preparedSamples)(void)samples_.publish(slot,std::move(sample));
        applyParameters(true);publishLatency();
        router_.configure(expressionRouteFor(routeChoice_.load(std::memory_order_acquire)),engine::ExpressionCaps{},15);
        router_.reset();
        if(!native_->usesTypedMidi() && info_.midi)native_->resetMidi();
        bypassResetPending_.store(false,std::memory_order_relaxed);
        rate_=rate;frames_=frames;prepared_=true;
    }
    void release()override {
        const ReactivationGate::Hold hold(gate_);
        if(native_->usesTypedMidi())native_->resetTypedMidi();
        else if(info_.midi)native_->resetMidi();
        router_.reset();
        bypassResetPending_.store(false,std::memory_order_relaxed);
        prepared_=false;
    }
    bool needsBypassTransition(std::int32_t)noexcept override {
        return (native_->usesTypedMidi() || info_.midi) && bypassResetPending_.load(std::memory_order_relaxed);
    }
    void processBypassTransition(const engine::NodeIo&)noexcept override {
        const ReactivationGate::Pass pass(gate_);
        if(!pass || !prepared_)return;
        if((native_->usesTypedMidi() || info_.midi) && bypassResetPending_.exchange(false,std::memory_order_relaxed)) {
            if(native_->usesTypedMidi())native_->resetTypedMidi();
            else {router_.reset();native_->resetMidi();}
        }
    }
    void process(const engine::NodeIo& io)noexcept override {
        const ReactivationGate::Pass pass(gate_);
        if(!pass || !prepared_){passThrough(io);return;}
        applyParameters();
        if(io.transport && !info_.usesTransportPosition)native_->tempo(io.transport->bpm);
        engine::MpeOutList messages(midi_.data(),static_cast<std::int32_t>(midi_.size()));
        engine::EventList notes(typedMidi_.data(),static_cast<std::int32_t>(typedMidi_.size()));
        const bool typed=native_->usesTypedMidi();
        const auto choice=routeChoice_.load(std::memory_order_acquire);
        const auto desired=expressionRouteFor(choice);
        if(typed) {
            bypassResetPending_.store(true,std::memory_order_relaxed);
            const auto packed=mpeZonePacked_.load(std::memory_order_acquire);
            if(choice==engine::RouteChoice::Plain) {
                native_->setTypedMidiMpeZone(false,-1,0);
            } else if(choice==engine::RouteChoice::MpeMidi || packed!=0) {
                const auto zone=packed!=0?engine::MpeOutputZone::fromPacked(packed):engine::MpeOutputZone{};
                std::uint16_t mask=0;
                for(int idx=0;idx<static_cast<int>(zone.memberCount);++idx)
                    mask=static_cast<std::uint16_t>(mask|(1u<<zone.memberChannel(idx)));
                native_->setTypedMidiMpeZone(true,zone.masterChannel(),mask);
            } else {
                native_->setTypedMidiMpeZone(true,-1,0);
            }
            for(const auto& event:io.events) {
                const bool perNoteExpression=event.type==engine::EventType::NoteExpression && event.noteId!=0;
                if(engine::isNoteStream(event.type) && !(desired==engine::ExpressionRoute::Plain && perNoteExpression))
                    notes.push(event);
            }
            if(notes.dropped()!=0) {
                native_->resetTypedMidi();
                notes.clear();
            }
        } else if(info_.midi) {
            bypassResetPending_.store(true,std::memory_order_relaxed);
            if(router_.current()!=desired)router_.switchTo(desired,io.blockOffset,messages);
            router_.route(io.events.first,io.events.count,io.blockOffset,messages);
        }
        const PdSampleBlock::Read read(sampleBlock_,samples_);
        bool automated=false;
        for(std::int32_t e=0;e<io.events.count && !automated;++e) {
            const auto& event=io.events.first[e];
            automated=(event.type==engine::EventType::ParamValue || event.type==engine::EventType::ParamMod) &&
                      indexOfWireId(event.paramId)!=descriptors_.size();
        }
        if(!automated) {
            // No lane moves this device in this block: exactly as before.
            for(std::int32_t i=0;i<messages.size();++i)native_->midi(messages.at(i));
            auto piece=io;
            if(typed)piece.events={notes.begin(),notes.size()};
            native_->process(piece);publishLatency();return;
        }
        // DF-E50: a lane's ParamValue (and a modulator's ParamMod) addressed to
        // this device is applied AT ITS FRAME: the native process is split
        // there, and the notes routed for the block reach the core before the
        // piece they fall in. Frames count from the block's start; one before
        // this segment applies at its start, one past it at its end.
        const std::int32_t start=io.blockOffset,end=io.blockOffset+std::max(0,io.frames);
        std::int32_t position=start,message=0,note=0;
        const auto feed=[&](std::int32_t before) {
            for(;message<messages.size() && messages.at(message).frame<before;++message)native_->midi(messages.at(message));
        };
        const auto run=[&](std::int32_t until) {
            if(until<=position)return;
            feed(until);
            engine::NodeIo piece=io;piece.blockOffset=position;piece.frames=until-position;
            if(typed) {
                const auto first=note;
                while(note<notes.size() && notes.at(note).frame<until)++note;
                piece.events={notes.begin()+first,note-first};
            }
            // A position-synced core keeps its own clock after the segment's
            // first piece: io's transport is the segment start's, not this piece's.
            if(info_.usesTransportPosition && position>start){piece.deviceTransport=nullptr;piece.transport=nullptr;}
            native_->process(piece);position=until;
        };
        for(std::int32_t e=0;e<io.events.count;++e) {
            const auto& event=io.events.first[e];
            if(event.type!=engine::EventType::ParamValue && event.type!=engine::EventType::ParamMod)continue;
            const auto index=indexOfWireId(event.paramId);
            if(index==descriptors_.size() || !std::isfinite(event.value))continue;
            run(std::clamp(event.frame,start,end));
            if(event.type==engine::EventType::ParamValue)current_[index]=std::clamp(event.value,0.0,1.0);
            else offset_[index]=event.value;
            send(index);
        }
        run(end);
        feed(std::numeric_limits<std::int32_t>::max());
        publishLatency();
    }
    std::int32_t latencySamples()const noexcept override{return latency_.load(std::memory_order_relaxed);}
    std::uint64_t latencyEpoch()const noexcept override{return epoch_.load(std::memory_order_relaxed);}
    bool setExpressionRoute(engine::RouteChoice choice)override {
        if(choice==engine::RouteChoice::NoteExpression)return false;
        routeChoice_.store(choice,std::memory_order_release);
        return true;
    }
    std::optional<engine::MpeOutputZone> mpeOutputZone()const noexcept override {
        if(!native_->usesTypedMidi())return std::nullopt;
        const auto packed=mpeZonePacked_.load(std::memory_order_acquire);
        return packed!=0?engine::MpeOutputZone::fromPacked(packed):engine::MpeOutputZone{};
    }
    bool setMpeOutputZone(engine::MpeOutputZone zone)noexcept override {
        if(!native_->usesTypedMidi() || !zone.valid())return false;
        mpeZonePacked_.store(zone==engine::MpeOutputZone{}?std::uint8_t{0}:zone.packed(),std::memory_order_release);
        return true;
    }
    void pumpMainThread()override{(void)samples_.collect();}
    std::vector<std::string> stateRoles()const override {
        std::vector<std::string> roles{"state"};
        for(const auto& declaration:declarations_.samples)roles.push_back("sample:"+std::to_string(declaration.id));
        return roles;
    }
    std::vector<std::uint8_t> saveState(const std::string& role)const override {
        if(role!="state") {
            for(const auto& declaration:declarations_.samples)if(role=="sample:"+std::to_string(declaration.id)) {
                const auto found=sampleStates_.find(declaration.id);
                return Payload::to_cbor(found==sampleStates_.end()?emptyBuiltinSample(info_.uid,declaration.id):found->second);
            }
            return {};
        }
        auto value=extra_;value["version"]=1;value["uid"]=info_.uid;
        if(info_.uid=="org.adidaw.builtin.shifter" || info_.uid=="org.adidaw.builtin.redux" ||
           info_.uid=="org.adidaw.builtin.echo")value["mappingVersion"]=2;
        if (info_.parameterVersion != "1") value["parameterVersion"] = identity_.version == "1" ? 1 : 2;
        // DF-E37 (c): each value in its unit beside its position, so a range
        // change keeps what the project plays (ADR-0188 d3).
        std::vector<float> positions(descriptors_.size());
        for(std::size_t i=0;i<descriptors_.size();++i)positions[i]=targets_[i].load(std::memory_order_relaxed);
        builtin_values::write(value,declarations_.params,positions.data());
        return Payload::to_cbor(value);
    }
    bool loadState(const std::string& role,const std::vector<std::uint8_t>& bytes)override {
        if(role!="state") {
            try {
                if(bytes.size()>40u*1024u*1024u)return false;
                const auto value=json_reader::fromCbor(bytes);const auto metadata=inspectBuiltinSample(value);
                if(metadata.uid!=info_.uid || role!="sample:"+std::to_string(metadata.slot) || !samples_.has(metadata.slot))return false;
                const double rate=prepared_?rate_:(metadata.empty || !value.contains("derived")?48000:value.at("derived").at("rate").get<double>());
                auto prepared=restoreBuiltinSample(value,rate);
                // Allocate/copy before publication; a failed state never half-applies.
                auto pending=sampleStates_;pending[metadata.slot]=value;
                if(!samples_.publish(metadata.slot,std::move(prepared)))return false;
                sampleStates_.swap(pending);return true;
            }catch(const std::exception&){return false;}
        }
        try {
            auto value=json_reader::fromCbor(bytes);
            // Compared as strings on purpose: json against std::string is ambiguous on
            // MSVC 14.51 once <string_view>'s rewritten operator== is a candidate (C2666).
            const auto& uid=value.at("uid");
            if(value.at("version")!=1 || !uid.is_string() || uid.get_ref<const std::string&>()!=info_.uid || !value.at("params").is_object())return false;
            if(info_.uid=="org.adidaw.builtin.shifter" && !migrateLegacyShifterState(value))return false;
            if(info_.uid=="org.adidaw.builtin.redux" && !migrateLegacyReduxState(value))return false;
            if(info_.uid=="org.adidaw.builtin.echo" && !migrateLegacyEchoState(value))return false;
            std::vector<std::pair<std::size_t,float>> pending;
            // A v1 preset imported into a new instance stores menu ordinals
            // as both positions and real values. Rebase both representations.
            // SC-480. A preset without the new declaration uses the ten-choice
            // Type scale. A real menu ordinal, when present, still takes priority.
            if (info_.uid == "org.adidaw.builtin.auto-filter" && !value.at("params").contains("43") &&
                value.at("params").contains("1")) {
                const double old = value.at("params").at("1").get<double>();
                if (!(old >= 0 && old <= 1)) return false;
                value["params"]["1"] = std::round(old * 9) / 10;
            }
            if (info_.uid == "org.adidaw.builtin.auto-filter" && !legacyAutoFilter_ &&
                value.value("parameterVersion",1) == 1 && value.at("params").contains("2")) {
                const double old = value.at("params").at("2").get<double>();
                if (!std::isfinite(old) || old < 0 || old > 1) return false;
                const double slope = old < .5 ? 0 : 1;
                value["params"]["2"] = slope;
                if (value.contains("real") && value.at("real").contains("2")) value["real"]["2"] = slope;
            }
            // DF-E37 (c): the real value is preferred, clamped and turned back
            // into a position; a bad known value refuses the whole state.
            if (info_.uid == "org.adidaw.builtin.reverb" && !legacyReverb_ && value.value("parameterVersion",1) == 1) {
                auto old = declarations_.params;
                reverbV1(old);
                if (!builtin_values::read(value,old,pending)) return false;
                double low = 100, high = 12000;
                bool lowOn = true, highOn = false;
                for (auto& [i,position] : pending) {
                    const auto real = natural(old[i], position);
                    if (i == 0) lowOn = real >= .5;
                    if (i == 2) highOn = real >= .5;
                    if (i == 1) low = real;
                    if (i == 3) high = real;
                    position = static_cast<float>(normalized(declarations_.params[i], real));
                }
                const auto [centre,width] = reverbBand(low,high,lowOn,highOn);
                std::erase_if(pending, [](const auto& item) { return item.first == 1 || item.first == 3; });
                pending.emplace_back(1,static_cast<float>(normalized(declarations_.params[1],centre)));
                pending.emplace_back(3,static_cast<float>(normalized(declarations_.params[3],width)));
            } else if(!builtin_values::read(value,declarations_.params,pending))return false;
            // Read the real value or position first, then convert just the supplied Channel.
            if (info_.uid == "org.adidaw.builtin.utility" && (value.value("parameterVersion", 1) == 1) != legacyUtility_)
                for (auto& [index, position] : pending)
                    if (declarations_.params[index].id == 3)
                        position = static_cast<float>(builtin_values::convertUtilityChannel(position, legacyUtility_));
            // DF-E57: a parameter the state set (by its position or by its
            // real value) keeps that value; every one it did not set returns
            // to its default, for every built-in: a newer version's added
            // parameters and a partial preset never keep a stale value.
            std::vector<bool> restored(descriptors_.size(),false);
            for(const auto& entry:pending) {
                if(entry.first<restored.size()) {
                    restored[entry.first]=true;
                }
            }
            for(std::size_t i=0;i<descriptors_.size();++i) {
                if(!restored[i]) {
                    pending.emplace_back(i,static_cast<float>(descriptors_[i].defaultValue.normalized));
                }
            }
            // ADI-Shaper also holds its audio while the whole state applies
            // (its flag); the others apply within one block, as before.
            std::optional<ReactivationGate::Hold> hold;
            if(info_.resetMissingParameters) {
                hold.emplace(gate_);
            }
            extra_=std::move(value);
            pairRevision_.fetch_add(1,std::memory_order_acq_rel);
            for(const auto& [index,target]:pending)store(index,target);
            stateRevision_.fetch_add(1,std::memory_order_release);
            pairRevision_.fetch_add(1,std::memory_order_release);
            parameterRevision_.fetch_add(1,std::memory_order_release);
            return true;
        }catch(const std::exception&){return false;}
    }
private:
    std::size_t findIndex(const std::string& id)const noexcept {
        for(std::size_t i=0;i<descriptors_.size();++i)if(descriptors_[i].id==id)return i;
        return descriptors_.size();
    }
    bool canPair(std::size_t first, std::size_t second) const noexcept {
        return first != second && first < descriptors_.size() && second < descriptors_.size() &&
               descriptors_[first].shape == ParamShape::Continuous && descriptors_[second].shape == ParamShape::Continuous;
    }
    void applyParameters(bool force=false)noexcept {
        // Writers publish their new targets before advancing the revision. A
        // change during this scan leaves another scan due on the next block.
        forceParameterRefresh_ |= force;
        const auto revision=parameterRevision_.load(std::memory_order_acquire);
        if(!forceParameterRefresh_ && revision==appliedRevision_)return;
        const auto pairRevision=pairRevision_.load(std::memory_order_acquire);
        if((pairRevision & 1u)!=0)return;
        const auto stateRevision=stateRevision_.load(std::memory_order_acquire);
        parameterSnapshot_.clear();
        for(std::size_t i=0;i<descriptors_.size();++i) {
            // DF-E61: an edit is counted, not compared: a stored value that
            // went A to B and back to A since the last scan is still an edit,
            // though it ends where the last scan saw it. The count is read
            // before the value, so an edit landing in between is applied
            // again on the next scan, never lost.
            const auto edits=edits_[i].load(std::memory_order_acquire);
            if(forceParameterRefresh_ || edits!=appliedEdits_[i])
                parameterSnapshot_.push_back({i,edits,targets_[i].load(std::memory_order_acquire)});
        }
        if (pairRevision != pairRevision_.load(std::memory_order_acquire)) return;
        const bool forced=forceParameterRefresh_;
        const bool stateChanged=stateRevision!=appliedStateRevision_;
        appliedRevision_=revision;
        appliedStateRevision_=stateRevision;
        forceParameterRefresh_=false;
        bool sentLink=false;
        for (const auto& change:parameterSnapshot_) {
            appliedEdits_[change.index]=change.edits;
            // The stored value (the user's knob) changed: it is the value
            // in force again until the lane's next event (DF-E50).
            current_[change.index]=change.target;
            send(change.index);
            if (change.index == linkParamIndex_) sentLink = true;
        }
        // Delay and Echo track live right-channel edits while Link is on, and
        // restore Left as leader when Link arrives last in a snapshot. A state
        // recall on a prepared device may leave Link unchanged, so resend Link
        // after the changed parameters without disturbing any active lane.
        if (stateChanged && !forced && !sentLink && linkParamIndex_ < descriptors_.size())
            send(linkParamIndex_);
    }
    /// Message side: a new stored value. Only a change counts as an edit, so
    /// a write of the value already stored leaves a lane's value in force.
    void store(std::size_t i,float target)noexcept {
        if(targets_[i].exchange(target,std::memory_order_acq_rel)!=target)edits_[i].fetch_add(1,std::memory_order_release);
    }
    /// The value in force plus any modulation offset, through the declaration's curve.
    void send(std::size_t i)noexcept {
        if (legacyReverb_ && i < 4) {
            const auto position = [this](std::size_t j) { return std::clamp(current_[j]+offset_[j],0.,1.); };
            const auto [centre,width] = reverbBand(natural(declarations_.params[1],position(1)),
                natural(declarations_.params[3],position(3)),position(0)>=.5,position(2)>=.5);
            native_->sendParameter(2,static_cast<float>(centre));
            native_->sendParameter(4,static_cast<float>(width));
            if (i == 1 || i == 3) return;
        }
        double value=std::clamp(current_[i]+offset_[i],0.0,1.0);
        // Lanes and macro ranges stay in the ref's order until they reach the DSP.
        if (legacyUtility_ && declarations_.params[i].id == 3)
            value = builtin_values::convertUtilityChannel(value, false);
        if (legacyAutoFilter_) {
            const auto& declaration = declarations_.params[i];
            if (declaration.id == 2) {
                constexpr float slopes[]{2,0,1,3}; // legacy 6, 12, 24, legacy 48
                native_->sendParameter(2,slopes[static_cast<std::size_t>(natural(declaration,value))]);
                return;
            }
            if (declaration.id == 38 && natural(declaration,value) == 4) {
                native_->sendParameter(38,6); // legacy Band Pass
                return;
            }
        }
        (void)native_->sendParameter(declarations_.params[i].id,static_cast<float>(natural(declarations_.params[i],value)));
    }
    /// An event's paramId is the declaration's id (the lane's param_ref, parsed).
    std::size_t indexOfWireId(std::uint32_t id)const noexcept {
        for(std::size_t i=0;i<declarations_.params.size();++i)
            if(declarations_.params[i].id>=0 && static_cast<std::uint32_t>(declarations_.params[i].id)==id)return i;
        return descriptors_.size();
    }
    void publishLatency()noexcept {
        const auto latency=native_->latencySamples();
        if(latency_.exchange(latency,std::memory_order_relaxed)!=latency)epoch_.fetch_add(1,std::memory_order_relaxed);
    }
    static engine::ExpressionRoute expressionRouteFor(engine::RouteChoice choice) noexcept {
        return choice==engine::RouteChoice::Plain ? engine::ExpressionRoute::Plain : engine::ExpressionRoute::MpeMidi;
    }
    bool legacyUtility_ = false;
    bool legacyAutoFilter_ = false;
    const BuiltinInfo& info_;DeviceIdentity identity_;PdDeclarations declarations_;
    std::unique_ptr<NativePdDevice> native_;std::vector<ParamDescriptor> descriptors_;
    bool legacyReverb_ = false;
    std::unique_ptr<std::atomic<float>[]> targets_;
    /// DF-E61: per parameter, how many times its stored value has changed
    /// (message side), and the count the audio thread last applied.
    std::unique_ptr<std::atomic<std::uint64_t>[]> edits_;std::vector<std::uint64_t> appliedEdits_;
    /// Audio thread (DF-E50): the normalized value in force, the stored target
    /// or the lane's latest, and the modulation offset on it, per parameter.
    std::vector<double> current_,offset_;
    std::size_t linkParamIndex_=0;
    std::atomic<std::uint64_t> parameterRevision_{0};std::uint64_t appliedRevision_=0;
    std::atomic<std::uint64_t> stateRevision_{0};std::uint64_t appliedStateRevision_=0;
    std::atomic<std::uint64_t> pairRevision_{0};
    struct ParameterSnapshot {std::size_t index;std::uint64_t edits;float target;};
    std::vector<ParameterSnapshot> parameterSnapshot_;
    bool forceParameterRefresh_=false;
    ReactivationGate gate_;bool prepared_=false;double rate_=0;std::int32_t frames_=0;
    std::atomic<bool> bypassResetPending_{false};
    std::atomic<std::int32_t> latency_{0};std::atomic<std::uint64_t> epoch_{0};
    std::atomic<engine::RouteChoice> routeChoice_{engine::RouteChoice::Auto};
    std::atomic<std::uint8_t> mpeZonePacked_{0};
    engine::MpeRouter router_;std::vector<engine::MpeOut> midi_;
    std::vector<engine::Event> typedMidi_;
    PdSampleSlots samples_;PdSampleBlock sampleBlock_;Payload extra_=Payload::object();
    std::map<std::int32_t,Payload> sampleStates_;
};
#endif
}
ReactivationGate* detail::builtinGateForTesting([[maybe_unused]] DeviceInstance& instance)noexcept {
#if ADI_WITH_PD
    if(auto* builtin=dynamic_cast<BuiltinDevice*>(&instance))return &builtin->gateForTesting();
#endif
    return nullptr;
}
std::shared_ptr<dsp::MultibandMonitor> builtinMultibandMonitor([[maybe_unused]] const DeviceInstance& instance) noexcept {
#if ADI_WITH_PD
    if (const auto* builtin = dynamic_cast<const BuiltinDevice*>(&instance)) return builtin->multibandMonitor();
#endif
    return {};
}
std::shared_ptr<const VocoderMeters> builtinVocoderMeters([[maybe_unused]] const DeviceInstance& instance) noexcept {
#if ADI_WITH_PD
    if (const auto* builtin = dynamic_cast<const BuiltinDevice*>(&instance)) return builtin->vocoderMeters();
#endif
    return {};
}
std::unique_ptr<DeviceInstance> makeBuiltinDevice(const engine::DeviceRequest& request,std::string& error) {
    try {
        if(!request.ref || request.ref->format!="internal"){error="built-in loader needs an internal plug-in reference";return {};}
        if(mix::functionForReference(request.ref->format,request.ref->uid))return makeMixFunction(request,error);
        const auto* info=findBuiltin(request.ref->uid);
        if(!info){error="unknown built-in device UID: "+request.ref->uid;return {};}
        if(info->category=="MIDI Effects")return makeMidiEffect(request);
        if(!info->available){error=std::string(info->name)+" is not available through this built-in loader";return {};}
#if ADI_WITH_PD
        return std::make_unique<BuiltinDevice>(*info,*request.ref);
#else
        error="built-in support is disabled in this build";return {};
#endif
    }catch(const std::exception& exception){error=exception.what();return {};}
}
engine::DeviceLoader withBuiltinDevices(engine::DeviceLoader fallback) {
    return [fallback=std::move(fallback)](const engine::DeviceRequest& request,std::string& error) {
        if(request.ref && request.ref->format=="internal")return makeBuiltinDevice(request,error);
        if(fallback)return fallback(request,error);
        error="no external-format device loader";return std::unique_ptr<DeviceInstance>{};
    };
}
}
