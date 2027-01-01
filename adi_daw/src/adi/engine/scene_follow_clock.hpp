// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/launcher.hpp"
#include "adi/engine/midi_expression_clock.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace adi::engine {

// The owner prepares the destination table in LaunchAudioProject. The driver
// only knows the chosen path, and therefore its sample anchors, once it plays.
// Keep the actual cuts for the whole callback, including the part already
// rendered by the launcher but still to be consumed by devices and MIDI.
class SceneFollowClock {
public:
    explicit SceneFollowClock(std::int32_t frames)
        : points_(2 * static_cast<std::size_t>(frames) + 4096), published_(points_.size()) {}

    struct Point {
        std::int64_t sample = 0, tick = 0;
        double seconds = 0, bpm = 0, shift = 0;
        std::optional<rows::TimeSignature> meter;
        std::int64_t bar = 0;
    };

    void reset() noexcept {
        if (size_) {
            sequence_.fetch_add(1);
            written_.store(0);
            sequence_.fetch_add(1);
        }
        size_ = 0;
        late.reset();
    }

    void begin(std::int64_t sample, bool rolling, std::uint64_t revision, std::int32_t frames) noexcept {
        if (!rolling || revision != revision_ || (size_ && sample < points_.data()[size_ - 1].sample))
            reset();
        revision_ = revision;
        // At most one automatic scene per sample. Compact only between
        // blocks, when no queued section refers to a previous meter.
        if (size_ + static_cast<std::size_t>(frames) + 2 >= points_.size()) {
            const auto keep = size_ / 2;
            std::copy_n(points_.data() + size_ - keep, keep, points_.data());
            size_ = keep;
        }
    }

    void add(const Point& cut) noexcept {
        while (size_ && points_.data()[size_ - 1].sample >= cut.sample) --size_;
        if (size_ == points_.size()) return;
        points_.data()[size_++] = cut;

        // The owner can be looking up an earlier, latency-compensated
        // sample while a new callback starts. Publish only the numbers
        // needed for inversion, once per change, never the driver's array.
        sequence_.fetch_add(1);
        const auto index = written_.load();
        auto& entry = published_.data()[index % published_.size()];
        entry.sample.store(cut.sample);
        entry.tick.store(cut.tick);
        entry.seconds.store(cut.seconds);
        entry.bpm.store(cut.bpm);
        entry.shift.store(cut.shift);
        written_.store(index + 1);
        sequence_.fetch_add(1);
    }

    [[nodiscard]] std::optional<Point> publishedAt(std::int64_t sample) const noexcept {
        for (int attempt = 0; attempt < 8; ++attempt) {
            const auto sequence = sequence_.load();
            if (sequence % 2 != 0) continue;
            const auto count = written_.load();
            const auto first = count - std::min(count, published_.size());
            auto low = first, high = count;
            while (low < high) {
                const auto mid = low + (high - low) / 2;
                if (published_.data()[mid % published_.size()].sample.load() <= sample) low = mid + 1;
                else high = mid;
            }
            if (low == first) {
                if (sequence_.load() == sequence) return {};
                continue;
            }
            const auto& entry = published_.data()[(low - 1) % published_.size()];
            Point point;
            point.sample = entry.sample.load();
            point.tick = entry.tick.load();
            point.seconds = entry.seconds.load();
            point.bpm = entry.bpm.load();
            point.shift = entry.shift.load();
            if (sequence_.load() == sequence) return point;
        }
        return {};
    }

    [[nodiscard]] std::span<const Point> cuts() const noexcept { return {points_.data(), size_}; }
    std::optional<LaunchSceneTransition> late;
    std::uint64_t lateGeneration = 0;

private:
    struct Published {
        std::atomic<std::int64_t> sample{0}, tick{0};
        std::atomic<double> seconds{0}, bpm{0}, shift{0};
    };
    static_assert(std::atomic<std::size_t>::is_always_lock_free && std::atomic<double>::is_always_lock_free &&
                  std::atomic<std::int64_t>::is_always_lock_free);
    std::vector<Point> points_;
    std::vector<Published> published_;
    std::atomic<std::size_t> written_{0}, sequence_{0};
    std::size_t size_ = 0;
    std::uint64_t revision_ = 0;
};

// Pure read projection. An untouched field continues to use the original
// map, including its ramps. A hand-back resumes that map at the heard beat.
struct ScenePlaybackClock {
    const TempoMap& base;
    std::span<const SceneFollowClock::Point> cuts;
    double rate;

    using Point = SceneFollowClock::Point;
    static constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    static constexpr double ppq = static_cast<double>(textproj::kPPQ);

    [[nodiscard]] const Point* at(std::int64_t value, std::int64_t Point::* key) const noexcept {
        if (cuts.empty() || value < cuts.front().*key) return nullptr;
        if (value >= cuts.back().*key) return &cuts.back();
        return std::upper_bound(cuts.data(), cuts.data() + cuts.size(), value,
            [key](auto v, const Point& point) { return v < point.*key; }) - 1;
    }

    [[nodiscard]] const Point* atSample(std::int64_t sample) const noexcept { return at(sample, &Point::sample); }

    [[nodiscard]] double bpmAt(std::int64_t tick) const noexcept {
        const auto* point = at(tick, &Point::tick);
        return point && point->bpm > 0 ? point->bpm : base.bpmAt(tick);
    }

    [[nodiscard]] double ticksToSeconds(std::int64_t tick) const noexcept {
        const auto* point = at(tick, &Point::tick);
        if (!point) return base.ticksToSeconds(tick);
        if (point->bpm <= 0) return base.ticksToSeconds(tick) + point->shift;
        return point->seconds + static_cast<double>(tick - point->tick) / ppq * 60. / point->bpm;
    }

    [[nodiscard]] std::int64_t sampleAt(std::int64_t tick) const noexcept {
        const auto sample = static_cast<long double>(ticksToSeconds(tick)) * rate;
        if (!std::isfinite(sample) || sample >= static_cast<long double>(limit)) return limit;
        return sample <= 0 ? 0 : static_cast<std::int64_t>(std::llround(sample));
    }

    [[nodiscard]] std::int64_t tickAt(std::int64_t sample) const noexcept {
        const auto* point = atSample(sample);
        const auto seconds = static_cast<double>(sample) / rate;
        if (!point) return base.secondsToTicks(seconds);
        if (point->bpm <= 0) return std::max(point->tick, base.secondsToTicks(seconds - point->shift));
        const auto delta = (seconds - point->seconds) * point->bpm / 60. * ppq;
        if (delta <= 0) return point->tick;
        const auto noise = std::min(0.125, 4. * std::numeric_limits<double>::epsilon() * seconds * point->bpm / 60. * ppq);
        if (delta + noise >= static_cast<double>(limit - point->tick)) return limit;
        return point->tick + static_cast<std::int64_t>(delta + noise);
    }

    [[nodiscard]] MidiNotePosition position(std::int64_t sample) const noexcept {
        const auto tick = tickAt(sample);
        const auto remainder = static_cast<double>(sample) / rate - ticksToSeconds(tick);
        return {tick, remainder * bpmAt(tick) * ppq / 60.};
    }

    [[nodiscard]] Point change(const LaunchSceneTransition& edge, bool handBack) const noexcept {
        const auto* previous = atSample(edge.sample);
        Point point = !handBack && previous ? *previous : Point{};
        point.tick = edge.tick;
        point.sample = edge.sample;
        // Keep the fractional sample between successive changes. Rounding
        // each duration separately makes a fast repeating scene drift.
        point.seconds = sampleAt(edge.tick) == edge.sample
            ? ticksToSeconds(edge.tick) : static_cast<double>(edge.sample) / rate;
        if (handBack) point.shift = point.seconds - base.ticksToSeconds(edge.tick);
        if (edge.tempoBpm > 0) point.bpm = edge.tempoBpm;
        if (edge.signatureNumerator > 0)
            point.meter = rows::TimeSignature{edge.tick, edge.signatureNumerator, edge.signatureDenominator};
        return point;
    }
};

} // namespace adi::engine
