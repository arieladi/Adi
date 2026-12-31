// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/warp_map.hpp"
#include "adi/engine/automation.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/groove.hpp"
#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <vector>

namespace adi::engine {

// A launch can arrive at any song tick, including partway through a loop.
// Keep the source grid immutable and evaluate the two sides of the current
// segment on the same Main clock as Arrangement marker projection.
class LaunchGroove {
public:
    LaunchGroove(std::shared_ptr<const WarpArrangementClock> clock,
                 std::shared_ptr<const AutomationLaneProgram> amount, const groove::Pattern& pattern,
                 std::int64_t clip, std::span<const WarpMarker> grid, bool reverse, double framesPerTick)
        : clock_(std::move(clock)), amount_(std::move(amount)), reverse_(reverse), framesPerTick_(framesPerTick) {
        grid_.reserve(grid.size());
        for (const auto& marker : grid)
            grid_.push_back({marker.tick, pattern.prepareHit(clip,static_cast<std::uint64_t>(marker.sourceFrame),
                                                           marker.tick)});
    }

    [[nodiscard]] double framesPerTick() const noexcept { return framesPerTick_; }

    // The caller owns this for just one render or prefetch. The launch
    // bank is immutable and shared even when the same clip has a fade tail.
    struct Cursor {
        const LaunchGroove* source;
        double origin = 0., first = 0., last = 0., rawFirst = 0., rawLast = 0.;
        [[nodiscard]] double map(double tick, double start, bool inverse = false) noexcept {
            return source->map(*this,tick,start,inverse);
        }
    };

private:
    // Convert a played position to the unshifted grid. Beats also needs
    // the inverse for slice start times. Keep both endpoints fixed.
    [[nodiscard]] double map(Cursor& cursor, double tick, double origin, bool inverse) const noexcept {
        if (grid_.size() < 3 || tick <= 0 || tick >= static_cast<double>(grid_.back().tick)) return tick;
        const auto last = static_cast<double>(grid_.back().tick);
        if (reverse_) tick = last-tick;
        const auto from = inverse ? cursor.rawFirst : cursor.first;
        const auto to = inverse ? cursor.rawLast : cursor.last;
        if (cursor.origin == origin && tick >= from && tick < to) {
            const auto value = std::lerp(inverse ? cursor.first : cursor.rawFirst,
                                         inverse ? cursor.last : cursor.rawLast,(tick-from)/(to-from));
            return reverse_ ? last-value : value;
        }
        std::size_t lo = 0, hi = grid_.size()-1;
        double left = 0., right = last;
        while (hi-lo > 1) {
            const auto index = lo+(hi-lo)/2;
            const auto at = inverse ? static_cast<double>(grid_.data()[index].tick) : moved(index,origin);
            if (at <= tick) { lo=index; left=at; }
            else { hi=index; right=at; }
        }
        const auto a = inverse ? moved(lo,origin) : static_cast<double>(grid_.data()[lo].tick);
        const auto b = inverse ? moved(hi,origin) : static_cast<double>(grid_.data()[hi].tick);
        cursor = inverse ? Cursor{this,origin,a,b,left,right} : Cursor{this,origin,left,right,a,b};
        const auto value = std::lerp(a,b,(tick-left)/(right-left));
        return reverse_ ? last-value : value;
    }

    struct Point { std::int64_t tick; groove::PreparedHit hit; };
    [[nodiscard]] double moved(std::size_t index, double origin) const noexcept {
        if (index == 0 || index+1 == grid_.size()) return static_cast<double>(grid_.data()[index].tick);
        // The previous moved marker may constrain an early hit. Walk back
        // only while that constraint can reach this marker. The next
        // authored tick bounds every predecessor, as in applyGroove.
        std::int64_t lower = static_cast<std::int64_t>(index);
        for (auto i=index; i>0; --i) {
            const auto& point = grid_.data()[i];
            const auto local = reverse_ ? grid_.back().tick-point.tick : point.tick;
            const auto frame = clock_->frameAtTick(std::max(0.,origin+static_cast<double>(local)));
            const auto amount = std::clamp(valueAt(*amount_, std::llround(std::clamp(frame,0.,0x1p60))),0.,130.);
            auto tick = point.tick;
            std::int64_t unused = 100;
            point.hit.apply(tick,unused,amount);
            const auto distance = static_cast<std::int64_t>(index-i);
            lower = std::max(lower, std::min(tick,grid_.data()[i+1].tick-1)+distance);
            if (lower >= point.tick+distance) break;
        }
        return static_cast<double>(lower);
    }
    std::shared_ptr<const WarpArrangementClock> clock_;
    std::shared_ptr<const AutomationLaneProgram> amount_;
    std::vector<Point> grid_;
    bool reverse_;
    double framesPerTick_;
};
} // namespace adi::engine
