// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/streaming_warp.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/engine/clip_modulation.hpp"
#include "adi/engine/warp_onset_cache.hpp"
#include "adi/engine/warp_laps.hpp"
#include "adi/engine/launch_groove.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>

namespace adi::engine {

// Preserve is a musical grid. Its slice boundaries in the file depend
// on the current Warp markers, including any groove on this repetition.
inline void projectBeatGrid(audio::WarpRenderPlan& plan, std::span<const WarpMarker> markers, std::int64_t step) {
    plan.transients.clear();
    if (markers.size()<2 || step<=0 || (markers.back().tick-1)/step>=1'000'000)
        throw std::runtime_error("Beats Preserve grid exceeds the onset limit");
    plan.transients.push_back(0);
    std::size_t next=1;
    for (auto tick=step;tick<markers.back().tick;) {
        while (markers[next].tick<tick) ++next;
        const auto& left=markers[next-1];
        const auto& right=markers[next];
        const auto fraction=static_cast<double>(tick-left.tick)/static_cast<double>(right.tick-left.tick);
        const auto frame=static_cast<std::uint64_t>(left.sourceFrame+
            std::llround(fraction*static_cast<double>(right.sourceFrame-left.sourceFrame)));
        if (frame>plan.transients.back() && frame<plan.sourceFrames) plan.transients.push_back(frame);
        if (markers.back().tick-tick<=step) break;
        tick+=step;
    }
}

// Bridge from Arrangement sample time to the source's AWRP musical time.
// This can be reused by a launcher or preview with a different placement.
class WarpClipPlayer {
public:
    struct Placement {
        double sourceOrigin = 0;
        std::int64_t firstFrame = 0, endFrame = 0;
        LaunchGroove::Cursor* groove = nullptr;
        [[nodiscard]] explicit operator bool() const noexcept { return firstFrame < endFrame; }
    };

    WarpClipPlayer(const WarpArrangementClock& tempo, audio::WarpRenderPlan plan,
                   std::vector<WarpMarker> markers, std::uint32_t sourceRate,
                   std::uint16_t channels, double sourceOrigin, double endTick,
                   double loopStart, double loopLength, bool reverseSynthesis = false,
                   const ClipModulation* modulation = nullptr, WarpLaps laps = {},
                   std::int64_t preserveGridStep = 0)
        : tempo_(tempo), pendingPlan_(std::move(plan)), markers_(std::move(markers)), laps_(std::move(laps)),
          preserveGridStep_(preserveGridStep), sourceRate_(sourceRate), channels_(channels), endTick_(endTick),
          loopStart_(loopStart), loopLength_(loopLength),
          arrangement_{sourceOrigin, std::numeric_limits<std::int64_t>::min(), endFrame(sourceOrigin)},
          framesPerTick_(tempo.constantFramesPerTick()),
          reverseEndTick_(reverseSynthesis && !markers_.empty() ? static_cast<double>(markers_.back().tick) : 0),
          reverseTexture_(reverseSynthesis && pendingPlan_.mode == audio::WarpMode::Texture),
          modulation_(modulation), offset_(modulation && modulation->displaced() && pendingPlan_.mode == audio::WarpMode::Beats) {
        if (pendingPlan_.mode == audio::WarpMode::Beats && pendingPlan_.transients.empty())
            onsetJob_ = requestWarpOnsets(pendingPlan_.source, pendingPlan_.sourceStart,
                                         pendingPlan_.sourceFrames);
        (void)prepare();
    }

    // Called before publication and thereafter by the only page writer.
    // Requesting the onset analysis and constructing DSP never run in process.
    bool prepare() {
        if (ready()) return true;
        if (onsetJob_) {
            const auto* result = onsetJob_->result();
            if (!result) return false;
            if (!*result) throw std::runtime_error("cannot read the Beats onset map");
            pendingPlan_.transients = result->frames;
            onsetJob_.reset();
        }
        player_ = std::make_unique<audio::StreamingWarp>(pendingPlan_, markers_, sourceRate_, channels_);
        for (const auto& [lap,markers] : laps_) {
            if (preserveGridStep_ > 0) projectBeatGrid(pendingPlan_,markers,preserveGridStep_);
            if (pendingPlan_.transients.size() > 1'000'000 / laps_.size())
                throw std::runtime_error("Groove repeats exceed the Beats onset budget");
            players_.emplace_back(lap,std::make_unique<audio::StreamingWarp>(pendingPlan_,markers,sourceRate_,channels_));
        }
        prepareLoopRanges();
        laps_ = {};
        pendingPlan_ = {};
        std::vector<WarpMarker>().swap(markers_);
        compiled_.store(player_.get(), std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool ready() const noexcept { return get() != nullptr; }

    // Driver seam for reusing a prepared voice at any quantized launch.
    // Recompute from the same launch tick and legato phase for a new tempo map.
    [[nodiscard]] Placement launchAt(double projectTick, double sourceTick = 0) const noexcept {
        if (!std::isfinite(projectTick) || !std::isfinite(sourceTick) || projectTick < 0 || sourceTick < 0)
            return {};
        const auto frame = tempo_.frameAtTick(projectTick);
        if (!std::isfinite(frame) || frame < 0 || frame >= 0x1p50) return {};
        const auto origin = projectTick - sourceTick;
        return {origin, std::llround(frame), endFrame(origin)};
    }

    bool renderFrame(std::int64_t frame, audio::WarpStreamInput input,
                     std::span<float> output) const noexcept {
        return renderFrame(arrangement_, frame, input, output);
    }

    double launchGain(Placement placement, std::int64_t frame) const noexcept {
        return modulation_ ? modulation_->launchGain(frame,placement.sourceOrigin) : 1.;
    }

    /// Nominal source phase after reflecting and folding the same clock
    /// as the render. A clip-level envelope follows this phase, independent
    /// of any overlapping grains or transient slices.
    [[nodiscard]] double sourceFrameAt(std::int64_t frame) const noexcept {
        return sourceFrameAt(arrangement_, frame);
    }

    [[nodiscard]] double sourceFrameAt(Placement placement, std::int64_t frame) const noexcept {
        const auto* player = get();
        if (!player) return 0;
        const auto lap = lapAt(placement, frame);
        const auto view = clockView(placement, lap);
        player = forLap(players_,lap,player_).get();
        const auto clock = view.clock();
        return player->sourceAtTick(clock.tickAtFrame(clock.context, static_cast<double>(view.processorFrame(frame))));
    }

    bool renderFrame(Placement placement, std::int64_t frame, audio::WarpStreamInput input,
                     std::span<float> output) const noexcept {
        const auto* player = get();
        if (offset_) frame = modulation_->displacedFrame(frame,placement.sourceOrigin-arrangement_.sourceOrigin);
        if (!player || frame < placement.firstFrame || frame >= placement.endFrame) {
            std::fill_n(output.data(), output.size(), 0.0f);
            return true;
        }
        const auto lap = lapAt(placement, frame);
        const auto view = clockView(placement, lap);
        player = forLap(players_,lap,player_).get();
        return player->renderFrame(view.processorFrame(frame), input, view.clock(), output);
    }

    template<class Add>
    void sourceRanges(std::int64_t first, std::int64_t last, Add&& add) const noexcept {
        sourceRanges(arrangement_, first, last, add);
    }

    template<class Add>
    void sourceRanges(Placement placement, std::int64_t first, std::int64_t last, Add&& add) const noexcept {
        if (offset_) {
            // Request the current attack first, then the reachable source
            // interval, including jumps between adjacent offset steps.
            const auto actual = modulation_->displacedFrame(first,placement.sourceOrigin-arrangement_.sourceOrigin);
            rangesAt(placement, actual, actual, add);
            const auto bounds = modulation_->bounds(first,last);
            first = bounds.first;
            last = bounds.second;
        }
        rangesAt(placement, first, last, add);
    }

private:
    template<class Add>
    void rangesAt(Placement placement, std::int64_t first, std::int64_t last, Add&& add) const noexcept {
        const auto* player = get();
        if (!placement) return;
        first = std::max(first, placement.firstFrame);
        last = std::min(last, placement.endFrame - 1);
        if (!player || first > last) return;
        const auto firstLap = lapAt(placement, first);
        const auto lastLap = lapAt(placement, last);
        const auto range = [&](std::int64_t from, std::int64_t to, double lap) {
            if (from > to) return;
            const auto view = clockView(placement, lap);
            const auto fromFrame = view.processorFrame(from), toFrame = view.processorFrame(to);
            const auto [begin, end] = std::minmax(fromFrame,toFrame);
            add(forLap(players_,lap,player_)->sourceRange(begin, end, view.clock()));
        };
        if (firstLap == lastLap) {
            range(first, last, firstLap);
            return;
        }

        // Cover both partial laps and the first full lap, then include
        // any later changes of source window inside this request.
        range(first, lapBoundary(placement, firstLap+1)-1, firstLap);
        range(lapBoundary(placement, lastLap), last, lastLap);
        if (lastLap > firstLap+1)
            range(lapBoundary(placement, firstLap+1), lapBoundary(placement, firstLap+2)-1, firstLap+1);
        if (lastLap > firstLap+2 && !loopRanges_.empty()) {
            const auto interior = changedLoopRange(firstLap+2,lastLap);
            if (interior.first < interior.last) add(interior);
        }
    }

private:
    // Store the union over each subtree of changed maps. The callback
    // queries a half-open lap interval in logarithmic time, even for very
    // short loops. Unchanged maps continue to share a single range.
    static audio::WarpSourceRange unite(audio::WarpSourceRange a, audio::WarpSourceRange b) noexcept {
        if (a.first >= a.last) return b;
        if (b.first >= b.last) return a;
        return {std::min(a.first,b.first), std::max(a.last,b.last)};
    }

    void prepareLoopRanges() {
        const auto n = players_.size();
        if (!n || loopLength_ <= 0) return;
        loopRanges_.resize(2*n);
        for (std::size_t i=0; i<n; ++i) {
            const auto& [lap,voice] = players_[i];
            const auto first = lapBoundary(arrangement_,lap);
            const auto end = lapBoundary(arrangement_,lap+1);
            if (end <= first) continue;
            const auto view = clockView(arrangement_,lap);
            const auto a = view.processorFrame(first), b = view.processorFrame(end-1);
            loopRanges_[n+i] = voice->sourceRange(std::min(a,b),std::max(a,b),view.clock());
        }
        for (auto i=n-1; i>0; --i)
            loopRanges_[i] = unite(loopRanges_[2*i],loopRanges_[2*i+1]);
    }

    [[nodiscard]] audio::WarpSourceRange changedLoopRange(double first, double end) const noexcept {
        const auto leaf = [&](double lap) {
            const auto* start = players_.data();
            const auto* at = std::lower_bound(start,start+players_.size(),lap,
                [](const auto& change,double value) { return change.first < value; });
            return players_.size()+static_cast<std::size_t>(at-start);
        };
        audio::WarpSourceRange result;
        const auto* ranges = loopRanges_.data();
        for (auto a=leaf(first), b=leaf(end); a<b; a/=2,b/=2) {
            if (a%2) result = unite(result,ranges[a++]);
            if (b%2) result = unite(result,ranges[--b]);
        }
        return result;
    }

    struct ClockView {
        const WarpArrangementClock* tempo;
        double originTick;
        double originFrame;
        std::int64_t frameOrigin;
        double framesPerTick;
        double reverseEndTick;
        std::int64_t reverseFrames, textureGridShift;
        bool causalTextureCenters;
        const ClipModulation* modulation;
        double modulationOrigin;
        LaunchGroove::Cursor* groove = nullptr;

        [[nodiscard]] std::int64_t processorFrame(std::int64_t arrangementFrame) const noexcept {
            const auto relative = arrangementFrame-frameOrigin;
            return reverseEndTick > 0 ? reverseFrames-1-relative : relative;
        }

        [[nodiscard]] audio::WarpStreamClock clock() const noexcept {
            audio::WarpStreamClock result{this, [](const void* context, double frame) noexcept {
                const auto& self = *static_cast<const ClockView*>(context);
                if (self.reverseEndTick > 0)
                    frame = static_cast<double>(self.reverseFrames)-frame;
                const auto tick = self.framesPerTick != 0 ? frame / self.framesPerTick :
                    self.tempo->tickAtFrame(frame + self.originFrame) - self.originTick;
                const auto source = self.groove ? self.groove->map(tick,self.originTick) : tick;
                return self.reverseEndTick > 0 ? self.reverseEndTick-source : source;
            }, [](const void* context, double tick) noexcept {
                const auto& self = *static_cast<const ClockView*>(context);
                if (self.reverseEndTick > 0) tick = self.reverseEndTick-tick;
                if (self.groove) tick = self.groove->map(tick,self.originTick,true);
                const auto frame = self.framesPerTick != 0 ? tick * self.framesPerTick :
                    self.tempo->frameAtTick(tick + self.originTick) - self.originFrame;
                return self.reverseEndTick > 0 ? static_cast<double>(self.reverseFrames)-frame : frame;
            }, tempo->maxTicksPerFrame(), textureGridShift, causalTextureCenters};
            if (modulation && modulation->pitched()) {
                result.pitchBound = modulation->pitchBound();
                result.meanPitch = [](const void* context,double a,double b) noexcept {
                    const auto& self = *static_cast<const ClockView*>(context);
                    if (self.reverseEndTick > 0) { a=self.reverseEndTick-a; b=self.reverseEndTick-b; }
                    return self.modulation->meanPitch(self.modulationOrigin+a,self.modulationOrigin+b);
                };
                result.pitchDistance = [](const void* context, double start, double end) noexcept {
                    const auto& self = *static_cast<const ClockView*>(context);
                    if (start == end) return 0.0;
                    const auto modTick = [&](double arrangementFrame) noexcept {
                        const auto raw = self.framesPerTick != 0
                            ? (arrangementFrame - self.originFrame) / self.framesPerTick
                            : self.tempo->tickAtFrame(arrangementFrame) - self.originTick;
                        const auto source = self.groove ? self.groove->map(raw, self.originTick) : raw;
                        return self.modulationOrigin + source;
                    };
                    if (self.framesPerTick != 0 && !self.groove) {
                        const auto a = self.reverseEndTick > 0
                            ? static_cast<double>(self.reverseFrames) - start + self.originFrame
                            : start + self.originFrame;
                        const auto b = self.reverseEndTick > 0
                            ? static_cast<double>(self.reverseFrames) - end + self.originFrame
                            : end + self.originFrame;
                        return (end - start) * self.modulation->meanPitch(modTick(a), modTick(b));
                    }
                    const double sign = end >= start ? 1.0 : -1.0;
                    const double lo = std::min(start, end);
                    const double hi = std::max(start, end);
                    const double first = self.reverseEndTick > 0
                        ? static_cast<double>(self.reverseFrames) - hi + self.originFrame
                        : lo + self.originFrame;
                    const double last = self.reverseEndTick > 0
                        ? static_cast<double>(self.reverseFrames) - lo + self.originFrame
                        : hi + self.originFrame;
                    double total = 0.0;
                    double pos = first;
                    // Use fixed cells on each ramp so paging and playback integrate the same
                    // prefix, even when a later Transpose step lowers the pitch.
                    constexpr int rampSteps = 16;
                    for (int guard = 0; pos < last && guard < 1024; ++guard) {
                        const auto interval = self.tempo->frameIntervalAt(pos);
                        const double stop = std::min(last, interval.endFrame);
                        if (!(stop > pos)) {
                            const auto next = std::nextafter(pos, last);
                            if (!(next > pos)) break;
                            pos = next;
                            continue;
                        }
                        if (interval.ramp && std::isfinite(interval.endFrame - interval.startFrame) &&
                            interval.endFrame > interval.startFrame) {
                            const double span = interval.endFrame - interval.startFrame;
                            const double step = span / static_cast<double>(rampSteps);
                            const int firstStep = std::clamp(
                                static_cast<int>(std::floor((pos - interval.startFrame) / step)),
                                0, rampSteps - 1);
                            const int lastStep = std::clamp(
                                static_cast<int>(std::floor((stop - interval.startFrame) / step)),
                                0, rampSteps - 1);
                            for (int i = firstStep; i <= lastStep; ++i) {
                                const double a = interval.startFrame + static_cast<double>(i) * step;
                                const double b = i + 1 == rampSteps
                                    ? interval.endFrame
                                    : interval.startFrame + static_cast<double>(i + 1) * step;
                                const double c = std::max(pos, a);
                                const double d = std::min(stop, b);
                                if (!(d > c)) continue;
                                const double ta = modTick(a), tb = modTick(b);
                                const double dt = tb - ta;
                                if (dt > 0.0) {
                                    const double tc = modTick(c), td = modTick(d);
                                    total += ((b - a) / dt) * self.modulation->pitchIntegral(tc, td);
                                } else {
                                    total += (d - c) * self.modulation->meanPitch(modTick(c), modTick(d));
                                }
                            }
                        } else {
                            total += (stop - pos) * self.modulation->meanPitch(modTick(pos), modTick(stop));
                        }
                        pos = stop;
                    }
                    if (pos < last)
                        total += (last - pos) * self.modulation->meanPitch(modTick(pos), modTick(last));
                    return sign * total;
                };
            }
            return result;
        }
    };

    [[nodiscard]] std::int64_t endFrame(double origin) const noexcept {
        if (loopLength_ > 0) return std::numeric_limits<std::int64_t>::max();
        return std::llround(std::clamp(tempo_.frameAtTick(origin + endTick_), -0x1p50, 0x1p50));
    }

    [[nodiscard]] std::int64_t lapBoundary(Placement placement, double lap) const noexcept {
        return std::llround(tempo_.frameAtTick(placement.sourceOrigin + loopStart_ + lap*loopLength_));
    }

    [[nodiscard]] double lapAt(Placement placement, std::int64_t frame) const noexcept {
        if (loopLength_ <= 0) return 0;
        const auto tick = tempo_.tickAtFrame(static_cast<double>(frame) + 0.5) - placement.sourceOrigin;
        const auto lap = std::max(0.0, std::floor((tick-loopStart_)/loopLength_));
        // At a half-frame tie the rounded boundary, rather than a floating
        // point comparison in tick space, owns the first sample of a lap.
        return lap > 0 && lapBoundary(placement, lap) > frame ? lap-1 : lap;
    }

    [[nodiscard]] ClockView clockView(Placement placement, double lap) const noexcept {
        const auto tick = placement.sourceOrigin + lap*loopLength_;
        // Session placements start at the launch tick. Their envelopes stay
        // on the clip-local clock even when launch is several bars later.
        const auto modulationOrigin = arrangement_.sourceOrigin + lap*loopLength_;
        const auto frame = tempo_.frameAtTick(tick);
        const auto rounded = std::llround(frame);
        if (reverseEndTick_ == 0)
            return {&tempo_, tick, static_cast<double>(rounded), rounded, framesPerTick_, 0, 0, 0, false, modulation_, modulationOrigin, placement.groove};
        // Keep the forward slice boundaries and envelopes. Reflect the
        // playback clock and the requested frame together.
        const auto duration = framesPerTick_ != 0 ? reverseEndTick_*framesPerTick_ :
            tempo_.frameAtTick(tick+reverseEndTick_)-frame;
        const auto reverseFrames = std::llround(std::clamp(duration,0.0,0x1p50));
        const bool causalTextureCenters = reverseTexture_ && framesPerTick_ == 0;
        auto textureGridShift = std::int64_t{0};
        if (causalTextureCenters) {
            // A future tempo edit can move the end of the virtual forward
            // window. Keep the grain grid and seed fixed at the lap's head.
            const auto headRate = tempo_.framesPerTickAt(tick + loopStart_);
            const auto phaseFrames = std::llround(std::clamp(reverseEndTick_ * headRate, 0.0, 0x1p50));
            textureGridShift = reverseFrames - phaseFrames;
        }
        return {&tempo_, tick, frame, rounded, framesPerTick_, reverseEndTick_,
            reverseFrames, textureGridShift, causalTextureCenters, modulation_, modulationOrigin, placement.groove};
    }

public:
    /// Arrangement render scratch for one clip in one callback slice.
    /// Tempo and grain state are owned by that consumer until the slice ends.
    class RenderCursor {
        friend class WarpClipPlayer;
        const WarpClipPlayer* owner_ = nullptr;
        ClockView view_{};
        const audio::StreamingWarp* voice_ = nullptr;
        std::int64_t next_ = 0, end_ = 0;
        audio::WarpTextureCursor texture_;
    };

    bool renderFrame(RenderCursor& cursor, std::int64_t frame, audio::WarpStreamInput input,
                     std::span<float> output) const noexcept {
        if (!reverseTexture_ || framesPerTick_ != 0) return renderFrame(frame, input, output);
        const auto* player = get();
        if (!player || frame < arrangement_.firstFrame || frame >= arrangement_.endFrame) {
            std::fill_n(output.data(), output.size(), 0.0f);
            return true;
        }
        if (cursor.owner_ != this || frame != cursor.next_ || frame >= cursor.end_) {
            const auto lap = lapAt(arrangement_, frame);
            cursor.end_ = loopLength_ > 0 ? lapBoundary(arrangement_, lap + 1) : arrangement_.endFrame;
            cursor.view_ = clockView(arrangement_, lap);
            cursor.voice_ = forLap(players_,lap,player_).get();
            cursor.texture_ = {};
            cursor.owner_ = this;
        }
        cursor.next_ = frame + 1;
        cursor.voice_->renderReversedTexture(cursor.view_.processorFrame(frame), input, cursor.view_.clock(),
                                      cursor.texture_, output);
        return true;
    }

private:
    [[nodiscard]] const audio::StreamingWarp* get() const noexcept {
        return compiled_.load(std::memory_order_acquire);
    }

    const WarpArrangementClock& tempo_;
    audio::WarpRenderPlan pendingPlan_;
    std::vector<WarpMarker> markers_;
    WarpLaps laps_;
    std::int64_t preserveGridStep_ = 0;
    LapChanges<std::unique_ptr<audio::StreamingWarp>> players_;
    std::vector<audio::WarpSourceRange> loopRanges_;
    std::uint32_t sourceRate_;
    std::uint16_t channels_;
    double endTick_, loopStart_, loopLength_;
    Placement arrangement_;
    double framesPerTick_, reverseEndTick_;
    bool reverseTexture_;
    const ClipModulation* modulation_;
    bool offset_;
    std::shared_ptr<const WarpOnsetJob> onsetJob_;
    std::unique_ptr<audio::StreamingWarp> player_;
    std::atomic<const audio::StreamingWarp*> compiled_{nullptr};
    static_assert(decltype(compiled_)::is_always_lock_free);
};

} // namespace adi::engine
