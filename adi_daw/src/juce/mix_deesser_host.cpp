// SPDX-License-Identifier: AGPL-3.0-or-later
#include "mix_deesser_host.hpp"
#include "mix_threshold_device.hpp"
#include "adi/mix/deesser/Core.hpp"
#include "adi/mix/deesser/ControlMapping.hpp"
namespace adi::device {
namespace {
namespace dsp = mix::deesser;
struct WideDeesser {
    dsp::Core core;
    bool isPrepared() const noexcept { return core.isPrepared(); }
    static constexpr auto group = "deesser";
    static constexpr auto page = "Allround Wide";
    static constexpr float minimumDb = -180;
    static float thresholdDb(float normalized) noexcept { return *dsp::thresholdFromNormalized(normalized); }
    bool configure(double rate, std::int32_t maximum, bool routed, bool keep, float threshold) {
        dsp::Settings settings;
        settings.keySource = routed ? dsp::KeySource::External : dsp::KeySource::Internal;
        settings.thresholdDb = threshold;
        settings.highPassHz = *dsp::frequencyFromNormalized(.176091372966766f);
        settings.lowPassHz = *dsp::frequencyFromNormalized(.845098376274109f);
        const dsp::PrepareSpec spec{rate, maximum, 2};
        return (keep ? core.reprepare(spec) : core.prepare(spec, settings)) == dsp::Status::Ok;
    }
    template <class T>
    void render(int frames, T *const *main, const T *const *key, int keyChannels, float threshold) noexcept {
        const auto block = core.beginBlock(frames);
        (void)core.processThreshold(block, 0, frames, main, key, keyChannels, threshold);
    }
};
} // namespace

std::unique_ptr<DeviceInstance> makeMixDeesserFunction(const engine::DeviceRequest &request, std::string &error) {
    const auto *fn = request.ref ? mix::functionForReference(request.ref->format, request.ref->uid) : nullptr;
    if (!fn || fn->kind != mix::Function::Deesser || (request.channels != 1 && request.channels != 2)) {
        error = "Wide De-esser requires mono or stereo audio";
        return {};
    }
    error.clear();
    return std::make_unique<detail::ThresholdDevice<WideDeesser>>(*request.ref, request.channels);
}
} // namespace adi::device
