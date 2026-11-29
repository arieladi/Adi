// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/launch_audio_runtime.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/engine/graph.hpp"
#include "adi/engine/launch_capture.hpp"
#include "adi/engine/launch_follow_playback.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launch_quantize.hpp"
#include "adi/engine/launch_warp_source.hpp"
#include "adi/engine/transport.hpp"
#include "adi/textproj.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace adi::engine {
namespace {
std::atomic<std::uint64_t> nextPcmRevision{1};

bool positiveAscending(const std::vector<std::int64_t>& ids) {
    return (ids.empty() || ids.front() > 0) &&
        std::is_sorted(ids.begin(), ids.end()) &&
        std::adjacent_find(ids.begin(), ids.end()) == ids.end();
}

bool needsCueLease(const LaunchSlot& slot, std::uint32_t rate) noexcept {
    const auto start = slot.physicalLoopEndFrame
        ? std::min(slot.physicalStartFrame,slot.physicalLoopBeginFrame) : slot.physicalStartFrame;
    return slot.physicalStartFrame + slot.physicalFrames - start > 3 * ClipPlayback::readAheadFrames(rate);
}

bool nativeCueClockStable(const LaunchBlock& block, const LaunchFollowPlayer* follow,
                          std::uint64_t performedScene, std::int64_t clip) noexcept {
    return (!block.preparedScene || block.preparedScene->token <= performedScene) &&
        (!block.followActionsEnabled || !follow || !follow->hasClipOrSceneActions(clip));
}

bool nativeLinkedTarget(const LaunchSlot& slot, const LaunchWarpSource& pages,
                        LaunchCueAdmission admission, std::int32_t frames) noexcept {
    if (slot.mode == LaunchMode::Repeat) return false;
    const auto looping = slot.loopEndTick > slot.loopStartTick;
    if (admission == LaunchCueAdmission::Linked) return !looping || !slot.fade;
    if (admission != LaunchCueAdmission::MusicalLinked) return false;
    if (!pages.player().hasConstantClock())
        return !looping && !slot.fade && slot.mode == LaunchMode::Trigger && pages.player().isRePitch();
    if (!looping) return true;
    // Even a cut immediately before the first wrap must fit the explicit
    // wrap list. Leave one sample for the independently rounded boundaries.
    const auto duration = static_cast<double>(slot.loopEndTick-slot.loopStartTick) *
        pages.player().constantFramesPerTick();
    return !slot.fade && duration * kMaximumLaunchWarpCueWraps >= static_cast<double>(frames) + 1;
}

const LaunchSlot* nativeMusicalCueTarget(const LaunchAudioClip& clip, LaunchView view,
                                        const LaunchRequest& request, std::int32_t frames) noexcept {
    const auto* pages = clip.warpPageReader();
    if (!pages || pages->wholeSourceFitsPageCache() || !request.track || !request.scene || view.slots.empty())
        return nullptr;
    const auto key = std::pair{*request.track,*request.scene};
    const auto* first = view.slots.data();
    const auto* end = first + view.slots.size();
    const auto* slot = std::lower_bound(first,end,key,[](const LaunchSlot& item,const auto& address) noexcept {
        return std::pair{item.track,item.scene} < address;
    });
    if (slot == end || std::pair{slot->track,slot->scene} != key || slot->clip != clip.clip() ||
        !nativeLinkedTarget(*slot,*pages,LaunchCueAdmission::MusicalLinked,frames)) return nullptr;
    return slot;
}

bool exactDynamicMusicalCue(const LaunchBlock& block, const WarpClipPlayer& player,
                            LaunchWarpPosition cue) noexcept {
    if (player.hasConstantClock()) return true;
    constexpr auto tickLimit = std::int64_t{1} << std::numeric_limits<double>::digits;
    if (cue.anchorSourceTick < 0 || cue.anchorSourceTick >= tickLimit ||
        !player.ownsExactSteppedGrid(cue.anchorTick,cue.frame) ||
        block.tickAtSample(block.clock,cue.frame) != cue.anchorTick) return false;
    const auto position = player.launchAt(static_cast<double>(cue.anchorTick),static_cast<double>(cue.anchorSourceTick));
    return position.firstFrame == cue.frame &&
        player.sourcePhaseAt(position,cue.frame) == static_cast<double>(cue.anchorSourceTick);
}

struct NativeCueWraps {
    std::array<LaunchWarpPosition,kMaximumLaunchWarpCueWraps> positions;
    std::size_t count = 0;
    bool bounded = true;
    bool endAtFirstWrap = false;
    std::int32_t demandFrames = 0;
    std::int64_t carryFadeAt = -1;
    std::optional<LaunchWarpPosition> stopTailReadAhead;

    [[nodiscard]] std::span<const LaunchWarpPosition> span() const noexcept {
        return {positions.data(),count};
    }
};

NativeCueWraps nativeCueWraps(const LaunchBlock& block, const LaunchSlot& slot,
                             LaunchWarpPosition cue, std::int32_t frames) noexcept {
    NativeCueWraps wraps{};
    if (slot.loopEndTick <= slot.loopStartTick) return wraps;
    constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    if (cue.frame < 0 || frames <= 0 || cue.frame > limit - frames || cue.anchorTick < 0 ||
        cue.anchorSourceTick < 0 || cue.anchorSourceTick >= slot.loopEndTick) {
        wraps.bounded = false;
        return wraps;
    }
    const auto end = cue.frame + frames;
    const auto lapTicks = slot.loopEndTick - slot.loopStartTick;
    auto tick = cue.anchorTick;
    auto previous = cue.frame;
    auto ticksToWrap = slot.loopEndTick - cue.anchorSourceTick;
    if (tick > limit - ticksToWrap) {
        wraps.bounded = false;
        return wraps;
    }
    while (tick <= limit - ticksToWrap) {
        tick += ticksToWrap;
        const auto first = block.sampleAtTick(block.clock,tick);
        if (first >= end) break;
        // The Launcher can stretch a same-sample wrap to one frame. Leave
        // those cases and multi-lap fade tails on the ordinary reader path.
        if (first <= previous || wraps.count == wraps.positions.size() || (wraps.count != 0 && slot.fade)) {
            wraps.bounded = false;
            break;
        }
        wraps.positions[wraps.count++] = {first,tick,slot.loopStartTick};
        previous = first;
        ticksToWrap = lapTicks;
    }
    return wraps;
}

constexpr auto exactCueTickLimit = std::int64_t{1} << std::numeric_limits<double>::digits;
constexpr auto exactCueFrameLimit = exactCueTickLimit / 64;

struct CueTempoUnits {
    std::int64_t ticks, frames;
};

CueTempoUnits cueTempoUnits(std::uint32_t bpm, std::uint32_t rate) noexcept {
    const auto numerator = std::int64_t{60} * rate;
    const auto denominator = textproj::kPPQ * static_cast<std::int64_t>(bpm);
    const auto factor = std::gcd(numerator,denominator);
    return {denominator / factor,numerator / factor};
}

std::optional<std::int64_t> exactPreparedRawFollow(const LaunchAudioClip& pcm,const LaunchSlot& source,
    const LaunchSlot& target,const LaunchTransition& edge,const LaunchBlock& block,
    std::int64_t followTick,std::uint32_t bpm) noexcept {
    const auto* pages = pcm.pageReader();
    if (!bpm || block.sampleRate!=pcm.rate() || (!pages && (!pcm.hasDirectPcm() || pcm.usesPages())) || pcm.followsTempo() ||
        pcm.latencySamples()!=0 || pcm.legacyAperture() || !source.nativePcmClock || source.fade || source.legato ||
        source.mode!=LaunchMode::Trigger || source.physicalStartFrame>=0 || source.physicalFrames!=0 ||
        source.startTick<0 || source.loopStartTick<source.startTick || source.loopEndTick<=source.loopStartTick ||
        source.endTick<source.loopEndTick || edge.sourceTick!=source.startTick || !edge.newRun || edge.fade ||
        target.track!=source.track || !target.legato || target.fade || target.mode!=LaunchMode::Trigger ||
        target.physicalStartFrame>=0 || target.physicalFrames!=0 || target.loopEndTick>target.loopStartTick ||
        !target.quantization || (*target.quantization!=LaunchQuantization::None &&
                                *target.quantization!=LaunchQuantization::Quarter)) return {};
    const auto [ticks,frames]=cueTempoUnits(bpm,pcm.rate());
    const auto frameAt=[&](std::int64_t tick)->std::optional<std::int64_t> {
        if (tick<0 || tick>=exactCueTickLimit || tick%ticks!=0 || tick/ticks>exactCueFrameLimit/frames) return {};
        return tick/ticks*frames;
    };
    const auto start=frameAt(source.startTick), head=frameAt(source.loopStartTick), end=frameAt(source.loopEndTick);
    if (!start || !head || !end || static_cast<std::uint64_t>(*end)>pcm.frames() ||
        pcm.frameForTick(source.startTick,bpm)!=*start || pcm.frameForTick(source.loopStartTick,bpm)!=*head ||
        pcm.frameForTick(source.loopEndTick,bpm)!=*end) return {};
    if (pages) {
        const auto window = pages->retainedRawFollowWindow(source.clip);
        if (!window || window->start != *start || window->head != *head || window->end != *end) return {};
    }
    const auto due=launch_quantize::nextGridTick(std::max(followTick,edge.tick),*target.quantization,block.meters);
    const auto launch=frameAt(edge.tick), cut=due ? frameAt(*due) : std::nullopt;
    if (!launch || !cut || *launch!=edge.sample || *cut<=*launch ||
        block.sampleAtTick(block.clock,edge.tick)!=*launch || block.tickAtSample(block.clock,*launch)!=edge.tick ||
        block.sampleAtTick(block.clock,*due)!=*cut || block.tickAtSample(block.clock,*cut)!=*due) return {};
    return (ticks+frames-1)/frames;
}

struct ConstantCueLoop {
    std::int64_t firstWrap, lapFrames;
    bool integralSourceHead, thirdSampleLap;
};

std::optional<ConstantCueLoop> constantCueLoop(
    const LaunchBlock& block, const LaunchSlot& slot, LaunchWarpPosition cue, std::int32_t frames,
    std::uint32_t fixedTempoBpm, std::uint32_t rate, bool allowThirds = false) noexcept {
    // The zero-origin projection uses exact integer ticks and at most four
    // rounded operations. The frame limit keeps their error below the
    // one-sixth sample distance from a rounding tie for thirds.
    constexpr auto tickLimit = exactCueTickLimit, frameLimit = exactCueFrameLimit;
    if (fixedTempoBpm == 0 || rate == 0 || block.sampleRate != rate || frames <= 0 ||
        cue.frame < 0 || cue.frame > frameLimit - frames || cue.anchorTick < 0 ||
        cue.anchorTick >= tickLimit || cue.anchorSourceTick < 0 || cue.anchorSourceTick >= slot.loopEndTick ||
        slot.loopStartTick < 0 || slot.loopStartTick >= slot.loopEndTick) return {};
    const auto untilWrap = slot.loopEndTick - cue.anchorSourceTick;
    if (untilWrap > tickLimit - cue.anchorTick) return {};
    const auto wrapTick = cue.anchorTick + untilWrap;
    const auto lapTicks = slot.loopEndTick - slot.loopStartTick;
    const auto [tickUnits,frameUnits] = cueTempoUnits(fixedTempoBpm,rate);
    const bool thirdSampleLap = lapTicks % tickUnits != 0;
    if (thirdSampleLap && (!allowThirds || tickUnits % 3 != 0)) return {};
    const auto scale = thirdSampleLap ? 3 : 1;
    const auto subticks = tickUnits / scale;
    const auto rounding = scale / 2;
    if (wrapTick % subticks != 0 || lapTicks % subticks != 0) return {};
    const auto end = cue.frame + frames;
    if (wrapTick / subticks > ((end-1)*scale+rounding) / frameUnits ||
        lapTicks / subticks > static_cast<std::int64_t>(frames)*scale / frameUnits) return {};
    const auto firstScaled = wrapTick / subticks * frameUnits;
    const auto lapScaled = lapTicks / subticks * frameUnits;
    const auto first = (firstScaled+rounding) / scale;
    const auto shortestLap = lapScaled / scale;
    const auto lapFrames = (lapScaled+scale-1) / scale;
    if (first <= cue.frame || shortestLap <= 0) return {};
    const auto wraps = 1 + (end-1-first) / shortestLap;
    if (wraps <= static_cast<std::int64_t>(kMaximumLaunchWarpCueWraps) ||
        wraps > (tickLimit-wrapTick) / lapTicks) return {};
    const auto next = (firstScaled+wraps*lapScaled+rounding) / scale;
    if (next > frameLimit || block.sampleAtTick(block.clock,wrapTick) != first ||
        block.sampleAtTick(block.clock,wrapTick + wraps * lapTicks) != next) return {};
    for (std::int64_t phase = 1; phase < scale; ++phase)
        if (block.sampleAtTick(block.clock,wrapTick+phase*lapTicks) !=
            (firstScaled+phase*lapScaled+rounding) / scale) return {};
    const auto integralSourceHead = slot.loopEndTick <= tickLimit && slot.loopStartTick % tickUnits == 0 &&
        slot.loopEndTick / tickUnits <= frameLimit / frameUnits;
    return ConstantCueLoop{first-cue.frame,lapFrames,integralSourceHead,thirdSampleLap};
}

std::optional<NativeCueWraps> halfSampleLinkedCue(
    const LaunchBlock& block, const LaunchSlot& slot, LaunchWarpPosition cue, std::int32_t frames,
    const WarpClipPlayer& player, std::uint32_t fixedTempoBpm, std::uint32_t rate) noexcept {
    if (fixedTempoBpm == 0 || rate == 0 || block.sampleRate != rate || frames <= 0 ||
        cue.frame < 0 || cue.frame > exactCueFrameLimit-frames || cue.anchorTick < 0 ||
        cue.anchorTick >= exactCueTickLimit || cue.anchorSourceTick < 0 || cue.anchorSourceTick >= slot.loopEndTick ||
        slot.loopStartTick < 0 || slot.loopStartTick >= slot.loopEndTick ||
        !player.sourceEndAtLeast(slot.loopEndTick)) return {};
    const auto untilWrap = slot.loopEndTick-cue.anchorSourceTick;
    if (untilWrap > exactCueTickLimit-cue.anchorTick) return {};
    auto tick = cue.anchorTick+untilWrap;
    const auto lap = slot.loopEndTick-slot.loopStartTick;
    const auto [tickUnits,frameUnits] = cueTempoUnits(fixedTempoBpm,rate);
    if (tickUnits % 2 != 0 || lap % tickUnits == 0 || slot.loopStartTick % tickUnits != 0) return {};
    const auto halfTicks = tickUnits/2;
    if (tick % halfTicks != 0 || lap % halfTicks != 0 ||
        tick/halfTicks > 2*exactCueFrameLimit/frameUnits ||
        lap/halfTicks > 2*static_cast<std::int64_t>(frames)/frameUnits) return {};
    auto scaled = tick/halfTicks*frameUnits;
    const auto lapScaled = lap/halfTicks*frameUnits;
    const auto end = cue.frame+frames;
    if (lapScaled <= 1 || (scaled+1)/2 <= cue.frame) return {};

    // Half ties can shift the actual processor start by a frame. Retain both
    // real placements and the next reanchor. Check every lap in this small
    // callback horizon before those three boundaries can stand in for it.
    NativeCueWraps result{};
    std::array<double,2> phases{};
    std::array<std::int64_t,2> lengths{};
    for (std::size_t index = 0; index <= 2*kMaximumLaunchWarpCueWraps; ++index) {
        const auto frame = (scaled+1)/2;
        if (frame > exactCueFrameLimit || block.sampleAtTick(block.clock,tick) != frame) return {};
        if (frame >= end) {
            if (index <= kMaximumLaunchWarpCueWraps) return {};
            result.count = 3;
            result.demandFrames = static_cast<std::int32_t>(result.positions[2].frame-cue.frame+1);
            return result;
        }
        if (index == 2*kMaximumLaunchWarpCueWraps || lap > exactCueTickLimit-tick) return {};
        const auto next = (scaled+lapScaled+1)/2;
        const auto placed = player.launchAt(static_cast<double>(tick),static_cast<double>(slot.loopStartTick));
        const auto phase = player.sourcePhaseAt(placed,frame);
        if (!phase || placed.firstFrame != frame || placed.endFrame < std::min(next,end)) return {};
        const auto swap = index%phases.size();
        if (index < phases.size()) {
            phases[swap] = *phase;
            lengths[swap] = next-frame;
        } else if (*phase != phases[swap] || next-frame != lengths[swap]) return {};
        if (index < 3) result.positions[index] = {frame,tick,slot.loopStartTick};
        scaled += lapScaled;
        tick += lap;
    }
    return {};
}

NativeCueWraps nativeCueWrapsWithConstantLap(const LaunchBlock& block, const LaunchSlot& slot, LaunchWarpPosition cue,
                                 std::int32_t frames, const LaunchWarpSource& pages,
                                 std::uint32_t fixedTempoBpm, std::uint32_t rate,
                                 LaunchCueAdmission admission) noexcept {
    auto wraps = nativeCueWraps(block,slot,cue,frames);
    const bool direct = admission == LaunchCueAdmission::ReadyOnly || admission == LaunchCueAdmission::Scheduled;
    const bool fadedDirect = direct && slot.fade && slot.mode == LaunchMode::Trigger &&
        wraps.count == 1 && pages.player().isRePitch();
    if ((!direct && admission != LaunchCueAdmission::Linked) || wraps.bounded ||
        (wraps.count != wraps.positions.size() && !fadedDirect) || !pages.player().matchesUnrolledClock(fixedTempoBpm,rate))
        return wraps;
    const auto fractionalLinked = admission == LaunchCueAdmission::Linked && !slot.fade && pages.player().isRePitch();
    if (fractionalLinked) {
        if (const auto halves = halfSampleLinkedCue(block,slot,cue,frames,pages.player(),fixedTempoBpm,rate))
            return *halves;
    }
    const auto loop = constantCueLoop(block,slot,cue,frames,fixedTempoBpm,rate,fractionalLinked);
    if (loop && loop->integralSourceHead && wraps.positions.data()[0].frame-cue.frame == loop->firstWrap) {
        const auto& first = wraps.positions.data()[0];
        const auto second = first.frame+loop->lapFrames;
        if (fadedDirect) {
            // A direct Trigger has one gain ramp across the whole run.
            // Its ordinary wraps only reanchor the voice.
            const auto tick = first.anchorTick+(slot.loopEndTick-slot.loopStartTick);
            if (block.sampleAtTick(block.clock,tick) != second) return wraps;
            wraps.positions.data()[1] = {second,tick,slot.loopStartTick};
            if (admission == LaunchCueAdmission::Scheduled &&
                launchFadeFrames(rate) <= frames-(second-cue.frame)) {
                // A Stop from any phase of this lap can need the unrolled
                // continuation after Loop End while its fade completes.
                wraps.stopTailReadAhead = LaunchWarpPosition{second,first.anchorTick,first.anchorSourceTick};
            }
        } else if (loop->thirdSampleLap) {
            const auto& player = pages.player();
            const auto place = [&player](const LaunchWarpPosition& wrap) noexcept {
                return player.launchAt(static_cast<double>(wrap.anchorTick),static_cast<double>(wrap.anchorSourceTick));
            };
            const auto& next = wraps.positions.data()[1];
            const auto& third = wraps.positions.data()[2];
            const auto representative = place(first);
            const auto successor = place(next);
            if (!player.sourceEndAtLeast(slot.loopEndTick) || !representative || representative.endFrame < second ||
                !successor || successor.endFrame <= second) return wraps;
            const auto firstPhase = player.sourcePhaseAt(representative,first.frame);
            if (!firstPhase || player.sourcePhaseAt(successor,next.frame) != firstPhase ||
                player.sourcePhaseAt(place(third),third.frame) != firstPhase) return wraps;
            // All three rounded wraps use the same processor start. Widen
            // the demand to the longest lap and keep the actual next anchor.
            wraps.positions.data()[1].frame = second;
        } else if (wraps.positions.data()[1].frame != second) return wraps;
        // Bound demand at the representative lap plus a sample at the
        // reanchor. The inherited prefix keeps its actual exclusive end.
        wraps.count = 2;
        wraps.demandFrames = static_cast<std::int32_t>(loop->firstWrap + loop->lapFrames + 1);
        wraps.bounded = true;
    }
    return wraps;
}

NativeCueWraps nativeCueRepeat(const LaunchBlock& block, const LaunchSlot& slot, LaunchWarpPosition position,
                              std::int32_t frames, const LaunchSourceCue& cue, bool scheduled) noexcept {
    NativeCueWraps wraps{};
    wraps.bounded = false;
    constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    if (!cue.repeat || cue.repeat->tick <= position.anchorTick || frames <= 0 ||
        position.frame < 0 || position.frame > limit - frames) return wraps;
    const auto& restart = *cue.repeat;
    const auto end = position.frame + frames;
    const auto first = block.sampleAtTick(block.clock,restart.tick);
    if (first <= position.frame) return wraps;

    const auto looping = slot.loopEndTick > slot.loopStartTick;
    const auto sourceEnd = looping ? slot.loopEndTick : slot.endTick;
    if (restart.sourceTick < 0 || restart.sourceTick >= sourceEnd) return wraps;
    // A later reset leaves this callback playing the inherited placement,
    // including ordinary wraps. Its saved Start still uses native read-ahead.
    if (first >= end) return nativeCueWraps(block,slot,position,frames);
    const auto lapTicks = sourceEnd - restart.sourceTick;
    if (scheduled) {
        if (position.anchorTick < 0 || position.anchorSourceTick < 0 || position.anchorSourceTick >= sourceEnd)
            return wraps;
        const auto ticksUntilEnd = sourceEnd - position.anchorSourceTick;
        if (position.anchorTick > limit - ticksUntilEnd) return wraps;
        const auto inheritedEnd = block.sampleAtTick(block.clock,position.anchorTick + ticksUntilEnd);
        const auto second = restart.followingTick == limit ? limit : block.sampleAtTick(block.clock,restart.followingTick);
        if (!slot.fade && first <= inheritedEnd) {
            // Use a fresh saved-Start placement at every grid reset. A
            // run spanning an ordinary source wrap needs a different plan.
            wraps.positions[wraps.count++] = {first,restart.tick,restart.sourceTick};
            auto next = LaunchWarpPosition{second,restart.followingTick,restart.sourceTick};
            while (next.frame < end) {
                const auto& previous = wraps.positions[wraps.count-1];
                if (wraps.count == wraps.positions.size() || next.frame <= previous.frame ||
                    previous.anchorTick > limit - lapTicks || next.anchorTick == limit ||
                    next.frame > block.sampleAtTick(block.clock,previous.anchorTick + lapTicks))
                    return wraps;
                wraps.positions[wraps.count++] = next;
                const auto following = launch_quantize::nextGridTick(next.anchorTick+1,restart.grid,block.meters);
                if (!following || *following <= next.anchorTick) return wraps;
                next.anchorTick = *following;
                next.frame = block.sampleAtTick(block.clock,*following);
            }
            const auto lastReset = wraps.positions[wraps.count-1].anchorTick;
            wraps.bounded = lastReset <= limit - lapTicks &&
                block.sampleAtTick(block.clock,lastReset + lapTicks) >= end;
            return wraps;
        }
        if (second < end) return wraps;
        if (first > inheritedEnd) {
            // The frame at the retrigger belongs to saved Start. Project
            // only earlier ordinary wraps, with a single unfaded lap allowed.
            if (!looping || slot.fade) return wraps;
            const auto beforeRestart = static_cast<std::int32_t>(first - position.frame);
            const auto ordinary = nativeCueWraps(block,slot,position,beforeRestart);
            if (!ordinary.bounded || ordinary.count != 1) return wraps;
            wraps.positions[wraps.count++] = ordinary.positions[0];
        }
    }
    if (restart.tick > limit - lapTicks || block.sampleAtTick(block.clock,restart.tick + lapTicks) < end)
        return wraps;

    // The Launcher uses a new clock anchor for saved Start, even on an End tie.
    wraps.positions[wraps.count++] = {first,restart.tick,restart.sourceTick};
    wraps.bounded = true;
    return wraps;
}

NativeCueWraps nativeCueRepeatWithIntegralPeriod(const LaunchBlock& block, const LaunchSlot& slot,
    LaunchWarpPosition position, std::int32_t frames, const LaunchSourceCue& cue, bool scheduled,
    const LaunchWarpSource& pages, std::uint32_t fixedTempoBpm, std::uint32_t rate,
    bool allowCarriedFade = false) noexcept {
    auto wraps = nativeCueRepeat(block,slot,position,frames,cue,scheduled);
    const auto singleEnd = !scheduled && wraps.bounded && wraps.count == 1;
    const auto looping = slot.loopEndTick > slot.loopStartTick;
    // On the fixed clock, every integral saved Start gives Beats slices
    // and Texture grains the same local frames and raw read ranges.
    const auto scheduledFadedEnd = scheduled && !looping && slot.fade &&
        (pages.player().isRePitch() || pages.player().isBeats() || pages.player().isTexture());
    const auto fadedEndRepeat = scheduledFadedEnd || (slot.fade && !scheduled && (!singleEnd || allowCarriedFade));
    const auto ordinaryWrapCandidate = scheduled && looping && wraps.count == 0;
    const auto oneShotGapCandidate = scheduled && !looping && wraps.count == 0 && pages.player().isRePitch();
    const auto sourceEnd = looping ? slot.loopEndTick : slot.endTick;
    if ((wraps.bounded && !singleEnd) ||
        (scheduled && wraps.count != wraps.positions.size() && !ordinaryWrapCandidate && !scheduledFadedEnd && !oneShotGapCandidate) ||
        !cue.repeat || (slot.fade && !fadedEndRepeat) ||
        (looping && slot.loopStartTick < 0) || fixedTempoBpm == 0 || rate == 0 || block.sampleRate != rate ||
        frames <= 0 || position.frame < 0 || position.frame > exactCueFrameLimit-frames ||
        position.anchorTick < 0 || position.anchorSourceTick < 0 || position.anchorSourceTick >= sourceEnd ||
        !pages.player().matchesUnrolledClock(fixedTempoBpm,rate)) return wraps;

    const auto& restart = *cue.repeat;
    if (restart.tick <= position.anchorTick || restart.tick >= exactCueTickLimit ||
        restart.sourceTick != slot.startTick || restart.sourceTick < 0 || restart.sourceTick >= sourceEnd ||
        sourceEnd > exactCueTickLimit) return wraps;
    const auto untilFirst = restart.tick-position.anchorTick;
    const auto untilEnd = sourceEnd-position.anchorSourceTick;
    const auto oneShotGap = oneShotGapCandidate && (!slot.fade || untilFirst > untilEnd);
    if ((untilFirst > untilEnd) != (ordinaryWrapCandidate || oneShotGap)) return wraps;
    const auto savedSpan = sourceEnd-restart.sourceTick;
    auto step = savedSpan;
    if (scheduled) {
        // Subdivision grids are anchored at zero and survive meter changes.
        if (restart.grid < LaunchQuantization::Half || restart.grid > LaunchQuantization::ThirtySecond ||
            restart.followingTick <= restart.tick || restart.followingTick >= exactCueTickLimit ||
            (!oneShotGap && restart.followingTick-restart.tick > step) ||
            launch_quantize::nextGridTick(position.anchorTick+1,restart.grid,block.meters) != restart.tick ||
            launch_quantize::nextGridTick(restart.tick+1,restart.grid,block.meters) != restart.followingTick)
            return wraps;
        step = restart.followingTick-restart.tick;
    } else if (restart.grid != LaunchQuantization::None || untilFirst != untilEnd ||
               !pages.player().sourceEndAtLeast(sourceEnd)) {
        return wraps;
    }

    const auto [tickUnits,frameUnits] = cueTempoUnits(fixedTempoBpm,rate);
    if (oneShotGap && (savedSpan % tickUnits != 0 || (untilFirst-untilEnd) % tickUnits != 0 ||
                       savedSpan > exactCueTickLimit-restart.tick || !pages.player().sourceEndsAt(sourceEnd)))
        return wraps;
    const auto end = position.frame+frames;
    if (restart.tick % tickUnits != 0 || step % tickUnits != 0 || restart.sourceTick % tickUnits != 0 ||
        (looping && slot.loopStartTick % tickUnits != 0) ||
        restart.tick/tickUnits > (end-1)/frameUnits || restart.sourceTick/tickUnits > exactCueFrameLimit/frameUnits)
        return wraps;
    const auto first = restart.tick/tickUnits*frameUnits;
    if (singleEnd) {
        const auto exactCut = first > position.frame && wraps.positions.data()->frame == first;
        if (!slot.fade) {
            // The private reader can continue beyond the stored End. Lease only
            // the inherited samples before the exact unfaded saved-Start reset.
            wraps.endAtFirstWrap = exactCut;
            return wraps;
        }
        const auto fadeFrames = launchFadeFrames(rate);
        if (!exactCut || end-first >= fadeFrames || !pages.player().sourceEndsAt(sourceEnd) ||
            step > exactCueTickLimit-restart.tick || step/tickUnits > (exactCueFrameLimit-first)/frameUnits) return wraps;
        const auto savedEnd = first+step/tickUnits*frameUnits;
        if (savedEnd < end || savedEnd-first < fadeFrames ||
            block.sampleAtTick(block.clock,restart.tick+step) != savedEnd) return wraps;
        const auto inherited = pages.player().launchAt(static_cast<double>(position.anchorTick),
                                                       static_cast<double>(position.anchorSourceTick));
        const auto saved = pages.player().launchAt(static_cast<double>(restart.tick),static_cast<double>(restart.sourceTick));
        if (inherited && saved && inherited.endFrame == first && saved.endFrame == savedEnd)
            wraps.carryFadeAt = first;
        return wraps;
    }
    if (step/tickUnits > frames/frameUnits) return wraps;
    const auto period = step/tickUnits*frameUnits;
    if (first <= position.frame || period <= 0) return wraps;
    const auto resets = 1 + (end-1-first)/period;
    // The explicit planner handles just one grid reset after an ordinary wrap.
    const auto explicitLimit = scheduled && !ordinaryWrapCandidate
        ? static_cast<std::int64_t>(wraps.positions.size()) : 1;
    // An inherited one-shot gap needs separate windows even when its resets
    // fit the explicit planner's array.
    const auto repeatedFadedGaps = scheduledFadedEnd && oneShotGap && savedSpan < step;
    if (((!oneShotGap || slot.fade) && !repeatedFadedGaps && resets <= explicitLimit) ||
        resets > (exactCueTickLimit-restart.tick)/step) return wraps;
    const auto gridAtEnd = scheduled && savedSpan == step && (looping || oneShotGap || untilFirst == untilEnd);
    const auto fadesBeforeSavedEnd = scheduledFadedEnd && savedSpan > step &&
        (oneShotGap || (untilFirst < untilEnd && pages.player().isRePitch()));
    if (fadesBeforeSavedEnd && !oneShotGap &&
        (untilEnd % tickUnits != 0 || savedSpan % tickUnits != 0 ||
         untilEnd > exactCueTickLimit-position.anchorTick || savedSpan > exactCueTickLimit-restart.tick))
        return wraps;
    if (scheduledFadedEnd && !gridAtEnd && !repeatedFadedGaps && !fadesBeforeSavedEnd) return wraps;
    const auto firstGridAtEnd = scheduled && looping && untilEnd == untilFirst;
    const auto savedMinimumFrames = period + (gridAtEnd ? 0 : 1);
    if ((gridAtEnd || firstGridAtEnd) && !pages.player().sourceEndAtLeast(sourceEnd)) return wraps;
    std::array<LaunchWarpPosition,kMaximumLaunchWarpCueWraps-2> ordinaryWraps;
    std::size_t ordinaryCount = 0;
    auto demandStartTick = restart.tick;
    auto demandStartFrame = first;
    std::optional<LaunchWarpPosition> lastOrdinary;
    if (scheduled && looping) {
        // A held grid owns an exact End tie. Otherwise leave a full
        // sample between the grid and Loop End, including fractional
        // source ticks. Prove each earlier Loop Begin separately.
        const auto sampleTicks = (tickUnits+frameUnits-1)/frameUnits;
        const auto lastResetTick = restart.tick+(resets-1)*step;
        if ((!gridAtEnd && savedSpan-step < sampleTicks) ||
            untilEnd > exactCueTickLimit-position.anchorTick || savedSpan > exactCueTickLimit-lastResetTick)
            return wraps;
        if (ordinaryWrapCandidate) {
            const auto firstWrapTick = position.anchorTick+untilEnd;
            const auto untilGrid = restart.tick-firstWrapTick;
            const auto lapSpan = sourceEnd-slot.loopStartTick;
            // A grid tied to an ordinary Loop End owns that sample.
            // Count only earlier wraps so its last ordinary lap remains
            // intact when the two authored ticks are identical.
            const auto laps = (untilGrid-1)/lapSpan;
            const auto sinceWrap = untilGrid-laps*lapSpan;
            const auto nextWrap = lapSpan-sinceWrap;
            if (sinceWrap < sampleTicks || (nextWrap != 0 && nextWrap < sampleTicks) ||
                nextWrap > exactCueTickLimit-restart.tick ||
                (nextWrap == 0 && !pages.player().sourceEndAtLeast(sourceEnd))) return wraps;
            const auto compress = laps >= static_cast<std::int64_t>(ordinaryWraps.size());
            const auto explicitLaps = compress ? 0 : laps;
            for (std::int64_t index = 0; index <= explicitLaps; ++index) {
                const auto wrapTick = firstWrapTick+index*lapSpan;
                if (wrapTick % tickUnits != 0) return wraps;
                const auto wrapFrame = wrapTick/tickUnits*frameUnits;
                if (wrapFrame <= position.frame || block.sampleAtTick(block.clock,wrapTick) != wrapFrame) return wraps;
                ordinaryWraps.data()[ordinaryCount++] = {wrapFrame,wrapTick,slot.loopStartTick};
            }
            if (compress) {
                // On the fixed reader clock each ordinary lap reuses the same
                // source interval. Put the saved-Start demand after one full
                // lap. Only the reader demand uses this earlier placement.
                // An exact authored End is enough. Check source ticks before
                // frame rounding so a shorter reader cannot cover this lap.
                if (lapSpan % tickUnits != 0 || slot.loopStartTick/tickUnits > exactCueFrameLimit/frameUnits ||
                    !pages.player().sourceEndAtLeast(sourceEnd)) return wraps;
                demandStartTick = firstWrapTick+lapSpan;
                demandStartFrame = demandStartTick/tickUnits*frameUnits;
                const auto lastWrapTick = firstWrapTick+laps*lapSpan;
                const auto lastWrapFrame = lastWrapTick/tickUnits*frameUnits;
                if (block.sampleAtTick(block.clock,demandStartTick) != demandStartFrame ||
                    block.sampleAtTick(block.clock,demandStartTick+step) != demandStartFrame+period ||
                    block.sampleAtTick(block.clock,lastWrapTick) != lastWrapFrame) return wraps;
                lastOrdinary = LaunchWarpPosition{lastWrapFrame,lastWrapTick,slot.loopStartTick};
            }
        } else if (!firstGridAtEnd && untilEnd-untilFirst < sampleTicks) {
            return wraps;
        }
    }
    const auto next = first+resets*period;
    if (next > exactCueFrameLimit || block.sampleAtTick(block.clock,restart.tick) != first ||
        block.sampleAtTick(block.clock,restart.tick+step) != first+period ||
        block.sampleAtTick(block.clock,restart.tick+resets*step) != next) return wraps;

    std::int32_t savedFadeDemand = 0;
    if (scheduled || fadedEndRepeat) {
        const auto inherited = pages.player().launchAt(static_cast<double>(position.anchorTick),
                                                       static_cast<double>(position.anchorSourceTick));
        const auto saved = pages.player().launchAt(static_cast<double>(restart.tick),static_cast<double>(restart.sourceTick));
        if (!inherited || !saved) return wraps;
        const auto inheritedEnd = ordinaryCount == 0 ? first : ordinaryWraps.data()[0].frame;
        if (oneShotGap) {
            const auto gapUnits = (untilFirst-untilEnd)/tickUnits;
            if (gapUnits > (first-position.frame-1)/frameUnits ||
                savedSpan/tickUnits > (exactCueFrameLimit-first)/frameUnits) return wraps;
            const auto oldEnd = first-gapUnits*frameUnits;
            const auto savedEnd = first+savedSpan/tickUnits*frameUnits;
            // The inherited crop bounds the first body. The saved crop
            // bounds a later body when its natural End precedes or meets the grid.
            if (inherited.endFrame != oldEnd || saved.endFrame != savedEnd ||
                block.sampleAtTick(block.clock,position.anchorTick+untilEnd) != oldEnd ||
                block.sampleAtTick(block.clock,restart.tick+savedSpan) != savedEnd) return wraps;
        }
        if (fadedEndRepeat) {
            // At an exact natural End the tail repeats End-1. Both endpoint
            // samples are already in the admitted ranges.
            const auto fadeFrames = launchFadeFrames(rate);
            const auto lastReset = next-period;
            const auto lastFade = repeatedFadedGaps ? lastReset+(saved.endFrame-first) : lastReset;
            const auto spills = end-lastFade < fadeFrames;
            // The exact old Beats or Texture End clamps its remaining
            // Fade to one rendered stereo sample.
            const auto heldFrames = fadeFrames-(end-lastFade);
            const auto exactNativeEndpointSpill = !spills || !scheduled ||
                (!pages.player().isBeats() && !pages.player().isTexture()) ||
                (gridAtEnd && !oneShotGap && !looping &&
                heldFrames > 0 && heldFrames < fadeFrames &&
                position.anchorSourceTick == restart.sourceTick &&
                position.anchorTick % tickUnits == 0 &&
                position.anchorTick/tickUnits <= exactCueFrameLimit/frameUnits &&
                position.frame == position.anchorTick/tickUnits*frameUnits &&
                inherited.firstFrame == position.frame && saved.firstFrame == first);
            const auto fitsInheritedFade = oneShotGap ? first-inherited.endFrame > fadeFrames :
                fadesBeforeSavedEnd ? inherited.endFrame == first+fadeFrames : inherited.endFrame == first;
            const auto fitsSavedFade = repeatedFadedGaps ? first+period-saved.endFrame > fadeFrames :
                fadesBeforeSavedEnd ? saved.endFrame >= first+period+fadeFrames : saved.endFrame == first+period;
            if (!pages.player().sourceEndsAt(sourceEnd) || !fitsInheritedFade || !fitsSavedFade ||
                period < fadeFrames || !exactNativeEndpointSpill ||
                (spills && (!allowCarriedFade || oneShotGap || fadesBeforeSavedEnd))) return wraps;
            if (fadesBeforeSavedEnd) {
                // Both regions are cropped. Inherited PCM can extend through
                // the first Fade, and later resets reuse one saved placement.
                if (!oneShotGap &&
                    (block.sampleAtTick(block.clock,position.anchorTick+untilEnd) != inherited.endFrame ||
                     block.sampleAtTick(block.clock,restart.tick+savedSpan) != saved.endFrame)) return wraps;
                const auto fadeEnd = first+period+fadeFrames;
                if (fadeEnd > end) return wraps;
                savedFadeDemand = static_cast<std::int32_t>(fadeEnd-position.frame);
            }
            if (spills) wraps.carryFadeAt = lastReset;
        } else if (!oneShotGap && (inherited.endFrame < inheritedEnd ||
                                  saved.endFrame < first+savedMinimumFrames)) {
            // A non-tied grid still needs one sample beyond the saved span.
            return wraps;
        }
    }
    if (scheduled) {
        for (std::size_t index = 0; index < ordinaryCount; ++index) {
            const auto& wrap = ordinaryWraps.data()[index];
            const auto head = pages.player().launchAt(static_cast<double>(wrap.anchorTick),
                                                      static_cast<double>(wrap.anchorSourceTick));
            const auto headEnd = index+1 == ordinaryCount ? demandStartFrame : ordinaryWraps.data()[index+1].frame;
            if (!head || head.endFrame < headEnd) return wraps;
        }
        if (lastOrdinary) {
            const auto representative = pages.player().launchAt(static_cast<double>(demandStartTick),
                                                                static_cast<double>(restart.sourceTick));
            const auto partial = pages.player().launchAt(static_cast<double>(lastOrdinary->anchorTick),
                                                         static_cast<double>(lastOrdinary->anchorSourceTick));
            if (!representative || representative.endFrame < demandStartFrame+savedMinimumFrames ||
                !partial || partial.endFrame < first)
                return wraps;
        }
    }
    // A held End reset owns the End sample, including a saved Loop End.
    // Each saved-Start interval ends at that same relative sample.
    std::copy_n(ordinaryWraps.data(),ordinaryCount,wraps.positions.data());
    wraps.count = ordinaryCount;
    wraps.positions.data()[wraps.count++] = {demandStartFrame,demandStartTick,restart.sourceTick};
    if (savedFadeDemand > 0) {
        wraps.demandFrames = savedFadeDemand;
    } else if (oneShotGap && resets == 1) {
        // Each read stops at its physical crop or the callback's exclusive
        // End, whichever comes first.
        wraps.demandFrames = frames;
    } else {
        wraps.positions.data()[wraps.count++] = {demandStartFrame+period,demandStartTick+step,restart.sourceTick};
        wraps.demandFrames = static_cast<std::int32_t>(demandStartFrame+period+1-position.frame);
    }
    wraps.bounded = true;
    return wraps;
}

bool needsWorkerCueLease(const LaunchAudioClip& clip) noexcept {
    return clip.latencySamples() > 0 && !clip.allWorkerPhasesPrimed();
}

bool needsRetainedPages(const LaunchSlot& slot, std::uint32_t rate) noexcept {
    return slot.physicalLoopEndFrame > 0 || slot.physicalFrames > 3 * ClipPlayback::readAheadFrames(rate);
}

bool pinnedOneShot(const LaunchSlot& slot) noexcept {
    return slot.physicalStartFrame >= 0 && slot.physicalFrames > 0 &&
        !slot.physicalLoopBeginFrame && !slot.physicalLoopEndFrame &&
        !slot.loopStartTick && !slot.loopEndTick;
}

bool pinnedPhysicalLoop(const LaunchSlot& slot) noexcept {
    return slot.physicalStartFrame >= 0 && slot.physicalFrames > 0 && slot.physicalLoopBeginFrame >= 0 &&
        slot.physicalLoopEndFrame > std::max(slot.physicalStartFrame,slot.physicalLoopBeginFrame) &&
        slot.physicalLoopEndFrame - slot.physicalStartFrame <= slot.physicalFrames;
}

bool samePinnedExtent(const LaunchSlot& before,const LaunchSlot& after) noexcept {
    return before.physicalStartFrame == after.physicalStartFrame &&
        before.physicalFrames == after.physicalFrames &&
        before.physicalLoopBeginFrame == after.physicalLoopBeginFrame &&
        before.physicalLoopEndFrame == after.physicalLoopEndFrame;
}

bool samePinnedEndOrigin(const LaunchSlot& before,const LaunchSlot& after) noexcept {
    const bool compatibleLoop = pinnedPhysicalLoop(before) && pinnedPhysicalLoop(after) &&
        before.physicalLoopBeginFrame == after.physicalLoopBeginFrame &&
        before.physicalLoopEndFrame == after.physicalLoopEndFrame;
    return (compatibleLoop || (pinnedOneShot(before) && pinnedOneShot(after))) && before.track == after.track &&
        before.clip == after.clip && before.scene == after.scene &&
        before.physicalStartFrame == after.physicalStartFrame && before.physicalFrames != after.physicalFrames &&
        !before.fade && !after.fade && !before.legato && !after.legato &&
        before.mode == LaunchMode::Trigger && after.mode == LaunchMode::Trigger;
}

std::int64_t pinnedStartAdvance(const LaunchSlot& before,const LaunchSlot& after) noexcept {
    if (!pinnedOneShot(before) || !pinnedOneShot(after) || before.track != after.track ||
        before.clip != after.clip || before.scene != after.scene || before.fade || after.fade ||
        before.legato || after.legato || before.mode != LaunchMode::Trigger || after.mode != LaunchMode::Trigger ||
        before.quantization != after.quantization || before.velocityAmount != after.velocityAmount ||
        after.physicalStartFrame <= before.physicalStartFrame) return 0;
    const auto advance = after.physicalStartFrame - before.physicalStartFrame;
    return before.physicalFrames - advance == after.physicalFrames ? advance : 0;
}

bool samePinnedShape(const LaunchSlot& a, const LaunchSlot& b) noexcept {
    return a.track == b.track && a.scene == b.scene && a.clip == b.clip &&
        a.physicalStartFrame == b.physicalStartFrame && a.physicalFrames == b.physicalFrames &&
        a.physicalLoopBeginFrame == b.physicalLoopBeginFrame && a.physicalLoopEndFrame == b.physicalLoopEndFrame &&
        a.fade == b.fade && a.mode == b.mode &&
        (a.physicalFrames > 0 || (a.startTick == b.startTick && a.endTick == b.endTick));
}

const LaunchTempoBank* tempoBankAt(const std::vector<LaunchTempoBank>& banks, std::int64_t sample) noexcept {
    if (banks.empty()) return nullptr;
    // Keep driver searches on raw pointers with MSVC iterator debugging enabled.
    const auto* first = banks.data();
    const auto* next = std::ranges::upper_bound(first,first+banks.size(),sample,{},&LaunchTempoBank::startSample);
    return next == first ? first : next - 1;
}

} // namespace

LaunchAudioClip LaunchAudioClip::fromSamples(std::int64_t clip, std::uint32_t rate, std::uint16_t channels,
                                             std::vector<float> pcm, bool directPcm) {
    if (clip <= 0 || rate == 0 || channels == 0 || pcm.empty() || pcm.size() % channels != 0)
        throw std::invalid_argument("invalid prepared Session clip audio");
    LaunchAudioClip result{clip, 0, rate, channels, std::move(pcm)};
    result.directPcm_ = directPcm;
    return result;
}

LaunchAudioProject::LaunchAudioProject(std::uint64_t incarnation, double bpm, std::vector<std::int64_t> tracks,
                                       std::vector<LaunchSlot> slots, std::vector<std::int64_t> scenes,
                                       std::vector<LaunchAudioClip> clips, LaunchQuantization global,
                                       std::shared_ptr<const LaunchFollowPlayer> follow, std::uint64_t followSeed,
                                       std::vector<std::int64_t> midiTracks, bool stored,
                                       std::vector<LaunchSceneClock> sceneClocks)
    : incarnation_(incarnation), pcmRevision_(nextPcmRevision.fetch_add(1, std::memory_order_relaxed)),
      bpm_(bpm), tracks_(std::move(tracks)), scenes_(std::move(scenes)),
      slots_(std::move(slots)), clips_(std::move(clips)), global_(global), follow_(std::move(follow)),
      followSeed_(followSeed), midiTracks_(std::move(midiTracks)), stored_(stored), sceneClocks_(std::move(sceneClocks)) {
    if (incarnation_ == 0 || !std::isfinite(bpm_) || bpm_ < 20.0 || bpm_ > 999.0 ||
        !isLaunchQuantizationCode(static_cast<std::int64_t>(global_)) ||
        !positiveAscending(tracks_) || !positiveAscending(scenes_) || !positiveAscending(midiTracks_) ||
        !std::includes(tracks_.begin(), tracks_.end(), midiTracks_.begin(), midiTracks_.end()))
        throw std::invalid_argument("invalid Session audio project clock, tracks or scenes");

    std::ranges::sort(sceneClocks_, {}, &LaunchSceneClock::scene);
    std::int64_t priorScene = 0;
    for (const auto& item : sceneClocks_) {
        if (item.scene <= priorScene || !std::ranges::binary_search(scenes_, item.scene) ||
            (!item.bpm && !item.signature))
            throw std::invalid_argument("invalid Session scene clock");
        priorScene = item.scene;
    }

    const auto lessClip = [](const LaunchAudioClip& a, const LaunchAudioClip& b) {
        return a.clip() < b.clip();
    };
    std::sort(clips_.begin(), clips_.end(), lessClip);
    if (!stored_ && std::ranges::any_of(clips_, [](const LaunchAudioClip& clip) { return clip.usesPages(); }))
        throw std::invalid_argument("a shared injected project cannot own Session page playback state");
    if (std::adjacent_find(clips_.begin(), clips_.end(), [](const auto& a, const auto& b) {
            return a.clip() == b.clip();
        }) != clips_.end())
        throw std::invalid_argument("duplicate Session clip PCM");

    auto previous = std::pair<std::int64_t, std::int64_t>{0, 0};
    std::unordered_set<std::int64_t> occupied;
    for (auto& slot : slots_) {
        const auto key = std::pair{slot.track, slot.scene};
        const bool invalidPlayback = slot.startTick < 0 || slot.endTick <= slot.startTick ||
            slot.loopStartTick < 0 || slot.loopEndTick < slot.loopStartTick ||
            slot.mode > LaunchMode::Repeat || !std::isfinite(slot.velocityAmount) ||
            slot.velocityAmount < 0.0f || slot.velocityAmount > 1.0f ||
            (slot.quantization && !isLaunchQuantizationCode(static_cast<std::int64_t>(*slot.quantization)));
        if (key <= previous || !std::binary_search(tracks_.begin(), tracks_.end(), slot.track) ||
            !std::binary_search(scenes_.begin(), scenes_.end(), slot.scene) || slot.clip < 0 ||
            (slot.clip > 0 && (invalidPlayback || (!stored_ && !isMidiTrack(slot.track) && !clip(slot.clip)) ||
                              !occupied.insert(slot.clip).second)))
            throw std::invalid_argument("invalid Session audio slot or missing prepared PCM");
        if (const auto* pcm = clip(slot.clip); pcm && pcm->pageReader()) {
            const auto physical = slot.physicalStartFrame >= 0;
            const auto first = physical ?
                (slot.physicalLoopEndFrame > 0 ? std::min(slot.physicalStartFrame,slot.physicalLoopBeginFrame)
                                               : slot.physicalStartFrame) : pcm->frameForTick(slot.startTick,bpm_);
            const auto last = physical ? slot.physicalStartFrame + slot.physicalFrames : pcm->frameForTick(slot.endTick,bpm_);
            // The checked raw window is retained only for this saved Follow.
            slot.liveRegionSupported = !pcm->pageReader()->retainedRawFollowWindow(slot.clip) &&
                pcm->pageReader()->retainsRange(slot.clip,first,last);
        }
        previous = key;
    }
}

const LaunchSceneClock* LaunchAudioProject::sceneClock(std::int64_t scene) const noexcept {
    if (sceneClocks_.empty()) return nullptr;
    const auto* start = sceneClocks_.data();
    const auto* finish = start + sceneClocks_.size();
    const auto* match = std::lower_bound(start, finish, scene,
        [](const LaunchSceneClock& item, std::int64_t id) { return item.scene < id; });
    return match != finish && match->scene == scene ? match : nullptr;
}

bool LaunchAudioProject::isMidiTrack(std::int64_t track) const noexcept {
    if (midiTracks_.empty()) return false;
    const auto* begin = midiTracks_.data();
    return std::binary_search(begin, begin + midiTracks_.size(), track);
}

bool LaunchAudioProject::supportsRate(double rate) const noexcept {
    if (!std::isfinite(rate) || rate <= 0 || rate != std::round(rate))
        return false;
    return std::all_of(clips_.begin(), clips_.end(), [rate](const LaunchAudioClip& pcm) {
        return pcm.rate() == rate;
    });
}

std::uint64_t LaunchAudioProject::residentBytes() const noexcept {
    std::uint64_t bytes = 0;
    for (const auto& clip : clips_) bytes += clip.bytes();
    return bytes;
}

bool LaunchAudioProject::hasPagedAudio() const noexcept {
    return std::ranges::any_of(clips_, &LaunchAudioClip::usesPages);
}

const LaunchAudioClip* LaunchAudioProject::clip(std::int64_t id) const noexcept {
    if (id <= 0 || clips_.empty())
        return nullptr;
    const auto* end = clips_.data() + clips_.size();
    const auto* pcm = std::lower_bound(clips_.data(), end, id,
        [](const LaunchAudioClip& candidate, std::int64_t target) { return candidate.clip() < target; });
    return pcm != end && pcm->clip() == id ? pcm : nullptr;
}

bool LaunchAudioDriver::postSource(const LaunchClipSourceEdit& edit, std::uint64_t baseline,
                                   std::unique_ptr<LaunchAudioClip>& replacement) noexcept {
    const auto token = sourceLease_.idleToken();
    if (!token) return false;
    sourceEdit_ = {edit,baseline,std::move(replacement)};
    if (sourceLease_.publish(*token)) return true;
    replacement = std::move(sourceEdit_.clip);
    return false;
}

void LaunchAudioDriver::collectSourceEdit() noexcept {
    if (!audio::onAudioThread && !sourceEditReserved()) sourceEdit_.clip.reset();
}

bool LaunchAudioDriver::hasSourceEdit() const noexcept {
    return sourcePhase_ == SourceEditPhase::Pending || sourcePhase_ == SourceEditPhase::Applied;
}

void LaunchAudioDriver::releaseSourceEdit() noexcept {
    sourcePhase_ = SourceEditPhase::Idle;
    sourceBoundary_.reset();
    // Source ranges from the preceding callback are no longer in use.
    // Only the owner may reclaim the prepared buffer after this release.
    sourceLease_.release();
}

void LaunchAudioDriver::suspendSourceEdits() noexcept {
    sourcePhase_ = SourceEditPhase::Idle;
    sourceBoundary_.reset();
    sourceLease_.suspend();
}

void LaunchAudioDriver::beginSourceCallback() noexcept {
    sourceLease_.resume();
    if (sourcePhase_ == SourceEditPhase::Retiring) releaseSourceEdit();
    if (sourcePhase_ == SourceEditPhase::Idle && sourceEditReserved()) sourcePhase_ = SourceEditPhase::Pending;
}

void LaunchAudioDriver::beginSourceSlice(const LaunchBlock& block, const LaunchAudioProject& media,
                                         std::span<const std::int64_t> tracks) noexcept {
    if (!hasSourceEdit()) return;
    const auto& edit = sourceEdit_.address;
    if (edit.incarnation != block.incarnation || !std::binary_search(tracks.begin(),tracks.end(),edit.track) ||
        !launcher_.matchesRunningClip(edit.track,edit.clip,edit.run) ||
        media.pcmRevision() > sourceEdit_.baseline ||
        (sourcePhase_ == SourceEditPhase::Applied && media.pcmRevision() != sourceEdit_.baseline)) {
        sourcePhase_ = SourceEditPhase::Retiring;
        return;
    }
    // An older graph already pinned by the driver cannot consume a request
    // made against the owner's newer PCM bank. Resolve only when it appears.
    if (sourcePhase_ == SourceEditPhase::Pending && sourceBoundary_ && block.sample != nextTimelineSample_) {
        if (block.arrangementWrap && edit.rate != ClipUpdateRate::None && block.tickAtSample) {
            const auto previous = std::max<std::int64_t>(0,block.tickAtSample(block.clock,nextTimelineSample_));
            const auto now = std::max<std::int64_t>(0,block.tickAtSample(block.clock,block.sample));
            const auto remaining = std::max<std::int64_t>(0,sourceBoundary_->tick - previous);
            sourceBoundary_->tick = now + std::min(remaining,std::numeric_limits<std::int64_t>::max() - now);
        } else sourceBoundary_.reset();
    }
}

void LaunchAudioDriver::trackSourceStatus(const LaunchTrackStatus& status) noexcept {
    if (!hasSourceEdit()) return;
    const auto& edit = sourceEdit_.address;
    if (status.track == edit.track && (status.run != edit.run || status.clip != edit.clip))
        sourcePhase_ = SourceEditPhase::Retiring;
}

LaunchAudioDriver::SourceRange LaunchAudioDriver::sourceRange(const LaunchBlock& block,
    const LaunchSection& section, std::uint64_t baseline) noexcept {
    if (!hasSourceEdit() || sourceEdit_.baseline != baseline)
        return {section.frames};
    const auto& edit = sourceEdit_.address;
    if (section.track != edit.track || section.clip != edit.clip || section.run != edit.run)
        return {section.frames};
    if (sourcePhase_ == SourceEditPhase::Applied) return {0,sourceEdit_.clip.get()};
    if (!sourceBoundary_) sourceBoundary_ = nextClipUpdateBoundary(block,block.sample,edit.rate,true);
    if (!sourceBoundary_) return {section.frames};
    const auto due = edit.rate == ClipUpdateRate::None ? sourceBoundary_->sample
        : block.sampleAtTick(block.clock,sourceBoundary_->tick);
    const auto first = block.sample + section.offset;
    if (due < 0 || due >= first + section.frames) return {section.frames};
    sourcePhase_ = SourceEditPhase::Applied;
    return {static_cast<std::int32_t>(std::max<std::int64_t>(0,due-first)),sourceEdit_.clip.get()};
}

bool LaunchAudioRuntime::postGainEdit(LaunchAudioDriver& driver, const LaunchClipGainEdit& edit) const noexcept {
    return edit.incarnation == project_->incarnation() && hasTrack(edit.track) && project_->clip(edit.clip) &&
        driver.gains_.post(edit, gainRevision());
}

bool LaunchAudioRuntime::postRegionEdit(LaunchAudioDriver& driver, const LaunchClipRegionEdit& edit,
                                       std::int64_t sample) const noexcept {
    if (edit.incarnation != project_->incarnation() || !hasTrack(edit.track)) return false;
    const auto& prepared = *mediaAt(sample);
    const auto* pcm = prepared.clip(edit.clip);
    const auto slots = prepared.view().slots;
    const auto slot = std::ranges::find_if(slots,[&](const LaunchSlot& candidate) {
        return candidate.track == edit.track && candidate.clip == edit.clip;
    });
    if (pcm) {
        const auto last = std::max(edit.region.end, edit.region.loop ? edit.region.loop->end : std::int64_t{0});
        const auto lastFrame = pcm->frameForTick(last, prepared.bpm());
        if (pcm->usesPages() && !pcm->pageReader()) return false;
        const bool physical = slot != slots.end() && slot->physicalStartFrame >= 0;
        const auto aperture = pcm->legacyAperture();
        if (aperture && !aperture->followProjectEnd &&
            (lastFrame < 0 || lastFrame > aperture->preparedEndFrame)) return false;
        if (!physical && (lastFrame < 0 || static_cast<std::uint64_t>(lastFrame) > pcm->frames())) return false;
        if (const auto* pages = pcm->pageReader()) {
            if (slot == slots.end() || !slot->liveRegionSupported || edit.region.start < slot->startTick ||
                last > slot->endTick || (!physical && !pages->retainsRange(edit.clip,
                    pcm->frameForTick(edit.region.start,prepared.bpm()),lastFrame))) return false;
        }
    } else if (!prepared.isMidiTrack(edit.track)) return false;
    return driver.launcher_.postRegionEdit(edit,slot != slots.end() ? &*slot : nullptr);
}

bool LaunchAudioRuntime::postSourceEdit(LaunchAudioDriver& driver, const LaunchClipSourceEdit& edit,
                                        std::unique_ptr<LaunchAudioClip>& replacement) const noexcept {
    if (audio::onAudioThread || !replacement || !tempoBanks_.empty() || edit.incarnation != project_->incarnation() ||
        edit.run == 0 || edit.rate > ClipUpdateRate::Bar || !hasTrack(edit.track) || project_->isMidiTrack(edit.track))
        return false;
    const auto* original = project_->clip(edit.clip);
    if (!original || !original->sameResidentSourceShape(*replacement)) return false;
    const auto slots = project_->view().slots;
    const auto slot = std::ranges::find_if(slots,[&](const LaunchSlot& value) {
        return value.track == edit.track && value.clip == edit.clip;
    });
    if (slot == slots.end() || slot->fade) return false;
    const auto resident = project_->residentBytes();
    if (resident > kSessionResidentPcmBudget || replacement->bytes() > kSessionResidentPcmBudget - resident) return false;
    return driver.postSource(edit,project_->pcmRevision(),replacement);
}

LaunchAudioRuntime::LaunchAudioRuntime(std::shared_ptr<const LaunchAudioProject> project,
                                       std::vector<std::int64_t> tracks, std::int32_t maxFrames,
                                       std::shared_ptr<const LaunchAudioProject> beforeClock,
                                       std::int64_t clockSample, std::uint64_t compatibleGainRevision,
                                       LaunchAudioDriver* owner, bool timedRawScene)
    : LaunchAudioRuntime(project, std::move(tracks), maxFrames,
        beforeClock ? std::vector<LaunchTempoBank>{{0, std::move(beforeClock)}, {clockSample, project}}
                    : std::vector<LaunchTempoBank>{}, compatibleGainRevision, owner, timedRawScene) {}

LaunchAudioRuntime::LaunchAudioRuntime(std::shared_ptr<const LaunchAudioProject> project,
                                       std::vector<std::int64_t> tracks, std::int32_t maxFrames,
                                       std::vector<LaunchTempoBank> banks, std::uint64_t compatibleGainRevision,
                                       LaunchAudioDriver* owner, bool timedRawScene)
    : project_(std::move(project)), tempoBanks_(std::move(banks)),
      tracks_(std::move(tracks)), ranges_(tracks_.size()), maxFrames_(maxFrames),
      compatibleGainRevision_(compatibleGainRevision), timedRawPlan_(timedRawScene ? tracks_.size() : 0) {
    if (!project_ || maxFrames <= 0)
        throw std::invalid_argument("invalid Session launch audio runtime format");
    if (!tempoBanks_.empty() && (tempoBanks_.size() < 2 || tempoBanks_.front().startSample != 0 ||
        tempoBanks_.back().media != project_))
        throw std::invalid_argument("invalid Session clock media handover");
    std::int64_t previous = -1;
    for (const auto& bank : tempoBanks_) {
        if (bank.startSample <= previous || !bank.media || bank.media->incarnation() != project_->incarnation())
            throw std::invalid_argument("invalid Session clock media handover");
        bankRevisions_.push_back(bank.media.get());
        previous = bank.startSample;
    }
    if (!tempoBanks_.empty()) {
        beforeClock_ = tempoBanks_[tempoBanks_.size()-2].media.get();
        clockSample_ = tempoBanks_.back().startSample;
    }
    std::ranges::sort(bankRevisions_, {}, &LaunchAudioProject::pcmRevision);
    bankRevisions_.erase(std::unique(bankRevisions_.begin(),bankRevisions_.end()),bankRevisions_.end());
    const auto known = project_->view().tracks;
    if (!positiveAscending(tracks_) || !std::includes(known.begin(), known.end(), tracks_.begin(), tracks_.end()))
        throw std::invalid_argument("Session audio runtime needs known tracks in ascending order");
    if (tracks_.size() == 2 && project_->stored() && !beforeClock_) {
        for (const auto& slot : project_->view().slots) {
            if (slot.clip == 0 || (slot.track != tracks_.front() && slot.track != tracks_.back())) continue;
            if (slot.fade) savedFadeTracks_[slot.track == tracks_.front() ? 0u : 1u] = true;
            if (const auto* clip = project_->clip(slot.clip); clip && clip->latencySamples() != 0)
                twoTrackZeroSourceDelay_ = false;
        }
    }
    if (owner && project_->stored()) {
        owner->collectPinnedSourceOwners();
        const auto gather = [&](const LaunchAudioProject& bank) {
            auto& into = pinnedBanks_.emplace_back(PinnedBank{&bank, {}}).candidates;
            for (const auto& slot : bank.view().slots) {
                if (slot.clip == 0) continue;
                const auto* pcm = bank.clip(slot.clip);
                const bool legacyPaged = pcm && pcm->pageReader() && pcm->legacyRaw();
                const auto* native = pcm ? pcm->warpPageReader() : nullptr;
                const bool nativeTarget = beforeClock_ && native && slot.legato && !slot.fade &&
                    slot.mode == LaunchMode::Trigger && slot.loopEndTick <= slot.loopStartTick &&
                    native->player().linearRePitchExtent(slot.endTick).has_value();
                if (slot.physicalFrames <= 0 && !legacyPaged && !nativeTarget) continue;
                into.push_back({slot, pcm && (nativeTarget || legacyPaged || needsRetainedPages(slot,pcm->rate()))
                    ? owner->ownerFor(*pcm) : nullptr});
            }
        };
        gather(*project_);
        for (const auto* bank : bankRevisions_)
            if (bank != project_.get()) gather(*bank);
    }
    // A one-frame loop can produce one range per frame per track. Reserve
    // that bound so a callback never drops or allocates a range.
    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        auto& track = ranges_[index];
        if (project_->isMidiTrack(tracks_[index])) track.midi.resize(static_cast<std::size_t>(maxFrames));
        track.items.resize(static_cast<std::size_t>(maxFrames));
        track.tails.resize(static_cast<std::size_t>(maxFrames) + 2);
    }
}

const std::shared_ptr<const LaunchAudioProject>& LaunchAudioRuntime::mediaAt(std::int64_t sample) const noexcept {
    const auto* bank = tempoBankAt(tempoBanks_,sample);
    return bank ? bank->media : project_;
}

std::shared_ptr<const LaunchAudioProject> LaunchAudioRuntime::bankAtTempo(double bpm) const noexcept {
    if (project_->bpm() == bpm) return project_;
    const auto bank = std::ranges::find_if(tempoBanks_, [&](const auto& entry) { return entry.media->bpm() == bpm; });
    return bank != tempoBanks_.end() ? bank->media : nullptr;
}

const LaunchAudioProject* LaunchAudioRuntime::mediaByRevision(std::uint64_t revision) const noexcept {
    if (project_->pcmRevision() == revision) return project_.get();
    if (bankRevisions_.empty()) return nullptr;
    const auto* first = bankRevisions_.data();
    const auto* end = first + bankRevisions_.size();
    const auto* bank = std::ranges::lower_bound(first,end,revision,{},&LaunchAudioProject::pcmRevision);
    return bank != end && (*bank)->pcmRevision() == revision ? *bank : nullptr;
}

const LaunchAudioRuntime::Candidate* LaunchAudioRuntime::pinnedCandidate(std::int64_t sample, std::int64_t track,
                                                                        std::int64_t clip) const noexcept {
    return pinnedCandidate(*mediaAt(sample),track,clip);
}

const LaunchAudioRuntime::Candidate* LaunchAudioRuntime::pinnedCandidate(const LaunchAudioProject& media,
                                                                        std::int64_t track, std::int64_t clip) const noexcept {
    if (pinnedBanks_.empty() || !hasTrack(track)) return nullptr;
    const auto* start = pinnedBanks_.data();
    const auto* stop = start + pinnedBanks_.size();
    const auto* bank = std::find_if(start,stop,[&](const PinnedBank& entry) { return entry.media == &media; });
    if (bank == stop || bank->candidates.empty()) return nullptr;
    const auto* first = bank->candidates.data();
    const auto* end = first + bank->candidates.size();
    auto* item = std::lower_bound(first,end,track,[](const Candidate& candidate,std::int64_t id) {
        return candidate.slot.track < id;
    });
    for (; item != end && item->slot.track == track; ++item)
        if (item->slot.clip == clip) return item;
    return nullptr;
}

void LaunchAudioDriver::collectPinnedSourceOwners() noexcept {
    // Owner is the only thread that acquires/drops a catalog reference. A
    // driver needs a live catalog to acquire its first lease. Existing runs
    // and tails keep their raw leases through graph reclamation and rendering.
    std::erase_if(sourceOwners_, [](const auto& entry) {
        const auto& source = entry.second;
        return source.use_count() == 1 && source->leases.load(std::memory_order_acquire) == 0;
    });
}

std::shared_ptr<LaunchPinnedSource> LaunchAudioDriver::ownerFor(const LaunchAudioClip& clip) {
    const auto* warp = clip.warpPageReader();
    const SourceKey key{warp ? static_cast<const void*>(warp) : static_cast<const void*>(clip.pageReader()),clip.clip()};
    if (!key.reader) return {};
    const auto position = sourceOwners_.lower_bound(key);
    if (position != sourceOwners_.end() && !(key < position->first)) return position->second;
    auto shared = warp ? clip.shareWarpPages() : clip.shareRawPages();
    if (!shared) return {};
    auto owner = std::make_shared<LaunchPinnedSource>(std::move(*shared));
    sourceOwners_.emplace_hint(position,key,owner);
    return owner;
}

LaunchAudioDriver::Retained* LaunchAudioDriver::findRetained(std::int64_t track, std::size_t count) noexcept {
    if (count == 0) return nullptr;
    auto* const end = retained_.data() + count;
    auto* item = std::lower_bound(retained_.data(),end,track,[](const Retained& entry,std::int64_t id) {
        return entry.track < id;
    });
    return item == end || item->track != track ? nullptr : item;
}

const LaunchAudioDriver::Retained* LaunchAudioDriver::retainedFor(std::int64_t track, std::int64_t clip,
                                                                std::uint64_t run) const noexcept {
    if (retainedCount_ == 0 || run == 0) return nullptr;
    const auto* end = retained_.data() + retainedCount_;
    const auto* item = std::lower_bound(retained_.data(),end,track,[](const Retained& entry,std::int64_t id) {
        return entry.track < id;
    });
    return item == end || item->track != track || item->clip != clip || item->run != run ? nullptr : item;
}

void LaunchAudioDriver::retire(LaunchPinnedSource* source) noexcept {
    // At most one retained run per track and two outstanding fades per track.
    // Unfinished ranges still point into these entries until finishRanges().
    if (source) retiring_.data()[retiringCount_++] = source;
}

void LaunchAudioDriver::retargetPinnedRun(const LaunchSlot& previous,const LaunchSlot& next,
                                           std::uint64_t run) noexcept {
    auto* retained = findRetained(previous.track,retainedCount_);
    if (!retained || retained->clip != previous.clip || retained->run != run) return;
    if (!samePinnedShape(retained->slot,previous)) {
        retireRun(previous.track,run);
        return;
    }
    // Launcher verified the copied slot's topology and phase. The old
    // reader keeps its prepared PCM identity until the live run ends.
    retained->clip = next.clip;
    retained->slot = next;
    gains_.retargetRun(next.track,previous.clip,next.clip,run);
}

void LaunchAudioDriver::retireRun(std::int64_t track, std::uint64_t run) noexcept {
    if (run == 0) return;
    auto* entry = findRetained(track,retainedCount_);
    if (!entry || entry->run != run) return;
    retire(entry->source);
    entry->run = 0;
    endedRetainedRun_ = true;
}

void LaunchAudioDriver::retainNativeRun(const LaunchSlot& slot,std::uint64_t run,std::uint64_t incarnation,
                                       std::uint64_t gain,LaunchPinnedSource& source) noexcept {
    auto* end = retained_.data()+retainedCount_;
    auto* at = std::lower_bound(retained_.data(),end,slot.track,[](const Retained& entry,std::int64_t track) {
        return entry.track < track;
    });
    // Timed reservation proved capacity and that this track has no lease.
    source.leases.fetch_add(1,std::memory_order_relaxed);
    std::move_backward(at,end,end+1);
    *at = {slot.track,slot.clip,run,incarnation,gain,&source,slot};
    ++retainedCount_;
}

void LaunchAudioDriver::finishRanges() noexcept {
    while (retiringCount_ != 0)
        retiring_.data()[--retiringCount_]->leases.fetch_sub(1,std::memory_order_release);
    if (endedRetainedRun_ && retainedCount_ != 0) {
        auto* const start = retained_.data();
        const auto* end = std::remove_if(start,start + retainedCount_,[](const Retained& entry) {
            return entry.run == 0;
        });
        retainedCount_ = static_cast<std::size_t>(end - start);
    }
    endedRetainedRun_ = false;
}

void LaunchAudioDriver::retirePausedRawOneShot(std::int64_t track,std::int64_t clip,std::uint64_t run) noexcept {
    launcher_.retirePausedRawOneShot(track,clip,run);
    retireRun(track,run);
    finishRanges();
}

void LaunchAudioDriver::suspend() noexcept {
    if (wasPlaying_) launcher_.suspendStatus();
    wasPlaying_ = false;
    for (std::size_t index = 0; index < tailCount_; ++index)
        retire(tails_.data()[index].pinned);
    tailCount_ = 0;
    finishRanges();
    nextTimelineSample_ = -1;
    suspendSourceEdits();
}

bool LaunchAudioDriver::matchesDeferredMixerReblock(const Transport& transport,MixerReblock mixer,
                                                     std::int64_t track) noexcept {
    if (!mixer || !nativeReblockResume_ || !transport.playing() || transport.looping() ||
        transport.countInRemaining() != 0 || transport.streamedFrames() != 0) return false;
    const auto& request = *nativeReblockResume_;
    if (request.mixer != mixer || request.track != track || request.revision != transport.revision() ||
        request.sample != transport.position()) return false;
    const auto* entry = retainedFor(track,request.clip,request.run);
    if (!entry || entry->source != request.source) return false;
    const auto placement = launcher_.nativePlacement(track,request.clip,request.run);
    return placement && placement.first == request.placement.first && placement.end == request.placement.end &&
        placement.sourceOrigin == request.placement.sourceOrigin;
}

bool LaunchAudioDriver::adoptPinnedRuns(const LaunchAudioRuntime* after,const Transport& transport,
        bool compatibleNativeClock,std::int64_t mixerNativeTrack,std::int32_t nativeReblockFrames,
        MixerReblock mixer) noexcept {
    const auto sample = transport.position();
    const bool atRunBoundary = !wasPlaying_ || nextTimelineSample_ == sample;
    const auto pausedResume = pinnedResumeRevision(transport);
    const bool resumedDeferredReblock = mixer ? matchesDeferredMixerReblock(transport,mixer,mixerNativeTrack) :
        transport.playing() && nativeReblockResume_ && !nativeReblockResume_->mixer &&
        nativeReblockResume_->revision == transport.revision();
    bool explicitResume = false;
    if (nativeReblockFrames > 0 && mixerNativeTrack == 0 && atRunBoundary && !resumedDeferredReblock &&
        retainedCount_ == 1 && transport.unadvancedExplicitPlay() && !transport.looping() && !transport.countInRemaining() &&
        transport.revision() == transportRevision_ + 2 && transport.lastLocateRevision() <= transportRevision_ &&
        !sourceEditReserved()) {
        // The last rolling callback ended at this held native cursor. Only
        // the ordinary producer Pause and explicit Play can span two revisions.
        const auto& entry = retained_.front();
        explicitResume = launcher_.canResumePausedNativeAt(sample,entry.track,entry.clip,entry.run);
    }
    const bool reblock = nativeReblockFrames > 0 && tailCount_ == 0 && atRunBoundary &&
        (pausedResume || resumedDeferredReblock || explicitResume);
    const auto retainedPlacement = [&](const Retained& entry,const LaunchWarpSource& reader) noexcept {
        if (!reblock || !entry.run || reader.readErrors() || !matchesRetainedNative(entry,after,sample))
            return LaunchPcmPlacement{};
        const auto placement = launcher_.nativePlacement(entry.track,entry.clip,entry.run);
        return placement && sample >= placement.first && sample <= placement.end ? placement : LaunchPcmPlacement{};
    };
    if (reblock) {
        for (const auto& entry : std::span(retained_).first(retainedCount_)) {
            auto* reader = entry.source->pcm.warpPageReader();
            const auto placement = reader ? retainedPlacement(entry,*reader) : LaunchPcmPlacement{};
            if (!placement || sample == placement.end) continue;
            const LaunchWarpSource::Window window{{placement.sourceOrigin,placement.first,placement.end},sample};
            reader->prefetch(window,{},nativeReblockFrames);
            // The old graph can still render this smaller physical callback.
            // Hold its run while the worker fills the exact source window.
            if (!reader->reserveCue(window,nativeReblockFrames,{})) {
                if (pausedResume && (!mixer || entry.track == mixerNativeTrack))
                    nativeReblockResume_ = DeferredNativeReblock{*pausedResume,mixer,sample,entry.track,
                        entry.clip,entry.run,entry.source,placement};
                return false;
            }
            reader->releaseCue();
        }
    }
    nativeReblockResume_.reset();
    finishRanges();
    const auto* ordinary = nativeReblockFrames > 0 && mixerNativeTrack == 0 ? nullptr : after;
    std::size_t retained = 0;
    for (std::size_t index = 0; index < retainedCount_; ++index) {
        auto& entry = retained_.data()[index];
        if (auto* warp = entry.source->pcm.warpPageReader()) {
            if (((compatibleNativeClock || entry.track == mixerNativeTrack) && matchesRetainedNative(entry,after,sample)) ||
                retainedPlacement(entry,*warp)) {
                // Keep the opened reader under the same authored mapping,
                // even when the new bank opened the same path.
                retained_.data()[retained++] = entry;
            } else {
                entry.source->leases.fetch_sub(1,std::memory_order_release);
            }
            continue;
        }
        const auto* next = ordinary ? ordinary->pinnedCandidate(sample,entry.track,entry.clip) : nullptr;
        if (next && ordinary->incarnation() == entry.incarnation && samePinnedShape(entry.slot,next->slot)) {
            retained_.data()[retained++] = entry;
        } else if (next && ordinary->incarnation() == entry.incarnation && next->source.get() == entry.source &&
                   (samePinnedEndOrigin(entry.slot,next->slot) || pinnedStartAdvance(entry.slot,next->slot) > 0)) {
            entry.slot = next->slot;
            retained_.data()[retained++] = entry;
        } else
            entry.source->leases.fetch_sub(1,std::memory_order_release);
    }
    retainedCount_ = retained;
    if (!ordinary) {
        std::size_t activeTails = 0;
        for (std::size_t index = 0; index < tailCount_; ++index) {
            const auto& tail = tails_.data()[index];
            if (tail.pinned)
                tail.pinned->leases.fetch_sub(1,std::memory_order_release);
            else
                tails_.data()[activeTails++] = tail;
        }
        tailCount_ = activeTails;
    }
    return true;
}

bool LaunchAudioDriver::matchesRetainedNative(const Retained& entry,const LaunchAudioRuntime* after,
                                              std::int64_t sample) noexcept {
    if (!after || after->incarnation() != entry.incarnation) return false;
    const auto* previous = entry.source->pcm.warpPageReader();
    const auto* next = after->pinnedCandidate(sample,entry.track,entry.clip);
    const auto* nextWarp = next && next->source ? next->source->pcm.warpPageReader() : nullptr;
    if (!previous || !nextWarp || !samePinnedShape(entry.slot,next->slot)) return false;
    const auto mapEnd = previous->player().linearRePitchExtent(entry.slot.endTick);
    return mapEnd && mapEnd == nextWarp->player().linearRePitchExtent(next->slot.endTick);
}

bool LaunchAudioDriver::canRetainPausedMixerNative(const LaunchAudioRuntime& after,const Transport& transport,
                                                  std::int64_t track,MixerReblock mixer) noexcept {
    const auto sample = transport.position();
    // A smaller graph may also arrive on the ordinary Play immediately after
    // its exact paused request found the original pages cold.
    if (track <= 0 || tailCount_ != 0 || (wasPlaying_ && nextTimelineSample_ != sample) ||
        (!pinnedResumeRevision(transport) && !matchesDeferredMixerReblock(transport,mixer,track))) return false;
    const auto runs = std::span(retained_).first(retainedCount_);
    const auto entry = std::ranges::find(runs,track,&Retained::track);
    if (entry == runs.end() || entry->run == 0) return false;
    const auto placement = launcher_.nativePlacement(track,entry->clip,entry->run);
    return placement && sample >= placement.first && sample < placement.end && matchesRetainedNative(*entry,&after,sample);
}

std::optional<std::uint64_t> LaunchAudioDriver::pinnedResumeRevision(const Transport& transport) const noexcept {
    // A normal pause and resume each add exactly one transport revision.
    // A locate, brace edit or count-in interrupts that transport intent.
    if (!transport.playing() && !transport.looping() && transport.countInRemaining() == 0 &&
        transport.revision() == transportRevision_ + 1) return transport.revision() + 1;
    return {};
}

void LaunchAudioDriver::retainPinnedRuns(const LaunchAudioRuntime& before, const LaunchAudioRuntime& after,
                                         const Transport& transport, bool preserveExisting) noexcept {
    struct Context {
        LaunchAudioDriver& driver;
        const LaunchAudioRuntime& before;
        const LaunchAudioRuntime& after;
        std::int64_t sample;
        std::size_t settledRuns;
        bool preserveExisting;
        std::optional<std::uint64_t> resumeRevision;
    };
    const Context context{*this,before,after,transport.position(),retainedCount_,preserveExisting,pinnedResumeRevision(transport)};
    (void)launcher_.anyRunningClip(&context,[](const void* opaque, std::int64_t track,
                                              std::int64_t clip, std::uint64_t run) noexcept {
        const auto& call = *static_cast<const Context*>(opaque);
        auto& driver = call.driver;
        const auto* old = call.before.pinnedCandidate(call.sample,track,clip);
        const auto* next = call.after.pinnedCandidate(call.sample,track,clip);
        // Native leases are admitted only by the matching timed launch.
        if (!old || !old->source || !old->source->pcm.pageReader() || !next) return false;
        const bool sameSource = old->source == next->source;
        const bool editedEnd = sameSource && samePinnedEndOrigin(old->slot,next->slot);
        const auto startAdvance = sameSource && call.resumeRevision ? pinnedStartAdvance(old->slot,next->slot) : 0;
        if (startAdvance > 0) driver.launcher_.advancePinnedStart(next->slot,run,startAdvance);
        if (editedEnd && pinnedPhysicalLoop(old->slot) && call.resumeRevision)
            driver.launcher_.carryPinnedLoopFollow(track,run,call.sample,*call.resumeRevision);
        const bool editedExtent = editedEnd || startAdvance > 0;
        if (driver.retainedCount_ == driver.retained_.size() || driver.findRetained(track,call.settledRuns))
            return false;
        if (!editedExtent && (!samePinnedShape(old->slot,next->slot) ||
            !call.before.dropsPinnedPages(&call.after,call.sample,track,clip,true) ||
            (!call.preserveExisting && !call.before.canRetainLegacyPages(&call.after,call.sample,track,clip))))
            return false;
        auto* source = old->source.get();
        source->leases.fetch_add(1,std::memory_order_relaxed);
        driver.retained_.data()[driver.retainedCount_++] = {track,clip,run,call.before.incarnation(),call.before.gainRevision(),
                                                           source,editedExtent ? next->slot : old->slot};
        return false;
    });
    if (retainedCount_ > context.settledRuns)
        std::sort(retained_.data(),retained_.data() + retainedCount_,[](const Retained& a,const Retained& b) {
            return a.track < b.track;
        });
}

bool LaunchAudioRuntime::dropsWorkerWarp(const LaunchAudioRuntime* after, std::int64_t sample,
                                        std::int64_t track, std::int64_t clip) const noexcept {
    const auto* source = hasTrack(track) ? mediaAt(sample)->clip(clip) : nullptr;
    return source && source->latencySamples() > 0 &&
        (!after || !after->hasTrack(track) || !after->mediaAt(sample)->clip(clip));
}

bool LaunchAudioRuntime::dropsResidentRaw(const LaunchAudioRuntime* after, std::int64_t sample,
                                         std::int64_t track, std::int64_t clip) const noexcept {
    if (!hasTrack(track)) return false;
    const auto* source = mediaAt(sample)->clip(clip);
    if (!source || !source->residentRawPcm()) return false;
    const auto* next = after && after->incarnation() == incarnation() && after->hasTrack(track)
        ? after->mediaAt(sample)->clip(clip) : nullptr;
    return !next || next->residentRawPcm() != source->residentRawPcm();
}

bool LaunchAudioRuntime::canRetainLegacyPages(const LaunchAudioRuntime* after, std::int64_t sample,
                                              std::int64_t track, std::int64_t clip) const noexcept {
    if (!after || after->incarnation() != incarnation() || !hasTrack(track) || !after->hasTrack(track)) return false;
    const auto* source = mediaAt(sample)->clip(clip);
    const auto* next = after->mediaAt(sample)->clip(clip);
    if (!source || !next || !source->legacyPageSource() || source->legacyPageSource() != next->legacyPageSource())
        return false;
    const auto* from = pinnedCandidate(sample,track,clip);
    const auto* to = after->pinnedCandidate(sample,track,clip);
    return from && from->source && to && to->source && samePinnedShape(from->slot,to->slot);
}

bool LaunchAudioRuntime::dropsPinnedPages(const LaunchAudioRuntime* after, std::int64_t sample,
                                         std::int64_t track, std::int64_t clip, bool retainedOnly) const noexcept {
    if (!hasTrack(track)) return false;
    const auto& bank = *mediaAt(sample);
    const auto* source = bank.clip(clip);
    if (!source || !source->pageReader() || source->latencySamples() != 0) return false;
    const auto slots = bank.view().slots;
    if (slots.empty()) return false;
    const auto* end = slots.data() + slots.size();
    auto* slot = std::lower_bound(slots.data(),end,track,
        [](const LaunchSlot& item,std::int64_t id) { return item.track < id; });
    for (; slot != end && slot->track == track; ++slot) {
        if (slot->clip != clip ||
            (!source->legacyRaw() && !needsRetainedPages(*slot,source->rate()))) continue;
        const auto* nextBank = after && after->hasTrack(track) ? after->mediaAt(sample).get() : nullptr;
        if (retainedOnly) {
            // An ordinary refresh may deliberately remove or move the slot.
            // Only wait for a source that is still declared on this track.
            if (!nextBank || nextBank->incarnation() != bank.incarnation()) return false;
            const auto nextSlots = nextBank->view().slots;
            if (nextSlots.empty()) return false;
            const auto* nextEnd = nextSlots.data() + nextSlots.size();
            const auto* retained = std::lower_bound(nextSlots.data(),nextEnd,track,
                [](const LaunchSlot& item,std::int64_t id) { return item.track < id; });
            while (retained != nextEnd && retained->track == track && retained->clip != clip) ++retained;
            if (retained == nextEnd || retained->track != track) return false;
        }
        const auto* next = nextBank ? nextBank->clip(clip) : nullptr;
        return !next || next->pageReader() != source->pageReader();
    }
    return false;
}

bool LaunchAudioDriver::blocksPinnedExtentEdit(const LaunchAudioRuntime& before,const LaunchAudioRuntime* after,
                                                const ClipProject& declarations,const Transport& transport,
                                                bool pausedClockChange) const noexcept {
    if (after && before.incarnation() != after->incarnation()) return false;
    struct Check {
        const LaunchAudioDriver& driver;
        const LaunchAudioRuntime& before;
        const LaunchAudioRuntime* after;
        const ClipProject& declarations;
        std::int64_t sample;
        bool pausedClockChange, ordinaryPause;
    };
    const Check check{*this,before,after,declarations,transport.position(),pausedClockChange,
                      pausedClockChange && pinnedResumeRevision(transport).has_value()};
    return launcher_.anyRunningClip(&check,[](const void* opaque,std::int64_t track,std::int64_t clip,
                                              std::uint64_t run) noexcept {
        const auto& call = *static_cast<const Check*>(opaque);
        const auto* old = call.before.pinnedCandidate(call.sample,track,clip);
        if (!old || !old->source || (call.after && !call.after->hasTrack(track))) return false;
        const bool loop = pinnedPhysicalLoop(old->slot);
        if (!loop && !pinnedOneShot(old->slot)) return false;
        const auto* next = call.after ? call.after->pinnedCandidate(call.sample,track,clip) : nullptr;
        // Preparation may omit a malformed pin or an unavailable source.
        // A removed, moved or muted slot is a different authored decision.
        if (!next || !(loop ? pinnedPhysicalLoop(next->slot) : pinnedOneShot(next->slot)) ||
            !call.after->mediaAt(call.sample)->clip(clip))
            return declaresAudibleLaunchClip(call.declarations,track,old->slot.scene,clip);
        if (old->slot.scene != next->slot.scene || samePinnedExtent(old->slot,next->slot)) return false;
        const auto* held = call.driver.retainedFor(track,clip,run);
        const auto startAdvance = call.ordinaryPause ? pinnedStartAdvance(old->slot,next->slot) : 0;
        return !call.pausedClockChange || (!startAdvance && !samePinnedEndOrigin(old->slot,next->slot)) ||
            old->source != next->source || (held && held->source != old->source.get()) ||
            !call.driver.launcher_.canKeepPinnedExtentRun(track,run,loop,startAdvance);
    });
}

bool LaunchAudioDriver::dropsRunningProtectedAudio(const LaunchAudioRuntime& before, const LaunchAudioRuntime* after,
                                               std::int64_t sample, bool externalTempo, bool pinnedPages,
                                               bool residentRaw) const noexcept {
    struct Check {
        const LaunchAudioRuntime& before;
        const LaunchAudioRuntime* after;
        std::int64_t sample;
        bool externalTempo, pinnedPages, residentRaw;
    };
    const Check check{before,after,sample,externalTempo,pinnedPages,residentRaw};
    return launcher_.anyRunningClip(&check,[](const void* opaque, std::int64_t track, std::int64_t clip,
                                              std::uint64_t) noexcept {
        const auto& query = *static_cast<const Check*>(opaque);
        return (query.externalTempo && query.before.dropsWorkerWarp(query.after,query.sample,track,clip)) ||
            (query.residentRaw && query.before.dropsResidentRaw(query.after,query.sample,track,clip)) ||
            (query.pinnedPages && query.before.dropsPinnedPages(query.after,query.sample,track,clip,!query.externalTempo) &&
             !query.before.canRetainLegacyPages(query.after,query.sample,track,clip));
    });
}

std::uint64_t LaunchAudioRuntime::gainRevision() const noexcept {
    if (compatibleGainRevision_ != 0) return compatibleGainRevision_;
    // All projections render the same owner content. Keep an active clip's
    // gain edit in effect until the scene replaces it, including its tail.
    return tempoBanks_.empty() ? project_->pcmRevision() : tempoBanks_.front().media->pcmRevision();
}

bool LaunchAudioRuntime::rebasePausedRawOneShot(LaunchAudioDriver& driver,const LaunchAudioRuntime& previous,
        const LaunchBlock& before,const LaunchBlock& after,std::int64_t track,std::int64_t clip,
        std::uint64_t run,std::int64_t age,std::uint64_t resumeRevision) noexcept {
    if (driver.wasPlaying_ || driver.tailCount_ || driver.retainedCount_ || driver.nativeReblockResume_ ||
        driver.sourceEditReserved() || !driver.gains_.idleOnDriver() ||
        !driver.gains_.hasSettledMultiplier(track,clip,run,1.0f) || !before.transportRevision ||
        *before.transportRevision != driver.transportRevision_ + 1) return false;
    const auto* old = previous.pinnedCandidate(before.sample,track,clip);
    const auto* next = pinnedCandidate(after.sample,track,clip);
    const auto* audio = mediaAt(after.sample)->clip(clip);
    auto* reader = audio ? audio->pageReader() : nullptr;
    if (!old || !next || !reader || age <= 0 || age >= old->slot.physicalFrames ||
        !reader->allPhysicalPhasesPrimed(clip)) return false;
    const auto start = next->slot.physicalStartFrame, extent = next->slot.physicalFrames;
    const auto elapsed = projectPausedRawRateFrame(age,before.sampleRate,after.sampleRate);
    if (start < 0 || extent <= 0 || start > std::numeric_limits<std::int64_t>::max() - extent ||
        !elapsed || *elapsed <= 0 || *elapsed >= extent || !reader->retainsRange(clip,start+*elapsed,start+extent)) return false;
    if (!driver.launcher_.rebasePausedRawOneShot(old->slot,next->slot,run,age,before,after)) return false;
    pausedRateCue_ = PausedRateCue{reader,track,clip,after.sample,start+*elapsed,extent-*elapsed,run,resumeRevision};
    return true;
}

void LaunchAudioRuntime::handoverPausedRateCue(LaunchAudioDriver& driver,LaunchAudioRuntime* next,
        const Transport& transport,bool compatible) noexcept {
    const auto cue = std::exchange(pausedRateCue_,std::nullopt);
    if (!cue || !driver.launcher_.matchesRunningClip(cue->track,cue->clip,cue->run)) return;
    const auto revision = transport.playing() ? cue->resumeRevision : cue->resumeRevision-1;
    if (compatible && next && transport.position() == cue->sample && transport.revision() == revision &&
        !transport.countInRemaining() && !transport.looping() && !transport.streamedFrames()) {
        const auto* old = pinnedCandidate(cue->sample,cue->track,cue->clip);
        const auto* incoming = next->pinnedCandidate(cue->sample,cue->track,cue->clip);
        const auto* audio = next->mediaAt(cue->sample)->clip(cue->clip);
        if (old && incoming && audio && audio->pageReader() == cue->reader && samePinnedShape(old->slot,incoming->slot)) {
            next->pausedRateCue_ = cue;
            return;
        }
    }
    driver.retirePausedRawOneShot(cue->track,cue->clip,cue->run);
}

bool LaunchAudioRuntime::admitStoppedIngress(LaunchAudioDriver& driver, LaunchBlock block,
        bool transportJustStopped, bool atRollingBoundary) const noexcept {
    block.incarnation = project_->incarnation();
    block.followPass = driver.pass_;
    auto view = mediaAt(block.sample)->view();
    view.tracks = tracks_;
    LaunchSink sink;
    sink.context = &driver;
    sink.transition = [](void* state, const LaunchTransition& edge) noexcept {
        static_cast<LaunchAudioDriver*>(state)->retireRun(edge.track,edge.oldRun);
    };
    sink.retargeted = [](void* state, const LaunchSlot& previous, const LaunchSlot& next, std::uint64_t run) noexcept {
        static_cast<LaunchAudioDriver*>(state)->retargetPinnedRun(previous,next,run);
    };
    return driver.launcher_.admitWhileStopped(block,view,sink,transportJustStopped,atRollingBoundary);
}

void LaunchAudioRuntime::startIfQueued(LaunchAudioDriver& driver, LaunchBlock block, Transport& transport) const noexcept {
    if (!project_->stored() || transport.playing() || transport.countInRemaining() != 0) return;
    block.sample = transport.sampleAt(0);
    // The stop itself advances one revision. Any intervening locate or
    // edit owns a different boundary even if it lands on the same sample.
    const bool atRollingBoundary = driver.wasPlaying_ && driver.nextTimelineSample_ == block.sample &&
        transport.revision() == driver.transportRevision_ + 1;
    if ((block.preparedScene && block.preparedScene->token > driver.performedSceneToken()) ||
        admitStoppedIngress(driver,block,driver.wasPlaying_,atRollingBoundary)) transport.play();
    driver.finishRanges();
}

LaunchAudioRuntime::TrackRanges* LaunchAudioRuntime::trackRanges(std::int64_t track) noexcept {
    if (tracks_.empty()) return nullptr;
    const auto* first = tracks_.data();
    const auto* end = first + tracks_.size();
    const auto* found = std::lower_bound(first,end,track);
    return found != end && *found == track ? ranges_.data() + (found - first) : nullptr;
}

bool LaunchAudioRuntime::hasCarriedFadeCapacity(LaunchAudioDriver& driver, const TrackRanges& rendered) const noexcept {
    if (rendered.tailCount != 0 || driver.tailCount_ != 0) return false;
    if (tracks_.size() == 1) return !driver.tails_.empty();
    if (tracks_.size() != 2 || !project_->stored() || beforeClock_ || driver.tails_.size() < 2) return false;
    const auto other = &rendered == ranges_.data() ? 1u : 0u;
    // A surviving run may still carry an older bank's Fade setting until
    // the launcher renders this track. A spent tail can already be in its ranges.
    return !savedFadeTracks_.data()[other] && ranges_.data()[other].tailCount == 0 &&
        !driver.launcher_.hasFadedRun(tracks_.data()[other]);
}

std::int64_t LaunchAudioRuntime::stopCaptureTrack() const noexcept {
    // A two-track observer has exactly one saved Fade track. In a solo
    // runtime front() and back() are the same track.
    return savedFadeTracks_.front() ? tracks_.front() : tracks_.back();
}

bool LaunchAudioRuntime::stopCapturePair() const noexcept {
    return tracks_.size() == 2 && twoTrackZeroSourceDelay_ && savedFadeTracks_.front() && savedFadeTracks_.back();
}

std::size_t LaunchAudioRuntime::stopCaptureIndex(std::int64_t track) const noexcept {
    return tracks_.empty() || track == tracks_.front() ? 0u : 1u;
}

void LaunchAudioRuntime::attachPairedStopEndpoints(LaunchAudioDriver& driver) noexcept {
    std::array<LaunchAudioDriver::Tail*,2> persistent{};
    for (auto& tail : std::span(driver.tails_).first(driver.tailCount_)) {
        const auto index = stopCaptureIndex(tail.track);
        const auto& observed = *observedStopEndpoint_[index];
        if (tail.track != tracks_[index] || persistent[index] || tail.pinned || tail.heldEndpoint ||
            tail.media != project_->pcmRevision() || tail.clip != observed.clip->clip() ||
            tail.warp.frame != observed.end.frame || tail.warp.anchorTick != observed.end.anchorTick ||
            tail.warp.anchorSourceTick != observed.end.anchorSourceTick)
            return;
        persistent[index] = &tail;
    }
    for (std::size_t index=0;index<persistent.size();++index) {
        const auto& ranges = ranges_[index];
        if (ranges.tailCount != 1 || ranges.carriedFade) return;
        const auto& tail = ranges.tails.front().range;
        const auto& observed = *observedStopEndpoint_[index];
        if (tail.pcm != observed.clip || tail.offset != 0 || tail.fadeElapsed != 0 || tail.frames <= 0 ||
            tail.warp.frame != observed.end.frame || tail.warp.anchorTick != observed.end.anchorTick ||
            tail.warp.anchorSourceTick != observed.end.anchorSourceTick)
            return;
        const auto fade = launchFadeFrames(tail.pcm->rate());
        if ((persistent[index] != nullptr) != (tail.frames < fade) ||
            (persistent[index] &&
             (persistent[index]->elapsed != tail.frames || persistent[index]->velocity != tail.velocity)))
            return;
    }
    // The ordinary Stop plans already exist. Publish the two whole
    // endpoint witnesses together after both actual transitions agree.
    for (std::size_t index=0;index<persistent.size();++index) {
        const auto value = observedStopEndpoint_[index]->value;
        ranges_[index].carriedFade = TrackRanges::CarriedFade{0,value};
        if (persistent[index]) persistent[index]->heldEndpoint = value;
    }
}

bool LaunchAudioRuntime::hasIndependentIdleClockBank(bool allowStreamingRaw) const noexcept {
    if (!project_->stored() || beforeClock_ || !timedRawPlan_.empty()) return false;
    const auto view = project_->view();
    if (view.slots.empty() || view.slots.size() > 2 || view.scenes.size() != 1 || tracks_.empty()) return false;
    const auto* clock = project_->sceneClock(view.scenes.front());
    if (clock && (clock->bpm || clock->signature)) return false;
    const auto* follow = project_->followPlayer();
    // The stored catalog admits at most one cell per track in a Scene.
    return std::ranges::all_of(view.slots, [&](const LaunchSlot& slot) {
        const auto* clip = project_->clip(slot.clip);
        if (!clip || (follow && follow->hasClipOrSceneActions(slot.clip)) || slot.mode != LaunchMode::Trigger ||
            slot.legato || slot.fade || slot.loopEndTick > slot.loopStartTick || slot.physicalStartFrame < 0 ||
            slot.physicalFrames <= 0 || project_->isMidiTrack(slot.track) || !hasTrack(slot.track) ||
            clip->followsTempo() || clip->legacyAperture() || clip->latencySamples() != 0) return false;
        if (!clip->usesPages()) return true;
        const auto* reader = clip->pageReader();
        const auto start = slot.physicalStartFrame;
        if (view.slots.size()!=1 || !reader || !slot.nativePcmClock ||
            slot.physicalLoopBeginFrame!=0 || slot.physicalLoopEndFrame!=0 ||
            start>std::numeric_limits<std::int64_t>::max()-slot.physicalFrames ||
            reader->firstFrame(slot.clip)!=start || !reader->hasPreparedNativeRawRevision(slot.clip)) return false;
        const auto end = start+slot.physicalFrames;
        if (clip->frames()!=static_cast<std::uint64_t>(end) || reader->nativeRawEnd(slot.clip)!=end) return false;
        // Streaming pages are eligible only with a pinned active run and a
        // lease of checked PCM for the exact physical callback.
        return (start==0 && reader->allPhysicalPhasesPrimed(slot.clip) && reader->retainsRange(slot.clip,0,end)) ||
            (allowStreamingRaw && reader->hasCheckedStreamingRawPages(slot.clip));
    });
}

std::shared_ptr<LaunchAudioRuntime> LaunchAudioRuntime::cloneIdleClockBank() const {
    auto clone = std::make_shared<LaunchAudioRuntime>(project_, tracks_, maxFrames_, nullptr, 0, gainRevision());
    clone->pinnedBanks_ = pinnedBanks_;
    return clone;
}

LaunchAudioRuntime::LinkFreeze LaunchAudioRuntime::freezeIdleClock(LaunchAudioDriver& driver,
        const LaunchAudioRuntime& previous,LaunchBlock installed,const Transport& transport,
        std::uint64_t rawRun) noexcept {
    if (active_ || previous.active_ || beforeClock_ || previous.beforeClock_ || !project_->stored() ||
        project_ != previous.project_ || gainRevision() != previous.gainRevision() ||
        maxFrames_ != previous.maxFrames_ || tracks_.empty() || tracks_.size() != previous.tracks_.size() ||
        !std::equal(tracks_.data(), tracks_.data()+tracks_.size(), previous.tracks_.data()) ||
        !transport.playing() || transport.looping() || !driver.wasPlaying_ ||
        transport.revision() != driver.transportRevision_ || transport.position() != driver.nextTimelineSample_ ||
        driver.tailCount_ || driver.retainedCount_ || driver.retiringCount_ || driver.nativeReblockResume_ ||
        driver.sourceEditReserved() ||
        !driver.gains_.idleOnDriver())
        return LinkFreeze::Reject;
    installed.sample = transport.position();
    installed.incarnation = incarnation();
    installed.followPass = driver.pass_;
    const auto slots = project_->view().slots;
    std::array<const LaunchSlot*,2> physicalRaw{};
    std::size_t admitted=0;
    LaunchPagedAudio* streamingPages = nullptr;
    if (transport.streamedFrames()>0 && !slots.empty() && slots.size()<=physicalRaw.size()) {
        for (const auto& slot : slots) {
            const auto* pcm = project_->clip(slot.clip);
            if (!pcm || !slot.nativePcmClock || pcm->rate()!=installed.sampleRate ||
                slot.physicalLoopBeginFrame || slot.physicalLoopEndFrame || slot.physicalStartFrame<0 ||
                slot.physicalFrames<=0 ||
                slot.physicalStartFrame>std::numeric_limits<std::int64_t>::max()-slot.physicalFrames ||
                static_cast<std::uint64_t>(slot.physicalStartFrame+slot.physicalFrames)>pcm->frames())
                break;
            auto* reader = pcm->pageReader();
            const bool resident = pcm->hasDirectPcm() && !pcm->usesPages();
            if (slots.size()==2 && (!resident || slot.physicalStartFrame!=0 ||
                static_cast<std::uint64_t>(slot.physicalFrames)!=pcm->frames()))
                break;
            // The owner has authenticated the original paged source.
            const bool retained = reader && slot.physicalStartFrame==0 &&
                reader->hasPreparedNativeRawRevision(slot.clip) && reader->allPhysicalPhasesPrimed(slot.clip) &&
                reader->retainsRange(slot.clip,0,slot.physicalFrames);
            const bool streaming = rawRun && reader && reader->firstFrame(slot.clip)==slot.physicalStartFrame &&
                pcm->frames()==static_cast<std::uint64_t>(slot.physicalStartFrame+slot.physicalFrames) &&
                reader->hasCheckedStreamingRawPages(slot.clip);
            if (!resident && !retained && !streaming) break;
            physicalRaw.data()[admitted++] = &slot;
            if (streaming) streamingPages = reader;
        }
    }
    const auto proven = std::span(physicalRaw).first(admitted==slots.size() ? admitted : 0);
    std::size_t index = 0;
    if (rawRun) {
        if (!streamingPages || proven.size()!=1) return LinkFreeze::Reject;
        const auto id = proven.front()->track;
        const auto* track = std::lower_bound(tracks_.data(),tracks_.data()+tracks_.size(),id);
        if (track == tracks_.data()+tracks_.size() || *track!=id)
            return LinkFreeze::Reject;
        index = static_cast<std::size_t>(track-tracks_.data());
        if (ranges_.data()[index].cuePages) return LinkFreeze::Reject;
    }
    Launcher::LinkRawRun raw{rawRun};
    if (!driver.launcher_.freezeIdleClock(installed,proven,rawRun ? &raw : nullptr))
        return LinkFreeze::Reject;
    if (!streamingPages) return LinkFreeze::Ready;
    const auto clip = proven.front()->clip;
    const auto cue = streamingPages->reserveCheckedRawCue(clip,raw.frame,installed.frames);
    if (cue != ClipPlayback::RawCue::Ready) {
        driver.launcher_.releaseIdleClock();
        return cue == ClipPlayback::RawCue::Cold ? LinkFreeze::Cold : LinkFreeze::Reject;
    }
    ranges_.data()[index].cuePages = streamingPages;
    ranges_.data()[index].cueClip = clip;
    return LinkFreeze::Ready;
}

void LaunchAudioRuntime::releaseIdleClock(LaunchAudioDriver& driver,bool streamingRaw) noexcept {
    driver.launcher_.releaseIdleClock();
    if (streamingRaw) finish();
}

bool LaunchAudioRuntime::reserveTimedRawScene(LaunchAudioDriver& driver, const LaunchAudioRuntime& outgoing,
        LaunchBlock previous, LaunchBlock candidate, const Transport& transport, const TimedSceneLatency& latency) noexcept {
    if (active_ || outgoing.active_ || !beforeClock_ || !project_->stored() ||
        !supportsTimedRawSceneTrackCount(timedRawPlan_.size()) ||
        candidate.frames <= 0 || candidate.frames > maxFrames_ ||
        clockSample_ > std::numeric_limits<std::int64_t>::max() - candidate.frames ||
        !candidate.preparedScene || !transport.playing() || transport.looping() ||
        transport.position() != clockSample_ || driver.nextTimelineSample_ != clockSample_ ||
        driver.transportRevision_ != transport.revision() || outgoing.mediaAt(clockSample_ - 1).get() != beforeClock_)
        return false;

    previous.sample = candidate.sample = clockSample_;
    previous.incarnation = beforeClock_->incarnation();
    candidate.incarnation = project_->incarnation();
    previous.followPass = candidate.followPass = driver.pass_;
    auto candidateView = project_->view();
    candidateView.tracks = tracks_;
    const LaunchSlot* workerSlot = nullptr;
    if (latency.origin == TimedSceneLatency::Origin::LaunchOverlay) {
        const auto key = std::pair{latency.track,candidate.preparedScene->scene};
        const auto slot = std::ranges::lower_bound(candidateView.slots,key,{},[](const LaunchSlot& cell) {
            return std::pair{cell.track,cell.scene};
        });
        if (slot != candidateView.slots.end() && slot->track == key.first && slot->scene == key.second &&
            slot->clip == latency.dormantClip) workerSlot = &*slot;
    }
    const auto workerTarget = workerSlot ? workerSlot->clip : 0;
    // The worker inherits an elapsed raw frame at the cut. Both clocks
    // place the authored Scene tick on that sample, including rounded cuts.
    if (workerTarget && (!previous.sampleAtTick || !candidate.tickAtSample ||
        previous.sampleAtTick(previous.clock,candidate.preparedScene->tick) != clockSample_)) return false;
    if (!driver.launcher_.freezeTimedScenePrefix(previous,candidate.preparedScene->token)) return false;
    const std::span actions(timedRawPlan_.data(),timedRawPlan_.size());
    const auto count = driver.launcher_.planTimedSceneActions(candidate,candidateView,*candidate.preparedScene,actions,workerTarget);
    if (!count || *count != actions.size()) return false;
    const auto startCount = static_cast<std::size_t>(
        std::ranges::count(actions,TimedSceneActionKind::Start,&TimedSceneAction::kind));
    const auto inherited = static_cast<std::size_t>(std::ranges::count_if(actions,[](const auto& action) {
        return action.kind == TimedSceneActionKind::Start && action.outgoingRun != 0;
    }));
    if (inherited == 0) return false;
    bool workerWithPairedRaw = false;
    if (latency.origin == TimedSceneLatency::Origin::LaunchOverlay) {
        const auto* oldDormant = beforeClock_->clip(latency.dormantClip);
        const auto* newDormant = project_->clip(latency.dormantClip);
        if (actions.size() != 2 || driver.tailCount_ != 0 ||
            !oldDormant || !newDormant || oldDormant->latencySamples() != latency.frames ||
            newDormant->latencySamples() != latency.frames) return false;

        workerWithPairedRaw = workerTarget && startCount == 1 && inherited == 1 &&
            std::ranges::any_of(actions,[&](const auto& action) {
                return action.kind == TimedSceneActionKind::Start && action.clip == workerTarget &&
                    action.track == latency.track && action.outgoingRun != 0;
            }) && std::ranges::any_of(actions,[&](const auto& action) {
                if (action.track == latency.track || action.outgoingClip <= 0 || action.outgoingRun == 0) return false;
                return (action.kind == TimedSceneActionKind::Stop && action.clip == 0) ||
                    (action.kind == TimedSceneActionKind::Continue && action.clip == action.outgoingClip);
            });
        if (inherited != 2 && !workerWithPairedRaw) return false;
        for (const auto& action : actions) {
            const auto* from = beforeClock_->clip(action.outgoingClip);
            if (!from || from->latencySamples() != 0 || from->followsTempo()) return false;
            if (workerWithPairedRaw && action.kind == TimedSceneActionKind::Stop) continue;
            const auto* to = project_->clip(action.clip);
            if (!to || to->followsTempo() || !to->pageReader()) return false;
            if (workerTarget && action.clip == workerTarget) {
                if (action.track != latency.track || to != newDormant || action.cue.physicalFrame >= 0 ||
                    newDormant->pageReader() == oldDormant->pageReader()) return false;
            } else if (to->latencySamples() != 0 || action.cue.physicalFrame < 0) return false;
        }
    }
    const bool threeMixer = latency.origin == TimedSceneLatency::Origin::MixerThreeTracks;
    if (threeMixer || latency.origin == TimedSceneLatency::Origin::MixerFourTracks) {
        const auto tracks = threeMixer ? 3u : 4u;
        if (actions.size() != tracks || startCount < tracks - 1 || inherited != startCount || driver.tailCount_ != 0)
            return false;
        // A compensated route can drain a saved Stop or continue on the
        // adopted reader through the lease check below.
        if (startCount != tracks && std::ranges::none_of(actions,[&](const auto& action) {
                return (action.kind == TimedSceneActionKind::Stop || action.kind == TimedSceneActionKind::Continue) &&
                    action.outgoingClip > 0 && action.outgoingRun != 0 && action.track != latency.track;
            })) return false;
    }
    const bool nativeWithSavedStop = actions.size() == 2 && startCount == 1 && inherited == 1 &&
        std::ranges::any_of(actions,[](const auto& action) {
            return action.kind == TimedSceneActionKind::Stop && action.outgoingRun != 0 && action.outgoingClip > 0;
        }) && std::ranges::any_of(actions,[&](const auto& action) {
            const auto* pcm = action.kind == TimedSceneActionKind::Start ? project_->clip(action.clip) : nullptr;
            return pcm && pcm->warpPageReader();
        });
    const bool mixer = latency.origin == TimedSceneLatency::Origin::Mixer;
    const bool nativeWithRawContinuation = (latency.origin == TimedSceneLatency::Origin::None ||
        (mixer && latency.frames > 0 && latency.track > 0)) &&
        actions.size() == 2 && startCount == 1 && inherited == 1 && driver.tailCount_ == 0 &&
        std::ranges::any_of(actions,[&](const auto& action) {
            if (action.kind != TimedSceneActionKind::Start || !action.outgoingRun || action.outgoingClip <= 0 ||
                (mixer && action.track != latency.track)) return false;
            const auto* old = beforeClock_->clip(action.outgoingClip);
            const auto* next = project_->clip(action.clip);
            const auto* pages = next ? next->warpPageReader() : nullptr;
            return old && old->warpPlayer() && pages && !pages->wholeSourceFitsPageCache();
        }) && std::ranges::any_of(actions,[&](const auto& action) {
            return action.kind == TimedSceneActionKind::Continue && action.clip == action.outgoingClip &&
                action.clip > 0 && action.outgoingRun != 0 && action.cue.physicalFrame >= 0 &&
                (!mixer || action.track != latency.track);
        });
    if (!nativeWithSavedStop && !nativeWithRawContinuation && !workerWithPairedRaw && startCount != actions.size()) {
        if (startCount < 2 || inherited != startCount) return false;
        const auto stopCount = static_cast<std::size_t>(
            std::ranges::count(actions,TimedSceneActionKind::Stop,&TimedSceneAction::kind));
        if (startCount + stopCount != actions.size()) {
            const auto noStops = static_cast<std::size_t>(std::ranges::count_if(actions,[](const auto& action) {
                return action.kind == TimedSceneActionKind::Continue || action.kind == TimedSceneActionKind::KeepIdle;
            }));
            if (startCount + stopCount + noStops != actions.size()) return false;
        }
    }

    // The complete plan has one action per catalog track in the same order.
    for (std::size_t index = 0; index < actions.size(); ++index) {
        const auto& action = actions[index];
        auto& ranges = ranges_.data()[index];
        const auto* pcm = project_->clip(action.clip);
        auto* native = pcm ? pcm->warpPageReader() : nullptr;
        const bool idleNative = native && action.kind == TimedSceneActionKind::Start &&
            action.outgoingRun == 0 && action.outgoingClip == 0;
        const bool needsIdleClearance = idleNative || action.kind == TimedSceneActionKind::KeepIdle ||
            (action.kind == TimedSceneActionKind::Stop && action.outgoingRun == 0);
        if (needsIdleClearance) {
            const auto tails = std::span(driver.tails_).first(driver.tailCount_);
            if (ranges.size || ranges.tailCount || ranges.cuePages || ranges.warpCuePages ||
                driver.findRetained(action.track,driver.retainedCount_) ||
                std::ranges::find(tails,action.track,&LaunchAudioDriver::Tail::track) != tails.end()) {
                finish();
                return false;
            }
        }
        if (action.kind == TimedSceneActionKind::Stop || action.kind == TimedSceneActionKind::KeepIdle)
            continue;
        if (workerSlot && action.clip == workerTarget) {
            const auto frame = pcm->frameForTick(action.cue.tick,project_->bpm());
            const auto duration = workerSlot->endTick - action.cue.tick;
            const auto tick = candidate.preparedScene->tick;
            auto* reader = pcm->pageReader();
            // Reserve the logical suffix now; the shared output ring plays it later.
            if (ranges.cuePages || ranges.warpCuePages || frame < 0 || action.cue.tick <= workerSlot->startTick ||
                duration <= 0 || tick > std::numeric_limits<std::int64_t>::max() - duration ||
                static_cast<std::uint64_t>(frame) >= pcm->frames() ||
                pcm->frames() - static_cast<std::uint64_t>(frame) < static_cast<std::uint64_t>(candidate.frames)) {
                finish();
                return false;
            }
            const auto end = candidate.sampleAtTick(candidate.clock,tick + duration);
            if (end < clockSample_ + candidate.frames ||
                static_cast<std::uint64_t>(end - clockSample_) != pcm->frames() - static_cast<std::uint64_t>(frame) ||
                !reader->reserveWorkerCue(action.clip,frame,candidate.frames,false)) {
                finish();
                return false;
            }
            ranges.cuePages = reader;
            ranges.cueClip = action.clip;
            ranges.timedCueFrame = frame;
            ranges.timedWarpCueTick = action.cue.tick;
            continue;
        }
        if (native) {
            const auto tick = candidate.preparedScene->tick;
            // The active native Mixer cut is scoped to the shared raw reader.
            if (actions.size() != 2 || action.kind != TimedSceneActionKind::Start ||
                (mixer && !idleNative && !nativeWithRawContinuation) ||
                (!nativeWithSavedStop && !nativeWithRawContinuation && (startCount != 2 || inherited != (idleNative ? 1u : 2u) ||
                                          actions[1 - index].cue.physicalFrame < 0)) ||
                action.cue.physicalFrame >= 0 || ranges.cuePages || ranges.warpCuePages ||
                !previous.tickAtSample || !previous.sampleAtTick || !candidate.tickAtSample ||
                previous.sampleAtTick(previous.clock,tick) != clockSample_) {
                finish();
                return false;
            }
            const auto sampledTick = previous.tickAtSample(previous.clock,clockSample_);
            const auto newSampledTick = candidate.tickAtSample(candidate.clock,clockSample_);
            const auto roundedUp = sampledTick > tick && newSampledTick != sampledTick;
            if (nativeWithRawContinuation && !roundedUp) {
                finish();
                return false;
            }
            auto placement = native->player().launchAt(static_cast<double>(tick),static_cast<double>(action.cue.tick));
            const Candidate* nativeOwner = nullptr;
            if (roundedUp && !idleNative) {
                nativeOwner = pinnedCandidate(clockSample_,action.track,action.clip);
                if (!nativeOwner || !nativeOwner->source || nativeOwner->source->pcm.warpPageReader() != native ||
                    driver.retainedCount_ == driver.retained_.size() || driver.findRetained(action.track,driver.retainedCount_)) {
                    finish();
                    return false;
                }
                const auto view = beforeClock_->view();
                const auto* outgoingPcm = beforeClock_->clip(action.outgoingClip);
                const auto* oldPlayer = outgoingPcm ? outgoingPcm->warpPlayer() : nullptr;
                const auto anchor = driver.launcher_.nativeAnchor(action.track,action.outgoingClip,action.outgoingRun);
                const auto before = std::ranges::find(view.slots,action.outgoingClip,&LaunchSlot::clip);
                const auto after = std::ranges::find(candidateView.slots,action.clip,&LaunchSlot::clip);
                if (!oldPlayer || !anchor || before == view.slots.end() || after == candidateView.slots.end() ||
                    before->startTick != after->startTick || before->endTick != after->endTick ||
                    before->track != action.track || after->track != action.track) {
                    finish();
                    return false;
                }
                const auto oldGeometry = oldPlayer->linearRePitchExtent(before->endTick);
                const auto newGeometry = native->player().linearRePitchExtent(after->endTick);
                const auto oldPlacement = oldPlayer->launchAt(static_cast<double>(anchor->first),static_cast<double>(anchor->second));
                const auto phase = oldPlayer->sourcePhaseAt(oldPlacement,clockSample_);
                if (!oldGeometry || oldGeometry != newGeometry || !phase ||
                    *phase < static_cast<double>(after->startTick) || *phase >= static_cast<double>(after->endTick)) {
                    finish();
                    return false;
                }
                placement = native->player().launchAtFrame(clockSample_,*phase,after->endTick);
            } else if (sampledTick > tick || newSampledTick != sampledTick) {
                finish();
                return false;
            }
            if (!placement || placement.firstFrame != clockSample_ || placement.endFrame < clockSample_ + candidate.frames ||
                !native->reserveCue({placement,clockSample_},candidate.frames,{})) {
                finish();
                return false;
            }
            ranges.warpCuePages = native;
            ranges.cueClip = action.clip;
            ranges.timedWarpCueTick = action.cue.tick;
            if (nativeOwner) {
                ranges.timedWarpPlacement = {placement.sourceOrigin,placement.firstFrame,placement.endFrame};
                ranges.timedWarpOutgoingRun = action.outgoingRun;
                ranges.timedWarpOwner = nativeOwner;
            }
            continue;
        }
        auto* reader = pcm ? pcm->pageReader() : nullptr;
        auto leaseFrames = candidate.frames;
        if (action.kind == TimedSceneActionKind::Continue) {
            const auto* before = outgoing.pinnedCandidate(clockSample_-1,action.track,action.clip);
            const auto* after = pinnedCandidate(clockSample_,action.track,action.clip);
            const auto* oldPcm = beforeClock_->clip(action.clip);
            const auto* retained = driver.retainedFor(action.track,action.clip,action.outgoingRun);
            if (!reader || !before || !after || !oldPcm || oldPcm->pageReader() != reader ||
                !samePinnedShape(before->slot,after->slot) || outgoing.gainRevision() != gainRevision() ||
                (retained && (!samePinnedShape(retained->slot,before->slot) ||
                              retained->source->pcm.pageReader() != reader)) ||
                action.cue.physicalFrame < before->slot.physicalStartFrame ||
                action.cue.physicalFrame - before->slot.physicalStartFrame > before->slot.physicalFrames) {
                finish();
                return false;
            }
            // A non-looping run can end inside this suffix. The Launcher
            // already closes it at its exclusive physical End.
            const auto elapsed = action.cue.physicalFrame - before->slot.physicalStartFrame;
            const auto remaining = before->slot.physicalFrames - elapsed;
            if (remaining == 0) {
                // A paired cut with a sole Start requires an active continuation.
                if (!workerWithPairedRaw && !nativeWithRawContinuation) continue;
                finish();
                return false;
            }
            leaseFrames = static_cast<std::int32_t>(std::min<std::int64_t>(leaseFrames,remaining));
        } else if ((action.outgoingRun == 0) != (action.outgoingClip == 0) || action.outgoingClip == action.clip) {
            finish();
            return false;
        }
        if (!reader || ranges.cuePages || action.cue.physicalFrame < 0 ||
            !reader->reserveCue(action.clip,action.cue.physicalFrame,leaseFrames,false,false)) {
            finish();
            return false;
        }
        ranges.cuePages = reader;
        ranges.cueClip = action.clip;
        if (action.kind == TimedSceneActionKind::Start) ranges.timedCueFrame = action.cue.physicalFrame;
    }
    return true;
}

void LaunchAudioDriver::abandonSelectedScene(std::uint64_t token) noexcept {
    launcher_.abandonSelectedScene(token);
    if (token > resolvedScene_.load(std::memory_order_relaxed))
        resolvedScene_.store(token,std::memory_order_release);
}

void LaunchAudioRuntime::finish() noexcept {
    active_ = false;
    for (std::size_t index = 0; index < ranges_.size(); ++index) {
        auto& ranges = ranges_.data()[index];
        if (ranges.cuePages) {
            ranges.cuePages->releaseCue(ranges.cueClip);
            ranges.cuePages = nullptr;
            ranges.timedCueFrame = -1;
            ranges.timedWarpCueTick = -1;
        }
        if (ranges.secondWorkerFollowPages) {
            ranges.secondWorkerFollowPages->releaseCue(ranges.secondWorkerFollowClip);
            ranges.secondWorkerFollowPages = nullptr;
        }
        ranges.workerFollowCue = false;
        if (ranges.warpCuePages) {
            ranges.warpCuePages->releaseCue();
            ranges.warpCuePages = nullptr;
            ranges.timedWarpCueTick = -1;
            ranges.timedWarpPlacement = {};
            ranges.timedWarpOutgoingRun = 0;
            ranges.timedWarpOwner = nullptr;
        }
    }
}

void LaunchAudioRuntime::begin(LaunchAudioDriver& driver, LaunchBlock block,
                               const Transport& transport, std::int64_t streamSample,
                               void* observerContext,
                               void (*observer)(void*, const LaunchTransition&, std::int64_t) noexcept,
                               void* sceneObserverContext,
                               void (*sceneObserver)(void*, const LaunchSceneTransition&, std::int64_t) noexcept,
                               LaunchCaptureBuffer* capture, std::uint32_t fixedTempoBpm) noexcept {
    if (active_) finish();
    for (std::size_t index = 0; index < ranges_.size(); ++index) {
        auto& ranges = ranges_.data()[index];
        ranges.size = 0;
        ranges.tailCount = 0;
        ranges.carriedFade.reset();
        ranges.carryFadeAt = -1;
    }
    const auto frames = block.frames;
    active_ = frames > 0 && frames <= maxFrames_ && transport.playing();
    stopEndpointToObserve_.fill(std::nullopt);
    const bool pairedStop = active_ && fixedTempoBpm && stopCapturePair() && driver.tails_.size() >= 2;
    const bool twoTrackStop = active_ && fixedTempoBpm && tracks_.size() == 2 && twoTrackZeroSourceDelay_ &&
        savedFadeTracks_.front() != savedFadeTracks_.back() &&
        !driver.launcher_.hasFadedRun(savedFadeTracks_.front() ? tracks_.back() : tracks_.front());
    stopCaptureBpm_ = active_ && project_->stored() && (tracks_.size() == 1 || twoTrackStop || pairedStop) && !beforeClock_ &&
        !transport.looping() && !block.preparedScene && streamSample >= 0 &&
        streamSample <= std::numeric_limits<std::int64_t>::max()-frames ? fixedTempoBpm : 0;
    stopCaptureFrames_ = stopCaptureBpm_ ? frames : 0;
    stopCaptureRevision_ = transport.revision();
    stopCaptureStreamEnd_ = stopCaptureBpm_ ? streamSample+frames : -1;
    for (auto& observed : observedStopEndpoint_)
        if (observed &&
            (!stopCaptureBpm_ || observed->bpm != stopCaptureBpm_ || !driver.wasPlaying_ ||
             observed->driver != &driver || observed->end.frame != transport.position() ||
             observed->transportRevision != stopCaptureRevision_ || observed->streamEnd != streamSample ||
             driver.nextTimelineSample_ != transport.position() || driver.transportRevision_ != transport.revision()))
            observed.reset();
    if (!active_) {
        driver.suspend();
        return;
    }
    if (const auto cue = std::exchange(pausedRateCue_, std::nullopt);
        cue && driver.launcher_.matchesRunningClip(cue->track,cue->clip,cue->run)) {
        auto* range = trackRanges(cue->track);
        const auto available = static_cast<std::int32_t>(std::min<std::int64_t>(frames,cue->remainder));
        const bool resume = transport.position() == cue->sample && transport.revision() == cue->resumeRevision &&
            !transport.looping() && !transport.streamedFrames();
        if (resume) {
            // A device Play can switch the clock before begin(). Settle
            // gestures that arrived during the hold before the first PCM.
            auto held = block;
            held.sample = cue->sample;
            (void)admitStoppedIngress(driver,held,false,false);
        }
        if (driver.launcher_.matchesRunningClip(cue->track,cue->clip,cue->run)) {
            if (resume && range && cue->reader->reserveCue(cue->clip,cue->sourceFrame,available,false)) {
                range->cuePages = cue->reader;
                range->cueClip = cue->clip;
            } else {
                driver.retirePausedRawOneShot(cue->track,cue->clip,cue->run);
            }
        }
    }
    if (!driver.wasPlaying_ || transport.streamedFrames() == 0) ++driver.pass_;
    driver.wasPlaying_ = true;
    block.incarnation = project_->incarnation();
    if (driver.tailIncarnation_ != block.incarnation) {
        while (driver.retainedCount_ != 0) {
            const auto& retained = driver.retained_.data()[--driver.retainedCount_];
            if (retained.run != 0) driver.retire(retained.source);
        }
        for (std::size_t index = 0; index < driver.tailCount_; ++index)
            driver.retire(driver.tails_.data()[index].pinned);
        driver.tailCount_ = 0;
        driver.tailIncarnation_ = block.incarnation;
        driver.lastMediaBpm_ = 0.0;
        driver.lastMediaRevision_ = 0;
    }
    std::size_t remainingTails = 0;
    for (std::size_t index = 0; index < driver.tailCount_; ++index) {
        auto tail = driver.tails_.data()[index];
        if (addTail(tail, 0, block.frames, capture))
            driver.tails_.data()[remainingTails++] = tail;
        else driver.retire(tail.pinned);
    }
    driver.tailCount_ = remainingTails;
    block.followPass = driver.pass_;
    block.transportRevision = transport.looping() ? std::nullopt : std::optional{transport.revision()};
    const auto* follow = project_->followPlayer();
    block.followActionsEnabled &= follow != nullptr;
    struct Context {
        LaunchAudioRuntime& runtime;
        LaunchAudioDriver& driver;
        const LaunchAudioProject* media;
        const LaunchAudioProject* previousMedia;
        LaunchView view;
        const LaunchBlock& block;
        const LaunchFollowPlayer* follow;
        std::uint64_t incarnation, seed;
        std::int64_t streamSample;
        std::int32_t frames;
        void* observerContext;
        void (*observer)(void*, const LaunchTransition&, std::int64_t) noexcept;
        void* sceneObserverContext;
        void (*sceneObserver)(void*, const LaunchSceneTransition&, std::int64_t) noexcept;
        LaunchCaptureBuffer* capture;
        bool arrangementLoop;
        std::uint32_t fixedTempoBpm;
        std::int32_t offset = 0;
        struct PairedCarry {
            LaunchScheduledCarryCandidate launch;
            LaunchWarpSource* reader = nullptr;
            std::int64_t lastReset = -1, nextReset = -1, period = 0;
            std::uint64_t activeRun = 0;
            bool admitted = false, emitted = false;
        };
        std::array<PairedCarry,2> paired{};
        bool pairStops = false;
        struct ExactStop {
            bool track = false;
            std::uint64_t allRequest = 0;
        };
        std::array<ExactStop,2> exactStops{};
    };
    if (streamSample < 0 || streamSample > std::numeric_limits<std::int64_t>::max() - frames) {
        observer = nullptr;
        sceneObserver = nullptr;
    }
    Context context{*this, driver, project_.get(), nullptr, {}, block, follow, block.incarnation,
        followPassSeed(project_->followSeed(), driver.pass_), streamSample, frames, observerContext, observer,
        sceneObserverContext, sceneObserver, capture, transport.looping(), fixedTempoBpm};
    context.pairStops = pairedStop && observedStopEndpoint_.front() && observedStopEndpoint_.back() &&
        observedStopEndpoint_.front()->reader != observedStopEndpoint_.back()->reader &&
        driver.tailCount_ == 0 && ranges_.front().tailCount == 0 && ranges_.back().tailCount == 0;
    LaunchSink sink{&context, [](void* state, const LaunchSection& section) noexcept {
        auto& call = *static_cast<Context*>(state);
        call.runtime.add(call.driver, *call.media, section, call.block, call.offset, call.capture);
    }, [](void* state, const LaunchTransition& edge) noexcept {
        auto& call = *static_cast<Context*>(state);
        const auto* outgoing = call.media;
        if (call.previousMedia && edge.offset == 0 && edge.oldFramesSinceStart > 0)
            outgoing = call.previousMedia;
        else if (edge.sample > 0)
            outgoing = call.runtime.mediaAt(edge.sample - 1).get();
        const auto planned = std::ranges::find_if(call.paired,[&edge](const auto& item) {
            return item.admitted && item.launch.target->track == edge.track;
        });
        bool carriedReset = false;
        if (planned != call.paired.end()) {
            const auto clip = planned->launch.target->clip;
            if (edge.sample == call.block.sample && edge.oldRun == planned->launch.outgoingRun &&
                edge.newClip == clip && edge.sourceTick == planned->launch.cue.tick) {
                planned->activeRun = edge.newRun;
            } else {
                const bool expected = planned->activeRun != 0 && edge.oldRun == planned->activeRun &&
                    edge.oldClip == clip && edge.newClip == clip && edge.newRun != edge.oldRun && edge.oldFade &&
                    edge.sample == planned->nextReset && edge.sourceTick == planned->launch.cue.repeat->sourceTick;
                carriedReset = expected && edge.sample == planned->lastReset;
                planned->activeRun = expected && !carriedReset ? edge.newRun : 0;
                if (expected && !carriedReset) planned->nextReset += planned->period;
            }
            // Only this observed repeat edge can authorize the carried endpoint.
            call.runtime.trackRanges(edge.track)->carryFadeAt = carriedReset ? edge.sample : -1;
        }
        const auto oldCount = call.driver.tailCount_;
        call.runtime.fadeOut(call.driver, *outgoing, edge, call.offset + edge.offset, call.frames, call.capture);
        if (call.pairStops && (edge.explicitImmediateStopTrack || edge.immediateStopAllRequest != 0) &&
            edge.newClip == 0 && edge.oldFade &&
            edge.oldFramesUntilMusicalEnd == 0 && edge.offset == 0 && call.offset == 0) {
            const auto index = call.runtime.stopCaptureIndex(edge.track);
            const auto& observed = *call.runtime.observedStopEndpoint_[index];
            const auto& rendered = call.runtime.ranges_[index];
            if (edge.track == call.runtime.tracks_[index] && observed.clip->clip() == edge.oldClip &&
                observed.run == edge.oldRun && observed.end.frame == edge.sample && rendered.tailCount == 1 &&
                rendered.tails.front().range.pcm == observed.clip && observed.reader == observed.clip->warpPageReader() &&
                observed.end.anchorTick == edge.oldClockAnchorTick &&
                observed.end.anchorSourceTick == edge.oldClockAnchorSourceTick &&
                call.driver.gains_.hasSettledMultiplier(edge.track,edge.oldClip,edge.oldRun,observed.multiplier))
                call.exactStops[index] = {edge.explicitImmediateStopTrack,edge.immediateStopAllRequest};
        }
        if (carriedReset && call.driver.tailCount_ == oldCount + 1) {
            const auto& tail = call.driver.tails_.data()[oldCount];
            planned->emitted = tail.track == edge.track && tail.clip == planned->launch.target->clip &&
                               tail.heldEndpoint.has_value();
        }
        call.driver.retireRun(edge.track,edge.oldRun);
        if (call.capture || call.observer) {
            auto logicalEdge = edge;
            logicalEdge.offset += call.offset;
            if (call.capture) (void)call.capture->append(logicalEdge);
            if (call.observer) call.observer(call.observerContext, logicalEdge, call.streamSample + logicalEdge.offset);
        }
    }, [](void* state, const LaunchTransition& edge) noexcept -> std::optional<LaunchFollowRequest> {
        const auto& call = *static_cast<const Context*>(state);
        if (!call.follow) return std::nullopt;
        const LaunchSlot* sourceSlot=nullptr;
        auto next = call.follow->followOnLaunch(edge,call.view,call.incarnation,call.block.followActionsEnabled,call.seed,sourceSlot);
        if (next && next->linked && next->physicalLaps == 0 && next->request.clip) {
            const auto* source = call.media->clip(edge.newClip);
            const auto* target = call.media->clip(*next->request.clip);
            if (source && sourceSlot && target && target->pageReader() && target->stereoOutput() &&
                (!source->pageReader() || source->pageReader() == target->pageReader()) &&
                !target->followsTempo() && needsWorkerCueLease(*target) && target->rate()==source->rate() &&
                call.fixedTempoBpm!=0 && call.fixedTempoBpm==call.media->bpm() &&
                !call.runtime.beforeClock_ && !call.arrangementLoop && next->request.track && next->request.scene &&
                nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target->clip())) {
                const auto key=std::pair{*next->request.track,*next->request.scene};
                const auto linked=std::ranges::lower_bound(call.view.slots,key,{},[](const LaunchSlot& slot) {
                    return std::pair{slot.track,slot.scene};
                });
                if (linked!=call.view.slots.end() && std::pair{linked->track,linked->scene}==key && linked->clip==target->clip()) {
                    if (const auto lap=exactPreparedRawFollow(*source,*sourceSlot,*linked,edge,call.block,next->tick,call.fixedTempoBpm)) {
                        next->minimumMusicalLapTicks=*lap;
                        next->nativeAuthority={call.media->pcmRevision(),edge.newRun,edge.newClip};
                        return next;
                    }
                }
            }
            // A fixed bank can forecast the wrapped musical phase. Keep the
            // original path when a prepared clock pair or Arrangement wrap
            // can rebase the pending deadline.
            const auto* native = target ? nativeMusicalCueTarget(*target,call.view,next->request,call.runtime.maxFrames_) : nullptr;
            const auto* targetWarp = native ? target->warpPlayer() : nullptr;
            const auto* sourceWarp = source ? source->warpPlayer() : nullptr;
            const bool dynamicNative = targetWarp && !targetWarp->hasConstantClock();
            bool exactAuthoredGrid = !dynamicNative;
            if (dynamicNative && sourceWarp && !source->usesPages() && sourceWarp->isRePitch() &&
                !sourceWarp->hasConstantClock() && native->quantization == LaunchQuantization::Quarter) {
                if (const auto grid = launch_quantize::nextGridTick(std::max(next->tick,edge.tick),
                        LaunchQuantization::Quarter,call.block.meters)) {
                    const auto frame = call.block.sampleAtTick(call.block.clock,*grid);
                    exactAuthoredGrid = sourceWarp->ownsExactSteppedGrid(*grid,frame) &&
                        targetWarp->ownsExactSteppedGrid(*grid,frame);
                }
            }
            if (exactAuthoredGrid && !call.runtime.beforeClock_ && !call.arrangementLoop && source &&
                (source->followsTempo() || source->latencySamples() > 0) && target &&
                (needsWorkerCueLease(*target) || (native &&
                    nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target->clip())))) {
                // Shorter laps can put two adjacent wraps on one sample.
                // For a step use the native reader's entire clock bound.
                if (dynamicNative) {
                    if (const auto bound = sourceWarp->maximumWholeClockTicksPerFrame()) {
                        next->minimumMusicalLapTicks = *bound;
                        next->nativeAuthority = {call.media->pcmRevision(),edge.newRun,edge.newClip};
                    }
                } else {
                    const auto ticksPerSample = static_cast<long double>(call.media->bpm()) * textproj::kPPQ /
                        (60.0L * source->rate());
                    next->minimumMusicalLapTicks = static_cast<std::int64_t>(std::ceil(ticksPerSample));
                    next->recheckNativeLoopCue = native && native->loopEndTick > native->loopStartTick;
                }
            }
        }
        return next;
    }, [](void* state, const LaunchTrackStatus& track, const LaunchSourceCue::ScheduledRepeat* repeat) noexcept {
        const auto& call = *static_cast<const Context*>(state);
        call.driver.trackSourceStatus(track);
        if (!track.queued.legatoSourceTick) return;
        const auto due = call.block.sampleAtTick(call.block.clock, track.queued.tick);
        const auto& media = *call.runtime.mediaAt(due);
        if (&media != call.media) return;
        const auto* clip = media.clip(track.queued.clip);
        if (clip && clip->followsTempo()) {
            const LaunchWarpPosition cue{due,track.queued.tick,*track.queued.legatoSourceTick};
            NativeCueWraps wraps{};
            const auto slots = call.view.slots;
            const auto slot = std::ranges::lower_bound(slots,std::pair{track.track,track.queued.scene},{},
                [](const LaunchSlot& item) noexcept { return std::pair{item.track,item.scene}; });
            const auto* nativePages = clip->warpPageReader();
            if (nativePages && !nativePages->wholeSourceFitsPageCache() && slot != slots.end() &&
                slot->clip == track.queued.clip &&
                nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),slot->clip)) {
                const auto stableClock = !call.runtime.beforeClock_ && !call.arrangementLoop &&
                    slot->track == track.track && slot->scene == track.queued.scene;
                if (slot->mode != LaunchMode::Repeat) {
                    wraps = stableClock ? nativeCueWrapsWithConstantLap(call.block,*slot,cue,call.runtime.maxFrames_,
                        *nativePages,call.fixedTempoBpm,clip->rate(),LaunchCueAdmission::Scheduled)
                        : nativeCueWraps(call.block,*slot,cue,call.runtime.maxFrames_);
                } else if (repeat && stableClock) {
                    const LaunchSourceCue source{cue.anchorSourceTick,-1,*repeat};
                    auto planned = nativeCueRepeatWithIntegralPeriod(call.block,*slot,cue,call.runtime.maxFrames_,
                        source,true,*nativePages,call.fixedTempoBpm,clip->rate());
                    if (planned.demandFrames > 0) wraps = planned;
                }
            }
            clip->prefetchWarp(cue,wraps.bounded ? wraps.span() : std::span<const LaunchWarpPosition>{},wraps.demandFrames,
                wraps.stopTailReadAhead ? &*wraps.stopTailReadAhead : nullptr);
        } else if (clip && clip->pageReader()) {
            const auto* rendered = call.runtime.trackRanges(track.track);
            if (rendered && rendered->holdsPagedCue(clip->pageReader(),clip->clip())) return;
            const auto frame = track.queued.legatoSourceFrame ? *track.queued.legatoSourceFrame
                : clip->frameForTick(*track.queued.legatoSourceTick,media.bpm());
            clip->pageReader()->prefetch(clip->clip(),frame);
        }
    }, [](void* state, const LaunchSceneTransition& edge) noexcept {
        const auto& call = *static_cast<const Context*>(state);
        if (edge.preparedToken != 0)
            call.driver.resolvedScene_.store(edge.preparedToken, std::memory_order_release);
        if (call.sceneObserver) {
            auto logicalEdge = edge;
            logicalEdge.offset += call.offset;
            const auto& prepared = call.block.preparedScene;
            if (prepared && edge.preparedToken == prepared->token) {
                logicalEdge.tempoBpm = prepared->tempoBpm;
                logicalEdge.signatureNumerator = prepared->signatureNumerator;
                logicalEdge.signatureDenominator = prepared->signatureDenominator;
            }
            call.sceneObserver(call.sceneObserverContext, logicalEdge, call.streamSample + logicalEdge.offset);
        }
    }, [](void* state, const LaunchSceneTransition& edge) noexcept -> std::optional<LaunchFollowRequest> {
        const auto& call = *static_cast<const Context*>(state);
        if (!call.follow) return std::nullopt;
        const auto next = call.follow->followOnSceneLaunch(edge.scene, edge.tick, edge.ordinal,
            call.incarnation, call.block.followActionsEnabled, call.seed);
        if (next && next->request.scene && call.runtime.sceneClock(*next->request.scene)) return std::nullopt;
        return next;
    }};
    sink.retargeted = [](void* state, const LaunchSlot& previous, const LaunchSlot& next, std::uint64_t run) noexcept {
        static_cast<Context*>(state)->driver.retargetPinnedRun(previous,next,run);
    };
    sink.admitLegatoCue = [](void* state, const LaunchSlot& target, const LaunchSourceCue& cue, std::int64_t tick,
                            std::int32_t offset, LaunchCueAdmission cueAdmission) noexcept {
        auto& call = *static_cast<Context*>(state);
        if (!call.media->stored()) return true;
        for (auto& planned : call.paired) {
            if (!planned.reader || planned.admitted || planned.launch.target->track != target.track) continue;
            const auto fresh = std::ranges::count_if(call.paired,[](const auto& item) {return item.emitted;});
            if (call.driver.tailCount_ == static_cast<std::size_t>(fresh) &&
                cueAdmission == LaunchCueAdmission::Scheduled && offset == 0 && planned.launch.tick == tick &&
                planned.launch.target == &target && cue == planned.launch.cue) {
                call.runtime.trackRanges(target.track)->warpCuePages = planned.reader;
                planned.admitted = true;
                return true;
            }
            planned.reader->releaseCue();
            planned = {};
        }
        const auto physical = target.physicalFrames > 0;
        if (const auto* staged = call.runtime.trackRanges(target.track); staged &&
            call.block.preparedScene && call.block.sample == call.runtime.clockSample_ && offset == 0 &&
            cueAdmission == LaunchCueAdmission::None) {
            if (physical && staged->timedCueFrame >= 0)
                return staged->cuePages && staged->cueClip == target.clip && staged->timedCueFrame == cue.physicalFrame;
            if (!physical && !call.runtime.timedRawPlan_.empty()) {
                const auto* pcm = call.media->clip(target.clip);
                const auto* native = pcm ? pcm->warpPageReader() : nullptr;
                if (native)
                    return staged->warpCuePages == native && staged->cueClip == target.clip &&
                        staged->timedWarpCueTick == cue.tick && call.block.preparedScene->tick == tick;
                if (pcm && pcm->latencySamples() > 0 && pcm->pageReader())
                    return staged->cuePages == pcm->pageReader() && staged->cueClip == target.clip &&
                        staged->timedWarpCueTick == cue.tick && call.block.preparedScene->tick == tick &&
                        staged->timedCueFrame == pcm->frameForTick(cue.tick,call.media->bpm());
            }
        }
        const auto scheduled = cueAdmission == LaunchCueAdmission::Scheduled;
        const auto linked = cueAdmission == LaunchCueAdmission::Linked;
        const auto musicalLinked = cueAdmission == LaunchCueAdmission::MusicalLinked;
        const auto readyOnly = cueAdmission == LaunchCueAdmission::ReadyOnly || cueAdmission == LaunchCueAdmission::HeldRepeat;
        if (physical ? !needsCueLease(target,static_cast<std::uint32_t>(call.block.sampleRate))
                     : !scheduled && !linked && !musicalLinked && !readyOnly) return true;
        if (musicalLinked && !physical && (call.runtime.beforeClock_ || call.arrangementLoop)) return true;
        const auto* pcm = call.media->clip(target.clip);
        const auto nativeImmediate = cueAdmission == LaunchCueAdmission::ReadyOnly;
        const auto nativeRepeat = cueAdmission == LaunchCueAdmission::HeldRepeat ||
            (target.mode == LaunchMode::Repeat && scheduled && cue.repeat);
        auto* nativePages = pcm ? pcm->warpPageReader() : nullptr;
        const auto nativeLinked = nativePages && !call.runtime.beforeClock_ && !call.arrangementLoop &&
            nativeLinkedTarget(target,*nativePages,cueAdmission,call.runtime.maxFrames_);
        if (nativePages && (scheduled || nativeImmediate || nativeRepeat || nativeLinked) &&
            (nativeRepeat ? target.mode == LaunchMode::Repeat
            : target.mode != LaunchMode::Repeat && (nativeImmediate || !nativePages->wholeSourceFitsPageCache()))) {
            // Arrangement wraps, prepared scenes and Follow Actions can
            // add another placement before this block's overlay. Their
            // launches keep the usual reader path.
            if (call.offset + call.block.frames != call.frames ||
                !nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target.clip))
                return true;
            auto* rendered = call.runtime.trackRanges(target.track);
            if (!rendered || rendered->cuePages || rendered->warpCuePages) return true;
            const auto sameReader = [nativePages](const Range& range) noexcept {
                return range.pcm && range.pcm->warpPageReader() == nativePages;
            };
            for (std::size_t index = 0; index < rendered->size; ++index)
                if (sameReader(rendered->items.data()[index])) return true;
            for (std::size_t index = 0; index < rendered->tailCount; ++index)
                if (sameReader(rendered->tails.data()[index].range)) return true;
            const auto remaining = call.frames - call.offset - offset;
            const LaunchWarpPosition position{call.block.sample + offset,tick,cue.tick};
            if (nativeLinked && musicalLinked && !exactDynamicMusicalCue(call.block,nativePages->player(),position))
                return false;
            // For Linked loops use the same full window as the forecast.
            // A shorter due slice could cross fewer wraps and calculate
            // a different union of source pages.
            const auto linkedLoop = nativeLinked && target.loopEndTick > target.loopStartTick;
            const auto cueFrames = linkedLoop ? call.runtime.maxFrames_ : remaining;
            const auto stableClock = !call.runtime.beforeClock_ && !call.arrangementLoop;
            const auto fixedScheduled = scheduled && stableClock;
            const auto scheduledBeatsEndpoint = call.runtime.tracks_.size() == 1 &&
                pcm->latencySamples() == 0 && nativePages->player().isBeats();
            const auto scheduledTextureEndpoint = call.runtime.tracks_.size() == 1 &&
                pcm->latencySamples() == 0 && nativePages->player().isTexture();
            const auto scheduledOneShotFade = target.fade && nativeRepeat && fixedScheduled &&
                target.loopEndTick <= target.loopStartTick && call.media->stored() &&
                (nativePages->player().isRePitch() || scheduledBeatsEndpoint || scheduledTextureEndpoint);
            const auto canCarryFade = target.fade && (cueAdmission == LaunchCueAdmission::HeldRepeat || scheduledOneShotFade) &&
                pcm->stereoOutput() && stableClock && call.offset == 0 && call.block.frames == call.frames &&
                call.runtime.hasCarriedFadeCapacity(call.driver,*rendered);
            const auto wraps = nativeRepeat
                ? stableClock ? nativeCueRepeatWithIntegralPeriod(call.block,target,position,cueFrames,cue,
                    scheduled,*nativePages,call.fixedTempoBpm,pcm->rate(),canCarryFade)
                    : nativeCueRepeat(call.block,target,position,cueFrames,cue,scheduled)
                : (linkedLoop || nativeImmediate || fixedScheduled) ? nativeCueWrapsWithConstantLap(call.block,target,position,cueFrames,*nativePages,
                                                 call.fixedTempoBpm,pcm->rate(),cueAdmission)
                             : nativeCueWraps(call.block,target,position,cueFrames);
            if (!wraps.bounded) return !(musicalLinked && linkedLoop);
            const auto demandFrames = wraps.demandFrames > 0 ? wraps.demandFrames : cueFrames;
            if (!pcm->reserveWarpCue(position,demandFrames,wraps.span(),wraps.endAtFirstWrap)) return false;
            rendered->warpCuePages = nativePages;
            rendered->carryFadeAt = wraps.carryFadeAt;
            return true;
        }
        if (!pcm) return !physical;
        auto* pages = pcm->pageReader();
        if (!pages || (!physical && !needsWorkerCueLease(*pcm))) return true;
        const auto frame = physical ? cue.physicalFrame : pcm->frameForTick(cue.tick,call.media->bpm());
        if (cueAdmission == LaunchCueAdmission::None || (physical && musicalLinked) || frame < 0) return false;
        auto* rendered = call.runtime.trackRanges(target.track);
        if (!rendered || rendered->warpCuePages || rendered->holdsPagedCue(pages,target.clip)) return false;
        // A short inherited one-shot can reach its own natural End before
        // this callback renders either range. Distinct aligned sources can
        // retain one more Follow cue under the same fixed clock.
        const bool workerFollow = musicalLinked && !physical && !target.fade && !cue.repeat &&
            target.mode == LaunchMode::Trigger && target.loopEndTick <= target.loopStartTick &&
            !call.runtime.beforeClock_ && !call.arrangementLoop && call.offset == 0 &&
            call.block.frames == call.frames && call.fixedTempoBpm == call.media->bpm() &&
            (!call.block.preparedScene || call.block.preparedScene->token <= call.driver.performedSceneToken());
        if (rendered->cuePages && (!rendered->workerFollowCue || !workerFollow || rendered->secondWorkerFollowPages))
            return false;
        // An earlier range on this source could trim the new reservation
        // before the due range reads it. Admit only an idle reader here.
        const auto sameReader = [pages,clip=target.clip](const Range& range) noexcept {
            return range.pcm && range.pcm->pageReader() == pages && range.pcm->clip() == clip;
        };
        for (std::size_t index = 0; index < rendered->size; ++index)
            if (sameReader(rendered->items.data()[index])) return false;
        for (std::size_t index = 0; index < rendered->tailCount; ++index)
            if (sameReader(rendered->tails.data()[index].range)) return false;
        // The exact slice can end earlier than its maximum at a timeline
        // wrap or phase change; reserve the outer callback's remaining PCM.
        const auto remaining = call.frames - call.offset - offset;
        if (physical) {
            const auto requestAhead = scheduled || linked;
            if (!pages->reserveCue(target.clip,frame,remaining,requestAhead,
                                   cueAdmission == LaunchCueAdmission::HeldRepeat)) return false;
        } else {
            const auto sample = call.block.sample + offset;
            const auto sliced = remaining > call.block.frames - offset;
            const auto wrapsInBlock = [&](std::int64_t at, std::int64_t phase) noexcept {
                if (target.loopEndTick <= target.loopStartTick) return false;
                const auto lap = std::min(target.loopEndTick - phase,std::numeric_limits<std::int64_t>::max() - at);
                const auto end = call.block.sampleAtTick(call.block.clock,at + lap);
                // Keep the loop head ready across a driver slice boundary
                // and when fixed-clock rounding lands a frame early at End.
                return sliced || end - sample <= remaining + 1;
            };
            auto wrap = wrapsInBlock(tick,cue.tick);
            std::optional<std::int64_t> restart;
            auto restartInBlock = false;
            if (cue.repeat) {
                restart = pcm->frameForTick(cue.repeat->sourceTick,call.media->bpm());
                const auto due = call.block.sampleAtTick(call.block.clock,cue.repeat->tick);
                // A later slice can rebase the pending deadline at an Arrangement wrap.
                restartInBlock = sliced || std::max(sample + 1,due) - sample < remaining;
                if (restartInBlock) wrap |= wrapsInBlock(cue.repeat->tick,cue.repeat->sourceTick);
            }
            std::array<std::int64_t,kMaximumLaunchWarpCueWraps> wrapOffsets{};
            std::optional<LaunchPagedAudio::WorkerLoopCue> loopCue;
            if (wrap && !sliced && call.offset == 0 && !restart && !target.fade && target.mode != LaunchMode::Repeat &&
                (scheduled || linked || musicalLinked) && !call.runtime.beforeClock_ && !call.arrangementLoop &&
                nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target.clip)) {
                const auto projected = nativeCueWraps(call.block,target,{sample,tick,cue.tick},remaining);
                if (projected.bounded && projected.count >= 2) {
                    for (std::size_t i = 0; i < projected.count; ++i)
                        wrapOffsets[i] = projected.positions[i].frame - sample;
                    loopCue = LaunchPagedAudio::WorkerLoopCue{pcm->frameForTick(target.loopStartTick,call.media->bpm()),
                        {wrapOffsets.data(),projected.count}};
                } else if (!projected.bounded && projected.count == wrapOffsets.size() &&
                           call.fixedTempoBpm == call.media->bpm()) {
                    const auto integral = constantCueLoop(call.block,target,{sample,tick,cue.tick},remaining,
                                                          call.fixedTempoBpm,pcm->rate());
                    if (integral)
                        loopCue = LaunchPagedAudio::WorkerLoopCue{pcm->frameForTick(target.loopStartTick,call.media->bpm()),
                            {},integral->firstWrap,integral->lapFrames};
                }
            }
            std::optional<LaunchPagedAudio::WorkerRepeatCue> repeatCue;
            if (scheduled && restartInBlock && !sliced && call.offset == 0 &&
                target.loopEndTick <= target.loopStartTick && !target.fade &&
                !call.runtime.beforeClock_ && !call.arrangementLoop &&
                nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target.clip)) {
                const auto resets = nativeCueRepeat(call.block,target,{sample,tick,cue.tick},remaining,cue,true);
                if (resets.bounded && resets.count >= 2) {
                    const auto cut = sample + remaining;
                    const auto inheritedFrames = resets.positions.front().frame - sample;
                    auto savedStartFrames = cut - resets.positions[resets.count-1].frame;
                    for (std::size_t i = 1; i < resets.count; ++i)
                        savedStartFrames = std::max(savedStartFrames,resets.positions[i].frame - resets.positions[i-1].frame);
                    repeatCue = LaunchPagedAudio::WorkerRepeatCue{static_cast<std::int32_t>(inheritedFrames),
                        static_cast<std::int32_t>(savedStartFrames)};
                }
            }
            if (!pages->reserveWorkerCue(target.clip,frame,remaining,wrap,restart,restartInBlock,loopCue,repeatCue))
                return false;
        }
        if (rendered->cuePages) {
            rendered->secondWorkerFollowPages = pages;
            rendered->secondWorkerFollowClip = target.clip;
        } else {
            rendered->cuePages = pages;
            rendered->cueClip = target.clip;
            rendered->workerFollowCue = workerFollow;
        }
        return true;
    };
    sink.prefetchLinkedLegato = [](void* state, const LaunchSlot& target, const LaunchLegatoForecast& forecast) noexcept {
        const auto& call = *static_cast<const Context*>(state);
        if (call.runtime.mediaAt(forecast.sample).get() != call.media) return;
        const auto* clip = call.media->clip(target.clip);
        if (!clip) return;
        if (const auto* native = clip->warpPageReader()) {
            if (!call.runtime.beforeClock_ && !call.arrangementLoop &&
                nativeLinkedTarget(target,*native,forecast.admission,call.runtime.maxFrames_) && !native->wholeSourceFitsPageCache() &&
                nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target.clip)) {
                const LaunchWarpPosition position{forecast.sample,forecast.tick,forecast.cue.tick};
                if (forecast.admission == LaunchCueAdmission::MusicalLinked &&
                    !exactDynamicMusicalCue(call.block,native->player(),position)) return;
                const auto wraps = nativeCueWrapsWithConstantLap(call.block,target,position,call.runtime.maxFrames_,*native,
                                                     call.fixedTempoBpm,clip->rate(),forecast.admission);
                if (wraps.bounded) clip->prefetchWarp(position,wraps.span(),wraps.demandFrames);
            }
            return;
        }
        if (!clip->pageReader()) return;
        const auto& cue = forecast.cue;
        const auto physical = target.physicalFrames > 0;
        if (physical ? !needsCueLease(target,clip->rate())
                     : !needsWorkerCueLease(*clip)) return;
        const auto* rendered = call.runtime.trackRanges(target.track);
        if (rendered && rendered->holdsPagedCue(clip->pageReader(),target.clip)) return;
        const auto frame = physical ? cue.physicalFrame : clip->frameForTick(cue.tick,call.media->bpm());
        clip->pageReader()->prefetch(target.clip,frame);
    };
    sink.legacyRawAnchor = [](void* state, std::int64_t clip, std::int64_t tick) noexcept {
        const auto& call = *static_cast<const Context*>(state);
        const auto* pcm = call.media->clip(clip);
        return pcm && (pcm->residentRawPcm() || pcm->legacyPageSource()) ? pcm->frameForTick(tick,call.media->bpm()) : -1;
    };
    sink.supportsNativeLoopCue = [](void* state, const LaunchSlot& target) noexcept {
        const auto& call = *static_cast<const Context*>(state);
        if (call.runtime.beforeClock_ || call.arrangementLoop || target.loopEndTick <= target.loopStartTick ||
            !nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target.clip)) return false;
        const auto* pcm = call.media->clip(target.clip);
        const auto* pages = pcm ? pcm->warpPageReader() : nullptr;
        return pages && !pages->wholeSourceFitsPageCache() &&
            nativeLinkedTarget(target,*pages,LaunchCueAdmission::MusicalLinked,call.runtime.maxFrames_);
    };
    sink.timedNativePlacement = [](void* state, const LaunchSlot& target, std::uint64_t outgoingRun,
           std::uint64_t incomingRun, std::int64_t sample) noexcept -> LaunchPcmPlacement {
        auto& call = *static_cast<Context*>(state);
        const auto* ranges = call.runtime.trackRanges(target.track);
        if (!ranges || ranges->cueClip != target.clip || ranges->timedWarpOutgoingRun != outgoingRun ||
            ranges->timedWarpPlacement.first != sample || !ranges->timedWarpOwner) return {};
        call.driver.retainNativeRun(target,incomingRun,call.incarnation,call.runtime.gainRevision(),
                                   *ranges->timedWarpOwner->source);
        return ranges->timedWarpPlacement;
    };
    sink.keepsNativePlacement = [](void* state,std::int64_t track,std::int64_t clip,std::uint64_t run,bool continuous) noexcept {
        auto& liveDriver = static_cast<Context*>(state)->driver;
        const auto* entry = liveDriver.retainedFor(track,clip,run);
        if (!entry || !entry->source->pcm.warpPageReader()) return false;
        if (!continuous) liveDriver.retireRun(track,run);
        return continuous;
    };
    sink.stagePairedScheduledCarry = [](void* state,std::span<const LaunchScheduledCarryCandidate,2> pair) noexcept {
        auto& call = *static_cast<Context*>(state);
        auto& runtime = call.runtime;
        if (runtime.beforeClock_ || call.arrangementLoop || call.offset || call.block.frames != call.frames ||
            !call.media->stored() || runtime.tracks_.size() != 2 || !runtime.twoTrackZeroSourceDelay_ ||
            call.driver.tails_.size() < 2 || call.driver.tailCount_ != 0) return;
        struct Ready {
            const LaunchAudioClip* clip = nullptr;
            LaunchWarpSource* reader = nullptr;
            LaunchWarpPosition position;
            NativeCueWraps wraps;
            std::int64_t firstReset = -1, period = 0;
        };
        std::array<Ready,2> ready;
        for (std::size_t i=0; i<ready.size(); ++i) {
            const auto& launch = pair[i];
            const auto& target = *launch.target;
            auto* ranges = runtime.trackRanges(target.track);
            const auto* clip = call.media->clip(target.clip);
            auto* reader = clip ? clip->warpPageReader() : nullptr;
            // A prior tail can finish inside this block and remain only in its track ranges.
            if (!ranges || ranges->tailCount || ranges->cuePages || ranges->warpCuePages ||
                !reader || (i && reader == ready.front().reader) || clip->latencySamples() != 0 ||
                !clip->stereoOutput() || !reader->player().isRePitch() ||
                !nativeCueClockStable(call.block,call.follow,call.driver.performedSceneToken(),target.clip))
                return;
            const LaunchWarpPosition position{call.block.sample,launch.tick,launch.cue.tick};
            const auto wraps = nativeCueRepeatWithIntegralPeriod(call.block,target,position,call.frames,launch.cue,
                true,*reader,call.fixedTempoBpm,clip->rate(),true);
            if (!wraps.bounded || wraps.carryFadeAt < 0 || (i && wraps.carryFadeAt != ready.front().wraps.carryFadeAt))
                return;
            const auto& repeat = *launch.cue.repeat;
            const auto first = call.block.sampleAtTick(call.block.clock,repeat.tick);
            const auto following = call.block.sampleAtTick(call.block.clock,repeat.followingTick);
            if (first <= call.block.sample || following <= first || first > wraps.carryFadeAt ||
                (wraps.carryFadeAt-first) % (following-first) != 0) return;
            ready[i] = {clip,reader,position,wraps,first,following-first};
        }
        // Hold both leases locally. Admission transfers each one to its track.
        const auto reserve = [&call](const Ready& item) noexcept {
            const auto& wraps = item.wraps;
            const auto demand = wraps.demandFrames > 0 ? wraps.demandFrames : call.frames;
            return item.clip->reserveWarpCue(item.position,demand,wraps.span(),wraps.endAtFirstWrap);
        };
        if (!reserve(ready.front())) return;
        if (!reserve(ready.back())) {
            ready.front().reader->releaseCue();
            return;
        }
        for (std::size_t i=0; i<ready.size(); ++i) {
            const auto& staged = ready[i];
            call.paired[i] = {pair[i],staged.reader,staged.wraps.carryFadeAt,staged.firstReset,staged.period};
        }
    };
    sink.currentNativeFollowBank = [](void* raw,const NativeLinkedFollowAuthority& authority) noexcept {
        const auto& call = *static_cast<Context*>(raw);
        if (call.runtime.beforeClock_ || call.arrangementLoop || call.media->pcmRevision()!=authority.pcmRevision) return false;
        const auto* source=call.media->clip(authority.sourceClip);
        if (!source || source->followsTempo()) return source!=nullptr;
        const bool sameSourceEdit=call.driver.hasSourceEdit() &&
            call.driver.sourceEdit_.address.clip==authority.sourceClip &&
            call.driver.sourceEdit_.address.run==authority.run;
        const auto* pages = source->pageReader();
        return call.fixedTempoBpm!=0 && call.fixedTempoBpm==call.media->bpm() && !sameSourceEdit &&
            (!pages || pages->retainedRawFollowWindow(authority.sourceClip));
    };
    sink.rawSourceTickAfterBankChange =
        [](void* state, std::int64_t clip, std::int64_t oldAnchor, std::int64_t elapsed) noexcept
            -> std::optional<std::int64_t> {
        const auto& call = *static_cast<const Context*>(state);
        const auto* before = call.previousMedia ? call.previousMedia->clip(clip) : nullptr;
        const auto* after = call.media->clip(clip);
        if (!before || !after || elapsed < 0) return std::nullopt;
        const auto oldFrame = before->frameForTick(oldAnchor, call.previousMedia->bpm());
        if (oldFrame < 0 || oldFrame > std::numeric_limits<std::int64_t>::max() - elapsed) return std::nullopt;
        const auto tick = after->tickForFrame(oldFrame + elapsed, call.media->bpm());
        return tick >= 0 ? std::optional{tick} : std::nullopt;
    };
    while (context.offset < frames) {
        block.sample = transport.sampleAt(context.offset);
        block.frames = static_cast<std::int32_t>(transport.contiguousFrames(context.offset, frames - context.offset));
        const auto* bank = tempoBankAt(tempoBanks_,block.sample);
        if (bank && bank + 1 != tempoBanks_.data() + tempoBanks_.size())
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(block.frames, (bank+1)->startSample - block.sample));
        block.arrangementWrap = transport.looping() && block.sample == transport.loopBegin() &&
            (context.offset > 0 || (driver.transportRevision_ == transport.revision() &&
                driver.nextTimelineSample_ == transport.loopEnd() && driver.loopBegin_ == transport.loopBegin() &&
                driver.loopEnd_ == transport.loopEnd()));
        if (block.frames <= 0)
            break;
        if (capture && capture->capturesPcm()) {
            if (block.sample <= std::numeric_limits<std::int64_t>::max() - block.frames)
                capture->notePcmTimeline(block.sample, block.sample + block.frames);
            else capture->markPcmDiscontinuity();
        }
        context.media = bank ? bank->media.get() : project_.get();
        // Keeping the previous bank's metadata in the pinned graph also lets
        // a stop or replacement fade out the old source after a seek.
        context.previousMedia = context.media->bpm() != driver.lastMediaBpm_
            ? mediaByRevision(driver.lastMediaRevision_) : nullptr;
        block.reanchorAudioSources = context.previousMedia != nullptr;
        context.view = context.media->view();
        context.view.tracks = tracks_;
        if (!driver.launcher_.idleClockFrozen(block)) {
            // The frozen clock prefix defers source replacement just like
            // launch, region and gain ingress.
            if (context.offset == 0) driver.beginSourceCallback();
            driver.beginSourceSlice(block,*context.media,tracks_);
            driver.gains_.begin(block, tracks_, gainRevision(), &driver,
                [](const void* raw, std::int64_t track, std::int64_t clip, std::uint64_t run) noexcept {
                    const auto* retained = static_cast<const LaunchAudioDriver*>(raw)->retainedFor(track,clip,run);
                    return retained ? retained->gainRevision : std::uint64_t{0};
                });
        }
        if (!driver.launcher_.process(block, context.view, sink))
            break;
        driver.lastMediaBpm_ = context.media->bpm();
        driver.lastMediaRevision_ = context.media->pcmRevision();
        context.offset += block.frames;
        driver.nextTimelineSample_ = block.sample + block.frames;
        driver.loopBegin_ = transport.loopBegin();
        driver.loopEnd_ = transport.loopEnd();
        driver.transportRevision_ = transport.revision();
    }
    for (const auto& planned : context.paired)
        if (planned.reader && !planned.admitted) planned.reader->releaseCue();
    if (pairedStop) {
        const auto& first = context.exactStops.front();
        const auto& second = context.exactStops.back();
        const bool sameBroadcast = first.allRequest != 0 && first.allRequest == second.allRequest;
        if ((first.track && second.track) || sameBroadcast)
            attachPairedStopEndpoints(driver);
        // Only a complete pair of candidates can supply the next Stop.
        if (!stopEndpointToObserve_.front() || !stopEndpointToObserve_.back() ||
            driver.tailCount_ != 0 || ranges_.front().tailCount != 0 || ranges_.back().tailCount != 0)
            stopEndpointToObserve_.fill(std::nullopt);
    } else if (tracks_.size() == 2) {
        const auto track = stopCaptureTrack();
        auto& candidate = stopEndpointToObserve_[stopCaptureIndex(track)];
        if (candidate && !hasCarriedFadeCapacity(driver,*trackRanges(track))) candidate.reset();
    }
    observedStopEndpoint_.fill(std::nullopt);
}

bool LaunchAudioRuntime::hasScene(std::int64_t scene) const noexcept {
    const auto scenes = project_->view().scenes;
    return std::binary_search(scenes.begin(), scenes.end(), scene);
}

bool LaunchAudioRuntime::addTail(LaunchAudioDriver::Tail& tail, std::int32_t offset,
                                std::int32_t frames, LaunchCaptureBuffer* capture) noexcept {
    if (frames <= 0 || tracks_.empty()) return false;
    const auto* media = mediaByRevision(tail.media);
    if (!tail.pinned && !media) return false;
    const auto* pcm = tail.pinned ? &tail.pinned->pcm : media->clip(tail.clip);
    if (!pcm) return false;
    const auto duration = launchFadeFrames(pcm->rate());
    if (tail.elapsed >= duration) return false;
    const auto* ids = tracks_.data();
    const auto* end = ids + tracks_.size();
    const auto* track = std::lower_bound(ids, end, tail.track);
    if (track == end || *track != tail.track) return false;
    auto& ranges = ranges_.data()[track - ids];
    if (ranges.tailCount >= ranges.tails.size()) return false;
    const auto source = tail.sourceFrame + std::min(tail.elapsed,
        std::numeric_limits<std::int64_t>::max() - std::max<std::int64_t>(0, tail.sourceFrame));
    const auto length = static_cast<std::int32_t>(std::min<std::int64_t>(frames, duration - tail.elapsed));
    auto warp = tail.warp;
    warp.frame += std::min(tail.elapsed, std::numeric_limits<std::int64_t>::max()-warp.frame);
    // The driver compacts its tail vector before overlay. Keep this callback's
    // sample value with the render index, independent of the driver's slots.
    if (tail.heldEndpoint && !ranges.carriedFade)
        ranges.carriedFade = TrackRanges::CarriedFade{ranges.tailCount,*tail.heldEndpoint};
    ranges.tails.data()[ranges.tailCount++] = {
        {offset, length, pcm, source, tail.velocity, tail.elapsed, warp, tail.sourceEndFrame}, tail.fadeInAtExit};
    if (capture && tail.velocity != 0.0f && tail.fadeInAtExit != 0 && pcm->frames() != 0)
        capture->markFadeTail();
    tail.elapsed += length;
    return tail.elapsed < duration;
}

void LaunchAudioRuntime::fadeOut(LaunchAudioDriver& driver, const LaunchAudioProject& media, const LaunchTransition& edge,
                                 std::int32_t offset, std::int32_t frames, LaunchCaptureBuffer* capture) noexcept {
    if (!edge.oldFade || offset < 0 || offset >= frames) return;
    const auto* retained = driver.retainedFor(edge.track,edge.oldClip,edge.oldRun);
    const bool outgoingBankChanged = mediaAt(edge.sample).get() != &media;
    const auto* declared = retained ? pinnedCandidate(media,edge.track,edge.oldClip) : nullptr;
    auto* pinned = declared && samePinnedShape(retained->slot,declared->slot) ? retained->source : nullptr;
    const auto* bankClip = media.clip(edge.oldClip);
    const auto* pcm = pinned ? &pinned->pcm : bankClip;
    if (!pcm) return;
    const auto anchor = edge.oldPhysicalSourceAnchorFrame >= 0 ? edge.oldPhysicalSourceAnchorFrame
        : pcm->frameForTick(edge.oldSourceAnchorTick, media.bpm());
    const auto source = anchor + std::min(edge.oldFramesSinceSourceAnchor,
        std::numeric_limits<std::int64_t>::max() - std::max<std::int64_t>(0, anchor));
    std::int64_t sourceEnd = -1;
    if (const auto aperture = bankClip ? bankClip->legacyAperture() : std::nullopt) {
        // A paired Scene still fades the outgoing prepared bank. Its next
        // block may already be on the incoming clock.
        sourceEnd = aperture->preparedEndFrame;
        if ((aperture->followProjectEnd || edge.oldRawProjectAperture) && !outgoingBankChanged &&
            edge.oldFramesUntilMusicalEnd >= 0)
            sourceEnd = source + std::min(edge.oldFramesUntilMusicalEnd,
                std::numeric_limits<std::int64_t>::max() - std::max<std::int64_t>(0, source));
    }
    LaunchAudioDriver::Tail tail{edge.track, edge.oldClip, source, 0,
        edge.oldFramesSinceStart, edge.oldVelocity * driver.gains_.currentMultiplier(edge.track, edge.oldRun),
        media.pcmRevision(), {edge.sample,edge.oldClockAnchorTick,edge.oldClockAnchorSourceTick}, pinned, sourceEnd};
    const auto& priorObservation = observedStopEndpoint_[stopCaptureIndex(edge.track)];
    if (priorObservation && edge.explicitImmediateStopTrack && edge.newClip == 0 &&
        edge.oldFramesUntilMusicalEnd == 0 && offset == 0 && !pinned &&
        !stopCapturePair() && edge.track == stopCaptureTrack()) {
        const auto& observed = *priorObservation;
        const auto* rendered = trackRanges(edge.track);
        if (rendered && observed.clip == pcm && observed.reader == pcm->warpPageReader() &&
            observed.run == edge.oldRun && observed.end.frame == edge.sample && observed.end.anchorTick == edge.oldClockAnchorTick &&
            observed.end.anchorSourceTick == edge.oldClockAnchorSourceTick && hasCarriedFadeCapacity(driver,*rendered) &&
            driver.gains_.hasSettledMultiplier(edge.track,edge.oldClip,edge.oldRun,observed.multiplier))
            tail.heldEndpoint = observed.value;
    }
    if (addTail(tail, offset, frames - offset, capture) && driver.tailCount_ < driver.tails_.size()) {
        if (pinned) pinned->leases.fetch_add(1,std::memory_order_relaxed);
        const auto* ranges = trackRanges(edge.track);
        auto* pages = pcm->warpPageReader();
        if (ranges && pages && ranges->warpCuePages == pages && ranges->carryFadeAt == edge.sample &&
            edge.oldClip == edge.newClip && edge.oldRun != edge.newRun) {
            const auto placement = pages->player().launchAt(static_cast<double>(tail.warp.anchorTick),
                                                           static_cast<double>(tail.warp.anchorSourceTick));
            if (placement && placement.endFrame == edge.sample) {
                // Hold the rendered stereo after the Warp envelope, channel
                // selection and source gain. The tail applies its usual Fade.
                std::array<float,2> endpoint{};
                float* channels[]{endpoint.data(),endpoint.data()+1};
                const AudioIo output{channels,nullptr,2,0,1,0};
                auto position = tail.warp;
                position.frame = edge.sample-1;
                const auto previousUnderruns = pages->underrunSamples();
                if (pcm->renderWarp(output,0,1,position,1.0,-1) && !pages->readErrors() &&
                    pages->underrunSamples() == previousUnderruns)
                    tail.heldEndpoint = endpoint;
            }
        }
        driver.tails_.data()[driver.tailCount_++] = tail;
    }
}

void LaunchAudioRuntime::add(LaunchAudioDriver& driver, const LaunchAudioProject& media, const LaunchSection& section,
                             const LaunchBlock& block, std::int32_t base, LaunchCaptureBuffer* capture) noexcept {
    const auto gain = driver.gains_.range(block, section);
    if (section.arrangement || section.frames <= 0 || tracks_.empty())
        return;
    const auto* ids = tracks_.data();
    const auto* end = ids + tracks_.size();
    const auto* track = std::lower_bound(ids, end, section.track);
    if (track == end || *track != section.track)
        return;
    auto& ranges = ranges_.data()[track - ids];
    if (ranges.size >= ranges.items.size()) return;
    if (!ranges.midi.empty()) ranges.midi.data()[ranges.size] = {section, block, base};
    const auto* retained = driver.retainedFor(section.track,section.clip,section.run);
    const auto* declared = retained ? pinnedCandidate(block.sample,section.track,section.clip) : nullptr;
    const auto exact = driver.launcher_.nativePlacement(section.track,section.clip,section.run);
    const auto* pinned = retained && ((exact && retained->source->pcm.warpPageReader()) ||
        (declared && samePinnedShape(retained->slot,declared->slot))) ? retained->source : nullptr;
    const auto* bankClip = media.clip(section.clip);
    const auto* pcm = pinned ? &pinned->pcm : bankClip;
    const auto replacement = driver.sourceRange(block,section,media.pcmRevision());
    const auto anchor = section.physicalSourceAnchorFrame >= 0 ? section.physicalSourceAnchorFrame
        : (pcm ? pcm->frameForTick(section.sourceAnchorTick, media.bpm()) : 0);
    const auto source = anchor <= std::numeric_limits<std::int64_t>::max() - section.framesSinceSourceAnchor
        ? anchor + section.framesSinceSourceAnchor : std::numeric_limits<std::int64_t>::max();
    const auto fade = section.fade ? section.framesSinceStart : -1;
    const auto aperture = bankClip ? bankClip->legacyAperture() : std::nullopt;
    const auto sourceEnd = aperture && !aperture->followProjectEnd && !section.rawProjectAperture
        ? aperture->preparedEndFrame : -1;
    const auto available = pcm ? pcm->frames() : 0;
    const auto captureEnd = sourceEnd < 0 ? available : std::min(available,static_cast<std::uint64_t>(sourceEnd));
    const bool tapePcm = capture && capture->capturesPcm() && media.stored() && pcm &&
        pcm->hasDirectPcm() && fade < 0 && section.velocity == 1.0f && source >= 0 &&
        static_cast<std::uint64_t>(source) <= captureEnd &&
        static_cast<std::uint64_t>(section.frames) <= captureEnd - static_cast<std::uint64_t>(source);
    if (capture && replacement.replacement) capture->markSourceEdit();
    if (capture && !tapePcm && section.clip != 0 && (pinned || section.regionIsLiveEdit ||
        (gain.beforeFrames > 0 && gain.before != 1.0f) ||
        (gain.beforeFrames < section.frames && gain.after != 1.0f))) capture->markSourceEdit();

    for (auto skip = std::int32_t{0}; skip < section.frames && ranges.size < ranges.items.size();) {
        const bool beforeGain = skip < gain.beforeFrames;
        const bool beforeReplacement = skip < replacement.beforeFrames;
        const auto rangeEnd = std::min(beforeGain ? gain.beforeFrames : section.frames,
            beforeReplacement ? replacement.beforeFrames : section.frames);
        const auto multiplier = beforeGain ? gain.before : gain.after;
        const auto* current = beforeReplacement ? pcm : replacement.replacement;
        const auto advanced = source + std::min<std::int64_t>(skip,
            std::numeric_limits<std::int64_t>::max() - std::max<std::int64_t>(0, source));
        const auto elapsed = fade < 0 ? -1 : fade + std::min<std::int64_t>(skip,
            std::numeric_limits<std::int64_t>::max() - fade);
        const auto first = block.sample + section.offset + skip;
        const LaunchWarpPosition warp{first,section.clockAnchorTick,section.clockAnchorSourceTick};
        const auto offset = base + section.offset + skip;
        const auto frames = rangeEnd - skip;
        const auto velocity = section.velocity * multiplier;
        ranges.items.data()[ranges.size++] = {offset, frames, current, advanced,
            velocity, elapsed, warp, sourceEnd, exact, !section.regionIsLiveEdit};
        if (stopCaptureBpm_ && offset+frames == stopCaptureFrames_ && !exact && current && section.run &&
            elapsed >= 0 && gain.before == gain.after && current->stereoOutput() && current->latencySamples() == 0 &&
            (stopCapturePair() || section.track == stopCaptureTrack())) {
            if (const auto* reader = current->warpPageReader(); reader &&
                reader->player().sourceEndsAt(section.endSourceTick) &&
                (reader->player().isRePitch() || reader->player().isBeats() || reader->player().isTexture()) &&
                elapsed >= launchFadeFrames(current->rate())-(frames-1) &&
                reader->player().matchesUnrolledClock(stopCaptureBpm_,current->rate()) &&
                nativeCueClockStable(block,media.followPlayer(),driver.performedSceneToken(),current->clip()) &&
                driver.gains_.hasSettledMultiplier(section.track,section.clip,section.run,multiplier)) {
                const auto placement = reader->player().launchAt(static_cast<double>(warp.anchorTick),
                                                                  static_cast<double>(warp.anchorSourceTick));
                if (placement && first >= 0 && first <= placement.endFrame &&
                    placement.endFrame-first == frames)
                    stopEndpointToObserve_[stopCaptureIndex(section.track)] = StopEndpoint{&driver,current,reader,section.run,
                        {placement.endFrame,warp.anchorTick,warp.anchorSourceTick},stopCaptureBpm_,multiplier,
                        stopCaptureRevision_, stopCaptureStreamEnd_};
            }
        }
        if (tapePcm && beforeReplacement) {
            (void)capture->appendPcmRange({section.track, section.clip, section.run, first, first + frames, advanced,
                section.regionIsLiveEdit, multiplier});
        }
        skip = rangeEnd;
    }
}

bool LaunchAudioRuntime::hasTrack(std::int64_t track) const noexcept {
    if (tracks_.empty()) return false;
    const auto* begin = tracks_.data();
    return std::binary_search(begin, begin + tracks_.size(), track);
}

std::span<const LaunchRenderSlice> LaunchAudioRuntime::sectionsFor(std::int64_t track) const noexcept {
    if (!active_ || tracks_.empty()) return {};
    const auto* ids = tracks_.data();
    const auto* end = ids + tracks_.size();
    const auto* found = std::lower_bound(ids, end, track);
    if (found == end || *found != track) return {};
    const auto& ranges = ranges_.data()[found - ids];
    return ranges.midi.empty() ? std::span<const LaunchRenderSlice>{}
                               : std::span<const LaunchRenderSlice>{ranges.midi.data(), ranges.size};
}

std::int32_t LaunchAudioRuntime::latencyForTrack(std::int64_t track) const noexcept {
    const auto forBank = [track](const LaunchAudioProject& bank) {
        const auto slots = bank.view().slots;
        auto maximum = std::int32_t{0};
        for (auto it = std::ranges::lower_bound(slots, track, {}, &LaunchSlot::track);
             it != slots.end() && it->track == track; ++it) {
            if (const auto* clip = bank.clip(it->clip)) maximum = std::max(maximum, clip->latencySamples());
        }
        return maximum;
    };
    auto maximum = forBank(*project_);
    for (const auto* bank : bankRevisions_) maximum = std::max(maximum,forBank(*bank));
    return maximum;
}

void LaunchAudioRuntime::overlay(std::int64_t track, const NodeIo& node, std::span<std::uint8_t> replaces) const noexcept {
    if (!active_ || tracks_.empty())
        return;
    const auto* ids = tracks_.data();
    const auto* end = ids + tracks_.size();
    const auto* found = std::lower_bound(ids, end, track);
    if (found == end || *found != track)
        return;
    const auto& ranges = ranges_.data()[found - ids];
    if (ranges.size == 0 && ranges.tailCount == 0)
        return;

    AudioIo io;
    io.frames = node.blockOffset + node.frames;
    io.numOut = node.channels;
    io.out = node.out;
    io.out64 = node.out64;
    const auto stopIndex = stopCaptureIndex(track);
    const auto& stopToObserve = stopEndpointToObserve_[stopIndex];
    const auto* stopCandidate = stopToObserve && node.blockOffset == 0 && io.numOut == 2 &&
        io.frames == stopCaptureFrames_ && ranges.tailCount == 0 &&
        ((io.out && io.out[0] && io.out[1]) || (io.out64 && io.out64[0] && io.out64[1])) ?
        &*stopToObserve : nullptr;
    auto* replace = replaces.size() >= static_cast<std::size_t>(io.frames) ? replaces.data() : nullptr;
    const auto* stop = ranges.items.data() + ranges.size;
    const auto* range = std::upper_bound(ranges.items.data(), stop, node.blockOffset,
        [](std::int32_t offset, const Range& item) { return offset < item.offset + item.frames; });
    for (; range != stop && range->offset < io.frames; ++range) {
        const auto start = std::max(range->offset, node.blockOffset);
        const auto finish = std::min(range->offset + range->frames, io.frames);
        if (replace) std::fill_n(replace + start, finish - start, std::uint8_t{1});
        const auto advance = start - range->offset;
        const auto available = range->sourceFrame <= std::numeric_limits<std::int64_t>::max() - advance;
        const auto fadeElapsed = range->fadeElapsed < 0 ? -1 : range->fadeElapsed +
            std::min<std::int64_t>(advance, std::numeric_limits<std::int64_t>::max() - range->fadeElapsed);
        auto warp = range->warp;
        warp.frame += std::min<std::int64_t>(advance,std::numeric_limits<std::int64_t>::max()-warp.frame);
        if (range->exact && range->pcm && range->pcm->renderWarp(io,start,finish-start,warp,
                range->velocity,fadeElapsed,false,&range->exact)) continue;
        const auto canObserve = stopCandidate && available && finish == io.frames && range->pcm == stopCandidate->clip &&
            warp.anchorTick == stopCandidate->end.anchorTick && warp.anchorSourceTick == stopCandidate->end.anchorSourceTick &&
            warp.frame >= 0 && warp.frame <= stopCandidate->end.frame &&
            stopCandidate->end.frame-warp.frame == finish-start;
        if (canObserve) {
            const auto* reader = stopCandidate->reader;
            const auto missedBefore = reader->underrunSamples();
            std::optional<std::array<float,2>> unweighted;
            auto& observed = observedStopEndpoint_[stopIndex];
            observed.reset();
            if (range->pcm->renderWarp(io,start,finish-start,warp,range->velocity,fadeElapsed,false,nullptr,&unweighted)) {
                if (unweighted && !reader->readErrors() && reader->underrunSamples() == missedBefore &&
                    std::isfinite((*unweighted)[0]) && std::isfinite((*unweighted)[1])) {
                    observed = stopToObserve;
                    observed->value = *unweighted;
                }
                continue;
            }
        }
        renderLaunchAudio(io, start, finish - start, available ? range->pcm : nullptr,
                          available ? range->sourceFrame + advance : 0, range->velocity, fadeElapsed, warp,
                          range->sourceEndFrame, range->useAuthoredLoop);
    }
    for (std::size_t index = 0; index < ranges.tailCount; ++index) {
        const auto& tail = ranges.tails.data()[index];
        const auto start = std::max(tail.range.offset, node.blockOffset);
        const auto finish = std::min(tail.range.offset + tail.range.frames, io.frames);
        if (start >= finish) continue;
        const auto advance = start - tail.range.offset;
        const auto source = tail.range.sourceFrame + std::min<std::int64_t>(advance,
            std::numeric_limits<std::int64_t>::max() - std::max<std::int64_t>(0, tail.range.sourceFrame));
        auto warp = tail.range.warp;
        warp.frame += std::min<std::int64_t>(advance,std::numeric_limits<std::int64_t>::max()-warp.frame);
        const auto* endpoint = ranges.carriedFade && ranges.carriedFade->rangeIndex == index
            ? &ranges.carriedFade->endpoint : nullptr;
        mixLaunchAudioTail(io, start, finish - start, *tail.range.pcm, source,
                           tail.range.velocity, tail.range.fadeElapsed + advance, tail.fadeInAtExit, warp,
                           tail.range.sourceEndFrame,endpoint);
    }
}

} // namespace adi::engine
