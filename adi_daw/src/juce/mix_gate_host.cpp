// SPDX-License-Identifier: AGPL-3.0-or-later
#include "mix_gate_host.hpp"
#include "mix_threshold_device.hpp"
#include "adi/mix/gate/Core.hpp"
namespace adi::device {
namespace {
namespace dsp = mix::gate;
struct ClassicGate {
    dsp::Core core;
    bool isPrepared() const noexcept { return core.isPrepared(); }
    static constexpr auto group = "gate";
    static constexpr auto page = "Classic";
    static constexpr float minimumDb = -60;
    static float thresholdDb(float normalized) noexcept { return 60.f * normalized - 60.f; }
    bool configure(double rate, std::int32_t maximum, bool routed, bool keep, float threshold) {
        dsp::Settings settings;
        settings.keySource = routed ? dsp::KeySource::External : dsp::KeySource::Internal;
        settings.thresholdDb = threshold;
        const dsp::PrepareSpec spec{rate, maximum, 2, dsp::ProcessingContract::CompleteRequests};
        return (keep ? core.reprepare(spec) : core.prepare(spec, settings)) == dsp::Status::Ok;
    }
    template <class T>
    void render(int frames, T *const *main, const T *const *key, int keyChannels, float threshold) noexcept {
        (void)core.processThresholdRequest(frames, main, key, keyChannels, threshold);
    }
};
} // namespace

std::unique_ptr<DeviceInstance> makeMixGateFunction(const engine::DeviceRequest &request, std::string &error) {
    const auto *fn = request.ref ? mix::functionForReference(request.ref->format, request.ref->uid) : nullptr;
    if (!fn || fn->kind != mix::Function::Gate || (request.channels != 1 && request.channels != 2)) {
        error = "Classic Gate requires mono or stereo audio";
        return {};
    }
    error.clear();
    return std::make_unique<detail::ThresholdDevice<ClassicGate>>(*request.ref, request.channels);
}
} // namespace adi::device
