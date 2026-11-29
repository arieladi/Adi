// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/warp_projection.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/textproj.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <stdexcept>
namespace adi::engine {
namespace {
double seconds(const auto& tempo,std::int64_t ticks) noexcept {
    return ticks<0?static_cast<double>(ticks)/textproj::kPPQ*60/tempo.bpmAt(0):tempo.ticksToSeconds(ticks);
}
constexpr std::int64_t maxSourceFrames = std::int64_t{1} << 50;
std::optional<std::int64_t> roundedSourceDistance(const WarpArrangementClock& clock,
    std::int64_t origin, std::int64_t end, double rate) noexcept {
    if (clock.sampleRate() != rate) return std::nullopt;
    // With no source offset, elapsed Waveform and Arrangement coordinates
    // share the same origin and the same rounded sample.
    if (origin == 0) return clock.nearestSampleAtTick(end,maxSourceFrames);
    if (const auto held = clock.exactSampleDistance(origin,end)) return held;
    return clock.nearestRampSampleDistance(origin,end);
}
std::optional<std::int64_t> roundedSourceDistance(const TempoMap& tempo,
    std::int64_t origin, std::int64_t end, double rate) {
    if (tempo.events.empty()) return std::nullopt;
    return roundedSourceDistance(WarpArrangementClock(tempo,rate),origin,end,rate);
}
TempoFrameProjection warpClockFrame(const auto& tempo, std::int64_t origin, std::int64_t tick, double rate,
                           const auto& fallbackFrame) {
    if(tick<0 || origin>std::numeric_limits<std::int64_t>::max()-tick || !std::isfinite(rate) || rate<=0)
        throw std::runtime_error("warp source clock is outside its supported range");
    const auto end = origin + tick;
    std::optional<std::int64_t> exact;
    if (rate >= 1 && rate <= 768000 && rate == std::trunc(rate)) {
        const auto bpm = tempo.fixedBpmForInterval(origin, end);
        if (bpm >= 1 && bpm < 1000 && bpm == std::trunc(bpm)) {
            if (const auto frame = projectFixedTempoFrame(tick,rate,bpm)) return *frame;
            throw std::runtime_error("warp source clock exceeds sample precision");
        }
        if (origin >= 0) exact = roundedSourceDistance(tempo,origin,end,rate);
    }
    const auto value = fallbackFrame(end);
    if(!std::isfinite(value) || value<0 || value>static_cast<double>(maxSourceFrames))
        throw std::runtime_error("warp source clock exceeds sample precision");
    // Only the integral anchor changes. Adaptive ramp subdivision still uses
    // the continuous projection for its chord error.
    return {value, exact ? *exact : std::llround(value)};
}
std::int64_t sourceSamples(const auto& tempo, std::int64_t origin, std::int64_t tick, double rate) {
    const auto fallbackFrame = [&](std::int64_t end) {
        return (seconds(tempo,end) - seconds(tempo,origin)) * rate;
    };
    return warpClockFrame(tempo,origin,tick,rate,fallbackFrame).rounded;
}
std::vector<audio::WarpAnchor> projectAnchors(std::span<const WarpMarker> markers,const TempoMap& tempo,
                                            const WarpArrangementClock* sharedClock,std::int64_t origin,double rate) {
    if(markers.size()<2 || markers.front()!=WarpMarker{0,0})throw std::runtime_error("warp needs a complete canonical marker map");
    if(markers.size()>1000000)throw std::runtime_error("warp marker count exceeds its reader bound");
    for(std::size_t index=1;index<markers.size();++index)
        if(markers[index].sourceFrame<=markers[index-1].sourceFrame || markers[index].tick<=markers[index-1].tick)
            throw std::runtime_error("warp marker clocks must increase");
    std::vector<WarpMarker> points(markers.begin(),markers.end());
    for (std::size_t i = 0; i < tempo.events.size(); ++i) {
        const auto& event = tempo.events[i];
        if(event.posTicks<0)throw std::runtime_error("warp needs a nonnegative project tempo map");
        if(origin<0 && event.posTicks>std::numeric_limits<std::int64_t>::max()+origin)
            throw std::runtime_error("warp source tick exceeds signed range");
        const auto tick=event.posTicks-origin;
        if (tick <= 0 || tick >= markers.back().tick || tempo.heldThroughEvent(i)) continue;
        const auto next=std::lower_bound(markers.begin(),markers.end(),tick,[](const WarpMarker& point,auto at){return point.tick<at;});
        if(next->tick==tick)continue;
        const auto& a=*(next-1);const auto& b=*next;
        const long double progress=static_cast<long double>(tick-a.tick)/static_cast<long double>(b.tick-a.tick);
        const auto source=a.sourceFrame+static_cast<std::int64_t>(std::llround(progress*static_cast<long double>(b.sourceFrame-a.sourceFrame)));
        points.push_back({source,tick});
    }
    std::sort(points.begin(),points.end(),[](const auto& a,const auto& b){return a.tick<b.tick;});
    std::vector<audio::WarpAnchor> result;result.reserve(points.size());
    const bool hasRamps = std::any_of(tempo.events.begin(), tempo.events.end(),
        [](const TempoEvent& point) { return point.curve == 1 || point.curve == 2; });
    // A directly constructed empty TempoMap retains its existing seconds
    // projection. Normal stored maps share the prepared exact tempo index.
    std::optional<WarpArrangementClock> clock;
    if (!sharedClock && !tempo.events.empty()) {
        clock.emplace(tempo,rate);
        sharedClock = &*clock;
    }
    const auto secondsAt = [&](std::int64_t tick) {
        return sharedClock ? seconds(*sharedClock,tick) : seconds(tempo,tick);
    };
    const auto originSeconds = secondsAt(origin);
    const auto fallbackFrame = [&](std::int64_t end) { return (secondsAt(end) - originSeconds) * rate; };
    const auto frameAt = [&](std::int64_t tick) {
        return sharedClock ? warpClockFrame(*sharedClock,origin,tick,rate,fallbackFrame) :
                             warpClockFrame(tempo,origin,tick,rate,fallbackFrame);
    };
    const auto append = [&](const WarpMarker& point, TempoFrameProjection target) {
        if(point.sourceFrame<0)throw std::runtime_error("warp source frame is negative");
        const auto frame=static_cast<std::uint64_t>(target.rounded);
        if(!result.empty() && (static_cast<std::uint64_t>(point.sourceFrame)<=result.back().sourceFrame || static_cast<std::uint64_t>(frame)<=result.back().outputFrame))
            throw std::runtime_error("warp tempo boundary is below source or output sample precision");
        if (result.size() >= 1000000) throw std::runtime_error("warp tempo projection exceeds the anchor bound");
        result.push_back({static_cast<std::uint64_t>(point.sourceFrame),frame});
    };
    // A ramp makes tick-to-output time nonlinear inside a warp marker pair.
    // Between tempo boundaries its derivative is monotone, so the largest
    // chord error is at most twice the midpoint error. Keep the generated
    // approximation below half an output frame before rounding anchors.
    const auto subdivide = [&](auto&& self, const WarpMarker& left, TempoFrameProjection leftFrame,
                              const WarpMarker& right, TempoFrameProjection rightFrame) -> void {
        const auto source = std::midpoint(left.sourceFrame, right.sourceFrame);
        if (source > left.sourceFrame && source < right.sourceFrame) {
            const auto progress = static_cast<long double>(source - left.sourceFrame) /
                                  static_cast<long double>(right.sourceFrame - left.sourceFrame);
            const auto tick = left.tick + std::llround(progress * static_cast<long double>(right.tick-left.tick));
            if (tick > left.tick && tick < right.tick) {
                const auto midFrame = frameAt(tick);
                if (midFrame.rounded > leftFrame.rounded && midFrame.rounded < rightFrame.rounded &&
                    std::abs(midFrame.unrounded - std::lerp(leftFrame.unrounded, rightFrame.unrounded,
                                                       static_cast<double>(progress))) > 0.25) {
                    const WarpMarker middle{source,tick};
                    self(self,left,leftFrame,middle,midFrame);
                    self(self,middle,midFrame,right,rightFrame);
                    return;
                }
            }
        }
        append(right,rightFrame);
    };
    auto previous = frameAt(points.front().tick);
    append(points.front(),previous);
    for (std::size_t i=1; i<points.size(); ++i) {
        const auto next = frameAt(points[i].tick);
        if (hasRamps && points[i].sourceFrame > points[i-1].sourceFrame)
            subdivide(subdivide,points[i-1],previous,points[i],next);
        else append(points[i],next);
        previous = next;
    }
    return result;
}
}
std::int64_t warpSourceSamples(const TempoMap& tempo,std::int64_t origin,std::int64_t tick,double rate) {
    return sourceSamples(tempo,origin,tick,rate);
}
std::int64_t warpSourceSamples(const WarpArrangementClock& tempo,std::int64_t origin,std::int64_t tick,double rate) {
    return sourceSamples(tempo,origin,tick,rate);
}
std::vector<audio::WarpAnchor> projectWarpAnchors(std::span<const WarpMarker> markers,const TempoMap& tempo,
                                                std::int64_t origin,double rate) {
    return projectAnchors(markers,tempo,nullptr,origin,rate);
}
std::vector<audio::WarpAnchor> projectWarpAnchors(std::span<const WarpMarker> markers,const TempoMap& tempo,
                                                const WarpArrangementClock& index,std::int64_t origin,double rate) {
    return projectAnchors(markers,tempo,&index,origin,rate);
}
}
