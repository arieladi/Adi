// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/streaming_warp.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/engine/warp_onset_cache.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>

namespace adi::engine {

// Bridge from Arrangement sample time to the source's AWRP musical time.
// This can be reused by a launcher or preview with a different placement.
class WarpClipPlayer {
public:
    struct Placement {
        double sourceOrigin = 0;
        std::int64_t firstFrame = 0, endFrame = 0;
        [[nodiscard]] explicit operator bool() const noexcept { return firstFrame < endFrame; }
    };

    WarpClipPlayer(const WarpArrangementClock& tempo, audio::WarpRenderPlan plan,
                   std::vector<WarpMarker> markers, std::uint32_t sourceRate,
                   std::uint16_t channels, double sourceOrigin, double endTick,
                   double loopStart, double loopLength, bool reverseSynthesis = false,
                   std::optional<std::int64_t> fixedTerminalFrame = {},
                   std::optional<std::int64_t> exactArrangementEnd = {}, double localArrangementFramesPerTick = 0,
                   std::optional<std::int64_t> exactArrangementOrigin = {}, bool exactSteppedLaps = false)
        : tempo_(tempo), pendingPlan_(std::move(plan)), markers_(std::move(markers)),
          sourceRate_(sourceRate), channels_(channels), endTick_(endTick),
          loopStart_(loopStart), loopLength_(loopLength),
          arrangement_{sourceOrigin, exactArrangementOrigin.value_or(std::numeric_limits<std::int64_t>::min()),
                       exactArrangementEnd ? *exactArrangementEnd : endFrame(sourceOrigin)},
          framesPerTick_(tempo.constantFramesPerTick()),
          arrangementFramesPerTick_(localArrangementFramesPerTick > 0 ? localArrangementFramesPerTick : framesPerTick_),
          reverseEndTick_(reverseSynthesis && !markers_.empty() ? static_cast<double>(markers_.back().tick) : 0),
          reverseTexture_(reverseSynthesis && pendingPlan_.mode == audio::WarpMode::Texture),
          exactArrangementLoop_(exactSteppedLaps ||
              (arrangementFramesPerTick_ != 0 && loopLength_ > 0 && reverseEndTick_ == 0 &&
               heldSampleAt(sourceOrigin + loopStart_ + loopLength_,framesPerTick_ == 0).has_value())),
          fixedTerminalFrame_(fixedTerminalFrame) {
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
        player_ = std::make_unique<audio::StreamingWarp>(pendingPlan_, markers_, sourceRate_, channels_,
                                                        fixedTerminalFrame_);
        pendingPlan_ = {};
        std::vector<WarpMarker>().swap(markers_);
        compiled_.store(player_.get(), std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool ready() const noexcept { return get() != nullptr; }
    [[nodiscard]] bool isRePitch() const noexcept {
        const auto* player = get();
        return player && player->mode() == audio::WarpMode::RePitch;
    }
    [[nodiscard]] bool isBeats() const noexcept {
        const auto* player = get();
        return player && player->mode() == audio::WarpMode::Beats;
    }
    [[nodiscard]] bool isTexture() const noexcept {
        const auto* player = get();
        return player && player->mode() == audio::WarpMode::Texture;
    }
    [[nodiscard]] bool hasConstantClock() const noexcept { return framesPerTick_ != 0; }
    [[nodiscard]] double constantFramesPerTick() const noexcept { return framesPerTick_; }
    [[nodiscard]] std::optional<std::int64_t> maximumWholeClockTicksPerFrame() const noexcept {
        return tempo_.maximumWholeTicksPerFrame();
    }
    [[nodiscard]] bool ownsExactSteppedGrid(std::int64_t tick, std::int64_t frame) const noexcept {
        constexpr auto tickLimit = std::int64_t{1} << std::numeric_limits<double>::digits;
        constexpr auto frameLimit = std::int64_t{1} << 50;
        return tick >= 0 && tick < tickLimit && frame >= 0 && frame < frameLimit &&
            tempo_.exactSampleAtTick(tick) == frame &&
            tempo_.tickAtFrame(static_cast<double>(frame)) == static_cast<double>(tick);
    }
    [[nodiscard]] bool sourceEndAtLeast(std::int64_t tick) const noexcept {
        return endTick_ >= static_cast<double>(tick);
    }
    [[nodiscard]] bool sourceEndsAt(std::int64_t tick) const noexcept {
        return endTick_ == static_cast<double>(tick);
    }

    [[nodiscard]] bool matchesUnrolledClock(std::uint32_t bpm, std::uint32_t rate) const noexcept {
        return reverseEndTick_ == 0 && loopLength_ == 0 && tempo_.matchesFixedTempo(bpm,rate);
    }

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

    [[nodiscard]] std::optional<WarpMarker> linearRePitchExtent(std::int64_t end) const noexcept {
        const auto* player = get();
        if (!player || loopLength_ != 0 || reverseEndTick_ != 0 || endTick_ < static_cast<double>(end)) return {};
        return player->linearRePitchExtent();
    }

    [[nodiscard]] std::optional<double> sourcePhaseAt(Placement placement, std::int64_t frame) const noexcept {
        if (loopLength_ != 0 || reverseEndTick_ != 0 || !placement ||
            frame < placement.firstFrame || frame >= placement.endFrame) return {};
        const auto view = clockView(placement,0);
        const auto clock = view.clock();
        return clock.tickAtFrame(clock.context,static_cast<double>(view.processorFrame(frame)));
    }

    [[nodiscard]] Placement launchAtFrame(std::int64_t frame, double sourceTick, std::int64_t logicalEnd) const noexcept {
        if (framesPerTick_ != 0 || frame < 0 || frame >= (std::int64_t{1} << 50) ||
            logicalEnd <= 0 || static_cast<double>(logicalEnd) > endTick_) return {};
        const auto project = tempo_.tickAtFrame(static_cast<double>(frame));
        auto placement = launchAt(project,sourceTick);
        if (!placement || placement.firstFrame != frame || sourcePhaseAt(placement,frame) != sourceTick) return {};
        const auto end = tempo_.frameAtTick(placement.sourceOrigin+static_cast<double>(logicalEnd));
        if (!std::isfinite(end) || end >= 0x1p50 || end < static_cast<double>(frame)) return {};
        placement.endFrame = std::min(placement.endFrame,static_cast<std::int64_t>(std::llround(end)));
        return placement;
    }

    bool renderFrame(std::int64_t frame, audio::WarpStreamInput input,
                     std::span<float> output) const noexcept {
        return renderPlacedFrame(arrangement_,frame,input,output,usesExactArrangementSamples());
    }

    bool renderFrame(Placement placement, std::int64_t frame, audio::WarpStreamInput input,
                     std::span<float> output) const noexcept {
        return renderPlacedFrame(placement,frame,input,output,false);
    }

    [[nodiscard]] bool hasVariableForwardNativeLaps() const noexcept {
        const auto* player = get();
        const auto phaseRate = usesExactArrangementSamples() ? arrangementFramesPerTick_ : framesPerTick_;
        return player && loopLength_ > 0 && reverseEndTick_ == 0 && phaseRate == 0 &&
            (player->mode() == audio::WarpMode::Beats || player->mode() == audio::WarpMode::Texture);
    }

    template<class Add>
    bool sourceRanges(std::int64_t first, std::int64_t last, Add&& add,
                      std::int64_t residentSourceFrames = 0, bool requireEveryLap = false) const noexcept {
        return placedSourceRanges(arrangement_,first,last,add,usesExactArrangementSamples(),
                                  residentSourceFrames,requireEveryLap);
    }

    template<class Add>
    void sourceRanges(Placement placement, std::int64_t first, std::int64_t last, Add&& add) const noexcept {
        placedSourceRanges(placement,first,last,add,false);
    }

private:
    bool renderPlacedFrame(Placement placement, std::int64_t frame, audio::WarpStreamInput input,
                           std::span<float> output, bool exactClock) const noexcept {
        const auto* player = get();
        if (!player || frame < placement.firstFrame || frame >= placement.endFrame) {
            std::fill_n(output.data(), output.size(), 0.0f);
            return true;
        }
        const auto view = clockView(placement,lapAt(placement,frame,exactClock),exactClock);
        return player->renderFrame(view.processorFrame(frame), input, view.clock(), output);
    }

    template<class Add>
    bool placedSourceRanges(Placement placement, std::int64_t first, std::int64_t last, Add& add,
                            bool exactClock, std::int64_t residentSourceFrames = 0,
                            bool requireEveryLap = false) const noexcept {
        const auto* player = get();
        if (!placement) return true;
        first = std::max(first, placement.firstFrame);
        last = std::min(last, placement.endFrame - 1);
        if (!player || first > last) return true;
        const auto firstLap = lapAt(placement,first,exactClock);
        const auto lastLap = lapAt(placement,last,exactClock);
        const auto range = [&](std::int64_t from, std::int64_t to, double lap) {
            if (from > to) return;
            const auto view = clockView(placement,lap,exactClock);
            const auto fromFrame = view.processorFrame(from), toFrame = view.processorFrame(to);
            const auto [begin, end] = std::minmax(fromFrame,toFrame);
            add(player->sourceRange(begin, end, view.clock()));
        };
        if (firstLap == lastLap) {
            range(first, last, firstLap);
            return true;
        }

        const auto middleLaps = lastLap-firstLap-1;
        const auto phaseRate = exactClock ? arrangementFramesPerTick_ : framesPerTick_;
        const auto mode = player->mode();
        const bool variableNativeLap = middleLaps > 1 && (residentSourceFrames > 0 || requireEveryLap) && phaseRate == 0 &&
            reverseEndTick_ == 0 && (mode == audio::WarpMode::Beats || mode == audio::WarpMode::Texture);
        constexpr int maxMiddleLaps = 6;
        if (variableNativeLap && (middleLaps > maxMiddleLaps || lastLap >= 0x1p53)) {
            if (residentSourceFrames <= 0) return false;
            // The whole source aperture fits the existing page allowance.
            // Reserving it takes bounded work even for sub-sample laps.
            add(audio::WarpSourceRange{0,residentSourceFrames});
            return true;
        }

        range(first,lapBoundary(placement,firstLap+1,exactClock)-1,firstLap);
        range(lapBoundary(placement,lastLap,exactClock),last,lastLap);
        // Under a variable clock each lap can visit different raw frames.
        // Integrate only the distinct, bounded set of selected physical laps.
        if (lastLap > firstLap+1) {
            const auto visits = variableNativeLap ? static_cast<int>(middleLaps) : 1;
            for (int i=1; i<=visits; ++i) {
                const auto lap = firstLap+i;
                range(lapBoundary(placement,lap,exactClock),lapBoundary(placement,lap+1,exactClock)-1,lap);
            }
        }
        return true;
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

        [[nodiscard]] std::int64_t processorFrame(std::int64_t arrangementFrame) const noexcept {
            const auto relative = arrangementFrame-frameOrigin;
            return reverseEndTick > 0 ? reverseFrames-1-relative : relative;
        }

        [[nodiscard]] audio::WarpStreamClock clock() const noexcept {
            return {this, [](const void* context, double frame) noexcept {
                const auto& self = *static_cast<const ClockView*>(context);
                if (self.reverseEndTick > 0)
                    frame = static_cast<double>(self.reverseFrames)-frame;
                const auto tick = self.framesPerTick != 0 ? frame / self.framesPerTick :
                    self.tempo->tickAtFrame(frame + self.originFrame) - self.originTick;
                return self.reverseEndTick > 0 ? self.reverseEndTick-tick : tick;
            }, [](const void* context, double tick) noexcept {
                const auto& self = *static_cast<const ClockView*>(context);
                if (self.reverseEndTick > 0) tick = self.reverseEndTick-tick;
                const auto frame = self.framesPerTick != 0 ? tick * self.framesPerTick :
                    self.tempo->frameAtTick(tick + self.originTick) - self.originFrame;
                return self.reverseEndTick > 0 ? static_cast<double>(self.reverseFrames)-frame : frame;
            }, tempo->maxTicksPerFrame(), textureGridShift, causalTextureCenters};
        }
    };

    [[nodiscard]] std::optional<std::int64_t> heldSampleAt(double tick, bool mixedSteps = false) const noexcept {
        if (tick >= 0 && tick < 0x1p63 && tick == std::trunc(tick)) {
            const auto integral = static_cast<std::int64_t>(tick);
            return mixedSteps ? tempo_.exactSampleAtTick(integral) : tempo_.exactPrefixSample(integral);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::int64_t endFrame(double origin) const noexcept {
        if (loopLength_ > 0) return std::numeric_limits<std::int64_t>::max();
        const auto tick = origin + endTick_;
        // Compute an integral held-clock End on the same nearest-sample
        // boundary as Arrangement placement. This runs at prepare or launch.
        if (const auto held = heldSampleAt(tick)) return *held;
        return std::llround(std::clamp(tempo_.frameAtTick(tick), -0x1p50, 0x1p50));
    }

    [[nodiscard]] std::int64_t lapBoundary(Placement placement, double lap, bool exactClock) const noexcept {
        const auto tick = placement.sourceOrigin + loopStart_ + lap*loopLength_;
        if (exactClock) {
            if (const auto held = heldSampleAt(tick,framesPerTick_ == 0)) return *held;
        }
        return std::llround(tempo_.frameAtTick(tick));
    }

    [[nodiscard]] double lapAt(Placement placement, std::int64_t frame, bool exactClock) const noexcept {
        if (loopLength_ <= 0) return 0;
        const auto tick = tempo_.tickAtFrame(static_cast<double>(frame) + 0.5) - placement.sourceOrigin;
        const auto lap = std::max(0.0, std::floor((tick-loopStart_)/loopLength_));
        // At a half-frame tie the rounded boundary, rather than a floating
        // point comparison in tick space, owns the first sample of a lap.
        return lap > 0 && lapBoundary(placement,lap,exactClock) > frame ? lap-1 : lap;
    }

    [[nodiscard]] ClockView clockView(Placement placement, double lap, bool exactClock = false) const noexcept {
        const auto tick = placement.sourceOrigin + lap*loopLength_;
        const auto held = !exactClock ? std::nullopt :
            loopLength_ > 0 ? heldSampleAt(tick,framesPerTick_ == 0) : std::optional{placement.firstFrame};
        const auto frame = held ? static_cast<double>(*held) : tempo_.frameAtTick(tick);
        const auto rounded = held ? *held : std::llround(frame);
        const auto phaseRate = exactClock ? arrangementFramesPerTick_ : framesPerTick_;
        if (reverseEndTick_ == 0)
            return {&tempo_, tick, static_cast<double>(rounded), rounded, phaseRate, 0, 0, 0, false};
        // Keep the forward slice boundaries and envelopes. Reflect the
        // playback clock and the requested frame together.
        const auto duration = phaseRate != 0 ? reverseEndTick_*phaseRate :
            tempo_.frameAtTick(tick+reverseEndTick_)-frame;
        const auto reverseFrames = std::llround(std::clamp(duration,0.0,0x1p50));
        const bool causalTextureCenters = reverseTexture_ && phaseRate == 0;
        auto textureGridShift = std::int64_t{0};
        if (causalTextureCenters) {
            // A future tempo edit can move the end of the virtual forward
            // window. Keep the grain grid and seed fixed at the lap's head.
            const auto headRate = tempo_.framesPerTickAt(tick + loopStart_);
            const auto phaseFrames = std::llround(std::clamp(reverseEndTick_ * headRate, 0.0, 0x1p50));
            textureGridShift = reverseFrames - phaseFrames;
        }
        return {&tempo_, tick, frame, rounded, phaseRate, reverseEndTick_,
            reverseFrames, textureGridShift, causalTextureCenters};
    }

public:
    /// Arrangement render scratch for one clip in one callback slice.
    /// The held clock and reversed grain state belong to that consumer until the slice ends.
    class RenderCursor {
        friend class WarpClipPlayer;
        const WarpClipPlayer* owner_ = nullptr;
        ClockView view_{};
        std::int64_t next_ = 0, end_ = 0;
        audio::WarpTextureCursor texture_;
    };

    bool renderFrame(RenderCursor& cursor, std::int64_t frame, audio::WarpStreamInput input,
                     std::span<float> output) const noexcept {
        const auto exactClock = usesExactArrangementSamples();
        if (!exactClock && (!reverseTexture_ || framesPerTick_ != 0))
            return renderFrame(frame,input,output);
        const auto* player = get();
        if (!player || frame < arrangement_.firstFrame || frame >= arrangement_.endFrame) {
            std::fill_n(output.data(), output.size(), 0.0f);
            return true;
        }
        if (cursor.owner_ != this || frame != cursor.next_ || frame >= cursor.end_) {
            const auto lap = lapAt(arrangement_,frame,exactClock);
            cursor.end_ = loopLength_ > 0 ? lapBoundary(arrangement_,lap + 1,exactClock) : arrangement_.endFrame;
            cursor.view_ = clockView(arrangement_,lap,exactClock);
            if (!exactClock) cursor.texture_ = {};
            cursor.owner_ = this;
        }
        cursor.next_ = frame + 1;
        if (exactClock)
            return player->renderFrame(cursor.view_.processorFrame(frame),input,cursor.view_.clock(),output);
        player->renderReversedTexture(cursor.view_.processorFrame(frame), input, cursor.view_.clock(),
                                      cursor.texture_, output);
        return true;
    }

private:
    [[nodiscard]] bool usesExactArrangementSamples() const noexcept {
        return exactArrangementLoop_ || arrangement_.firstFrame >= 0;
    }

    [[nodiscard]] const audio::StreamingWarp* get() const noexcept {
        return compiled_.load(std::memory_order_acquire);
    }

    const WarpArrangementClock& tempo_;
    audio::WarpRenderPlan pendingPlan_;
    std::vector<WarpMarker> markers_;
    std::uint32_t sourceRate_;
    std::uint16_t channels_;
    double endTick_, loopStart_, loopLength_;
    Placement arrangement_;
    double framesPerTick_, arrangementFramesPerTick_, reverseEndTick_;
    bool reverseTexture_, exactArrangementLoop_;
    std::optional<std::int64_t> fixedTerminalFrame_;
    std::shared_ptr<const WarpOnsetJob> onsetJob_;
    std::unique_ptr<audio::StreamingWarp> player_;
    std::atomic<const audio::StreamingWarp*> compiled_{nullptr};
    static_assert(decltype(compiled_)::is_always_lock_free);
};

} // namespace adi::engine
