// SPDX-License-Identifier: GPL-3.0-or-later
//
// See device_model.hpp for why this file has no JUCE in it.

#include "juce/device_model.hpp"
#include "adi/gesture_navigation_detail.hpp"
#include <stdexcept>

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>
#include <utility>

namespace adi::device {

std::optional<double> parameterNumber(std::string_view text, std::string_view unit) {
    constexpr auto whitespace = " \t\r\n";
    const auto last = text.find_last_not_of(whitespace);
    if (last == std::string_view::npos)
        return std::nullopt;
    text = text.substr(0, last + 1);
    if (text.ends_with(unit))
        text.remove_suffix(unit.size());
    std::string normalized(text);
    if (const auto comma = normalized.find(','); comma != std::string::npos) {
        if (normalized.find('.') != std::string::npos || normalized.find(',', comma + 1) != std::string::npos)
            return std::nullopt;
        normalized[comma] = '.';
    }
    std::istringstream input{normalized};
    input.imbue(std::locale::classic());
    double number = 0;
    if (!(input >> number) || !std::isfinite(number))
        return std::nullopt;
    input >> std::ws;
    return input.eof() ? std::optional{number} : std::nullopt;
}

const char* toString(ParamDomain d) noexcept {
    switch (d) {
        case ParamDomain::Normalized: return "normalized";
        case ParamDomain::Real:       return "real";
        case ParamDomain::Enum:       return "enum";
    }
    return "normalized";
}

std::string DeviceIdentity::describe() const {
    // Never empty. A placeholder that says "a plugin is missing" and nothing
    // else is the failure SPEC 7.1 exists to prevent: the user cannot act on
    // it, cannot search for it, and cannot tell whether it matters.
    std::string s = name.empty() ? std::string("unknown plugin") : name;
    if (!vendor.empty())  s += " by " + vendor;
    if (!version.empty()) s += " (" + version + ")";
    if (!format.empty())  s += " [" + format + "]";
    if (!uid.empty())     s += " uid " + uid;
    return s;
}

// ---------------------------------------------------------------------------

const ParamDescriptor* DeviceInstance::findParam(const std::string& paramId) const noexcept {
    const std::int32_t n = paramCount();
    for (std::int32_t i = 0; i < n; ++i) {
        const ParamDescriptor* d = paramAt(i);
        if (d != nullptr && d->id == paramId) return d;
    }
    return nullptr;
}

ParamValue DeviceInstance::getParam(const std::string& paramId) const noexcept {
    const ParamDescriptor* d = findParam(paramId);
    return d != nullptr ? d->defaultValue : ParamValue{};
}

bool DeviceInstance::setParam(const std::string&, const ParamValue&) { return false; }

// ---------------------------------------------------------------------------

void passThrough(const engine::NodeIo& io) noexcept {
    if (io.wide()) {
        for (std::int32_t c = 0; c < io.channels; ++c) {
            double* dst = io.out64[c];
            if (dst == nullptr) continue;
            dst += io.blockOffset;
            const double* src = (io.in64 != nullptr) ? io.in64[c] : nullptr;
            for (std::int32_t i = 0; i < io.frames; ++i)
                dst[i] = src != nullptr ? src[io.blockOffset + i] : 0.0;
        }
        return;
    }
    if (io.out == nullptr) return;
    for (std::int32_t c = 0; c < io.channels; ++c) {
        float* dst = io.out[c];
        if (dst == nullptr) continue;
        // BLOCK-relative, not segment-relative. `in` and `out` point at the
        // start of the BLOCK and `blockOffset` says where this segment begins
        // in them; `frames` is the segment's length alone. Omitting the offset
        // wrote every segment on top of the first, so a block that ADR-0042
        // split into four -- which at ADR-0054's 500 Hz is most blocks
        // carrying a controller stream -- emitted the last segment at the
        // block start and stale memory for the rest of it.
        dst += io.blockOffset;
        const float* src = (io.in != nullptr) ? io.in[c] : nullptr;
        if (src != nullptr) {
            src += io.blockOffset;
            for (std::int32_t i = 0; i < io.frames; ++i) dst[i] = src[i];
        } else {
            // No input at all. Writing nothing would hand the next node
            // whatever was in that buffer last block, which is the previous
            // segment repeated -- audible, and it reaches the monitors.
            for (std::int32_t i = 0; i < io.frames; ++i) dst[i] = 0.0f;
        }
    }
}

// ---------------------------------------------------------------------------
// MissingDevice
// ---------------------------------------------------------------------------

void MissingDevice::process(const engine::NodeIo& io) noexcept { passThrough(io); }

void MissingDevice::addParam(ParamDescriptor d, ParamValue v) {
    params_.push_back(std::move(d));
    values_.push_back(v);
}

const ParamDescriptor* MissingDevice::paramAt(std::int32_t i) const noexcept {
    if (i < 0 || i >= static_cast<std::int32_t>(params_.size())) return nullptr;
    return &params_[static_cast<std::size_t>(i)];
}

ParamValue MissingDevice::getParam(const std::string& paramId) const noexcept {
    for (std::size_t i = 0; i < params_.size(); ++i)
        if (params_[i].id == paramId) return values_[i];
    return {};
}

bool MissingDevice::setParam(const std::string& paramId, const ParamValue& v) {
    // A missing device still ACCEPTS parameter changes, and that is not a
    // curiosity. Undo must work on a machine where the plugin is absent: the
    // op log is the source of truth (ADR-0038) and the recorded value is what
    // gets written back out when the project is saved. Refusing here would
    // make an undo silently do nothing, and then a save would flatten it.
    for (std::size_t i = 0; i < params_.size(); ++i) {
        if (params_[i].id == paramId) { values_[i] = v; return true; }
    }
    return false;
}

void MissingDevice::keepState(const std::string& role, std::vector<std::uint8_t> bytes) {
    for (auto& [r, b] : state_) {
        if (r == role) { b = std::move(bytes); return; }
    }
    state_.emplace_back(role, std::move(bytes));
}

std::vector<std::string> MissingDevice::stateRoles() const {
    std::vector<std::string> out;
    out.reserve(state_.size());
    for (const auto& [r, b] : state_) out.push_back(r);
    return out;
}

std::vector<std::uint8_t> MissingDevice::saveState(const std::string& role) const {
    // Byte for byte. Anything else here -- re-encoding, padding, truncating --
    // is the same as losing it, because we cannot read these bytes and so
    // cannot tell that we have damaged them.
    for (const auto& [r, b] : state_)
        if (r == role) return b;
    return {};
}

bool MissingDevice::loadState(const std::string& role, const std::vector<std::uint8_t>& b) {
    keepState(role, b);
    return true;
}

// ---------------------------------------------------------------------------
// DeviceNode
// ---------------------------------------------------------------------------

DeviceNode::DeviceNode(DeviceInstance& inst) : inst_(&inst),
    hosted_(inst.loaded() && (inst.identity().format == "clap" || inst.identity().format == "vst3")) {
    if (inst.producesNotes() && inst.eventFlow() == engine::EventFlow::Through) enableNoteOutput(inst.identity().format == "internal");
}

bool DeviceNode::suspensionInhibited() const noexcept {
    return (hosted_ && instrumentAwake_.load(std::memory_order_relaxed)) ||
        (inst_ && (inst_->hasHostedEditor() ||
            (hosted_ && (offlineRender_.load(std::memory_order_relaxed) || inst_->hasPendingParamChanges()))));
}

void DeviceNode::prepare(double sampleRate, std::int32_t maxFrames) {
    if (inst_ != nullptr) inst_->prepare(sampleRate, maxFrames);
}

void DeviceNode::release() {
    if (inst_ != nullptr) inst_->release();
}

void DeviceNode::process(const engine::NodeIo& io) noexcept {
    // Standalone calls have no graph-owned delay. The graph instead calls
    // processActive after selecting between its primed dry line and DSP.
    if (inst_ == nullptr || bypassed()) { passThrough(io); return; }
    processActive(io);
}

void DeviceNode::processActive(const engine::NodeIo& io) noexcept {
    if (inst_ == nullptr) { passThrough(io); return; }
    inst_->process(io);
    if (sidechainListen_.load(std::memory_order_relaxed) &&
        !offlineRender_.load(std::memory_order_relaxed) && !io.exporting) {
        if (io.wide()) {
            if (io.out64 != nullptr) {
                for (std::int32_t c = 0; c < io.channels; ++c) {
                    if (!io.out64[c]) continue;
                    auto* dst = io.out64[c] + io.blockOffset;
                    const auto* src = io.sidechain64 && io.sidechain64[c]
                                          ? io.sidechain64[c] + io.blockOffset : nullptr;
                    if (src != nullptr)
                        std::memcpy(dst, src, static_cast<std::size_t>(io.frames) * sizeof(double));
                    else
                        std::fill_n(dst, io.frames, 0.0);
                }
            }
        } else if (io.out != nullptr) {
            for (std::int32_t c = 0; c < io.channels; ++c) {
                if (!io.out[c]) continue;
                auto* dst = io.out[c] + io.blockOffset;
                const auto* src = io.sidechain && io.sidechain[c]
                                      ? io.sidechain[c] + io.blockOffset : nullptr;
                if (src != nullptr)
                    std::memcpy(dst, src, static_cast<std::size_t>(io.frames) * sizeof(float));
                else
                    std::fill_n(dst, io.frames, 0.0f);
            }
        }
    }
}
void DeviceNode::didSuspend() noexcept {
    didSuspendAfterBypass(bypassed());
}

void DeviceNode::didSuspendAfterBypass(bool bypass) noexcept {
    if (inst_ != nullptr && !bypass) inst_->didSuspend();
}

bool DeviceNode::needsBypassTransition(std::int32_t configuredLatency) noexcept {
    return inst_ != nullptr && inst_->needsBypassTransition(configuredLatency);
}

void DeviceNode::processBypassTransition(const engine::NodeIo& io) noexcept {
    if (inst_ != nullptr) inst_->processBypassTransition(io);
}

std::int64_t DeviceNode::tailSamples() const noexcept {
    return tailSamplesAfterBypass(bypassed());
}

std::int64_t DeviceNode::tailSamplesAfterBypass(bool bypass) const noexcept {
    // ADR-0043's escape hatch, and it is checked FIRST. `always_process` is
    // set by a user who has heard their reverb cut off, and a device that
    // reports a tail of zero is exactly the case they set it for -- so it has
    // to win over the report rather than be combined with it.
    if (alwaysProcess()) return engine::kInfiniteTail;

    // A bypassed device is not running, so it has nothing to finish. Reporting
    // a tail here would hold a whole chain awake behind a device the user
    // switched off.
    if (bypass || inst_ == nullptr) return 0;

    return inst_->tailSamples();
}

engine::EventFlow DeviceNode::eventFlow() const noexcept {
    return eventFlowAfterBypass(bypassed());
}

engine::EventFlow DeviceNode::eventFlowAfterBypass(bool bypass) const noexcept {
    // A bypassed instrument is not running, so it consumes nothing -- the same
    // transparency that makes bypass run no device DSP. Notes then
    // reach whatever follows it, which is what bypassing a synth in front of
    // a second one should do.
    if (bypass || inst_ == nullptr) return engine::EventFlow::Through;
    return inst_->eventFlow();
}

std::int32_t DeviceNode::latencySamples() const noexcept {
    return latencyReport().samples;
}

engine::LatencyReport DeviceNode::latencyReport() const noexcept {
    // ADR-0203 d4: only deleting the device releases its delay. The graph
    // substitutes a plain delay line while bypassed, without running DSP.
    if (inst_ == nullptr) return {0, false};
    return inst_->latencyReport();
}

engine::LatencyReport DeviceInstance::latencyReport() const noexcept {
    if (!loaded()) return {0, false};
    const auto samples = latencySamples();
    return samples < 0 ? engine::LatencyReport{0, false} : engine::LatencyReport{samples, true};
}

// ---------------------------------------------------------------------------
// The parameter sink (ADR-0124)
// ---------------------------------------------------------------------------

void DeviceInstance::setParamSink(engine::ParamEditCapture* capture,
                                  std::int64_t deviceId) noexcept {
    // Device id first, capture second: a producer that loads a non-null
    // capture then sees the id that goes with it. Unhooking stores the null
    // capture first for the same reason.
    if (capture == nullptr) {
        sink_.store(nullptr, std::memory_order_release);
        sinkDevice_.store(0, std::memory_order_release);
        return;
    }
    sinkDevice_.store(deviceId, std::memory_order_release);
    sink_.store(capture, std::memory_order_release);
}

void DeviceInstance::installCaptureBinding(std::shared_ptr<const DeviceCaptureBinding> binding) {
    if (!binding || !binding->parameters) throw std::invalid_argument("capture binding has no parameter ring");
    // Allocate bookkeeping before exchange; publication itself cannot fail.
    captureOwners_.push_back(std::move(binding));
    setParamSink(nullptr,0);
    captureBinding_.store(captureOwners_.back().get(),std::memory_order_seq_cst);
    (void)collectCaptureBindings();
}
void DeviceInstance::detachCaptureBinding() noexcept {
    captureBinding_.store(nullptr,std::memory_order_seq_cst);
}
bool DeviceInstance::captureCallbacksQuiescent() const noexcept {
    return captureReaders_.load(std::memory_order_seq_cst)==0;
}
bool DeviceInstance::collectCaptureBindings() noexcept {
    if(!captureCallbacksQuiescent())return false;
    const auto* current=captureBinding_.load(std::memory_order_seq_cst);
    std::erase_if(captureOwners_,[current](const auto& owner){return owner.get()!=current;});
    return true;
}
const DeviceCaptureBinding* DeviceInstance::acquireCaptureBinding(bool& admitted) noexcept {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    // Announcement precedes pointer load in the same total order as owner
    // exchange/zero observation. Unsupported concurrent SDK entry is faulted
    // while this announcement still protects the immutable binding.
    constexpr std::uint64_t maximumSupportedCallbacks=65535;
    const auto readers=captureReaders_.fetch_add(1,std::memory_order_seq_cst);
    const auto* binding=captureBinding_.load(std::memory_order_seq_cst);
    admitted=readers<maximumSupportedCallbacks;
    if(!admitted && binding) {
        if(binding->parameterFence)binding->parameterFence->captureFault();
        if(binding->stateFence)binding->stateFence->captureFault();
    }
    return binding;
}
void DeviceInstance::reportCaptureFault() noexcept {
    bool admitted=false;const auto* binding=acquireCaptureBinding(admitted);(void)admitted;
    if(binding) {
        if(binding->parameterFence)binding->parameterFence->captureFault();
        if(binding->stateFence)binding->stateFence->captureFault();
    }
    releaseCaptureBinding();
}
void DeviceInstance::releaseCaptureBinding() noexcept {
    captureReaders_.fetch_sub(1,std::memory_order_seq_cst);
}
DeviceInstance::StateSignal::StateSignal(DeviceInstance& owner) noexcept : owner_(&owner) {
    bool admitted=false;binding_=owner.acquireCaptureBinding(admitted);
    if(admitted && binding_ && binding_->stateFence) {
        reserved_=binding_->stateFence->beginSignal();
        if(!reserved_)binding_->stateFence->captureFault();
    }
}
DeviceInstance::StateSignal::~StateSignal() {
    if(reserved_)binding_->stateFence->finishSignal();
    owner_->releaseCaptureBinding();
}

void DeviceInstance::setParamAutomated(std::int32_t index, bool on) noexcept {
    if (index < 0) return;
    const std::size_t bit = static_cast<std::size_t>(index);
    const std::size_t w = bit / 64;
    if (w >= kAutomatedWords) return;
    const std::uint64_t m = std::uint64_t{1} << (bit % 64);
    if (on) automated_[w].fetch_or(m, std::memory_order_release);
    else    automated_[w].fetch_and(~m, std::memory_order_release);
}

bool DeviceInstance::paramIsAutomated(std::int32_t index) const noexcept {
    if (index < 0) return false;
    const std::size_t bit = static_cast<std::size_t>(index);
    const std::size_t w = bit / 64;
    if (w >= kAutomatedWords) return false;
    return (automated_[w].load(std::memory_order_acquire) &
            (std::uint64_t{1} << (bit % 64))) != 0;
}

void DeviceInstance::clearAutomatedParams() noexcept {
    for (auto& w : automated_) w.store(0, std::memory_order_release);
}

bool DeviceInstance::broadcastParam(std::int32_t index, engine::ParamEventKind kind,
                                    double normalized) noexcept {
    // ADR-0196, 27a item 3: AN ECHO MUST NOT BECOME AN EDIT.
    //
    // The loop this breaks: a lane sends a value into the plug-in, the
    // plug-in broadcasts that value back (CLAP through `outPush` on the audio
    // thread, VST3 through `audioProcessorParameterChanged` on the message
    // thread), the broadcast becomes a `ParamEdit`, `ParamOps` drains it into
    // a `device.setParam` op -- and that op counts as a user edit, so
    // ADR-0162's override fires and the lane is switched off by its own
    // playback.
    //
    // FILTERED HERE, at the one choke point BOTH formats pass through, and
    // not at the automation source: automation values never reach this
    // function in the first place. They go host -> plug-in; only the echo
    // comes back. Filtering "automation values" would have watched a path
    // nothing travels.
    //
    // NOT A DUPLICATE OF ADR-0110 d3's ECHO GUARD, and the difference is the
    // shape of the traffic. `ParamEditCapture::expectEcho` is ONE-SHOT: the
    // op glue arms it on the message thread with the exact value it is about
    // to set, and it swallows that one broadcast within a TTL. That is right
    // for a `setParam` -- an undo, a replayed op, a preset.
    //
    // Automation is not one value. It is a value every ADR-0054 grid tick
    // plus one at every point, generated on the AUDIO thread, for as long as
    // the lane plays. Arming a message-thread one-shot at 500 Hz from the
    // audio thread is not a smaller version of that problem, it is a
    // different one. A standing mark on the parameter is the shape that fits.
    //
    // A GESTURE IS NOT FILTERED. Begin and End bracket a HUMAN dragging the
    // plug-in's own control, which is exactly the thing ADR-0162's override
    // is for -- a user grabbing an automated parameter should take it over.
    // Only the values are dropped.
    const auto bit=index>=0?static_cast<std::size_t>(index):kAutomatedWords*64;
    const auto word=bit/64;
    const auto mask=std::uint64_t{1}<<(bit%64);
    if(word<gesturing_.size() && kind==engine::ParamEventKind::Begin)
        gesturing_[word].fetch_or(mask,std::memory_order_relaxed);
    const bool human=word<gesturing_.size() && (gesturing_[word].load(std::memory_order_relaxed)&mask)!=0;
    if (kind == engine::ParamEventKind::Value && paramIsAutomated(index) && !human) {
        echoesFiltered_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bool admitted=false;
    const auto* binding=acquireCaptureBinding(admitted);
    if(admitted && binding) {
        (void)binding->parameters->push({binding->deviceId,index,kind,normalized},binding->parameterFence.get());
    } else if(admitted) {
        // Legacy standalone binding: caller owns capture lifetime and ensures
        // producer quiescence when changing its borrowed pointer/identity.
        auto* capture=sink_.load(std::memory_order_acquire);
        if(capture)(void)capture->push({sinkDevice_.load(std::memory_order_acquire),index,kind,normalized});
    }
    releaseCaptureBinding();
    if(word<gesturing_.size() && kind==engine::ParamEventKind::End)
        gesturing_[word].fetch_and(~mask,std::memory_order_relaxed);
    return true;
}

}  // namespace adi::device
