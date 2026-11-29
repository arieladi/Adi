// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace adi { namespace rows { struct TempoEvent; } }

namespace adi::engine {
struct TempoMap;

struct TempoTickPosition {
    std::int64_t wholeTick;
    double fraction;
};

struct TempoFrameProjection {
    double unrounded;
    std::int64_t rounded;
};

// Integer clock projection for a held interval within the exact PCM range.
[[nodiscard]] std::optional<TempoFrameProjection> projectFixedTempoFrame(std::int64_t ticks, double rate,
                                                                      double bpm) noexcept;

// Owner-side proof of the last tick reached by the initial held tempo.
[[nodiscard]] std::int64_t heldTempoPrefixEnd(const TempoMap&) noexcept;

// A prepared sample-clock index over the effective TempoMap. It shares tempo
// curve math with TempoMap, with bounded per-frame lookup and inversion.
class WarpArrangementClock {
public:
    WarpArrangementClock(const TempoMap&, double sampleRate);
    WarpArrangementClock(std::span<const rows::TempoEvent>, double sampleRate);
    ~WarpArrangementClock();

    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

    [[nodiscard]] double frameAtTick(double tick) const noexcept;
    // Only for a held integral interval from zero, including its closing edge.
    [[nodiscard]] std::optional<std::int64_t> exactPrefixSample(std::int64_t tick) const noexcept;
    // Exact nearest sample on a held span with a bounded rational absolute origin.
    [[nodiscard]] std::optional<std::int64_t> exactSampleAtTick(std::int64_t tick) const noexcept;
    // Nearest sample on the musical clock, with exact half frames rounded later.
    // Reject values outside the caller's supported nonnegative frame range.
    [[nodiscard]] std::optional<std::int64_t> nearestSampleAtTick(
        std::int64_t tick, std::int64_t limit = std::numeric_limits<std::int64_t>::max()) const noexcept;
    // First physical sample at or after a certified held grid tick.
    [[nodiscard]] std::optional<std::int64_t> exactCeilingSampleAtTick(std::int64_t tick) const noexcept;
    // First playable sample on a certified held grid or an integrated ramp grid.
    // Uncertified step-only projections retain their existing caller policy.
    [[nodiscard]] std::optional<std::int64_t> firstSampleAtTick(std::int64_t tick) const noexcept;
    // Nearest physical duration between two points with certified held phase.
    [[nodiscard]] std::optional<std::int64_t> exactSampleDistance(std::int64_t first,
                                                                  std::int64_t last) const noexcept;
    // Integrate a distance across at most two adjacent segments including a ramp.
    // Add their elapsed durations before rounding to the nearest frame.
    [[nodiscard]] std::optional<std::int64_t> nearestRampSampleDistance(
        std::int64_t first, std::int64_t last) const noexcept;
    [[nodiscard]] double tickAtFrame(double frame) const noexcept;
    /// Invert a driver sample without rounding the large whole tick into its fractional part.
    [[nodiscard]] TempoTickPosition positionAtFrameExact(std::int64_t frame) const noexcept;
    /// Fractional inverse only on a ramp, for readers with an existing held clock.
    [[nodiscard]] std::optional<double> rampTickAtFrame(double frame) const noexcept;
    /// Preserve TempoMap's seconds projection where an existing caller
    /// makes its own sample-rounding decision.
    [[nodiscard]] double ticksToSeconds(std::int64_t tick) const noexcept;
    [[nodiscard]] std::int64_t secondsToTicks(double seconds) const noexcept;
    [[nodiscard]] std::int64_t storedNanosecondsToTicks(std::int64_t nanos) const noexcept;
    [[nodiscard]] double bpmAt(std::int64_t tick) const noexcept;
    [[nodiscard]] double bpmAtPosition(double tick) const noexcept;
    [[nodiscard]] long double secondsAtPosition(long double tick) const noexcept;
    [[nodiscard]] long double positionAtSeconds(long double seconds) const noexcept;
    [[nodiscard]] long double integratedSecondsAtPosition(long double tick) const noexcept;
    [[nodiscard]] double framesPerTickAt(double tick) const noexcept;
    /// Minimum and maximum over a half-open interval, including ramp limits.
    /// Used during owner-side source preparation.
    [[nodiscard]] std::pair<double, double> framesPerTickRange(double firstTick, double endTick) const noexcept;
    [[nodiscard]] double constantFramesPerTick() const noexcept;
    [[nodiscard]] bool matchesFixedTempo(std::uint32_t bpm, std::uint32_t rate) const noexcept;
    /// BPM when the whole interval lies in one held tempo, or zero otherwise.
    [[nodiscard]] double fixedBpmForInterval(std::int64_t firstTick, std::int64_t endTick) const noexcept;
    [[nodiscard]] double maxTicksPerFrame() const noexcept;
    // A driver admission compares an integral minimum lap against this
    // complete clock bound. A double can round INT64_MAX up to 2^63.
    [[nodiscard]] std::optional<std::int64_t> maximumWholeTicksPerFrame() const noexcept {
        const auto bound = std::ceil(maxTicksPerFrame());
        return std::isfinite(bound) && bound > 0.0 && bound < 0x1p63
            ? std::optional{static_cast<std::int64_t>(bound)} : std::nullopt;
    }
    [[nodiscard]] double minTicksPerFrame() const noexcept;

private:
    struct Segment;
    void prepareExactSampleAnchors() noexcept;
    [[nodiscard]] std::optional<std::int64_t> exactHeldSampleAtTick(std::int64_t tick, bool ceil) const noexcept;
    [[nodiscard]] const Segment& segmentAtTick(double tick) const noexcept;
    [[nodiscard]] const Segment& segmentAtFrame(double frame) const noexcept;
    [[nodiscard]] const Segment& segmentAtExactTick(std::int64_t tick) const noexcept;
    [[nodiscard]] double rampTickAtFrame(const Segment&, double frame) const noexcept;

    double sampleRate_;
    double leadInBpm_;
    double minimumBpm_ = 0;
    double maximumBpm_ = 0;
    std::int64_t heldPrefixEnd_;
    std::vector<Segment> segments_;
};

} // namespace adi::engine
