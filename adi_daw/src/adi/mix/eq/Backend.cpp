// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Backend.hpp"
#include "../eq_chain/Backend.hpp"
#include <atomic>

namespace adi::mix::eq {
namespace {
class Backend final : public EqProcessingBackend {
public:
    explicit Backend(bool offline) : serial_(offline ? eq_chain::OwnerMode::Offline : eq_chain::OwnerMode::Threaded) {}
    bool supportsDouble() const noexcept override { return true; }
    void prepare(double rate, std::int32_t maximum, std::int32_t channels,
                 const Settings& settings) override {
        prepared_ = false;
        rate_ = rate;
        channels_ = channels;
        applyCarve();
        applyFocus();
        audioSettings_.eq = settings;
        serial_.prepare({rate, maximum, channels}, audioSettings_);
        maximum_ = maximum;
        prepared_ = true;
    }
    void setCarve(const carve::Settings& value) noexcept override {
        requestedCarve_=value;
        applyCarve();
    }
    void setFocus(bool enabled, const focus::Settings& settings) noexcept override {
        requestedFocus_=enabled;
        audioSettings_.focus=settings;
        applyFocus();
    }
    void sourceChanged(bool connected) noexcept override {
        connected_=connected;
        applyCarve();
        serial_.changeKeySource(connected);
    }
    void release() noexcept override {
        prepared_ = false;
        // The serial adapter joins its owner, then retains the same EQ object
        // for its authored learning/prepare law on stopped reactivation.
        serial_.release();
    }
    void process(float* const* main, const float* const* key, std::int32_t keyChannels,
                 std::int32_t frames, const Settings& settings, std::uint64_t physicalBlock,
                 std::int32_t configuredLatency,
                 std::optional<carve::ReductionSnapshot>* observation) noexcept override {
        run(main, key, keyChannels, frames, settings, physicalBlock, configuredLatency, observation);
    }
    void process(double* const* main, const double* const* key, std::int32_t keyChannels,
                 std::int32_t frames, const Settings& settings, std::uint64_t physicalBlock,
                 std::int32_t configuredLatency,
                 std::optional<carve::ReductionSnapshot>* observation) noexcept override {
        run(main, key, keyChannels, frames, settings, physicalBlock, configuredLatency, observation);
    }
    void pumpMainThread() override {
        // Main relays atomics and schedules owner work. It never becomes a
        // concurrent Core pending-plan reader or performs heavy preparation.
        serial_.pumpMainThread();
    }
    std::int32_t advertisedLatency() const noexcept override {
        return serial_.advertisedLatency();
    }
    std::string_view processingIssue() const noexcept override {
        if (unsupported_.load(std::memory_order_relaxed))
            return "Carve requires a sample rate between 44.1 and 384 kHz. EQ remains active.";
        if (unsupportedFocus_.load(std::memory_order_relaxed))
            return "Focus requires a stereo channel at 44.1 to 192 kHz. Other EQ stages remain available.";
        switch (serial_.status().failure) {
        case eq_chain::BackendFailure::WorkerStart:
            return "EQ configuration could not start; the last applied processing remains active.";
        case eq_chain::BackendFailure::OwnerService:
            return "EQ configuration failed; the last applied processing remains active.";
        case eq_chain::BackendFailure::None: return {};
        }
        return {};
    }
private:
    void applyFocus() noexcept {
        const bool supported = focus::supportsFormat(rate_, channels_);
        unsupportedFocus_.store(requestedFocus_&&!supported,std::memory_order_relaxed);
        audioSettings_.focusEnabled=requestedFocus_&&supported;
    }
    void applyCarve() noexcept {
        const bool supported=rate_>=44100. && rate_<=384000.;
        unsupported_.store(requestedCarve_.enabled&&!supported,std::memory_order_relaxed);
        audioSettings_.carveEnabled=requestedCarve_.enabled&&supported;
        audioSettings_.carve=requestedCarve_;
        audioSettings_.carve.enabled=audioSettings_.carveEnabled&&connected_;
    }
    template<class Sample>
    void run(Sample* const* main, const Sample* const* key, std::int32_t keyChannels,
             std::int32_t frames, const Settings& settings, std::uint64_t physicalBlock,
             std::int32_t configuredLatency, std::optional<carve::ReductionSnapshot>* observation) noexcept {
        if (observation) observation->reset();
        if (!prepared_ || frames <= 0 || frames > maximum_ || !main || !main[0] ||
            (channels_ == 2 && !main[1]) || keyChannels < 0 || keyChannels > 2 || (keyChannels && !key)) return;
        // The existing EQ facade refused malformed positive-width key planes.
        // Keep that policy even though the general serial core can zero a plane.
        for (std::int32_t ch = 0; ch < keyChannels; ++ch) if (!key[ch]) return;
        audioSettings_.eq = settings;
        (void)serial_.process(main, key, keyChannels, frames, audioSettings_, physicalBlock,
                              configuredLatency, observation);
    }
    eq_chain::Backend serial_;
    carve::Settings requestedCarve_ = [] { carve::Settings s; s.enabled=false; return s; }();
    double rate_=48000.;
    bool connected_=false, requestedFocus_=false;
    std::atomic<bool> unsupportedFocus_{false};
    std::atomic<bool> unsupported_{false};
    // Audio-only DTO while running. Stopped preparation may initialize it;
    // the unused downstream defaults are constructed once, not per segment.
    eq_chain::Settings audioSettings_;
    std::int32_t channels_ = 0, maximum_ = 0;
    bool prepared_ = false;
};
} // namespace
std::unique_ptr<EqProcessingBackend> makeBackend(bool offline) { return std::make_unique<Backend>(offline); }
} // namespace adi::mix::eq
