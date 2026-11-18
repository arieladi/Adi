// SPDX-License-Identifier: AGPL-3.0-or-later
#include "mix_gate_host.hpp"
#include "adi/mix/gate/Core.hpp"
#include "adi/mix_functions.hpp"
#include "adi/ops.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <type_traits>

namespace adi::device {
namespace {
namespace g = mix::gate;
constexpr float thresholdDb(float normalized) noexcept { return 60.f * normalized - 60.f; }
bool unit(double value) noexcept { return std::isfinite(value) && value >= 0 && value <= 1; }

class GateDevice final : public DeviceInstance {
  public:
    GateDevice(const rows::PluginRef &ref, int channels)
        : identity_{ref.format, ref.uid, ref.name, ref.vendor, ref.version}, channels_(channels) {
        threshold_.id = "0";
        threshold_.name = "Threshold";
        threshold_.unit = "dB";
        threshold_.domain = ParamDomain::Real;
        threshold_.groupId = "gate";
        threshold_.groupName = "Classic";
        threshold_.minReal = -60;
        threshold_.maxReal = 0;
        threshold_.hasRealRange = true;
        threshold_.defaultValue = ParamValue::withReal(.5, -30);
    }
    const DeviceIdentity &identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    bool processesDouble() const noexcept override { return true; }
    std::int32_t sidechainInputChannels() const noexcept override { return channels_; }
    bool configureSidechain(bool active) override {
        wantKey_ = active;
        return true;
    }
    void willBeHanded(engine::Precision width) override { nextWidth_ = width; }
    void prepare(double rate, std::int32_t maximum) override {
        const ReactivationGate::Hold hold(access_);
        if (prepared_ && rate_ == rate && maximum_ == maximum && routed_ == wantKey_ && width_ == nextWidth_)
            return;
        if (maximum <= 0 || maximum > (1 << 24))
            throw std::runtime_error("Invalid Gate block size");
        // A mono signal drives both detector lanes, and the host consumes its
        // first output. Stereo processing uses the graph's output buffers directly.
        if (channels_ == 1) {
            const auto capacity = static_cast<std::size_t>(maximum);
            if (mono32_.size() < capacity)
                mono32_.resize(capacity);
            if (mono64_.size() < capacity)
                mono64_.resize(capacity);
        }
        g::Settings s;
        s.keySource = wantKey_ ? g::KeySource::External : g::KeySource::Internal;
        s.thresholdDb = thresholdDb(target_.load(std::memory_order_acquire));
        const g::PrepareSpec p{rate, maximum, 2, g::ProcessingContract::CompleteRequests};
        const auto status = core_.isPrepared() && rate == rate_ && wantKey_ == routed_
                                ? core_.reprepare(p) : core_.prepare(p, s);
        if (status != g::Status::Ok)
            throw std::runtime_error("Classic Gate preparation failed");
        prepared_ = true;
        maximum_ = maximum;
        rate_ = rate;
        routed_ = wantKey_;
        width_ = nextWidth_;
    }
    void release() override {
        const ReactivationGate::Hold hold(access_);
        prepared_ = false;
    }
    void process(const engine::NodeIo &io) noexcept override {
        if (io.frames <= 0 || io.blockOffset < 0)
            return;
        const ReactivationGate::Pass pass(access_);
        if (!pass || !prepared_ || io.channels != channels_ ||
            (io.events.count > 0 && !io.events.first)) {
            passThrough(io);
            return;
        }
        if (io.frames > maximum_ || io.blockOffset > maximum_ - io.frames)
            return;
        if (io.wide())
            processSegment(io, io.in64, io.out64, io.sidechain64, mono64_.data());
        else
            processSegment(io, io.in, io.out, io.sidechain, mono32_.data());
    }
    std::int32_t paramCount() const noexcept override { return 1; }
    const ParamDescriptor *paramAt(std::int32_t i) const noexcept override {
        return i == 0 ? &threshold_ : nullptr;
    }
    ParamValue getParam(const std::string &id) const noexcept override {
        const float n = target_.load(std::memory_order_acquire);
        return id == "0" ? ParamValue::withReal(n, thresholdDb(n)) : ParamValue{};
    }
    bool setParam(const std::string &id, const ParamValue &v) override {
        if (id != "0" || !unit(v.normalized))
            return false;
        target_.store(static_cast<float>(v.normalized), std::memory_order_release);
        return true;
    }
    std::string paramText(const std::string &id, double normalized) const override {
        if (id != "0" || !unit(normalized))
            return {};
        if (cachedValue_ != normalized) {
            char text[32]{};
            std::snprintf(text, sizeof(text), "%.2f dB", static_cast<double>(thresholdDb(static_cast<float>(normalized))));
            cachedText_ = text;
            cachedValue_ = normalized;
        }
        return cachedText_;
    }
    std::vector<std::string> stateRoles() const override { return {"state"}; }
    std::vector<std::uint8_t> saveState(const std::string &role) const override {
        if (role != "state")
            return {};
        return Payload::to_cbor(Payload{{"version", 1}, {"uid", identity_.uid},
            {"params", {{"0", target_.load(std::memory_order_acquire)}}}});
    }
    bool loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) override {
        if (role != "state" || bytes.size() > 65536)
            return false;
        try {
            const auto s = Payload::from_cbor(bytes);
            const auto &params = s.at("params");
            if (!s.at("version").is_number_integer() || s.at("version") != 1 || s.at("uid") != identity_.uid ||
                !params.is_object() || params.size() != 1 || !params.at("0").is_number())
                return false;
            return setParam("0", ParamValue::fromNormalized(params.at("0").get<double>()));
        } catch (const std::exception &) {
            return false;
        }
    }

  private:
    template <class T>
    void processSegment(const engine::NodeIo &io, const T *const *in, T *const *out,
                        const T *const *keys, T *mono) noexcept {
        if (!out || !out[0] || (channels_ == 2 && !out[1]))
            return;
        const auto offset = io.blockOffset;
        std::array<T *, 2> audio{out[0] + offset, channels_ == 1 ? mono : out[1] + offset};
        for (int lane = 0; lane < channels_; ++lane) {
            const auto c = static_cast<std::size_t>(lane);
            if (!in || !in[c])
                std::fill_n(audio[c], io.frames, T{});
            else if (out[c] != in[c])
                std::copy_n(in[c] + offset, io.frames, audio[c]);
        }
        if (channels_ == 1)
            std::copy_n(audio[0], io.frames, mono);
        const bool keyed = routed_ && keys && keys[0] && (channels_ == 1 || keys[1]);
        auto n = target_.load(std::memory_order_acquire);
        int start = 0;
        const auto renderUntil = [&](int end) {
            if (start == end)
                return;
            std::array<T *, 2> main{audio[0] + start, audio[1] + start};
            std::array<const T *, 2> key{};
            if (keyed)
                key = {keys[0] + offset + start, keys[channels_ - 1] + offset + start};
            (void)core_.processThresholdRequest(end - start, main.data(), key.data(), keyed ? 2 : 0, thresholdDb(n));
            start = end;
        };
        for (int j = 0; j < io.events.count; ++j) {
            const auto &e = io.events.first[j];
            if (e.type != engine::EventType::ParamValue || e.paramId != 0 || !unit(e.value) ||
                e.frame < offset + start || e.frame >= offset + io.frames)
                continue;
            const auto value = static_cast<float>(e.value);
            if (value == n)
                continue;
            renderUntil(e.frame - offset);
            n = value;
            target_.store(n, std::memory_order_release);
        }
        renderUntil(io.frames);
    }
    DeviceIdentity identity_;
    int channels_;
    ReactivationGate access_;
    g::Core core_;
    ParamDescriptor threshold_;
    std::atomic<float> target_{.5f};
    mutable double cachedValue_ = -1;
    mutable std::string cachedText_;
    bool prepared_ = false, wantKey_ = false, routed_ = false;
    double rate_ = 0;
    std::int32_t maximum_ = 0;
    engine::Precision nextWidth_{}, width_{};
    std::vector<float> mono32_;
    std::vector<double> mono64_;
};
} // namespace

std::unique_ptr<DeviceInstance> makeMixGateFunction(const engine::DeviceRequest &request, std::string &error) {
    const auto *fn = request.ref ? mix::functionForReference(request.ref->format, request.ref->uid) : nullptr;
    if (!fn || fn->kind != mix::Function::Gate || (request.channels != 1 && request.channels != 2)) {
        error = "Classic Gate requires mono or stereo audio";
        return {};
    }
    error.clear();
    return std::make_unique<GateDevice>(*request.ref, request.channels);
}
} // namespace adi::device
