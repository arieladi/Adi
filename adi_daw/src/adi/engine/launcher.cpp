// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/launcher.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace adi::engine {
namespace {
constexpr auto lastTick = std::numeric_limits<std::int64_t>::max();
// Live 12 readings N2, N3, N5 and N11 are still owed for these edge cases.
constexpr bool gateReleaseCancelsUnheardLaunch = true;
constexpr bool togglePressCancelsUnheardLaunch = true;
constexpr bool repeatWithoutQuantizationRestartsAtClipEnd = true;
constexpr bool legatoUsesPreviousClipRelativePosition = true;
constexpr bool backToArrangementIsImmediate = true;
constexpr bool stopAllUsesGlobalLaunchQuantization = true;
constexpr bool scenesUseGlobalLaunchQuantization = true; // L3: scene vs explicit clip setting
constexpr bool followBypassesGlobalLaunchQuantization = true; // Live 12 manual 16.7
// While the clock is stopped, a scene with nothing to play settles its Stop
// buttons without starting the clock. The Live 12.4 empty-scene case is owed.
constexpr bool emptySceneStartsStoppedTransport = false;
constexpr bool preserveQuantizedDeadlinesAcrossArrangementWrap = true;
constexpr bool stopAllCancelsSceneFollow = true;
constexpr auto bufferWriting = std::numeric_limits<std::uint32_t>::max();
static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

bool canProcessBlockRange(const LaunchBlock& block) noexcept {
    return block.tickAtSample && block.sampleAtTick && block.frames > 0 && block.sample >= 0 &&
        block.sample <= lastTick - block.frames;
}

std::int64_t add(std::int64_t lhs, std::int64_t rhs) noexcept {
    return rhs > lastTick - lhs ? lastTick : lhs + rhs;
}

std::int64_t atSample(const LaunchBlock& block, std::int64_t sample) noexcept {
    return std::max<std::int64_t>(0, block.tickAtSample(block.clock, sample));
}

std::int32_t offsetForSample(const LaunchBlock& block, std::int64_t sample) noexcept {
    if (sample <= block.sample) return 0;
    return static_cast<std::int32_t>(std::min<std::int64_t>(block.frames, sample - block.sample));
}

std::int32_t offsetAt(const LaunchBlock& block, std::int64_t tick) noexcept {
    return tick == lastTick ? block.frames : offsetForSample(block,block.sampleAtTick(block.clock,tick));
}

std::int64_t gridAtOrAfterSample(const LaunchBlock& block, LaunchQuantization grid,
                                 std::int64_t sample) noexcept {
    return launch_quantize::nextRoundedGridTick(sample,grid,block.meters,
        [&](std::int64_t frame) { return atSample(block,frame); },
        [&](std::int64_t tick) { return block.sampleAtTick(block.clock,tick); }).value_or(lastTick);
}

std::int64_t gridForPress(const LaunchBlock& block, LaunchQuantization grid,
                         std::int64_t now) noexcept {
    return grid == LaunchQuantization::None ? now : gridAtOrAfterSample(block,grid,block.sample);
}

std::span<const LaunchSlot> trackSlots(const LaunchView& view, std::int64_t track) noexcept {
    const auto first = std::lower_bound(view.slots.begin(), view.slots.end(), track,
        [](const LaunchSlot& slot, auto key) { return slot.track < key; });
    const auto last = std::upper_bound(first, view.slots.end(), track,
        [](auto key, const LaunchSlot& slot) { return key < slot.track; });
    return {first, last};
}

const LaunchSlot* findSlot(const LaunchView& view, std::int64_t track,
                           std::int64_t scene) noexcept {
    const auto key = std::pair(track,scene);
    const auto it = std::lower_bound(view.slots.begin(), view.slots.end(), key,
        [](const LaunchSlot& slot, const auto& address) { return std::pair(slot.track,slot.scene) < address; });
    return it != view.slots.end() && it->track == track && it->scene == scene ? &*it : nullptr;
}

const LaunchSlot* findClip(const LaunchView& view, std::int64_t track,
                           std::int64_t clip) noexcept {
    if (clip == 0) return nullptr;
    const auto slots = trackSlots(view,track);
    const auto it = std::find_if(slots.begin(), slots.end(),
        [clip](const LaunchSlot& slot) { return slot.clip == clip; });
    return it == slots.end() ? nullptr : &*it;
}

const LaunchSlot* addressedSlot(const LaunchView& view, const LaunchRequest& request) noexcept {
    if (!request.track) return nullptr;
    if (request.scene) {
        const auto* slot = findSlot(view,*request.track,*request.scene);
        return slot && (!request.clip || *request.clip == slot->clip) ? slot : nullptr;
    }
    return request.clip ? findClip(view,*request.track,*request.clip) : nullptr;
}

bool occupied(const LaunchSlot* slot) noexcept {
    return slot && slot->clip > 0 && slot->startTick >= 0 && slot->endTick > slot->startTick;
}

bool loops(const LaunchSlot& slot) noexcept {
    return slot.loopStartTick >= 0 && slot.loopEndTick > slot.loopStartTick;
}

std::int64_t sourceEnd(const LaunchSlot& slot) noexcept {
    return loops(slot) ? slot.loopEndTick : slot.endTick;
}

struct PhysicalLap {
    std::int64_t startFrame = -1, endFrame = -1, startTick = 0, endTick = 0, cueFrame = -1;
    std::int64_t originFrame() const noexcept { return cueFrame < 0 ? startFrame : cueFrame; }
    std::int64_t length() const noexcept { return endFrame - originFrame(); }
    PhysicalLap withCue(std::int64_t frame) const noexcept {
        if (startFrame < 0 || frame < startFrame || frame >= endFrame) return *this;
        return {startFrame,endFrame,startTick,endTick,frame};
    }
    std::int64_t tickAt(std::int64_t elapsed) const noexcept {
        if (elapsed >= length()) return endTick;
        const auto offset = originFrame() - startFrame + std::max<std::int64_t>(0,elapsed);
        const auto fraction = static_cast<long double>(offset) / static_cast<long double>(endFrame - startFrame);
        return startTick + static_cast<std::int64_t>(fraction * static_cast<long double>(endTick - startTick));
    }
    std::int64_t frameAt(std::int64_t tick) const noexcept {
        if (tick <= startTick) return startFrame;
        if (tick >= endTick) return endFrame;
        const auto fraction = static_cast<long double>(tick - startTick) / static_cast<long double>(endTick - startTick);
        return startFrame + std::llround(fraction * static_cast<long double>(endFrame - startFrame));
    }
};

PhysicalLap physicalExtent(const LaunchSlot& slot) noexcept {
    return {slot.physicalStartFrame,slot.physicalStartFrame + slot.physicalFrames,slot.startTick,slot.endTick};
}

PhysicalLap physicalLap(const LaunchSlot* slot, bool wrapped) noexcept {
    if (!slot || slot->physicalFrames <= 0) return {};
    if (!slot->physicalLoopEndFrame)
        return physicalExtent(*slot);
    return {wrapped ? slot->physicalLoopBeginFrame : slot->physicalStartFrame,slot->physicalLoopEndFrame,
            wrapped ? slot->loopStartTick : slot->startTick,slot->loopEndTick};
}

PhysicalLap cuedPhysicalLap(const LaunchSlot* slot, std::uint64_t completedLoops, std::int64_t cue) noexcept {
    // A Legato cue in the repeated region can precede the authored Start.
    const bool wrapped = cue < 0 ? completedLoops != 0
        : slot && slot->physicalLoopEndFrame && cue >= slot->physicalLoopBeginFrame;
    return physicalLap(slot,wrapped).withCue(cue);
}

std::int64_t wrapSource(const LaunchSlot& slot, std::int64_t position) noexcept {
    if (loops(slot) && position >= slot.loopEndTick)
        return slot.loopStartTick + (position - slot.loopEndTick) % (slot.loopEndTick - slot.loopStartTick);
    return position;
}

std::int64_t launchSourceTick(const LaunchSlot& target, const LaunchSlot* previous,
                             std::int64_t previousSourceTick) noexcept {
    auto position = target.startTick;
    if (previous && target.legato && previous->clip != target.clip) {
        const auto previousPosition = wrapSource(*previous,previousSourceTick);
        position = legatoUsesPreviousClipRelativePosition
            ? add(target.startTick,std::max<std::int64_t>(0,previousPosition - previous->startTick)) : previousPosition;
    }
    position = wrapSource(target,position);
    return position < sourceEnd(target) ? position : target.startTick;
}

LaunchSourceCue launchSourceCue(const LaunchSlot& target, const LaunchSlot* previous,
                                std::int64_t previousTick, std::int64_t previousFrame = -1) noexcept {
    const auto tick = launchSourceTick(target,previous,previousTick);
    // A same-slot retrigger uses the saved Start. Projecting it back
    // through rounded loop endpoints can move a physical Start.
    if (!target.legato || !previous || previous->clip == target.clip) return {tick,-1};
    const auto first = physicalLap(&target,false);
    if (first.startFrame < 0) return {tick,-1};
    const auto loop = physicalLap(&target,true);

    auto frame = first.startFrame;
    if (previousFrame >= 0 && previous->physicalStartFrame >= 0) {
        frame = legatoUsesPreviousClipRelativePosition
            ? add(first.startFrame,std::max<std::int64_t>(0,previousFrame - previous->physicalStartFrame))
            : std::max(first.startFrame,previousFrame);
        if (frame >= first.endFrame)
            frame = target.physicalLoopEndFrame ? loop.startFrame + (frame - loop.endFrame) % loop.length() : first.startFrame;
    } else {
        const auto& mapping = target.physicalLoopEndFrame && tick >= loop.startTick ? loop : first;
        frame = std::min(mapping.endFrame - 1,mapping.frameAt(tick));
    }
    return {cuedPhysicalLap(&target,0,frame).tickAt(0),frame};
}

std::optional<LaunchSourceCue::ScheduledRepeat> repeatCue(const LaunchBlock& block, const LaunchSlot& target,
    std::int64_t tick, std::int64_t restart, LaunchQuantization grid) noexcept {
    if (restart <= tick || restart == lastTick) return {};
    const auto following = grid == LaunchQuantization::None ? lastTick :
        launch_quantize::nextGridTick(add(restart,1),grid,block.meters).value_or(lastTick);
    return LaunchSourceCue::ScheduledRepeat{restart,launchSourceTick(target,nullptr,0),following,grid};
}

LaunchSourceCue cueFromPrevious(const LaunchSlot& target, const LaunchSlot* previous,
                                const PhysicalLap& lap, std::int64_t elapsed, std::int64_t sourceTick) noexcept {
    const auto frame = lap.startFrame < 0 ? -1 :
        previous->physicalLoopEndFrame && elapsed == lap.length() ? previous->physicalLoopBeginFrame :
        lap.originFrame() + std::min(elapsed,lap.length());
    return launchSourceCue(target,previous,lap.startFrame < 0 ? sourceTick : lap.tickAt(elapsed),frame);
}

bool hasMusicalLap(const LaunchSlot* slot, std::int64_t minTicks) noexcept {
    return occupied(slot) && (!loops(*slot) || slot->loopEndTick - slot->loopStartTick >= minTicks);
}

std::optional<std::int64_t> musicalSourceAtCut(const LaunchSlot& slot, const LaunchBlock& block,
                                              std::int64_t anchorTick, std::int64_t anchorSourceTick,
                                              std::int64_t cutSample, std::int64_t cutTick) noexcept {
    const auto end = sourceEnd(slot);
    const auto firstEndTick = add(anchorTick,std::max<std::int64_t>(0,end - anchorSourceTick));
    const auto firstEndSample = block.sampleAtTick(block.clock,firstEndTick);
    const auto source = add(anchorSourceTick,std::max<std::int64_t>(0,cutTick - anchorTick));
    if (!loops(slot)) {
        if (firstEndSample < cutSample) return {};
        return firstEndSample == cutSample ? end : std::min(end,source);
    }

    // A rounded source wrap and a grid tick can occupy the same sample.
    // The old run contributes its wrapped phase at that cut.
    const auto length = slot.loopEndTick - slot.loopStartTick;
    const auto wrap = cutTick <= firstEndTick ? firstEndTick : cutTick - (cutTick - firstEndTick) % length;
    const auto wrapSample = block.sampleAtTick(block.clock,wrap);
    const auto nextWrapSample = block.sampleAtTick(block.clock,add(wrap,length));
    if (wrapSample == nextWrapSample) return {};
    return wrapSample == cutSample || nextWrapSample == cutSample ? end : source;
}

bool validRegion(const LaunchClipRegion& region) noexcept {
    return region.start >= 0 && region.end > region.start &&
        (!region.loop || (region.loop->begin >= region.start && region.loop->end > region.loop->begin &&
                         region.loop->end <= region.end));
}

bool regionFits(const LaunchSlot* prepared, const LaunchClipRegion& region) noexcept {
    return occupied(prepared) && prepared->liveRegionSupported &&
        region.start >= prepared->startTick && region.end <= prepared->endTick;
}

bool physicalRegionFits(const LaunchSlot* slot, const LaunchPhysicalRegion& region) noexcept {
    return occupied(slot) && slot->physicalFrames > 0 && region.startFrame >= slot->physicalStartFrame &&
        region.endFrame > region.startFrame && region.endFrame <= slot->physicalStartFrame + slot->physicalFrames &&
        (!region.loopEndFrame || (region.loopBeginFrame >= region.startFrame &&
            region.loopEndFrame > region.loopBeginFrame && region.loopEndFrame <= region.endFrame));
}

std::optional<LaunchPhysicalRegion> physicalRegionFor(const LaunchSlot* slot, const LaunchClipRegion& region) noexcept {
    if (!regionFits(slot,region) || slot->physicalFrames <= 0) return {};
    const auto extent = physicalExtent(*slot);
    const LaunchPhysicalRegion frames{extent.frameAt(region.start),extent.frameAt(region.end),
        region.loop ? extent.frameAt(region.loop->begin) : 0,
        region.loop ? extent.frameAt(region.loop->end) : 0};
    if (!physicalRegionFits(slot,frames)) return {};
    return frames;
}

const LaunchSlot* effectiveSlot(const LaunchSlot* prepared, const std::optional<LaunchClipRegion>& region,
                                const std::optional<LaunchPhysicalRegion>& physical, LaunchSlot& scratch) noexcept {
    if (physical) {
        if (!physicalRegionFits(prepared,*physical)) return prepared;
        const auto extent = physicalExtent(*prepared);
        const auto tick = [&](std::int64_t frame) { return extent.tickAt(frame - extent.startFrame); };
        scratch = *prepared;
        scratch.startTick = tick(physical->startFrame);
        scratch.endTick = tick(physical->endFrame);
        scratch.loopStartTick = physical->loopEndFrame ? tick(physical->loopBeginFrame) : 0;
        scratch.loopEndTick = physical->loopEndFrame ? tick(physical->loopEndFrame) : 0;
        scratch.physicalStartFrame = physical->startFrame;
        scratch.physicalFrames = physical->endFrame - physical->startFrame;
        scratch.physicalLoopBeginFrame = physical->loopBeginFrame;
        scratch.physicalLoopEndFrame = physical->loopEndFrame;
        return &scratch;
    }
    if (!region || !regionFits(prepared,*region)) return prepared;
    scratch = *prepared;
    scratch.startTick = region->start;
    scratch.endTick = region->end;
    scratch.loopStartTick = region->loop ? region->loop->begin : 0;
    scratch.loopEndTick = region->loop ? region->loop->end : 0;
    scratch.physicalStartFrame = -1;
    scratch.physicalFrames = 0;
    scratch.physicalLoopBeginFrame = scratch.physicalLoopEndFrame = 0;
    return &scratch;
}

float launchVelocity(const LaunchSlot& slot, float velocity) noexcept {
    const auto amount = std::isfinite(slot.velocityAmount)
        ? std::clamp(slot.velocityAmount, 0.0f, 1.0f) : 0.0f;
    return 1.0f - amount * (1.0f - std::clamp(velocity,0.0f,1.0f));
}
} // namespace

bool Launcher::Run::moveSource(std::int64_t source, std::int64_t tick, const LaunchSink& sink) noexcept {
    if (source == sourceTick) return false;
    sourceTick = anchorSourceTick = pcmAnchorTick = source;
    anchorTick = tick;
    pcmAnchorFrame = frames;
    if (legacyRawAnchorFrame >= 0 && sink.legacyRawAnchor)
        legacyRawAnchorFrame = sink.legacyRawAnchor(sink.context,clip,source);
    return true;
}

Launcher::Launcher(std::size_t maximumTracks)
    : tracks_(maximumTracks), scratch_(maximumTracks),
      activeTracks_(tracks_.data()), spareTracks_(scratch_.data()) {
    for (auto& frame : statusBuffers_) frame.rows = std::make_unique<LaunchTrackStatus[]>(maximumTracks);
}

Launcher::~Launcher() = default;

std::optional<std::pair<std::int64_t,std::int64_t>> Launcher::nativeAnchor(
        std::int64_t track, std::int64_t clip, std::uint64_t run) noexcept {
    const auto* item = findTrack(track);
    if (!item || item->run.serial != run || item->run.clip != clip || item->run.nativePlacement) return {};
    return std::pair{item->run.anchorTick,item->run.anchorSourceTick};
}

LaunchPcmPlacement Launcher::nativePlacement(std::int64_t track, std::int64_t clip, std::uint64_t run) noexcept {
    const auto* item = findTrack(track);
    return item && item->run.serial == run && item->run.clip == clip ? item->run.nativePlacement : LaunchPcmPlacement{};
}

bool Launcher::postRegionEdit(const LaunchClipRegionEdit& edit, const LaunchSlot* prepared) noexcept {
    if (edit.track <= 0 || edit.clip <= 0 || edit.incarnation == 0 || edit.run == 0 ||
        !validRegion(edit.region) || edit.rate > ClipUpdateRate::Bar)
        return false;
    const auto physical = physicalRegionFor(prepared,edit.region);
    if (prepared && prepared->physicalFrames > 0 && !physical) return false;
    const auto write = regionWritten_.load(std::memory_order_relaxed);
    if (write - regionRead_.load(std::memory_order_acquire) == regionMailbox_.size()) return false;
    regionMailbox_[static_cast<std::size_t>(write % regionMailbox_.size())] = {edit,physical};
    regionWritten_.store(write + 1,std::memory_order_release);
    return true;
}

bool Launcher::regionEditsSettled(const LaunchStatusHeader& status,
                                  std::span<const std::int64_t> tracks) const noexcept {
    const auto written = regionWritten_.load(std::memory_order_relaxed);
    const auto unread = written - status.regionEditsRead;
    if (unread > regionMailbox_.size()) return false;
    // Only the owner writes the mailbox. The driver reads it and publishes
    // its completed position alongside the status used by this check.
    for (auto index = status.regionEditsRead; index != written; ++index) {
        const auto& request = regionMailbox_[static_cast<std::size_t>(index % regionMailbox_.size())];
        if (std::ranges::find(tracks,request.edit.track) != tracks.end()) return false;
    }
    return true;
}

void Launcher::drainRegionEdits(const LaunchBlock& block, const LaunchView& view) noexcept {
    auto read = regionRead_.load(std::memory_order_relaxed);
    const auto write = regionWritten_.load(std::memory_order_acquire);
    while (read != write) {
        const auto& request = regionMailbox_[static_cast<std::size_t>(read++ % regionMailbox_.size())];
        const auto& edit = request.edit;
        auto* track = findTrack(edit.track);
        if (!track || track->run.clip != edit.clip || track->run.serial != edit.run || edit.incarnation != block.incarnation)
            continue;
        const auto* prepared = findClip(view,edit.track,edit.clip);
        const auto physical = request.physical ? request.physical : physicalRegionFor(prepared,edit.region);
        if (physical ? !physicalRegionFits(prepared,*physical) :
            !regionFits(prepared,edit.region) || prepared->physicalFrames > 0) continue;
        if (const auto boundary = nextClipUpdateBoundary(block,block.sample,edit.rate,true))
            track->regionEdit = RegionPending{edit,*boundary,physical};
    }
    regionRead_.store(read,std::memory_order_release);
}

Launcher::Track* Launcher::findTrack(std::int64_t id) noexcept {
    const std::span active(activeTracks_,trackCount_);
    const auto it = std::lower_bound(active.begin(), active.end(), id,
        [](const Track& track, auto target) { return track.id < target; });
    return it != active.end() && it->id == id ? &*it : nullptr;
}

bool Launcher::matchesRunningClip(std::int64_t track, std::int64_t clip, std::uint64_t run) noexcept {
    const auto* current = findTrack(track);
    return current && run != 0 && current->run.serial == run && current->run.clip == clip;
}

bool Launcher::canResumePausedNativeAt(std::int64_t sample,std::int64_t track,std::int64_t clip,
                                       std::uint64_t run) noexcept {
    if (sample != nextSample_ || timedPrefix_ || deferredRetargetSize_ || userScene_ || followScene_ ||
        !gestures_.emptyOnDriver() || regionRead_.load(std::memory_order_relaxed) != regionWritten_.load(std::memory_order_acquire))
        return false;
    const auto* item = findTrack(track);
    return item && run && item->run.serial == run && item->run.clip == clip && item->run.nativePlacement &&
        !item->run.arrangement && !item->run.fade && !item->run.region && !item->run.physicalRegion &&
        !item->user && !item->back && !item->gateStop && !item->follow && !item->repeat &&
        !item->sceneFollow && !item->dueScene && !item->regionEdit;
}

void Launcher::adopt(const LaunchBlock& block, const LaunchView& view, LaunchSink sink) noexcept {
    if (incarnation_ != block.incarnation) {
        trackCount_ = 0;
        nextSample_ = -1;
        incarnation_ = block.incarnation;
        userScene_.reset();
        followScene_.reset();
        sceneOrdinal_ = 0;
        lastPreparedScene_ = 0;
        stoppedPreparedAllThrough_ = 0;
        stopAllSuppressesSceneFollow_ = false;
    }
    if (view.tracks.size() == trackCount_ &&
        std::equal(view.tracks.begin(), view.tracks.end(), activeTracks_,
                   [](auto id, const Track& track) { return id == track.id; })) return;

    std::size_t old = 0, next = 0;
    const auto stopRemovedTrack = [&](const Track& track) {
        if (track.run.clip != 0 && sink.transition) {
            sink.transition(sink.context, {track.id, track.run.clip, 0, 0, block.sample,
                atSample(block,block.sample), 0, false, track.run.serial, 0, 0, 1.0f, false,
                track.run.pcmAnchorTick,track.run.frames-track.run.pcmAnchorFrame,
                track.run.frames,track.run.velocity,track.run.fade,track.run.anchorTick,track.run.anchorSourceTick});
        }
    };
    for (const auto id : view.tracks) {
        while (old < trackCount_ && activeTracks_[old].id < id) stopRemovedTrack(activeTracks_[old++]);
        if (old < trackCount_ && activeTracks_[old].id == id) spareTracks_[next++] = activeTracks_[old++];
        else {
            spareTracks_[next] = {};
            spareTracks_[next++].id = id;
        }
    }
    while (old < trackCount_) stopRemovedTrack(activeTracks_[old++]);
    std::swap(activeTracks_,spareTracks_);
    trackCount_ = next;
}

bool Launcher::valid(const LaunchRequest& request, const LaunchBlock& block,
                     const LaunchView& view) noexcept {
    if (request.incarnation != block.incarnation || !std::isfinite(request.velocity)) return false;
    switch (request.kind) {
    case LaunchRequestKind::SlotPress:
    case LaunchRequestKind::SlotRelease:
        return request.track && findTrack(*request.track) && occupied(addressedSlot(view,request));
    case LaunchRequestKind::ScenePress:
        return request.scene && std::binary_search(view.scenes.begin(),view.scenes.end(),*request.scene);
    case LaunchRequestKind::StopTrack:
        return request.track && findTrack(*request.track);
    case LaunchRequestKind::BackToArrangement:
        return !request.track || findTrack(*request.track);
    case LaunchRequestKind::StopAll:
        return !request.track && !request.scene && !request.clip;
    case LaunchRequestKind::CancelScene:
        return request.scene && *request.scene > 0 && !request.track && !request.clip;
    case LaunchRequestKind::RetargetRunning:
        return false; // this gesture is admitted as a separate prepared batch
    }
    return false;
}

void Launcher::queueStop(Track& track, const Pending& stop, std::uint64_t preparedThrough) noexcept {
    track.user = stop;
    track.back.reset();
    track.gateStop.reset();
    track.follow.reset();
    track.repeat.reset();
    track.sceneFollow.reset();
    track.dueScene.reset();
    track.stoppedPreparedThrough = std::max(track.stoppedPreparedThrough,preparedThrough);
    track.stopSuppressesFollow = true;
}

bool Launcher::preparedFollowersCanceled(const Track& track, std::uint64_t token) const noexcept {
    return token && token <= std::max(stoppedPreparedAllThrough_,track.stoppedPreparedThrough);
}

void Launcher::applyUser(const LaunchRequest& request, const LaunchBlock& block,
                         const LaunchView& view, std::int64_t now, std::uint64_t requestId) noexcept {
    // The owner has already published this scene's clock. Its performed
    // boundary must remain paired with that published timing generation.
    if (userScene_ && userScene_->preparedToken &&
        (request.kind == LaunchRequestKind::ScenePress || request.kind == LaunchRequestKind::CancelScene ||
         (request.kind == LaunchRequestKind::BackToArrangement && !request.track)))
        return;
    switch (request.kind) {
    case LaunchRequestKind::CancelScene:
        if (userScene_ && userScene_->scene == *request.scene) userScene_.reset();
        if (followScene_ && followScene_->scene == *request.scene) cancelSceneFollow();
        for (auto& track : std::span(activeTracks_,trackCount_)) {
            if (track.user && track.user->sceneGesture && track.user->scene == *request.scene)
                track.user.reset();
        }
        return;
    case LaunchRequestKind::StopTrack:
    case LaunchRequestKind::StopAll: {
        const bool all = request.kind == LaunchRequestKind::StopAll;
        const auto grid = !all || stopAllUsesGlobalLaunchQuantization ? block.global : LaunchQuantization::None;
        Pending stop{Action::Stop,gridForPress(block,grid,now),0,0,1.0f,grid,false,0,false,admission_};
        stop.explicitImmediateStopTrack = !all && grid == LaunchQuantization::None;
        if (all && block.global == LaunchQuantization::None) stop.immediateStopAllRequest = requestId;
        const auto preparedThrough = std::max({request.preparedSceneToken,
            block.preparedScene ? block.preparedScene->token : 0, userScene_ ? userScene_->preparedToken : 0});
        if (all) {
            // A published clock still settles when the owner cannot withdraw it.
            // Its followers and scene Follow Action are canceled independently.
            if (userScene_ && !userScene_->preparedToken) userScene_.reset();
            stoppedPreparedAllThrough_ = std::max(stoppedPreparedAllThrough_,preparedThrough);
            if (stopAllCancelsSceneFollow) {
                cancelSceneFollow();
                stopAllSuppressesSceneFollow_ = true;
            }
            for (auto& track : std::span(activeTracks_,trackCount_)) queueStop(track,stop,preparedThrough);
        } else {
            queueStop(*findTrack(*request.track),stop,preparedThrough);
        }
        return;
    }
    case LaunchRequestKind::BackToArrangement: {
        const auto grid = backToArrangementIsImmediate ? LaunchQuantization::None : block.global;
        const Pending back{Action::Arrangement,gridForPress(block,grid,now),0,0,1.0f,grid,false,0,false,admission_};
        const auto handBack = [&](Track& track) {
            track.user.reset();
            track.gateStop.reset();
            // A later, quantized slot press must leave Arrangement audible
            // from this immediate hand-back until its own due sample.
            track.back = back;
        };
        if (request.track) handBack(*findTrack(*request.track));
        else {
            userScene_.reset();
            cancelSceneFollow();
            for (auto& track : std::span(activeTracks_,trackCount_)) handBack(track);
        }
        return;
    }
    case LaunchRequestKind::ScenePress:
        armUserScene({*request.scene,gridForPress(block,block.global,now),0,block.global,admission_},
            request.velocity,block,view,now);
        return;
    case LaunchRequestKind::SlotPress:
    case LaunchRequestKind::SlotRelease:
        break;
    case LaunchRequestKind::RetargetRunning:
        return;
    }

    const auto& slot = *addressedSlot(view,request);
    auto& track = *findTrack(slot.track);
    const auto edge = request.kind == LaunchRequestKind::SlotPress ? LaunchEdge::Press : LaunchEdge::Release;
    const auto running = track.run.clip == slot.clip;
    const auto queued = track.user && track.user->action == Action::Start && track.user->clip == slot.clip;
    if (edge == LaunchEdge::Press && track.gateStop && track.gateStop->clip == slot.clip)
        track.gateStop.reset();
    if (edge == LaunchEdge::Release && slot.mode == LaunchMode::Gate && queued &&
        gateReleaseCancelsUnheardLaunch) {
        track.user.reset();
        if (!running) return;
    }
    if (edge == LaunchEdge::Press && slot.mode == LaunchMode::Toggle && queued && !running &&
        togglePressCancelsUnheardLaunch) {
        track.user.reset();
        return;
    }
    const auto decision = launchEdge(running ? LaunchPhase::Running : LaunchPhase::Idle,slot.mode,edge);
    if (decision.repeat == LaunchRepeat::Release) {
        if (track.repeat && track.repeat->clip == slot.clip) track.repeat.reset();
        if (queued && track.user) track.user->repeat = false;
    }
    if (decision.playback == LaunchPlayback::Unchanged) return;
    const auto grid = slot.quantization.value_or(block.global);
    const auto tick = gridForPress(block,grid,now);
    const auto action = decision.playback == LaunchPlayback::Stop ? Action::Stop : Action::Start;
    const Pending pending{action,tick,slot.scene,slot.clip,request.velocity,grid,
                          decision.repeat == LaunchRepeat::Hold,0,false,admission_};
    if (edge == LaunchEdge::Release && slot.mode == LaunchMode::Gate) track.gateStop = pending;
    else track.user = pending;
}

void Launcher::armUserScene(ScenePending scene, float velocity, const LaunchBlock& block,
                            const LaunchView& view, std::int64_t now) noexcept {
    const auto displaced = userScene_;
    scene.velocity = velocity;
    userScene_ = scene;
    for (auto& track : std::span(activeTracks_,trackCount_)) {
        if (displaced && track.user && track.user->sceneGesture && track.user->scene == displaced->scene)
            track.user.reset();
        if (preparedFollowersCanceled(track,scene.preparedToken)) continue;
        const auto* slot = findSlot(view,track.id,scene.scene);
        if (occupied(slot)) {
            const auto grid = scene.preparedToken || scenesUseGlobalLaunchQuantization
                ? scene.grid : slot->quantization.value_or(scene.grid);
            const auto tick = grid == scene.grid ? scene.tick : gridForPress(block,grid,now);
            track.user = Pending{Action::Start,tick,slot->scene,slot->clip,velocity,grid,
                false,scene.earliestSample,true,scene.admission};
        } else if (!slot || slot->hasStop) {
            track.user = Pending{Action::Stop,scene.tick,scene.scene,0,1.0f,scene.grid,
                false,scene.earliestSample,true,scene.admission};
        }
    }
}

void Launcher::applyFollow(const LaunchFollowRequest& follow, const LaunchBlock& block,
                           const LaunchView& view, std::int64_t now, std::int64_t earliestSample) noexcept {
    const auto& request = follow.request;
    if (!block.followActionsEnabled || follow.tick < 0 || !valid(request,block,view)) return;
    const auto due = std::max(follow.tick,now);
    const auto followGrid = followBypassesGlobalLaunchQuantization ? LaunchQuantization::None : block.global;
    if (request.kind == LaunchRequestKind::SlotPress) {
        const auto& slot = *addressedSlot(view,request);
        auto& track = *findTrack(slot.track);
        if (track.stopSuppressesFollow) return;
        const auto grid = slot.quantization.value_or(followGrid);
        const auto tick = launch_quantize::nextGridTick(due,grid,block.meters).value_or(lastTick);
        track.follow = Pending{Action::Start,tick,slot.scene,slot.clip,request.velocity,
            grid,false,earliestSample};
        track.follow->physicalLaps = follow.physicalLaps;
        if (follow.physicalLaps > 0) track.follow->linkedAdmission = LaunchCueAdmission::Linked;
        else if (follow.linked && follow.minimumMusicalLapTicks > 0 && slot.legato && slot.clip != track.run.clip) {
            track.follow->linkedAdmission = LaunchCueAdmission::MusicalLinked;
            track.follow->minimumMusicalLapTicks = follow.minimumMusicalLapTicks;
            track.follow->recheckNativeLoopCue = follow.recheckNativeLoopCue;
            track.follow->nativeAuthority = follow.nativeAuthority;
        }
    }
    if (request.kind == LaunchRequestKind::StopTrack) {
        auto& track = *findTrack(*request.track);
        if (track.stopSuppressesFollow) return;
        track.follow = Pending{Action::Stop,due,0,0,1.0f,LaunchQuantization::None,false,earliestSample};
        track.follow->physicalLaps = follow.physicalLaps;
    }
    if (request.kind == LaunchRequestKind::ScenePress) {
        if (stopAllSuppressesSceneFollow_) return;
        followScene_ = ScenePending{*request.scene,due,earliestSample};
        for (auto& track : std::span(activeTracks_,trackCount_)) {
            track.sceneFollow.reset();
            if (track.stopSuppressesFollow) continue;
            const auto* slot = findSlot(view,track.id,*request.scene);
            if (occupied(slot)) {
                track.sceneFollow = Pending{Action::Start,due,slot->scene,slot->clip,request.velocity,
                    LaunchQuantization::None,false,earliestSample,true};
            } else if (!slot || slot->hasStop) {
                track.sceneFollow = Pending{Action::Stop,due,*request.scene,0,1.0f,
                    LaunchQuantization::None,false,earliestSample,true};
            }
        }
    }
}

void Launcher::cancelSceneFollow() noexcept {
    if (!followScene_) return;
    followScene_.reset();
    for (auto& track : std::span(activeTracks_,trackCount_)) track.sceneFollow.reset();
}

void Launcher::discardUnpublishedScene(const LaunchBlock& block) noexcept {
    if (!block.preparedScenePinned || !userScene_ || !userScene_->preparedToken ||
        (block.preparedScene && block.preparedScene->token == userScene_->preparedToken)) return;
    for (auto& track : std::span(activeTracks_,trackCount_)) {
        if (track.user && track.user->sceneGesture && track.user->scene == userScene_->scene) track.user.reset();
    }
    userScene_.reset();
}

std::optional<Launcher::Pending> Launcher::preparedFollower(const Track& track, const LaunchView& view,
        const ScenePending& pending, std::int64_t sample, std::int64_t tick) const noexcept {
    if (preparedFollowersCanceled(track,pending.preparedToken)) return {};
    const auto* slot = findSlot(view,track.id,pending.scene);
    if (slot && !occupied(slot) && !slot->hasStop) return {};
    const auto action = occupied(slot) ? Action::Start : Action::Stop;
    return Pending{action,tick,pending.scene,slot ? slot->clip : 0,pending.velocity,
        LaunchQuantization::None,false,sample,true,pending.admission,true};
}

void Launcher::settleScene(const ScenePending& pending, bool fromFollow, bool rolling,
                           const LaunchBlock& block, const LaunchView& view, LaunchSink sink,
                           std::int32_t offset) noexcept {
    const bool validScene = std::binary_search(view.scenes.begin(),view.scenes.end(),pending.scene);
    const auto sample = block.sample + offset;
    const auto tick = rolling && block.sampleAtTick(block.clock,pending.tick) == sample
        ? pending.tick : atSample(block,sample);
    if (fromFollow) {
        for (auto& track : std::span(activeTracks_,trackCount_)) {
            track.dueScene = validScene ? track.sceneFollow : std::nullopt;
            track.sceneFollow.reset();
            if (track.dueScene) {
                track.dueScene->tick = tick;
                track.dueScene->earliestSample = sample;
            }
        }
    }
    if (!validScene) return;
    if (pending.preparedToken) {
        for (auto& track : std::span(activeTracks_,trackCount_)) {
            if (const auto target = preparedFollower(track,view,pending,sample,tick)) {
                track.dueScene = target;
                if (track.user && track.user->sceneGesture && track.user->scene == pending.scene)
                    track.user.reset();
            }
        }
    }
    const bool clockOnly = pending.preparedToken && pending.preparedToken <= stoppedPreparedAllThrough_;
    if (!fromFollow && !clockOnly) {
        cancelSceneFollow();
        stopAllSuppressesSceneFollow_ = false;
    }
    const LaunchSceneTransition edge{pending.scene,sample,tick,offset,++sceneOrdinal_,fromFollow,pending.preparedToken};
    if (sink.scenePerformed) sink.scenePerformed(sink.context,edge);
    if (!clockOnly && rolling && block.followActionsEnabled && sink.followOnSceneLaunch) {
        const auto follow = sink.followOnSceneLaunch(sink.context,edge);
        if (follow && follow->tick > tick && follow->request.kind == LaunchRequestKind::ScenePress)
            applyFollow(*follow,block,view,tick,sample + 1);
    }
}

bool Launcher::transition(Track& track, const LaunchBlock& block, const LaunchView& view,
                          LaunchSink sink, const Pending& pending, std::int32_t offset,
                          std::int64_t tick, LaunchCueAdmission cueAdmission, std::int64_t projectedEnd) noexcept {
    const auto previous = track.run;
    const auto* target = pending.clip ? findSlot(view,track.id,pending.scene) : nullptr;
    if (pending.sceneGesture && !std::binary_search(view.scenes.begin(),view.scenes.end(),pending.scene)) return false;
    if (pending.action == Action::Start) {
        if (!occupied(target) || target->clip != pending.clip) return false;
    } else if (pending.clip != 0 && previous.clip != pending.clip) {
        return false;
    } else if (pending.sceneGesture) {
        const auto* slot = findSlot(view,track.id,pending.scene);
        if (slot && (occupied(slot) || !slot->hasStop)) return false;
    }

    LaunchSlot oldGeometry;
    const auto* oldSlot = previous.clip
        ? effectiveSlot(findClip(view,track.id,previous.clip),previous.region,previous.physicalRegion,oldGeometry) : nullptr;
    const auto oldLap = cuedPhysicalLap(oldSlot,previous.completedLoops,previous.physicalCueFrame);
    const auto elapsed = previous.frames - previous.pcmAnchorFrame;
    LaunchSourceCue cue;
    const auto repeatAtSourceEnd = pending.repeat && pending.grid == LaunchQuantization::None &&
        repeatWithoutQuantizationRestartsAtClipEnd;
    auto repeatTick = lastTick;
    if (pending.action == Action::Start) {
        const auto legato = occupied(oldSlot) && target->clip != previous.clip && target->legato;
        auto sourceTick = previous.sourceTick;
        if (legato && cueAdmission == LaunchCueAdmission::MusicalLinked && oldLap.startFrame < 0) {
            const auto cut = block.sample + offset;
            const auto source = musicalSourceAtCut(*oldSlot,block,previous.anchorTick,previous.anchorSourceTick,
                                                   cut,atSample(block,cut));
            if (source) sourceTick = *source;
            else cueAdmission = LaunchCueAdmission::None;
        }
        cue = cueFromPrevious(*target,oldSlot,oldLap,elapsed,sourceTick);
        if (pending.repeat) {
            repeatTick = repeatAtSourceEnd ? add(tick,sourceEnd(*target) - cue.tick)
                : launch_quantize::nextGridTick(add(tick,1),pending.grid,block.meters).value_or(lastTick);
            cue.repeat = repeatCue(block,*target,tick,repeatTick,pending.grid);
        }
        if (legato && sink.admitLegatoCue && !sink.admitLegatoCue(sink.context,*target,cue,tick,offset,cueAdmission)) return false;
    }
    track.follow.reset();
    track.repeat.reset();
    track.regionEdit.reset();
    track.run = {};
    track.run.arrangement = pending.action == Action::Arrangement;
    if (pending.action == Action::Start) {
        track.stopSuppressesFollow = false;
        const auto position = cue.tick;
        track.run = {target->scene,target->clip,position,0,launchVelocity(*target,pending.velocity),
                     ++runSerial_,false,tick,position,position,0,0,target->fade};
        track.run.physicalCueFrame = cue.physicalFrame;
        if (pending.prepared && previous.serial && target->legato && sink.timedNativePlacement)
            track.run.nativePlacement = sink.timedNativePlacement(sink.context,*target,previous.serial,
                                                                  track.run.serial,block.sample+offset);
        if (target->startTick > 0 && target->physicalStartFrame < 0 && !target->legato &&
            !loops(*target) && sink.legacyRawAnchor) {
            track.run.legacyRawAnchorFrame = sink.legacyRawAnchor(sink.context,target->clip,position);
            track.run.legacyRawFixedBpm = target->legacyRawFixedBpm;
            track.run.legacyRawFrameRate = block.sampleRate;
        }
        if (pending.repeat && repeatTick > tick) {
            track.repeat = pending;
            track.repeat->tick = repeatTick;
            track.repeat->earliestSample = block.sample + offset + 1;
            track.repeat->physicalLaps = repeatAtSourceEnd && target->physicalFrames > 0 ? 1 : 0;
        }
    }
    if (previous.arrangement == track.run.arrangement && previous.serial == track.run.serial) return true;
    const auto followOrdinal = track.run.clip != 0 ? ++track.followOrdinal : 0;
    const auto sample = block.sample + offset;
    const auto oldFramesUntilEnd = previous.fade && projectedEnd >= 0 && projectedEnd != lastTick
        ? std::max(projectedEnd,sample) - sample : -1;
    const auto stopAllRequest = pending.admission == admission_ ? pending.immediateStopAllRequest : 0;
    const LaunchTransition edge{track.id,previous.clip,track.run.clip,track.run.sourceTick,
        sample,tick,offset,track.run.arrangement,previous.serial,track.run.serial,followOrdinal,
        track.run.velocity,track.run.fade,oldLap.startFrame >= 0 ? oldLap.tickAt(0) : previous.pcmAnchorTick,elapsed,
        previous.frames,previous.velocity,previous.fade,previous.anchorTick,previous.anchorSourceTick,
        oldLap.startFrame >= 0 ? oldLap.originFrame() : previous.legacyRawAnchorFrame,oldFramesUntilEnd,
        previous.legacyRawAnchorFrame >= 0 && previous.legacyRawFixedBpm == 0,pending.explicitImmediateStopTrack,
        stopAllRequest};
    if (sink.transition) sink.transition(sink.context,edge);
    if (block.followActionsEnabled && sink.followOnLaunch && edge.newClip != 0) {
        const auto follow = sink.followOnLaunch(sink.context,edge);
        if (follow && follow->tick > tick && follow->request.track == track.id &&
            (follow->request.kind == LaunchRequestKind::StopTrack ||
             follow->request.kind == LaunchRequestKind::SlotPress)) {
            applyFollow(*follow,block,view,tick,edge.sample + 1);
        }
    }
    return true;
}

void Launcher::render(Track& track, const LaunchBlock& block, const LaunchView& view,
                      LaunchSink sink, std::int64_t tick, std::int32_t cursor,
                      std::int32_t end) noexcept {
    auto phaseChangedAtCursor = false;
    std::uint64_t projectedRawRun = 0;
    auto refusedUserStartAtCursor = false;
    if (track.run.legacyRawAnchorFrame >= 0 && track.run.legacyRawFrameRate != block.sampleRate)
        track.run.legacyRawAnchorFrame = -1;
    while (cursor < end) {
        const LaunchSlot* preparedSlot = nullptr;
        if (track.run.clip != 0) {
            preparedSlot = findSlot(view,track.id,track.run.scene);
            if (!preparedSlot || preparedSlot->clip != track.run.clip)
                preparedSlot = findClip(view,track.id,track.run.clip);
            if (preparedSlot) {
                track.run.scene = preparedSlot->scene;
                track.run.fade = preparedSlot->fade;
                if (track.run.legacyRawFixedBpm != preparedSlot->legacyRawFixedBpm)
                    track.run.legacyRawFixedBpm = 0;
            }
        }
        if (track.run.region && !(track.run.physicalRegion
              ? physicalRegionFits(preparedSlot,*track.run.physicalRegion)
              : regionFits(preparedSlot,*track.run.region))) {
            track.run.region.reset();
            track.run.physicalRegion.reset();
            track.run.physicalCueFrame = -1;
            if (occupied(preparedSlot)) {
                const auto start = preparedSlot->startTick;
                const auto position = wrapSource(*preparedSlot,std::max(track.run.sourceTick,start));
                phaseChangedAtCursor |= track.run.moveSource(position < sourceEnd(*preparedSlot) ? position : start,tick,sink);
            }
        }
        LaunchSlot regionGeometry;
        const auto* slot = effectiveSlot(preparedSlot,track.run.region,track.run.physicalRegion,regionGeometry);
        const auto elapsed = track.run.frames - track.run.pcmAnchorFrame;
        const auto lap = cuedPhysicalLap(slot,track.run.completedLoops,track.run.physicalCueFrame);
        const bool reanchor = lap.startFrame < 0 && slot && cursor == 0 && block.reanchorAudioSources &&
            !track.run.nativePlacement && track.run.legacyRawAnchorFrame < 0;
        if (lap.startFrame >= 0) {
            track.run.pcmAnchorTick = lap.tickAt(0);
            track.run.sourceTick = lap.tickAt(elapsed);
        } else if (reanchor && slot->nativePcmClock && track.run.frames != 0 && projectedRawRun != track.run.serial &&
                   sink.rawSourceTickAfterBankChange) {
            if (const auto rawTick = sink.rawSourceTickAfterBankChange(sink.context,track.run.clip,
                    track.run.pcmAnchorTick,track.run.frames-track.run.pcmAnchorFrame)) {
                // Raw audio changes its tick projection, not its physical phase.
                // Retain the old PCM anchor for any outgoing edge at this sample.
                projectedRawRun = track.run.serial;
                track.run.anchorTick = tick;
                track.run.anchorSourceTick = track.run.sourceTick = *rawTick;
            }
        }
        auto sourceOffset = block.frames;
        auto sourceTick = lastTick;
        auto projectedEnd = lastTick;
        if (track.run.clip != 0 && !occupied(slot)) {
            sourceOffset = cursor;
            sourceTick = tick;
        } else if (lap.startFrame >= 0) {
            const auto remaining = std::max<std::int64_t>(0,lap.length() - elapsed);
            if (remaining <= block.frames - cursor) {
                sourceOffset = cursor + static_cast<std::int32_t>(remaining);
                sourceTick = atSample(block,block.sample + sourceOffset);
            }
        } else if (slot && track.run.nativePlacement) {
            projectedEnd = track.run.nativePlacement.end;
            sourceTick = atSample(block,projectedEnd);
            sourceOffset = std::max(cursor,offsetForSample(block,projectedEnd));
        } else if (slot) {
            const auto untilEnd = std::max<std::int64_t>(0,sourceEnd(*slot) - track.run.anchorSourceTick);
            sourceTick = add(track.run.anchorTick,untilEnd);
            const auto endSample = sourceTick == lastTick ? lastTick : block.sampleAtTick(block.clock,sourceTick);
            sourceOffset = std::max(cursor,sourceTick == lastTick ? block.frames : offsetForSample(block,endSample));
            if (sourceOffset == cursor && untilEnd > 0 && phaseChangedAtCursor) ++sourceOffset;
            if (!loops(*slot)) projectedEnd = endSample;
        }
        std::optional<Pending>* next = nullptr;
        auto boundary = end;
        bool editRegion = false;
        const bool prepared = track.dueScene && track.dueScene->prepared;
        const auto usesPhysicalLaps = [lap](const Pending& pending) noexcept {
            return lap.startFrame >= 0 && pending.physicalLaps > 0;
        };
        for (auto* candidate : {prepared ? &track.dueScene : &track.back, &track.user, &track.gateStop,
                                prepared ? &track.back : &track.dueScene, &track.follow, &track.repeat}) {
            if (!*candidate) continue;
            const auto earliest = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                (*candidate)->earliestSample - block.sample, 0, block.frames));
            auto due = offsetAt(block,(*candidate)->tick);
            if (usesPhysicalLaps(**candidate)) {
                if (track.run.completedLoops + 1 < static_cast<std::uint64_t>((*candidate)->physicalLaps))
                    continue;
                due = sourceOffset;
            }
            const auto offset = std::max({cursor,earliest,due});
            if (offset < boundary) {
                boundary = offset;
                next = candidate;
            }
        }
        if (track.regionEdit) {
            const auto& pending = *track.regionEdit;
            const auto fits = pending.physical ? physicalRegionFits(preparedSlot,*pending.physical)
                                               : regionFits(preparedSlot,pending.edit.region);
            if (pending.edit.clip != track.run.clip || pending.edit.run != track.run.serial || !fits) {
                track.regionEdit.reset();
            } else {
                const auto editSample = pending.edit.rate == ClipUpdateRate::None
                    ? pending.boundary.sample : block.sampleAtTick(block.clock,pending.boundary.tick);
                const auto relative = std::max(block.sample,editSample) - block.sample;
                const auto offset = static_cast<std::int32_t>(std::min<std::int64_t>(
                    block.frames,std::max<std::int64_t>(cursor,relative)));
                // Saved raw Follow forecasts already defer to this region at its cut.
                const bool tiedResidentRawFollow = offset == boundary && next == &track.follow &&
                    (*next)->nativeAuthority && slot && slot->nativePcmClock;
                if (offset < boundary || tiedResidentRawFollow) {
                    boundary = offset;
                    next = nullptr;
                    editRegion = true;
                }
            }
        }
        if (sourceOffset < boundary) {
            boundary = sourceOffset;
            next = nullptr;
            editRegion = false;
        }
        auto edgeTick = next && !usesPhysicalLaps(**next) ? (*next)->tick : sourceTick;
        if (editRegion) {
            const auto target = track.regionEdit->boundary.tick;
            edgeTick = block.sampleAtTick(block.clock,target) == block.sample + boundary
                ? target : atSample(block,block.sample + boundary);
        }
        if (offsetAt(block,edgeTick) < boundary)
            edgeTick = atSample(block,block.sample + boundary);
        const auto nextTick = boundary < end ? edgeTick : atSample(block,block.sample + boundary);
        const auto atSourceEdge = slot && sourceOffset == boundary &&
            (boundary < block.frames || (track.run.nativePlacement ? projectedEnd == block.sample+boundary
             : sourceTick != lastTick && block.sampleAtTick(block.clock,sourceTick) == block.sample+boundary));
        if (boundary > cursor) {
            if (reanchor && (!slot->nativePcmClock || projectedRawRun == track.run.serial)) {
                track.run.pcmAnchorTick = track.run.sourceTick;
                track.run.pcmAnchorFrame = track.run.frames;
            }
            auto endSource = track.run.sourceTick;
            if (slot) {
                if (lap.startFrame >= 0)
                    endSource = lap.tickAt(add(elapsed,boundary-cursor));
                else
                    endSource = atSourceEdge ? sourceEnd(*slot) : std::min(sourceEnd(*slot),
                        add(track.run.anchorSourceTick,std::max<std::int64_t>(0,nextTick - track.run.anchorTick)));
            }
            if (sink.section) sink.section(sink.context, {track.id,track.run.clip,track.run.sourceTick,
                endSource,cursor,boundary-cursor,track.run.velocity,track.run.arrangement,
                slot && slot->fade,track.run.serial,track.run.frames,tick,
                track.run.pcmAnchorTick,track.run.frames-track.run.pcmAnchorFrame,track.run.region.has_value(),
                track.run.anchorTick,track.run.anchorSourceTick,
                lap.startFrame >= 0 ? lap.originFrame() : track.run.legacyRawAnchorFrame,
                track.run.legacyRawAnchorFrame >= 0 && track.run.legacyRawFixedBpm == 0});
            track.run.sourceTick = endSource;
            track.run.frames = add(track.run.frames,boundary-cursor);
            cursor = boundary;
            phaseChangedAtCursor = false;
            refusedUserStartAtCursor = false;
        }
        if (cursor == end) break;
        if (next) {
            auto pending = **next;
            next->reset();
            if (next == &track.follow && !currentNativeFollow(track,pending,sink)) {
                // A new media bank or source authority cannot inherit this
                // exact-step cue as an ordinary unleased Follow.
                tick = nextTick;
                continue;
            }
            if (usesPhysicalLaps(pending) && pending.grid != LaunchQuantization::None) {
                const auto sample = block.sample + cursor;
                const auto target = gridAtOrAfterSample(block,pending.grid,sample);
                const auto targetSample = target == lastTick ? lastTick : block.sampleAtTick(block.clock,target);
                if (targetSample != sample) {
                    pending.tick = target;
                    pending.physicalLaps = 0;
                    *next = pending;
                    continue;
                }
                edgeTick = target;
            }
            if (pending.linkedAdmission == LaunchCueAdmission::MusicalLinked &&
                (!hasMusicalLap(slot,pending.minimumMusicalLapTicks) ||
                 (pending.recheckNativeLoopCue &&
                  !supportsNativeLoopCue(pending,findSlot(view,track.id,pending.scene),sink))))
                pending.linkedAdmission = LaunchCueAdmission::None;
            if (next == &track.follow && pending.linkedAdmission != LaunchCueAdmission::None && refusedUserStartAtCursor) {
                // A due manual Start owns its sample even when its cue is cold.
                // A Follow deferred to a later grid already continued above.
                tick = nextTick;
                continue;
            }
            if (atSourceEdge) track.run.sourceTick = sourceEnd(*slot);
            const auto run = track.run.serial;
            auto cueAdmission = LaunchCueAdmission::None;
            if (next == &track.user && !pending.sceneGesture) {
                if (pending.grid != LaunchQuantization::None) cueAdmission = LaunchCueAdmission::Scheduled;
                else cueAdmission = pending.repeat ? LaunchCueAdmission::HeldRepeat : LaunchCueAdmission::ReadyOnly;
            } else if (next == &track.follow) {
                cueAdmission = pending.linkedAdmission;
            }
            if (transition(track,block,view,sink,pending,cursor,edgeTick,cueAdmission,projectedEnd)) {
                if (track.dueScene && track.dueScene->earliestSample <= block.sample + cursor)
                    track.dueScene.reset();
                if (pending.prepared) {
                    for (auto* other : {&track.back,&track.user,&track.gateStop}) {
                        if (*other && (*other)->earliestSample <= block.sample + cursor &&
                            offsetAt(block,(*other)->tick) <= cursor) other->reset();
                    }
                }
            } else if (next == &track.user && pending.action == Action::Start && !pending.sceneGesture) {
                const auto* requested = findSlot(view,track.id,pending.scene);
                refusedUserStartAtCursor = occupied(requested) && requested->clip == pending.clip;
            }
            phaseChangedAtCursor = phaseChangedAtCursor || run != track.run.serial;
        } else if (editRegion) {
            const auto region = track.regionEdit->edit.region;
            track.run.physicalRegion = track.regionEdit->physical;
            track.regionEdit.reset();
            track.run.region = region;
            if (track.run.nativePlacement && sink.keepsNativePlacement)
                sink.keepsNativePlacement(sink.context,track.id,track.run.clip,track.run.serial,false);
            track.run.nativePlacement = {};
            if (const auto& frames = track.run.physicalRegion; frames && lap.startFrame >= 0) {
                const auto played = std::min(lap.length(),track.run.frames - track.run.pcmAnchorFrame);
                auto frame = std::max(frames->startFrame,lap.originFrame() + played);
                if (frames->loopEndFrame && frame >= frames->loopEndFrame)
                    frame = frames->loopBeginFrame + (frame - frames->loopEndFrame) %
                        (frames->loopEndFrame - frames->loopBeginFrame);
                else if (frame >= frames->endFrame)
                    frame = frames->startFrame;
                const auto extent = physicalExtent(*preparedSlot);
                const auto editedSourceTick = extent.tickAt(frame - extent.startFrame);
                track.run.physicalCueFrame = frame;
                track.run.sourceTick = track.run.anchorSourceTick = track.run.pcmAnchorTick = editedSourceTick;
                track.run.anchorTick = edgeTick;
                track.run.pcmAnchorFrame = track.run.frames;
                phaseChangedAtCursor = true;
                tick = nextTick;
                continue;
            }
            auto revisedPosition = std::max(track.run.sourceTick,region.start);
            if (region.loop && revisedPosition >= region.loop->end) {
                revisedPosition = region.loop->begin + (revisedPosition - region.loop->end) %
                    (region.loop->end - region.loop->begin);
            } else if (revisedPosition >= region.end) {
                revisedPosition = region.start;
            }
            phaseChangedAtCursor |= track.run.moveSource(revisedPosition,edgeTick,sink);
        } else if (occupied(slot) && loops(*slot)) {
            track.run.sourceTick = track.run.anchorSourceTick = slot->loopStartTick;
            track.run.anchorTick = nextTick;
            track.run.pcmAnchorTick = slot->loopStartTick;
            track.run.pcmAnchorFrame = track.run.frames;
            if (track.run.legacyRawAnchorFrame >= 0 && sink.legacyRawAnchor)
                track.run.legacyRawAnchorFrame = sink.legacyRawAnchor(sink.context,track.run.clip,slot->loopStartTick);
            track.run.physicalCueFrame = -1;
            ++track.run.completedLoops;
            phaseChangedAtCursor = true;
        } else {
            // A follow action can be due after a one-shot has stopped sounding.
            const auto follow = track.follow;
            const auto repeat = track.repeat;
            transition(track,block,view,sink,Pending{Action::Stop,nextTick},cursor,nextTick,
                       LaunchCueAdmission::None,projectedEnd);
            track.follow = follow;
            track.repeat = repeat;
        }
        tick = nextTick;
    }
}

Launcher::RetargetResult Launcher::retarget(std::span<const LaunchRequest> requests,
                                            const LaunchBlock& block, const LaunchView& view, LaunchSink sink) noexcept {
    if (requests.empty() || requests.size() > LaunchGestureQueue::capacity || !requests.front().scene)
        return RetargetResult::Rejected;
    const auto scene = *requests.front().scene;
    std::array<std::int64_t, LaunchGestureQueue::capacity> tracks{};
    std::size_t count = 0;
    for (const auto& request : requests) {
        if (request.kind != LaunchRequestKind::RetargetRunning || request.incarnation != block.incarnation ||
            request.scene != scene || scene <= 0 || !request.track || !request.clip || !request.expectedClip ||
            *request.clip <= 0 || request.clip == request.expectedClip || request.expectedRun == 0)
            return RetargetResult::Rejected;
        const auto* track = findTrack(*request.track);
        if (!track || track->run.clip != *request.expectedClip || track->run.serial != request.expectedRun ||
            track->run.nativePlacement) return RetargetResult::Rejected;
        tracks[count++] = *request.track;
    }
    auto* end = tracks.data() + count;
    std::sort(tracks.data(),end);
    if (std::adjacent_find(tracks.data(),end) != end)
        return RetargetResult::Rejected;
    if (!std::binary_search(view.scenes.begin(),view.scenes.end(),scene))
        return RetargetResult::PendingView;

    for (const auto& request : requests) {
        const auto* before = findClip(view,*request.track,*request.expectedClip);
        const auto* after = findSlot(view,*request.track,scene);
        if (!occupied(before) || !occupied(after) || after->clip != *request.clip ||
            before->startTick != after->startTick || before->endTick != after->endTick ||
            before->loopStartTick != after->loopStartTick || before->loopEndTick != after->loopEndTick ||
            before->physicalStartFrame != after->physicalStartFrame || before->physicalFrames != after->physicalFrames ||
            before->physicalLoopBeginFrame != after->physicalLoopBeginFrame ||
            before->physicalLoopEndFrame != after->physicalLoopEndFrame ||
            before->mode != after->mode || before->quantization != after->quantization ||
            before->legato != after->legato || before->fade != after->fade || before->velocityAmount != after->velocityAmount)
            return RetargetResult::Rejected;
    }
    for (const auto& request : requests) {
        auto& track = *findTrack(*request.track);
        const auto rebindRunRequest = [&](std::optional<Pending>& pending) {
            if (pending && pending->clip == *request.expectedClip) {
                pending->clip = *request.clip;
                pending->scene = scene;
            }
        };
        rebindRunRequest(track.repeat);
        rebindRunRequest(track.gateStop);
        if (track.user && track.user->action == Action::Stop && !track.user->sceneGesture)
            rebindRunRequest(track.user);
        // No new run edge, chase, gain ramp or Follow Action draw. The new
        // clip section names the copy and the old run's exact clock and age.
        if (sink.retargeted) {
            const auto& before = *findClip(view,track.id,*request.expectedClip);
            const auto& after = *findSlot(view,track.id,scene);
            sink.retargeted(sink.context,before,after,track.run.serial);
        }
        track.run.clip = *request.clip;
        track.run.scene = scene;
    }
    return RetargetResult::Applied;
}

void Launcher::drain(const LaunchBlock& block, const LaunchView& view, std::int64_t now, LaunchSink sink) noexcept {
    ++admission_;
    if (deferredRetargetSize_ &&
        retarget(std::span(deferredRetarget_).first(deferredRetargetSize_),block,view,sink) != RetargetResult::PendingView)
        deferredRetargetSize_ = 0;
    for (std::size_t remaining = LaunchGestureQueue::capacity; remaining > 0;) {
        const auto result = gestures_.pop(batch_);
        if (result.status != LaunchGestureQueue::PopStatus::Ready) break;
        const auto gesture = std::span(batch_).first(result.size);
        if (std::any_of(gesture.begin(),gesture.end(),[](const LaunchRequest& request) {
                return request.kind == LaunchRequestKind::RetargetRunning;
            })) {
            switch (retarget(gesture,block,view,sink)) {
            case RetargetResult::PendingView:
                std::copy_n(gesture.data(),gesture.size(),deferredRetarget_.data());
                deferredRetargetSize_ = gesture.size();
                break;
            case RetargetResult::Applied:
                deferredRetargetSize_ = 0;
                break;
            case RetargetResult::Rejected:
                break;
            }
        } else if (std::all_of(gesture.begin(),gesture.end(),
                        [&](const auto& request) { return valid(request,block,view); })) {
            // Reserve zero for the ordinary Stop route at sequence wrap.
            for (std::size_t i=0; i<gesture.size(); ++i)
                applyUser(gesture[i],block,view,now,result.firstSequence+i+1);
        }
        // A producer may refill the ring while it is drained. Bound the
        // callback's admission work even under continuous owner activity.
        if (result.size >= remaining) break;
        remaining -= result.size;
    }
}

bool Launcher::admitWhileStopped(const LaunchBlock& block, const LaunchView& view, LaunchSink sink,
                                 bool transportJustStopped, bool atRollingBoundary) noexcept {
    timedPrefix_.reset();
    if (!block.tickAtSample || !block.sampleAtTick || block.sample < 0 || view.tracks.size() > tracks_.size())
        return false;
    adopt(block,view,sink);
    discardUnpublishedScene(block);
    const auto now = atSample(block,block.sample);
    drain(block,view,now,sink);
    const auto active = std::span(activeTracks_,trackCount_);
    const auto fresh = [this](const std::optional<Pending>& pending) {
        return pending && pending->admission == admission_;
    };
    const auto holdSlotStart = [transportJustStopped](const Pending& pending) {
        return transportJustStopped && pending.action == Action::Start && !pending.sceneGesture;
    };
    if (std::any_of(active.begin(),active.end(),[&](const Track& track) {
            return fresh(track.user) && !holdSlotStart(*track.user) && (track.user->action == Action::Start ||
                (emptySceneStartsStoppedTransport && track.user->sceneGesture));
        })) return true;
    if (userScene_ && userScene_->admission == admission_) {
        const auto scene = *userScene_;
        userScene_.reset();
        settleScene(scene,false,false,block,view,sink,0);
    }
    for (auto& track : active) {
        for (auto* request : {&track.back,&track.user,&track.gateStop}) {
            if (!*request) continue;
            const auto& candidate = **request;
            if (transportJustStopped && request == &track.user && candidate.action == Action::Stop &&
                candidate.clip == 0 && !candidate.sceneGesture && candidate.grid != LaunchQuantization::None) {
                // A rolling prefix can drain the Stop and end just before
                // its due sample. Treat that exact held boundary as due.
                const auto due = block.sampleAtTick(block.clock,candidate.tick);
                if (due > block.sample || (!fresh(*request) &&
                    (!atRollingBoundary || due != block.sample || candidate.earliestSample > block.sample))) continue;
            } else if (!fresh(*request)) continue;
            // The unheard slot command can run on explicit resume or be
            // replaced by a later gesture after the clock has been held.
            if (request == &track.user && holdSlotStart(candidate)) continue;
            const auto pending = candidate;
            request->reset();
            transition(track,block,view,sink,pending,0,now);
        }
        if (track.run.clip && !occupied(findClip(view,track.id,track.run.clip)))
            transition(track,block,view,sink,Pending{Action::Stop,now},0,now);
    }
    publishStatus(block,view,sink,false,now);
    return false;
}

bool Launcher::freezeTimedScenePrefix(const LaunchBlock& block, std::uint64_t token) noexcept {
    if (block.sample != nextSample_ || block.arrangementWrap || block.incarnation != incarnation_ ||
        !block.tickAtSample || atSample(block,block.sample) != nextTick_ || block.followPass != followPass_ ||
        timedPrefix_ || deferredRetargetSize_ || userScene_ || followScene_ || !gestures_.emptyOnDriver() ||
        regionRead_.load(std::memory_order_relaxed) != regionWritten_.load(std::memory_order_acquire)) return false;
    timedPrefix_ = TimedPrefix{block.sample,block.incarnation,block.followPass,token};
    return true;
}

bool Launcher::freezeIdleClock(const LaunchBlock& block,std::span<const LaunchSlot* const> physicalRaw,
                               LinkRawRun* rawRun) noexcept {
    if (!canProcessBlockRange(block) || physicalRaw.size()>2 || (rawRun && physicalRaw.size()!=1)) return false;
    if (rawRun) rawRun->frame = -1;
    for (std::size_t i = 0; i < trackCount_; ++i) {
        const auto& track = activeTracks_[i];
        if (track.user || track.back || track.gateStop || track.follow || track.repeat ||
            track.sceneFollow || track.dueScene || track.regionEdit) return false;
        const auto& run = track.run;
        if (run.arrangement && !run.clip) continue;
        const auto found=std::ranges::find_if(physicalRaw,[&](const LaunchSlot* slot) { return slot->track==track.id; });
        if (found==physicalRaw.end()) return false;
        const auto& slot=**found;
        if (!run.serial || (rawRun && run.serial!=rawRun->serial) ||
            run.clip!=slot.clip || run.scene!=slot.scene || run.arrangement || run.fade ||
            run.region || run.physicalRegion || run.nativePlacement || run.physicalCueFrame>=0 ||
            run.legacyRawAnchorFrame>=0 || run.carryPhysicalFollowAt>=0 ||
            run.completedLoops || run.pcmAnchorFrame!=0 || run.pcmAnchorTick!=slot.startTick ||
            run.frames<=0 || run.frames>=slot.physicalFrames-block.frames)
            return false;
        // The saved physical lap supplies both PCM origin and source tick.
        // With no edge in this slice, the new timeline tick cannot move either.
        if (run.sourceTick!=physicalExtent(slot).tickAt(run.frames)) return false;
        if (rawRun) {
            if (slot.physicalStartFrame<0 || slot.physicalStartFrame>lastTick-run.frames) return false;
            // The reader leases absolute source frames, including saved Start.
            rawRun->frame=slot.physicalStartFrame+run.frames;
        }
    }
    return (!rawRun || rawRun->frame>=0) && freezeTimedScenePrefix(block,0);
}

bool Launcher::idleClockFrozen(const LaunchBlock& block) const noexcept {
    return timedPrefix_ && timedPrefix_->token == 0 && !block.arrangementWrap &&
        timedPrefix_->sample == block.sample && timedPrefix_->incarnation == block.incarnation &&
        timedPrefix_->followPass == block.followPass && !block.preparedScene;
}

void Launcher::releaseIdleClock() noexcept {
    if (timedPrefix_ && timedPrefix_->token == 0) timedPrefix_.reset();
}

void Launcher::abandonSelectedScene(std::uint64_t token) noexcept {
    timedPrefix_.reset();
    if (userScene_ && userScene_->preparedToken == token) {
        LaunchBlock revoked;
        revoked.preparedScenePinned = true;
        discardUnpublishedScene(revoked);
    }
    lastPreparedScene_ = std::max(lastPreparedScene_,token);
}

std::optional<std::size_t> Launcher::planTimedSceneActions(const LaunchBlock& block, const LaunchView& candidate,
        const PreparedSceneLaunch& scene, std::span<TimedSceneAction> result, std::int64_t workerTarget) const noexcept {
    if (!timedPrefix_ || !block.sampleAtTick || timedPrefix_->sample != block.sample ||
        timedPrefix_->incarnation != block.incarnation || timedPrefix_->followPass != block.followPass ||
        timedPrefix_->token != scene.token || scene.token <= lastPreparedScene_ ||
        block.sampleAtTick(block.clock,scene.tick) != block.sample ||
        !std::isfinite(scene.velocity) || candidate.tracks.size() != trackCount_ || result.size() < trackCount_ ||
        !std::binary_search(candidate.scenes.begin(),candidate.scenes.end(),scene.scene)) return {};

    const ScenePending pending{scene.scene,scene.tick,0,LaunchQuantization::None,admission_ + 1,scene.token,scene.velocity};
    auto count = std::size_t{0};
    for (const auto& track : std::span(activeTracks_,trackCount_)) {
        if (candidate.tracks[static_cast<std::size_t>(&track - activeTracks_)] != track.id ||
            track.regionEdit || track.run.region || track.run.physicalRegion || track.run.nativePlacement ||
            track.user || track.back || track.gateStop || track.follow || track.repeat ||
            track.dueScene || track.sceneFollow) return {};
        const auto action = preparedFollower(track,candidate,pending,block.sample,scene.tick);
        const auto* cell = findSlot(candidate,track.id,scene.scene);
        const bool continues = cell && cell->clip == 0 && !cell->hasStop;
        if (!action && !continues) continue;
        const bool savedStop = cell && cell->clip == 0 && cell->hasStop && action && action->action == Action::Stop;

        const auto& run = track.run;
        const bool idle = run.clip == 0 && run.serial == 0;
        const bool clearIdle = !run.fade && run.physicalCueFrame < 0 && run.legacyRawAnchorFrame < 0 &&
            run.completedLoops == 0;
        if ((continues || savedStop) && idle) {
            // Both empty cells can act on a clear track without a source.
            // An active run at End still follows the live-run path.
            if (!clearIdle) return {};
            const auto kind = savedStop ? TimedSceneActionKind::Stop : TimedSceneActionKind::KeepIdle;
            result[count++] = {kind,track.id,0,0,0,{}};
            continue;
        }
        const auto* previous = run.clip ? findClip(candidate,track.id,run.clip) : nullptr;
        if (run.clip && !occupied(previous)) return {};
        const auto lap = cuedPhysicalLap(previous,run.completedLoops,run.physicalCueFrame);
        if (continues || action->action == Action::Stop) {
            if (!cell || cell->clip != 0 || !previous || !run.serial || previous->physicalStartFrame < 0 ||
                previous->physicalFrames <= 0 || previous->physicalLoopEndFrame || previous->fade ||
                previous->mode != LaunchMode::Trigger) return {};
            if (continues) {
                const auto elapsed = run.frames - run.pcmAnchorFrame;
                // The old prefix can end exactly with this lap still live.
                // Let the selected suffix settle its natural Stop.
                if (elapsed < 0 || elapsed > lap.length()) return {};
                result[count++] = {TimedSceneActionKind::Continue,track.id,run.clip,run.clip,run.serial,
                    {run.sourceTick,lap.originFrame()+elapsed}};
            } else {
                result[count++] = {TimedSceneActionKind::Stop,track.id,0,run.clip,run.serial,{}};
            }
            continue;
        }
        if (action->action != Action::Start || !occupied(cell)) return {};
        const auto& target = *cell;
        auto sourceTick = run.sourceTick;
        if (previous && lap.startFrame < 0) {
            const auto endTick = add(run.anchorTick,std::max<std::int64_t>(0,sourceEnd(*previous) - run.anchorSourceTick));
            if (endTick != lastTick && block.sampleAtTick(block.clock,endTick) <= block.sample)
                sourceTick = sourceEnd(*previous);
        }
        const auto elapsed = run.frames-run.pcmAnchorFrame;
        if (workerTarget && target.clip == workerTarget) {
            if (!target.legato || target.physicalFrames > 0 || target.fade || loops(target) ||
                target.mode != LaunchMode::Trigger || !previous || !run.serial || previous->clip == target.clip ||
                previous->fade || previous->mode != LaunchMode::Trigger || lap.startFrame < 0 ||
                previous->physicalLoopEndFrame || loops(*previous) || elapsed < 0 || elapsed >= lap.length()) return {};
        } else if (target.physicalFrames <= 0) {
            if (!target.legato || loops(target) || !block.tickAtSample) return {};
            if (idle) {
                if (!clearIdle) return {};
            } else if (!previous || !run.serial || previous->clip == target.clip || lap.startFrame >= 0 ||
                       loops(*previous) || sourceTick < previous->startTick || sourceTick >= sourceEnd(*previous)) {
                return {};
            }
        }
        auto cue = cueFromPrevious(target,previous,lap,elapsed,sourceTick);
        // An idle track opens its first physical lap at saved Start. Keep
        // that exact aperture in the plan even when no phase was inherited.
        if (idle && target.physicalFrames > 0)
            cue.physicalFrame = target.physicalStartFrame;
        result[count++] = {TimedSceneActionKind::Start,track.id,target.clip,run.clip,run.serial,cue};
    }
    return count;
}

bool Launcher::process(const LaunchBlock& block, const LaunchView& view, LaunchSink sink,
                       std::span<const LaunchFollowRequest> follow) noexcept {
    const auto prefix = timedPrefix_;
    timedPrefix_.reset();
    if (!canProcessBlockRange(block) || view.tracks.size() > tracks_.size()) return false;
    adopt(block,view,sink);
    discardUnpublishedScene(block);
    const auto now = atSample(block,block.sample);
    const auto active = std::span(activeTracks_,trackCount_);
    const auto uninterrupted = nextSample_ < 0 || block.sample == nextSample_;
    for (auto& track : active)
        if (track.run.nativePlacement && (!sink.keepsNativePlacement ||
            !sink.keepsNativePlacement(sink.context,track.id,track.run.clip,track.run.serial,uninterrupted)))
            track.run.nativePlacement = {};
    if (followPass_ != block.followPass) {
        for (auto& track : active) {
            track.followOrdinal = 0;
            // A covered paused End handover preserves an existing linked
            // Stop only on the ordinary resume at the held playhead.
            if (track.run.carryPhysicalFollowAt != block.sample ||
                track.run.carryPhysicalFollowRevision != block.transportRevision) track.follow.reset();
            track.run.carryPhysicalFollowAt = -1;
        }
        sceneOrdinal_ = 0;
        cancelSceneFollow();
        followPass_ = block.followPass;
    }
    if (nextSample_ >= 0 && (block.sample != nextSample_ || now != nextTick_)) {
        for (auto& track : active) {
            track.run.anchorTick = now;
            track.run.anchorSourceTick = track.run.sourceTick;
        }
    }
    if (!block.followActionsEnabled) {
        for (auto& track : active) track.follow.reset();
        cancelSceneFollow();
    }
    if (nextSample_ >= 0 && block.sample != nextSample_) {
        // A natural loop must still reach a grid deadline even if the loop is
        // shorter than its grid. An explicit locate resolves its new grid.
        for (auto& track : active) {
            for (auto* pending : {&track.back,&track.user,&track.gateStop}) {
                if (*pending) {
                    if (userScene_ && userScene_->preparedToken && (*pending)->sceneGesture &&
                        (*pending)->scene == userScene_->scene)
                        continue;
                    (*pending)->tick = block.arrangementWrap && preserveQuantizedDeadlinesAcrossArrangementWrap
                        ? add(now,std::max<std::int64_t>(0,(*pending)->tick-nextTick_))
                        : gridForPress(block,(*pending)->grid,now);
                }
            }
            for (auto* pending : {&track.follow,&track.repeat}) {
                if (*pending) {
                    (*pending)->tick = add(now,std::max<std::int64_t>(0,(*pending)->tick-nextTick_));
                    (*pending)->earliestSample = block.sample;
                }
            }
            if (track.regionEdit) {
                auto& pending = *track.regionEdit;
                if (block.arrangementWrap) {
                    pending.boundary.tick = add(now,std::max<std::int64_t>(0,pending.boundary.tick-nextTick_));
                    pending.boundary.sample = block.sampleAtTick(block.clock,pending.boundary.tick);
                } else if (const auto boundary = nextClipUpdateBoundary(block,block.sample,pending.edit.rate,true)) {
                    pending.boundary = *boundary;
                } else {
                    track.regionEdit.reset();
                }
            }
        }
        if (userScene_ && !userScene_->preparedToken) {
            userScene_->tick = block.arrangementWrap && preserveQuantizedDeadlinesAcrossArrangementWrap
                ? add(now,std::max<std::int64_t>(0,userScene_->tick-nextTick_))
                : gridForPress(block,userScene_->grid,now);
        }
        if (followScene_) {
            followScene_->tick = add(now,std::max<std::int64_t>(0,followScene_->tick-nextTick_));
            followScene_->earliestSample = block.sample;
        }
    }
    const bool frozen = prefix && !block.arrangementWrap && prefix->sample == block.sample &&
        prefix->incarnation == block.incarnation && prefix->followPass == block.followPass &&
        (!block.preparedScene || block.preparedScene->token <= lastPreparedScene_ ||
         block.preparedScene->token == prefix->token);
    if (frozen) ++admission_;
    else {
        drain(block,view,now,sink);
        drainRegionEdits(block,view);
    }
    if (block.preparedScene && block.preparedScene->token > lastPreparedScene_) {
        const auto& scene = *block.preparedScene;
        lastPreparedScene_ = scene.token;
        if (scene.tick >= 0 && std::isfinite(scene.velocity) &&
            std::binary_search(view.scenes.begin(),view.scenes.end(),scene.scene))
            armUserScene({scene.scene,scene.tick,0,LaunchQuantization::None,admission_,scene.token},
                scene.velocity,block,view,now);
    }
    for (const auto& due : follow) applyFollow(due,block,view,now);
    // Both candidates must come from this drained callback prefix, before
    // ascending track traversal can emit either track's outgoing tails.
    if (sink.stagePairedScheduledCarry && uninterrupted && !block.arrangementWrap &&
        !frozen && active.size() == 2 && !userScene_ && !followScene_) {
        const auto first = scheduledCarryCandidate(active.front(),block,view);
        const auto second = scheduledCarryCandidate(active.back(),block,view);
        if (first && second) {
            const std::array pair{*first,*second};
            sink.stagePairedScheduledCarry(sink.context,pair);
        }
    }
    auto cursor = std::int32_t{0};
    while (cursor < block.frames) {
        const auto sceneOffset = [&](const std::optional<ScenePending>& pending) {
            if (!pending) return block.frames;
            const auto earliest = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                pending->earliestSample - block.sample,0,block.frames));
            return std::max({cursor,earliest,offsetAt(block,pending->tick)});
        };
        const auto userOffset = sceneOffset(userScene_);
        const auto followOffset = sceneOffset(followScene_);
        const auto end = std::min(userOffset,followOffset);
        if (end > cursor) {
            const auto tick = atSample(block,block.sample + cursor);
            for (auto& track : active) render(track,block,view,sink,tick,cursor,end);
            cursor = end;
        }
        if (cursor == block.frames) break;
        const bool fromFollow = followOffset < userOffset;
        auto& next = fromFollow ? followScene_ : userScene_;
        const auto pending = *next;
        next.reset();
        settleScene(pending,fromFollow,true,block,view,sink,cursor);
    }
    nextSample_ = block.sample + block.frames;
    nextTick_ = atSample(block,nextSample_);
    publishStatus(block,view,sink,true,nextTick_);
    return true;
}

std::optional<LaunchScheduledCarryCandidate> Launcher::scheduledCarryCandidate(
        const Track& track,const LaunchBlock& block,const LaunchView& view) const noexcept {
    if (!track.user || track.back || track.gateStop || track.dueScene || track.follow ||
        track.repeat || track.sceneFollow || track.regionEdit) return {};
    const auto& due = *track.user;
    if (due.action != Action::Start || !due.repeat || due.grid == LaunchQuantization::None ||
        due.sceneGesture || due.prepared || due.earliestSample > block.sample ||
        due.tick == lastTick || block.sampleAtTick(block.clock,due.tick) != block.sample) return {};
    const auto* target = findSlot(view,track.id,due.scene);
    const auto& run = track.run;
    const auto* previous = findSlot(view,track.id,run.scene);
    if (!occupied(target) || target->clip != due.clip || !target->legato || !target->fade ||
        target->mode != LaunchMode::Repeat || target->physicalFrames > 0 || loops(*target) ||
        !occupied(previous) || previous->clip != run.clip || target->clip == run.clip ||
        !run.serial || run.arrangement || run.fade || previous->fade || loops(*previous) || run.region ||
        run.physicalRegion || run.nativePlacement) return {};
    const auto lap = cuedPhysicalLap(previous,run.completedLoops,run.physicalCueFrame);
    const auto elapsed = run.frames-run.pcmAnchorFrame;
    if (elapsed < 0 || (lap.startFrame >= 0 ? elapsed >= lap.length()
        : run.sourceTick < previous->startTick || run.sourceTick >= sourceEnd(*previous))) return {};
    const auto priorEnd = add(run.anchorTick,std::max<std::int64_t>(0,sourceEnd(*previous)-run.anchorSourceTick));
    if (lap.startFrame < 0 && (priorEnd == lastTick || block.sampleAtTick(block.clock,priorEnd) <= block.sample))
        return {};
    auto cue = cueFromPrevious(*target,previous,lap,elapsed,run.sourceTick);
    const auto restart = launch_quantize::nextGridTick(add(due.tick,1),due.grid,block.meters).value_or(lastTick);
    cue.repeat = repeatCue(block,*target,due.tick,restart,due.grid);
    if (!cue.repeat) return {};
    return LaunchScheduledCarryCandidate{target,cue,due.tick,run.serial};
}

std::optional<LaunchLegatoForecast> Launcher::queuedLegatoSourceCue(const Track& track, const Pending& pending,
    const LaunchSlot& target, const LaunchSlot* current, const LaunchBlock& block, std::int64_t endSample) const noexcept {
    const auto& run = track.run;
    if (!target.legato || target.clip == run.clip || !occupied(current) || pending.tick == lastTick) return {};
    const auto lap = cuedPhysicalLap(current,run.completedLoops,run.physicalCueFrame);
    struct Deadline { std::int64_t sample = lastTick, gridTick = lastTick; };
    const auto deadlineFor = [&](const Pending& event) -> Deadline {
        if (event.physicalLaps > 0 && lap.startFrame >= 0) {
            const auto first = std::max<std::int64_t>(0,lap.length() - (run.frames - run.pcmAnchorFrame));
            const auto period = physicalLap(current,true).length();
            const auto completed = std::min(run.completedLoops,static_cast<std::uint64_t>(event.physicalLaps));
            const auto laps = std::max<std::int64_t>(0,event.physicalLaps - static_cast<std::int64_t>(completed) - 1);
            if (laps > (lastTick - first) / period) return {};
            const auto lapEnd = std::max(event.earliestSample,add(endSample,first + laps * period));
            if (event.grid == LaunchQuantization::None) return {lapEnd};
            const auto tick = gridAtOrAfterSample(block,event.grid,lapEnd);
            return tick == lastTick ? Deadline{} : Deadline{block.sampleAtTick(block.clock,tick),tick};
        }
        if (event.tick == lastTick) return {};
        const auto gridSample = block.sampleAtTick(block.clock,event.tick);
        return event.earliestSample > gridSample ? Deadline{event.earliestSample} : Deadline{gridSample,event.tick};
    };
    const auto deadline = deadlineFor(pending);
    const auto dueSample = deadline.sample;
    if (dueSample == lastTick) return {};
    // Match render's tie order so a linked launch never hides an earlier or
    // coincident user Start/Stop. Leave scene settlement conservative.
    const bool prepared = track.dueScene && track.dueScene->prepared;
    auto winsTie = true;
    for (auto* event : {prepared ? &track.dueScene : &track.back, &track.user, &track.gateStop,
                        prepared ? &track.back : &track.dueScene, &track.follow, &track.repeat}) {
        if (!*event) continue;
        if (&**event == &pending) { winsTie = false; continue; }
        const auto sample = deadlineFor(**event).sample;
        if (sample < dueSample || (sample == dueSample && winsTie)) return {};
    }
    if (track.sceneFollow && deadlineFor(*track.sceneFollow).sample <= dueSample) return {};
    if (track.regionEdit && (track.regionEdit->edit.rate == ClipUpdateRate::None
        ? track.regionEdit->boundary.sample : block.sampleAtTick(block.clock,track.regionEdit->boundary.tick)) <= dueSample)
        return {};

    const auto anchorTick = deadline.gridTick == lastTick ? atSample(block,dueSample) : deadline.gridTick;
    const auto forecast = [&](LaunchSourceCue cue) {
        return LaunchLegatoForecast{cue,dueSample,anchorTick,pending.linkedAdmission};
    };
    if (current->physicalFrames > 0) {
        const auto elapsed = add(run.frames - run.pcmAnchorFrame,std::max<std::int64_t>(0,dueSample - endSample));
        if (elapsed < lap.length() || (!current->physicalLoopEndFrame && elapsed == lap.length()))
            return forecast(launchSourceCue(target,current,lap.tickAt(elapsed),lap.originFrame()+elapsed));
        if (!current->physicalLoopEndFrame) return {};
        const auto wrapped = physicalLap(current,true);
        const auto phase = (elapsed - lap.length()) % wrapped.length();
        return forecast(launchSourceCue(target,current,wrapped.tickAt(phase),wrapped.startFrame+phase));
    }
    // Musical Linked inherits from the rendered sample. A grid tick can
    // round to that sample without being its tick-at-sample value.
    const auto dueTick = pending.linkedAdmission == LaunchCueAdmission::MusicalLinked ? atSample(block,dueSample) : anchorTick;
    const auto source = musicalSourceAtCut(*current,block,run.anchorTick,run.anchorSourceTick,dueSample,dueTick);
    return source ? std::optional{forecast(launchSourceCue(target,current,*source))} : std::nullopt;
}

LaunchTrackStatus Launcher::trackStatus(const Track& track, const LaunchBlock& block,
    const LaunchView& view, std::int64_t endSample, std::optional<LaunchSourceCue::ScheduledRepeat>* repeat) const noexcept {
    const auto& run = track.run;
    LaunchTrackStatus status;
    status.track = track.id;
    status.clip = run.clip;
    status.scene = run.scene;
    status.sourceTick = run.sourceTick;
    status.run = run.serial;
    status.completedLoops = run.completedLoops;
    status.hasLiveRegion = run.region.has_value() || track.regionEdit.has_value();
    const LaunchSlot* slot = nullptr;
    LaunchSlot regionGeometry;
    if (run.clip) {
        status.source = LaunchTrackSource::Session;
        slot = findSlot(view,track.id,run.scene);
        if (!slot || slot->clip != run.clip) slot = findClip(view,track.id,run.clip);
        slot = effectiveSlot(slot,run.region,run.physicalRegion,regionGeometry);
        const auto lap = cuedPhysicalLap(slot,run.completedLoops,run.physicalCueFrame);
        const auto elapsed = run.frames - run.pcmAnchorFrame;
        if (lap.startFrame >= 0) status.sourceTick = lap.tickAt(elapsed);
        if (slot && loops(*slot)) {
            status.loopStartTick = slot->loopStartTick;
            status.loopLengthTicks = slot->loopEndTick - slot->loopStartTick;
        } else if (lap.startFrame >= 0) {
            status.remainingSamples = std::max<std::int64_t>(0,lap.length() - elapsed);
        } else if (run.nativePlacement) {
            status.remainingSamples = std::max<std::int64_t>(0,run.nativePlacement.end-endSample);
        } else if (occupied(slot)) {
            const auto end = add(run.anchorTick,std::max<std::int64_t>(0,slot->endTick - run.anchorSourceTick));
            status.remainingSamples = std::max<std::int64_t>(0,block.sampleAtTick(block.clock,end) - endSample);
        }
    } else if (!run.arrangement) {
        status.source = LaunchTrackSource::Silence;
    }
    const Pending* pending = track.user ? &*track.user : nullptr;
    if (track.gateStop && (!pending || track.gateStop->tick < pending->tick)) pending = &*track.gateStop;
    if (track.back && (!pending || track.back->tick <= pending->tick)) pending = &*track.back;
    if (pending) {
        if (pending->sceneGesture && !std::binary_search(view.scenes.begin(),view.scenes.end(),pending->scene))
            return status;
        const auto* target = pending->scene ? findSlot(view,track.id,pending->scene) : nullptr;
        LaunchQueuedAction action = LaunchQueuedAction::None;
        if (occupied(target) && target->clip == pending->clip) action = LaunchQueuedAction::Start;
        if (pending->action == Action::Stop) {
            const auto mayStop = pending->clip ? pending->clip == run.clip
                : !pending->sceneGesture || !target || (!occupied(target) && target->hasStop);
            action = mayStop ? LaunchQueuedAction::Stop : LaunchQueuedAction::None;
        }
        if (pending->action == Action::Arrangement) action = LaunchQueuedAction::BackToArrangement;
        if (action != LaunchQueuedAction::None) status.queued = {action,pending->clip,pending->scene,pending->tick};
        if (action == LaunchQueuedAction::Start) {
            if (const auto forecast = queuedLegatoSourceCue(track,*pending,*target,slot,block,endSample)) {
                status.queued.legatoSourceTick = forecast->cue.tick;
                if (forecast->cue.physicalFrame >= 0) status.queued.legatoSourceFrame = forecast->cue.physicalFrame;
                if (repeat && pending->repeat && !pending->sceneGesture && pending->grid != LaunchQuantization::None &&
                    forecast->tick == pending->tick) {
                    const auto first = launch_quantize::nextGridTick(add(pending->tick,1),pending->grid,block.meters);
                    if (first) *repeat = repeatCue(block,*target,pending->tick,*first,pending->grid);
                }
            }
        }
    }
    return status;
}

bool Launcher::supportsNativeLoopCue(const Pending& pending, const LaunchSlot* target, LaunchSink sink) noexcept {
    return occupied(target) && target->clip == pending.clip && target->legato &&
        sink.supportsNativeLoopCue && sink.supportsNativeLoopCue(sink.context,*target);
}

bool Launcher::currentNativeFollow(const Track& track,const Pending& pending, LaunchSink sink) noexcept {
    const auto& authority = pending.nativeAuthority;
    if (!authority) return true;
    return track.run.serial == authority.run && track.run.clip == authority.sourceClip &&
        !track.run.region && !track.run.physicalRegion && !track.run.nativePlacement &&
        sink.currentNativeFollowBank && sink.currentNativeFollowBank(sink.context,authority);
}

void Launcher::prefetchLinkedLegato(Track& track, const LaunchView& view, const LaunchBlock& block,
                                    LaunchSink sink, std::int64_t endSample) const noexcept {
    if (!track.follow || track.follow->linkedAdmission == LaunchCueAdmission::None || !track.run.clip) return;
    const auto& pending = *track.follow;
    if (!currentNativeFollow(track,pending,sink)) {
        // A source bank observed on the driver supersedes this cue even
        // if an older bank is later republished before the deadline.
        track.follow.reset();
        return;
    }
    const auto* target = findSlot(view,track.id,pending.scene);
    if (!occupied(target) || target->clip != pending.clip ||
        (pending.linkedAdmission == LaunchCueAdmission::MusicalLinked && target->physicalFrames > 0)) return;
    const auto* current = findSlot(view,track.id,track.run.scene);
    if (!current || current->clip != track.run.clip) current = findClip(view,track.id,track.run.clip);
    LaunchSlot region;
    current = effectiveSlot(current,track.run.region,track.run.physicalRegion,region);
    if (pending.linkedAdmission == LaunchCueAdmission::MusicalLinked &&
        (!hasMusicalLap(current,pending.minimumMusicalLapTicks) ||
         (pending.recheckNativeLoopCue && !supportsNativeLoopCue(pending,target,sink)))) return;
    const auto forecast = queuedLegatoSourceCue(track,pending,*target,current,block,endSample);
    if (forecast) sink.prefetchLinkedLegato(sink.context,*target,*forecast);
}

std::uint32_t Launcher::claimStatusBuffer() noexcept {
    const auto current = publishedStatus_.load(std::memory_order_relaxed);
    for (std::uint32_t index = 0; index < statusBufferCount; ++index) {
        if (index == current) continue;
        auto idle = std::uint32_t{0};
        if (statusBuffers_[index].readers.compare_exchange_strong(idle,bufferWriting,
                std::memory_order_acq_rel,std::memory_order_relaxed)) return index;
    }
    return statusBufferCount;
}

void Launcher::finishStatusBuffer(std::uint32_t index) noexcept {
    auto& frame = statusBuffers_[index];
    frame.header.revision = ++statusSerial_;
    publishedStatus_.store(index,std::memory_order_release);
    // A reader acquiring the unlocked frame also observes its publication.
    frame.readers.store(0,std::memory_order_release);
}

void Launcher::publishStatus(const LaunchBlock& block, const LaunchView& view, LaunchSink sink,
                             bool playing, std::int64_t endTick) noexcept {
    const auto index = claimStatusBuffer();
    const auto endSample = playing ? block.sample + block.frames : block.sample;
    auto* frame = index < statusBufferCount ? &statusBuffers_[index] : nullptr;
    const bool prefetch = playing && sink.prefetchLinkedLegato;
    if (!frame && !sink.trackStatus && !prefetch) return;
    auto back = false;
    for (std::size_t row = 0; row < trackCount_; ++row) {
        std::optional<LaunchSourceCue::ScheduledRepeat> repeat;
        const auto status = trackStatus(activeTracks_[row],block,view,endSample,playing && sink.trackStatus ? &repeat : nullptr);
        back = back || status.source != LaunchTrackSource::Arrangement;
        if (frame) frame->rows[row] = status;
        if (sink.trackStatus) sink.trackStatus(sink.context,status,repeat ? &*repeat : nullptr);
        if (prefetch) prefetchLinkedLegato(activeTracks_[row],view,block,sink,endSample);
    }
    if (frame) {
        frame->header = {block.incarnation,0,endSample,endTick,trackCount_,playing,back,
            regionRead_.load(std::memory_order_relaxed)};
        finishStatusBuffer(index);
    }
}

void Launcher::suspendStatus() noexcept {
    const auto current = publishedStatus_.load(std::memory_order_relaxed);
    if (current >= statusBufferCount || !statusBuffers_[current].header.transportPlaying) return;
    const auto index = claimStatusBuffer();
    if (index >= statusBufferCount) return;
    const auto& source = statusBuffers_[current];
    auto& target = statusBuffers_[index];
    std::copy_n(source.rows.get(),source.header.trackCount,target.rows.get());
    target.header = source.header;
    target.header.transportPlaying = false;
    finishStatusBuffer(index);
}

bool Launcher::canKeepPinnedExtentRun(std::int64_t id,std::uint64_t run,bool loop,
                                       std::int64_t startAdvance) const noexcept {
    if (trackCount_ == 0) return false;
    const auto* begin = activeTracks_;
    const auto* end = begin + trackCount_;
    const auto* track = std::lower_bound(begin,end,id,
        [](const Track& item,std::int64_t target) { return item.id < target; });
    return track != end && track->id == id && track->run.serial == run &&
        (loop || track->run.completedLoops == 0) && track->run.physicalCueFrame < 0 &&
        (startAdvance == 0 || track->run.frames - track->run.pcmAnchorFrame > startAdvance) &&
        !track->run.region && !track->run.physicalRegion && !track->regionEdit && !track->repeat &&
        (!track->follow || (loop && track->follow->action == Action::Stop && track->follow->physicalLaps > 0));
}

std::optional<std::int64_t> projectPausedRawRateFrame(std::int64_t frame,double fromRate,double toRate) noexcept {
    if (frame < 0) return {};
    const auto project = [frame](std::int64_t fromFrames,std::int64_t toFrames) -> std::optional<std::int64_t> {
        const auto periods = frame / fromFrames;
        if (frame % fromFrames || periods > lastTick / toFrames) return {};
        return periods * toFrames;
    };
    if (fromRate == 48000 && toRate == 96000) return project(1,2);
    if (fromRate == 96000 && toRate == 48000) return project(2,1);
    if (fromRate == 44100 && toRate == 48000) return project(147,160);
    if (fromRate == 48000 && toRate == 44100) return project(160,147);
    return {};
}

bool Launcher::rebasePausedRawOneShot(const LaunchSlot& before,const LaunchSlot& after,
                                      std::uint64_t serial,std::int64_t age,const LaunchBlock& heldBefore,
                                      const LaunchBlock& heldAfter) noexcept {
    const auto project = [&](std::int64_t frame) noexcept {
        return projectPausedRawRateFrame(frame,heldBefore.sampleRate,heldAfter.sampleRate);
    };
    const auto elapsed = project(age);
    const auto raw = [](const LaunchSlot& slot) noexcept {
        return occupied(&slot) && slot.nativePcmClock && slot.physicalStartFrame >= 0 &&
            slot.physicalFrames > 0 && slot.physicalStartFrame <= lastTick - slot.physicalFrames &&
            !slot.loopStartTick && !slot.loopEndTick && !slot.physicalLoopBeginFrame && !slot.physicalLoopEndFrame &&
            slot.mode == LaunchMode::Trigger && !slot.fade && !slot.legato;
    };
    if (heldBefore.sample != nextSample_ || project(heldBefore.sample) != heldAfter.sample ||
        !elapsed || !heldBefore.tickAtSample || !heldAfter.tickAtSample ||
        heldBefore.incarnation != incarnation_ || heldAfter.incarnation != incarnation_ ||
        heldBefore.arrangementWrap || heldAfter.arrangementWrap || heldBefore.preparedScene || heldAfter.preparedScene ||
        atSample(heldBefore,heldBefore.sample) != nextTick_ || atSample(heldAfter,heldAfter.sample) != nextTick_ ||
        timedPrefix_ || deferredRetargetSize_ || userScene_ || followScene_ || trackCount_ != 1 ||
        regionRead_.load(std::memory_order_relaxed) != regionWritten_.load(std::memory_order_acquire) ||
        !raw(before) || !raw(after) || before.track != after.track || before.clip != after.clip ||
        before.scene != after.scene || before.startTick != after.startTick || before.endTick != after.endTick ||
        before.quantization != after.quantization || before.velocityAmount != after.velocityAmount ||
        project(before.physicalStartFrame) != after.physicalStartFrame ||
        project(physicalExtent(before).endFrame) != physicalExtent(after).endFrame ||
        !serial || !canKeepPinnedExtentRun(before.track,serial,false,0))
        return false;
    auto* track = findTrack(before.track);
    auto& run = track->run;
    if (run.arrangement || run.clip != before.clip || run.scene != before.scene || run.fade || run.nativePlacement ||
        run.legacyRawAnchorFrame >= 0 || run.pcmAnchorFrame != 0 || run.frames != age || run.frames <= 0 || run.frames >= before.physicalFrames ||
        track->back || track->gateStop || track->sceneFollow || track->dueScene ||
        (track->user && (track->user->action != Action::Stop || track->user->clip || track->user->scene ||
                         track->user->sceneGesture || track->user->prepared || track->user->earliestSample != 0)))
        return false;

    run.frames = *elapsed;
    run.sourceTick = physicalExtent(after).tickAt(run.frames);
    nextSample_ = heldAfter.sample;
    return true;
}

void Launcher::retirePausedRawOneShot(std::int64_t id,std::int64_t clip,std::uint64_t serial) noexcept {
    auto* track = findTrack(id);
    if (!track || !serial || track->run.serial != serial || track->run.clip != clip) return;
    track->run = {};
    track->run.arrangement = false;
    track->follow.reset();
    track->repeat.reset();
    track->regionEdit.reset();
    track->stopSuppressesFollow = true;
}

void Launcher::advancePinnedStart(const LaunchSlot& slot,std::uint64_t run,std::int64_t startAdvance) noexcept {
    auto* track = findTrack(slot.track);
    if (!track || track->run.serial != run) return;
    // Elapsed PCM is relative to saved Start. Account for the narrower
    // origin without altering the run's absolute source frame or Stop.
    auto& phase = track->run;
    phase.pcmAnchorFrame += startAdvance;
    phase.pcmAnchorTick = slot.startTick;
    phase.sourceTick = physicalExtent(slot).tickAt(phase.frames - phase.pcmAnchorFrame);
}

void Launcher::carryPinnedLoopFollow(std::int64_t id,std::uint64_t run,std::int64_t sample,
                                    std::uint64_t resumeRevision) noexcept {
    auto* track = findTrack(id);
    if (track && track->run.serial == run && track->follow && track->follow->action == Action::Stop &&
        track->follow->physicalLaps > 0) {
        track->run.carryPhysicalFollowAt = sample;
        track->run.carryPhysicalFollowRevision = resumeRevision;
    }
}

bool Launcher::hasFadedRun(std::int64_t track) noexcept {
    const auto* active = findTrack(track);
    return active && active->run.clip != 0 && active->run.fade;
}

bool Launcher::anyRunningClip(const void* context,
    bool (*matches)(const void*, std::int64_t track, std::int64_t clip, std::uint64_t run) noexcept) const noexcept {
    for (std::size_t index = 0; index < trackCount_; ++index) {
        const auto& track = activeTracks_[index];
        if (track.run.clip && matches(context,track.id,track.run.clip,track.run.serial)) return true;
    }
    return false;
}

bool Launcher::readStatus(std::span<LaunchTrackStatus> out, LaunchStatusHeader& header) const noexcept {
    constexpr auto attempts = 4;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        const auto index = publishedStatus_.load(std::memory_order_acquire);
        if (index >= statusBufferCount) return false;
        const auto& frame = statusBuffers_[index];
        auto readers = frame.readers.load(std::memory_order_relaxed);
        if (readers >= bufferWriting - 1 || !frame.readers.compare_exchange_strong(readers,readers + 1,
                std::memory_order_acq_rel,std::memory_order_relaxed)) continue;
        if (publishedStatus_.load(std::memory_order_acquire) != index) {
            frame.readers.fetch_sub(1,std::memory_order_release);
            continue;
        }
        header = frame.header;
        const auto fits = out.size() >= header.trackCount;
        if (fits) std::copy_n(frame.rows.get(),header.trackCount,out.data());
        frame.readers.fetch_sub(1,std::memory_order_release);
        return fits;
    }
    return false;
}

} // namespace adi::engine
