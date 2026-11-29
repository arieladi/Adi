// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/device_param_ref.hpp"
#include "adi/engine/midi_hardware.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/freeze_state.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/row_capture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
//
// The session. See session.hpp for the three decisions; this file is their
// mechanics. ADR-0122.

#include "adi/engine/session.hpp"
#include "adi/engine/link_first_slice.hpp"
#include "adi/engine/midi_expression_clock.hpp"
#include "adi/engine/project_view.hpp"

#include "adi/applied_batches_detail.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/audio/io_audit.hpp"
#include "juce/clap_host.hpp"
#include "adi/engine/audio_recording.hpp"
#include "adi/engine/audio_io_slice.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_follow_playback.hpp"
#include "adi/engine/launch_ops.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launch_warp_source.hpp"
#include "adi/engine/midi_input_capture.hpp"
#include "adi/gesture_capture_detail.hpp"

#include <algorithm>
#include <bit>
#include <numbers>
#include <limits>
#include <cmath>
#include <cstddef>
#include <exception>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <functional>
#include <mutex>
#include <thread>

namespace adi::engine {

namespace {

struct TimedWorkerPair {
    std::int64_t worker;
    TimedSceneActionKind rawAction;
    bool operator==(const TimedWorkerPair&) const = default;
};

struct TimedNativeTarget {
    std::int64_t clip = 0;
    bool continuesRaw = false;
};

struct TimedNativeContinuation {
    std::int64_t clip;
    TimedSceneLatency latency;
    bool operator==(const TimedNativeContinuation&) const = default;
};

std::optional<std::int64_t> timedNativeContinuationTrack(const rows::Model& model, double rate,
        TimedSceneLatency latency, std::int32_t renderedLatency) noexcept {
    if (latency.origin == TimedSceneLatency::Origin::None && renderedLatency == 0) return std::int64_t{0};
    if (latency.origin != TimedSceneLatency::Origin::Mixer || latency.track <= 0 ||
        renderedLatency <= 0 || renderedLatency != latency.frames ||
        static_cast<double>(model.project.sampleRate) != rate) return {};
    const auto strip = std::ranges::find(model.strips,latency.track,&rows::MixerStrip::trackId);
    if (strip == model.strips.end() || strip->delaySamples != -latency.frames) return {};
    return latency.track;
}

} // namespace

struct Session::PreparedScene : PreparedSceneLaunch {
    // This launch was admitted only as a timed transaction on its adopted overlay.
    std::optional<TimedWorkerPair> requiredWorkerPair;
    std::optional<TimedNativeContinuation> requiredNativeContinuation;
};

namespace {

// Preserve playback with Monitor Off until the overlap behavior is measured (R45).
constexpr bool kMonitorOffMutesPreviousTake = false;
std::atomic<std::uint64_t> nextLaunchIncarnation{1};

bool pinnedLegatoTarget(const LaunchSlot& slot, std::int64_t scene) noexcept {
    return slot.scene == scene && slot.legato && slot.physicalFrames > 0;
}

bool pinnedLegatoLoop(const LaunchSlot& slot) noexcept {
    return slot.legato && slot.physicalFrames > 0 && slot.physicalLoopEndFrame > 0;
}

bool retainedPinnedLegatoLoop(const LaunchSlot& slot, std::span<const LaunchSlot> slots,
                             std::int64_t scene) noexcept {
    if (!pinnedLegatoLoop(slot)) return false;
    const auto cell = std::ranges::lower_bound(slots,std::pair{slot.track,scene},{},[](const LaunchSlot& candidate) {
        return std::pair{candidate.track,candidate.scene};
    });
    return cell != slots.end() && cell->track == slot.track && cell->scene == scene && !cell->clip && !cell->hasStop;
}

bool hasReadyPhysicalSource(const LaunchAudioClip* clip, const LaunchSlot& slot) noexcept {
    return clip && slot.physicalStartFrame >= 0 && slot.physicalFrames > 0 &&
        !clip->followsTempo() && clip->latencySamples() == 0 &&
        static_cast<std::uint64_t>(slot.physicalStartFrame) + static_cast<std::uint64_t>(slot.physicalFrames) <= clip->frames();
}

bool hasCompletePhysicalWindow(const LaunchAudioProject& bank, const LaunchSlot& slot) noexcept {
    const auto* clip = bank.clip(slot.clip);
    return hasReadyPhysicalSource(clip,slot) &&
        (!clip->pageReader() || clip->pageReader()->allPhysicalPhasesPrimed(slot.clip));
}

std::int64_t timedOverlayWorkerTarget(const LaunchAudioProject& bank, std::int64_t scene,
                                      TimedSceneLatency latency, const rows::Model& model) noexcept {
    if (latency.origin != TimedSceneLatency::Origin::LaunchOverlay) return 0;
    const auto slots = bank.view().slots;
    const auto target = std::ranges::find(slots,latency.dormantClip,&LaunchSlot::clip);
    const auto* pcm = bank.clip(latency.dormantClip);
    if (target == slots.end() || target->track != latency.track || target->scene != scene ||
        !target->legato || target->fade || target->mode != LaunchMode::Trigger || target->physicalFrames > 0 ||
        target->loopEndTick > target->loopStartTick || !pcm || pcm->followsTempo() ||
        !pcm->pageReader() || pcm->latencySamples() != latency.frames || pcm->allWorkerPhasesPrimed() ||
        !pcm->pageReader()->workerSourceRateMatches(target->clip)) return 0;
    const auto stored = std::ranges::find(model.audioClips,target->clip,&rows::AudioClip::clipId);
    if (stored == model.audioClips.end() || !stored->warpEnabled || stored->reverse || stored->warpMode != "complex" ||
        stored->transposeSemis != 0 || stored->formantShift != 0 || stored->channelMode != 0) return 0;
    return target->clip;
}

bool retainsPreparedSceneWorkerLoop(const LaunchAudioProject& bank,const LaunchSlot& slot,
                                   const rows::Model& model) noexcept {
    if (!bank.stored() || !slot.legato || slot.fade || slot.mode!=LaunchMode::Trigger ||
        slot.physicalStartFrame>=0 || slot.startTick!=0 || slot.loopStartTick!=0 ||
        slot.loopEndTick<=0 || slot.loopEndTick!=slot.endTick) return false;
    const auto* follow=bank.followPlayer();
    if (follow && follow->hasClipOrSceneActions(slot.clip)) return false;
    const auto* pcm=bank.clip(slot.clip);
    const auto* reader=pcm ? pcm->pageReader() : nullptr;
    if (!reader || pcm->followsTempo() || !pcm->stereoOutput() || !pcm->latencySamples() || pcm->frames()==0 ||
        pcm->frames()>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        !reader->workerSourceRateMatches(slot.clip)) return false;
    const auto end=static_cast<std::int64_t>(pcm->frames());
    if (reader->firstFrame(slot.clip)!=0 || pcm->frameForTick(slot.endTick,bank.bpm())!=end ||
        !reader->retainsRange(slot.clip,0,end)) return false;
    const auto saved=std::ranges::find(model.audioClips,slot.clip,&rows::AudioClip::clipId);
    return saved!=model.audioClips.end() && saved->warpEnabled && !saved->reverse && saved->warpMode=="complex" &&
        saved->transposeSemis==0 && saved->formantShift==0 && saved->channelMode==0;
}

bool keepsRetainedSceneWorkerDelays(const LaunchAudioRuntime& adopted,const LaunchAudioProject& before,
                                  const LaunchAudioProject& after) noexcept {
    const auto delayFor=[](const LaunchAudioProject& bank,std::int64_t track) {
        const auto slots=bank.view().slots;
        auto maximum=std::int32_t{0};
        for (auto at=std::ranges::lower_bound(slots,track,{},&LaunchSlot::track);
             at!=slots.end() && at->track==track;++at)
            if (const auto* pcm=bank.clip(at->clip)) maximum=std::max(maximum,pcm->latencySamples());
        return maximum;
    };
    return std::ranges::all_of(adopted.routedTracks(),[&](auto track) {
        return adopted.latencyForTrack(track)==std::max(delayFor(before,track),delayFor(after,track));
    });
}

// Admit raw, non-looping audio tracks with long disk targets that need
// exact cue-page leases. A saved empty cell can accompany a sole Complex
// Start on its adopted overlay.
bool timedRawScene(const LaunchAudioProject& before, std::int64_t scene, TimedSceneLatency latency,
                   const rows::Model& model, std::optional<TimedWorkerPair>* workerPair = nullptr) noexcept {
    const auto view = before.view();
    if (!before.stored() || !supportsTimedRawSceneTrackCount(view.tracks.size()) ||
        std::ranges::any_of(view.tracks,[&](auto track) { return before.isMidiTrack(track); })) return false;
    const bool overlay = latency.origin == TimedSceneLatency::Origin::LaunchOverlay;
    const auto workerTarget = timedOverlayWorkerTarget(before,scene,latency,model);
    auto targets = std::size_t{0};
    auto stops = std::size_t{0};
    auto noStops = std::size_t{0};
    auto emptyOnEarlyStrip = false;
    for (const auto& slot : view.slots) {
        if (slot.clip == 0) {
            if (slot.scene != scene) continue;
            emptyOnEarlyStrip = emptyOnEarlyStrip || slot.track == latency.track;
            if (slot.hasStop) {
                ++stops;
            } else {
                const auto trackSlots = std::ranges::equal_range(view.slots,slot.track,{},&LaunchSlot::track);
                if (std::ranges::none_of(trackSlots,[&](const LaunchSlot& source) {
                        const auto* pcm = before.clip(source.clip);
                        return pcm && pcm->pageReader();
                    })) return false;
                ++noStops;
            }
            continue;
        }
        const auto* clip = before.clip(slot.clip);
        if (overlay && slot.clip == latency.dormantClip && slot.track == latency.track) {
            if (slot.scene == scene) {
                if (slot.clip != workerTarget) return false;
                ++targets;
            }
            continue;
        }
        if (!hasReadyPhysicalSource(clip,slot) || slot.physicalLoopEndFrame != 0 ||
            slot.fade || slot.mode != LaunchMode::Trigger ||
            (before.followPlayer() && before.followPlayer()->hasClipOrSceneActions(slot.clip))) return false;
        if (slot.scene != scene) continue;
        if (!pinnedLegatoTarget(slot,scene) || !clip->pageReader() || hasCompletePhysicalWindow(before,slot))
            return false;
        ++targets;
    }
    if (overlay) {
        if (view.tracks.size() != 2) return false;
        const bool workerWithEmpty = workerTarget && targets == 1 && stops + noStops == 1 && !emptyOnEarlyStrip;
        if (workerWithEmpty && workerPair)
            *workerPair = TimedWorkerPair{workerTarget,stops ? TimedSceneActionKind::Stop : TimedSceneActionKind::Continue};
        return workerWithEmpty || (targets == 2 && stops == 0 && noStops == 0);
    }
    if (latency.origin == TimedSceneLatency::Origin::MixerThreeTracks)
        return view.tracks.size() == 3 && targets >= 2 && targets + stops + noStops == 3 && !emptyOnEarlyStrip;
    if (latency.origin == TimedSceneLatency::Origin::MixerFourTracks)
        return view.tracks.size() == 4 && targets >= 3 && targets + stops + noStops == 4 && !emptyOnEarlyStrip;
    return targets >= 2 && targets + stops + noStops == view.tracks.size();
}

bool samePhysicalWindow(const LaunchSlot& before, const LaunchSlot& after) noexcept {
    return before.track == after.track && before.physicalStartFrame == after.physicalStartFrame &&
        before.physicalFrames == after.physicalFrames && before.physicalLoopBeginFrame == after.physicalLoopBeginFrame &&
        before.physicalLoopEndFrame == after.physicalLoopEndFrame;
}

bool sameLogicalWarpWindow(const LaunchSlot& before, const LaunchSlot& after) noexcept {
    return before.track == after.track && before.startTick == after.startTick && before.endTick == after.endTick &&
        before.loopStartTick == after.loopStartTick && before.loopEndTick == after.loopEndTick;
}

bool sameNativeWarpWindow(const LaunchAudioClip* beforeAudio, const LaunchSlot& before,
                          const LaunchAudioClip* afterAudio, const LaunchSlot& after) noexcept {
    const auto nativeWarp = [](const LaunchAudioClip* clip) {
        return clip && clip->followsTempo() && clip->latencySamples() == 0;
    };
    return nativeWarp(beforeAudio) && nativeWarp(afterAudio) && beforeAudio->usesPages() == afterAudio->usesPages() &&
        sameLogicalWarpWindow(before,after);
}

// The mixed cut leases the native Legato cue and the paired raw action.
// The catalog proves the before/after source geometry for both tracks.
TimedNativeTarget timedNativeLegatoTarget(const LaunchAudioProject& before, std::int64_t scene,
                                        bool allowSavedStop, std::optional<std::int64_t> continuationTrack) noexcept {
    const auto view = before.view();
    if (!before.stored() || view.tracks.size() != 2 ||
        std::ranges::any_of(view.tracks,[&](auto track) { return before.isMidiTrack(track); })) return {};
    const auto target = std::ranges::find_if(view.slots,[&](const LaunchSlot& slot) {
        const auto* pcm = before.clip(slot.clip);
        const auto* pages = pcm ? pcm->warpPageReader() : nullptr;
        return slot.scene == scene && slot.legato && pages && !pages->wholeSourceFitsPageCache();
    });
    if (target == view.slots.end()) return {};

    auto cells = std::size_t{0};
    bool nativeSource = false;
    bool rawSource = false;
    bool rawPager = false;
    bool continuesRaw = false;
    for (const auto& slot : view.slots) {
        if (!slot.clip) {
            if (slot.scene != scene) continue;
            if (slot.track == target->track) return {};
            if (slot.hasStop ? !allowSavedStop :
                !continuationTrack || (*continuationTrack && *continuationTrack != target->track)) return {};
            continuesRaw = !slot.hasStop;
            ++cells;
            continue;
        }
        const auto* pcm = before.clip(slot.clip);
        if (!pcm || slot.fade || slot.mode != LaunchMode::Trigger ||
            (before.followPlayer() && before.followPlayer()->hasClipOrSceneActions(slot.clip))) return {};
        if (slot.track == target->track) {
            if (!pcm->followsTempo() || pcm->latencySamples() != 0 || slot.physicalFrames > 0 ||
                slot.loopEndTick > slot.loopStartTick) return {};
            if (slot.scene != scene) nativeSource = true;
        } else {
            if (!hasReadyPhysicalSource(pcm,slot) || slot.physicalLoopEndFrame != 0) return {};
            if (slot.scene != scene) {
                rawSource = true;
                rawPager = rawPager || pcm->pageReader() != nullptr;
            } else if (!pinnedLegatoTarget(slot,scene) || !pcm->pageReader() ||
                     hasCompletePhysicalWindow(before,slot)) return {};
        }
        if (slot.scene == scene) ++cells;
    }
    if (cells != 2 || !nativeSource || !rawSource) return {};
    if (continuesRaw && (!rawPager ||
        !before.clip(target->clip)->warpPageReader()->player().linearRePitchExtent(target->endTick))) return {};
    return {target->clip,continuesRaw};
}

bool samePreparedWarpWindow(const LaunchAudioClip* beforeAudio, const LaunchSlot& before,
                            const LaunchAudioClip* afterAudio, const LaunchSlot& after) noexcept {
    return beforeAudio && afterAudio && beforeAudio->latencySamples() > 0 &&
        beforeAudio->latencySamples() == afterAudio->latencySamples() && sameLogicalWarpWindow(before,after);
}

const LaunchSlot* sceneCell(const LaunchView& view, std::int64_t track, std::int64_t scene) noexcept {
    const auto key = std::pair{track,scene};
    const auto address = [](const LaunchSlot& slot) { return std::pair{slot.track,slot.scene}; };
    const auto it = std::ranges::lower_bound(view.slots,key,{},address);
    return it != view.slots.end() && address(*it) == key ? &*it : nullptr;
}

bool retainsTrack(const LaunchView& view, std::int64_t track, std::int64_t scene) noexcept {
    const auto* cell = sceneCell(view,track,scene);
    return cell && !cell->clip && !cell->hasStop;
}

bool unpinnedNativeOneShot(const LaunchAudioProject& media, const LaunchSlot& slot) noexcept {
    if (!slot.nativePcmClock || slot.physicalFrames > 0 || slot.legato || slot.loopEndTick > slot.loopStartTick)
        return false;
    const auto* pcm = media.clip(slot.clip);
    return pcm && pcm->hasDirectPcm();
}

const LaunchSlot* residentLinearRePitchTrigger(const LaunchAudioProject& bank) noexcept {
    const auto view=bank.view();
    if (!bank.stored() || view.scenes.size()!=1 || view.slots.size()!=1) return nullptr;
    const auto* sceneClock=bank.sceneClock(view.scenes.front());
    if (sceneClock && (sceneClock->bpm || sceneClock->signature)) return nullptr;
    const auto& slot=view.slots.front();
    const auto* follow=bank.followPlayer();
    const auto* pcm=bank.clip(slot.clip);
    const auto* player=pcm && !pcm->usesPages() && pcm->latencySamples()==0 ? pcm->warpPlayer() : nullptr;
    if (slot.mode!=LaunchMode::Trigger || slot.legato || slot.fade || slot.startTick!=0 || slot.nativePcmClock ||
        slot.loopEndTick>slot.loopStartTick || bank.isMidiTrack(slot.track) ||
        (follow && follow->hasClipOrSceneActions(slot.clip)) || !player || !player->hasConstantClock())
        return nullptr;
    const auto extent=player->linearRePitchExtent(slot.endTick);
    return extent && extent->tick==slot.endTick && player->sourceEndsAt(slot.endTick) ? &slot : nullptr;
}

bool sameNativeOneShotWindow(const LaunchAudioProject& before, const LaunchSlot& oldSlot,
                             const LaunchAudioProject& after, const LaunchSlot* newSlot) noexcept {
    if (!newSlot || newSlot->clip != oldSlot.clip || !unpinnedNativeOneShot(before,oldSlot) ||
        !unpinnedNativeOneShot(after,*newSlot)) return false;
    const auto* oldPcm = before.clip(oldSlot.clip);
    const auto* newPcm = after.clip(newSlot->clip);
    return oldPcm->sameResidentSourceShape(*newPcm) &&
        oldPcm->frameForTick(oldSlot.startTick,before.bpm()) == newPcm->frameForTick(newSlot->startTick,after.bpm()) &&
        oldPcm->frameForTick(oldSlot.endTick,before.bpm()) == newPcm->frameForTick(newSlot->endTick,after.bpm());
}

std::string deviceRef(const rows::Device& row) {
    std::string s = "devices#" + std::to_string(row.id);
    if (!row.name.empty()) s += " (" + row.name + ")";
    return s;
}

std::vector<std::uint8_t> toU8(const std::vector<std::byte>& in) {
    std::vector<std::uint8_t> out(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) out[i] = static_cast<std::uint8_t>(in[i]);
    return out;
}

device::ParamValue valueOf(const rows::PluginParam& p) noexcept {
    return p.real ? device::ParamValue::withReal(p.normalized, *p.real)
                  : device::ParamValue::fromNormalized(p.normalized);
}

// The project a capture is stamped with, as recording_commands compares it when the take lands:
// SQLite's resolved name of the main database.
std::string recordingIdentity(const Store& store) {
    SQLite::Statement row(store.db(),"PRAGMA database_list");
    while(row.executeStep())if(row.getColumn(1).getString()=="main")return row.getColumn(2).getString();
    return {};
}

}  // namespace

struct ScopeLease::State {
    mutable std::mutex mutex;
    std::shared_ptr<const ScopeTap> current;
    std::function<void()> release;
    bool alive = true;
};
ScopeLease::ScopeLease(std::shared_ptr<State> state) : state_(std::move(state)) {}
ScopeLease::~ScopeLease() { reset(); }
ScopeLease::ScopeLease(ScopeLease&& other) noexcept : state_(std::move(other.state_)) {}
ScopeLease& ScopeLease::operator=(ScopeLease&& other) noexcept {
    if (this != &other) { reset(); state_ = std::move(other.state_); }
    return *this;
}
void ScopeLease::reset() noexcept {
    auto state = std::move(state_);
    if (!state) return;
    std::function<void()> release;
    {
        std::lock_guard lock(state->mutex);
        release = std::move(state->release);
        state->current.reset();
        state->alive = false;
    }
    // Owner publication may fail to allocate. The consumer is already gone; leaving
    // its previous capture publication alive until the next rebuild is safe.
    if (release) try { release(); } catch (...) {}
}
ScopeLease::operator bool() const noexcept {
    if (!state_) return false;
    std::lock_guard lock(state_->mutex);
    return state_->alive;
}
std::shared_ptr<const ScopeTap> ScopeLease::tap() const {
    if (!state_) return {};
    std::lock_guard lock(state_->mutex);
    return state_->current;
}

struct Session::InputMonitors {
    // The driver lends these buffers for one logical slice. Graph processing
    // joins its workers before the driver clears or replaces the pointers.
    const float* const* input = nullptr;
    std::int32_t channels = 0;

    class Source final : public Node {
    public:
        Source(const InputMonitors& owner, const Transport& transport,
               const std::span<const std::int64_t>& recordingTracks, std::int64_t track,
               std::array<std::int32_t, 2> sourceChannels, std::vector<ClipPlayback::SampleRange> ranges)
            : owner_(owner), transport_(transport), recordingTracks_(recordingTracks), track_(track),
              channels_(sourceChannels), ranges_(std::move(ranges)) {
            std::sort(ranges_.begin(), ranges_.end());
            std::size_t count = 0;
            for (const auto& range : ranges_) {
                if (count && range.first <= ranges_[count-1].second)
                    ranges_[count-1].second = std::max(ranges_[count-1].second, range.second);
                else
                    ranges_[count++] = range;
            }
            ranges_.resize(count);
        }
        bool processesDouble() const noexcept override { return true; }
        const char* name() const noexcept override { return "hardware input monitor"; }
        void process(const NodeIo& io) noexcept override {
            if (io.wide()) copy(io, io.out64);
            else copy(io, io.out);
        }
    private:
        const InputMonitors& owner_;
        const Transport& transport_;
        const std::span<const std::int64_t>& recordingTracks_;
        std::int64_t track_;
        std::array<std::int32_t, 2> channels_;
        std::vector<ClipPlayback::SampleRange> ranges_;

        template <class Sample>
        void copy(const NodeIo& io, Sample* const* out) noexcept {
            if (!out) return;
            const bool mono = channels_[0] == channels_[1];
            for (std::int32_t c = 0; c < io.channels; ++c) {
                if (!out[c]) continue;
                const auto channel = mono ? channels_[0] : c < 2 ? channels_[static_cast<std::size_t>(c)] : -1;
                const float* source = owner_.input && channel >= 0 && channel < owner_.channels
                    ? owner_.input[channel] : nullptr;
                if (source) std::copy_n(source + io.blockOffset, io.frames, out[c] + io.blockOffset);
                else std::fill_n(out[c] + io.blockOffset, io.frames, Sample{});
            }
            if (ranges_.empty() || !transport_.playing())
                return;
            if (!recordingTracks_.empty()) {
                const auto* first = recordingTracks_.data();
                if (std::binary_search(first, first + recordingTracks_.size(), track_))
                    return;
            }
            const auto* begin = ranges_.data();
            const auto* end = begin + ranges_.size();
            for (std::int32_t i = io.blockOffset; i < io.blockOffset + io.frames; ++i) {
                const auto sample = transport_.sampleAt(i);
                const auto* after = std::upper_bound(begin, end, sample,
                    [](std::int64_t at, const ClipPlayback::SampleRange& range) { return at < range.first; });
                if (after != begin && sample < (after-1)->second)
                    for (std::int32_t c = 0; c < io.channels; ++c)
                        if (out[c]) out[c][i] = Sample{};
            }
        }
    };
    std::map<std::int64_t, std::unique_ptr<Source>> tracks;
};

struct Session::ScopeRuntime {
    struct Request { ScopeSource source; double seconds; std::shared_ptr<ScopeLease::State> state; };
    struct PortKey {
        Node::ScopePorts* ports = nullptr;
        bool output = false;
        std::uint64_t epoch = 0;
        auto operator<=>(const PortKey&) const = default;
    };
    struct Binding {
        PortKey key;
        std::shared_ptr<Node::ScopePorts> ports;
        std::shared_ptr<const void> identity;
        std::shared_ptr<ScopeTap> tap;
    };
    struct Bindings : Sequenced { std::vector<Binding> items; };
    std::map<std::uint64_t, Request> requests;
    std::map<ScopeSource, double> legacy;
    std::map<PortKey, Binding> groups;
    std::map<ScopeSource, std::shared_ptr<ScopeTap>> bySource;
    SnapshotPublisher<Bindings> publisher;
    std::unique_ptr<Bindings> deferred; // owner only; newest desired plan behind one unacknowledged publication
    bool dirty = false; // owner only; a failed demand rebuild must reconcile before deferred publication
    const Bindings* audio = nullptr; // audio only, protected by publisher's strict epoch
    std::uint64_t next = 0;

    bool awaitingAudio() const noexcept {
        return publisher.publishedSeq() > publisher.inUseSeq();
    }
    void publishOrDefer(std::unique_ptr<Bindings>& plan) {
        publisher.collect();
        if (awaitingAudio()) {
            deferred = std::move(plan);
            return;
        }
        // Any publication failure preserves both the caller's candidate and
        // the previous deferred demand. Acceptance below is nonthrowing.
        publisher.publishPrepared(plan);
        deferred.reset();
    }
    std::size_t collect() {
        const auto freed = publisher.collect();
        if (deferred && !awaitingAudio()) publisher.publishPrepared(deferred);
        return freed;
    }

    void adopt() noexcept {
        const auto* plan = publisher.peek();
        if (plan == audio) return;
        // Finish all access to the previous plan before announcing the new one.
        // Ports themselves outlive a retired Node; no graph-collection assumption.
        if (audio) for (const auto& binding : audio->items) {
            auto& port = binding.key.output ? binding.ports->output : binding.ports->input;
            port.store(nullptr, std::memory_order_release);
        }
        if (plan) for (const auto& binding : plan->items) {
            auto& port = binding.key.output ? binding.ports->output : binding.ports->input;
            port.store(binding.tap.get(), std::memory_order_release);
        }
        publisher.announce(plan);
        audio = plan;
    }
    void revoke() noexcept {
        for (auto& [id, request] : requests) {
            (void)id;
            std::lock_guard lock(request.state->mutex);
            request.state->alive = false;
            request.state->release = {};
            request.state->current.reset();
        }
        // Session destruction is after the driver stops. The last publication is
        // still protected, even if a graph holding its Node has already retired.
        if (audio) for (const auto& binding : audio->items) {
            auto& port = binding.key.output ? binding.ports->output : binding.ports->input;
            port.store(nullptr, std::memory_order_release);
        }
    }
};

struct Session::ExternalTempoDraft {
    SessionSpec spec;
    std::vector<rows::TempoEvent> history;
    std::optional<std::int64_t> authoredResume;
    rows::Model playback;
    std::shared_ptr<const ClipProject> project;
    std::shared_ptr<ClipPlayback> clips;
    std::shared_ptr<MidiClips> midi;
    std::shared_ptr<MidiClipState> midiState;
    std::shared_ptr<StripAutomation> strips;
    std::shared_ptr<DeviceAutomationBinding> deviceAutomation;
    std::shared_ptr<const TimingView> timing;
    device::DeviceHost::RebuildSpec rebuild;
    std::chrono::steady_clock::time_point stagedAt;
};

struct Session::PendingLoad {
    const Store* store = nullptr;
    std::thread::id owner;
    std::optional<gesture::detail::StoreWriteStamp> stamp;
    std::optional<AuthoredPreimage> preimage;
    std::uint64_t sequence = 0;
    std::vector<std::size_t> deviceRows;
    std::size_t next = 0;
    bool borrowedSnapshot = false;
    bool failed = false;
};

Session::Session()
    : midiInput_(std::make_unique<LiveMidiInput>()), midiInputCapture_(std::make_unique<MidiInputCapture>()),
      recording_(std::make_unique<AudioInputRecorder>()), gestureAudio_(makeGestureAudio()),
      endpoint_(std::make_shared<SessionEndpoint>()) {
    scopeRuntime_ = std::make_unique<ScopeRuntime>();
    endpoint_->owner_=this;
}
Session::~Session() {
    reverseTerminal_.state.reset();
    scopeRuntime_->revoke();
    endpoint_->owner_=nullptr;
    endpoint_->keyRoutes_.reset();
    lifetime_.reset();
    for(const auto& client:runtimeClients_)client->sessionEnded();
    runtimeClients_.clear();
}

DeviceRuntimeToken Session::deviceRuntimeToken(std::int64_t deviceId) const {
    DeviceRuntimeToken result;
    const auto* entry=entryFor(deviceId);
    if(!entry || entry->retired || !entry->runtimeIdentity)return result;
    auto* instance=const_cast<Session*>(this)->instanceFor(deviceId);
    if(!instance)return result;
    auto data=std::make_shared<DeviceRuntimeToken::Data>();
    data->session=endpoint_;data->identity=entry->runtimeIdentity;data->instance=instance;
    data->deviceId=deviceId;data->runtimeEpoch=runtimeEpoch_;data->shapeEpoch=instance->preparationShapeEpoch();
    data->pluginRef=entry->resolvedPluginRef;data->format=entry->resolvedFormat;data->uid=entry->resolvedUid;
    result.data_=std::move(data);return result;
}

device::DeviceInstance* Session::resolveDevice(const DeviceRuntimeToken& token) noexcept {
    if(!token.data_ || token.data_->runtimeEpoch!=runtimeEpoch_)return nullptr;
    const auto owner=token.data_->session.lock();
    if(!owner || owner->get()!=this || token.data_->identity.expired())return nullptr;
    const auto* entry=entryFor(token.data_->deviceId);
    if(!entry || entry->retired || !entry->runtimeIdentity ||
       token.data_->identity.owner_before(entry->runtimeIdentity) ||
       entry->runtimeIdentity.owner_before(token.data_->identity) ||
       entry->resolvedPluginRef!=token.data_->pluginRef || entry->resolvedFormat!=token.data_->format ||
       entry->resolvedUid!=token.data_->uid)return nullptr;
    auto* instance=instanceFor(token.data_->deviceId);
    return instance==token.data_->instance && instance->preparationShapeEpoch()==token.data_->shapeEpoch?instance:nullptr;
}

bool Session::presentationReady(const AppliedSource& source,std::uint64_t sequence) const noexcept {
    if(presentationPending_)return false;
    for(const auto& client:runtimeClients_)if(!client->presentationReady(source,sequence))return false;
    return true;
}
void Session::retainRuntimeClient(std::shared_ptr<SessionRuntimeClient> client) {
    if(!client)return;
    if(std::find(runtimeClients_.begin(),runtimeClients_.end(),client)==runtimeClients_.end())
        runtimeClients_.push_back(std::move(client));
}

AudioInputRecorder& Session::recording() noexcept{return *recording_;}
bool Session::recordingStartsAfterLoop(std::int64_t insertTick,
                                       std::optional<std::int64_t> playingSample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || !timing->settings.loopEnabled || !timing->settings.hasLoop)
        return false;
    const auto start = playingSample ? *playingSample
                                     : timing->sampleForTick(timing->settings.songStartTicks.value_or(insertTick));
    return start >= timing->loopEnd;
}
bool Session::configureArrangementLoopRecording(AudioRecordingSpec& options, std::string& error) const {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || !timing->settings.loopEnabled || !timing->settings.hasLoop) {
        error = "The loop brace is not ready for recording.";
        return false;
    }

    auto authored = TempoMap::fromRows(model_.tempo);
    if (timing->spec.externalTempoBpm || timing->tempo.events != authored.events) {
        error = "Loop recording needs playback to follow the project's authored tempo.";
        return false;
    }

    const auto begin = timing->loopBegin;
    const auto end = timing->loopEnd;
    const AudioRecordingLoop::AuthoredEdges edges{timing->settings.loopStartTicks, timing->settings.loopEndTicks};
    if (begin < 0 || end <= begin || end > (std::int64_t{1} << 50) ||
        end != timing->punchOutSample || !edges.valid()) {
        error = "Set a loop brace with a duration that can be recorded at this sample rate.";
        return false;
    }

    AudioRecordingLoop loop{begin, end};
    loop.tempo = std::make_shared<const TempoMap>(std::move(authored));
    loop.authoredEdges = edges;
    options.loop = std::move(loop);
    return true;
}
bool Session::setSelectionArmedTrack(std::int64_t track) {
    if (track == selectionArmedTrack_) return true;
    const auto previous = std::exchange(selectionArmedTrack_, track);
    if (!loaded_ || rebuild()) return true;
    selectionArmedTrack_ = previous;
    return false;
}

bool Session::startRecording(const AudioRecordingSpec& options,std::string& error) {
    if(!live_){error="No active audio session for recording";return false;}
    if(options.sampleRate!=spec_.sampleRate || options.maxFrames!=static_cast<std::uint32_t>(spec_.maxFrames)) {
        error="Recording format must match the active audio device";return false;
    }
    for(const auto& target:options.targets) {
        const auto track=std::find_if(model_.tracks.begin(),model_.tracks.end(),[&](const auto& row){return row.id==target.trackId;});
        if(track==model_.tracks.end() || !recordArmed(*track) || (track->kind!="audio" && track->kind!="midi")) {
            error="Recording target must be an armed audio or MIDI track";return false;
        }
        if (target.source == RecordingSource::MainMix && (track->kind != "audio" || spec_.channels < 2)) {
            error = "Resampling needs Main stereo and an armed audio track";
            return false;
        }
    }
    if(!options.recoveryProjectUuid.empty() && options.sourceProject!=recordingProject_) {
        error="Recording recovery was configured for a different project";
        return false;
    }
    auto captured=options;captured.sourceProject=recordingProject_;
    return recording_->start(captured,error);
}

// ---------------------------------------------------------------------------
// Lookups
// ---------------------------------------------------------------------------

const rows::PluginRef* Session::refFor(const rows::Device& row) const noexcept {
    if (!row.pluginRefId) return nullptr;
    for (const rows::PluginRef& r : model_.pluginRefs)
        if (r.id == *row.pluginRefId) return &r;
    return nullptr;
}

const rows::DeviceChain* Session::chainOf(std::int64_t chainId) const noexcept {
    for (const rows::DeviceChain& c : model_.deviceChains)
        if (c.id == chainId) return &c;
    return nullptr;
}

const Session::Entry* Session::entryFor(std::int64_t deviceId) const noexcept {
    const auto it = byId_.find(deviceId);
    return it == byId_.end() ? nullptr : &entries_[it->second];
}

device::DeviceNode* Session::nodeFor(std::int64_t deviceId) noexcept {
    const Entry* e = entryFor(deviceId);
    return e == nullptr ? nullptr : &devices_.nodeAt(e->hostIndex);
}

device::DeviceInstance* Session::instanceFor(std::int64_t deviceId) noexcept {
    const Entry* e = entryFor(deviceId);
    return e == nullptr ? nullptr : &devices_.deviceAt(e->hostIndex);
}

std::vector<device::DeviceNode*> Session::chainFor(std::int64_t trackId) {
    std::vector<device::DeviceNode*> out;
    if (trackId == 0) return out;

    // The rows arrive ordered -- chains by (track, ord), devices by (chain, ord)
    // -- so a track's chain is a walk, not a sort. Several chains directly on
    // one track is not a shape the spec describes (§6.6: ONE ordered list);
    // they are concatenated in `ord` order rather than refused, and named.
    int chainsOnTrack = 0;
    for (const rows::DeviceChain& c : model_.deviceChains) {
        if (!c.trackId || *c.trackId != trackId) continue;
        if (frozenSources_.contains(trackId))
            continue;
        ++chainsOnTrack;
        // `devices` is sorted by chainId first, so the chain's rows are one run.
        auto first = std::lower_bound(
            model_.devices.begin(), model_.devices.end(), c.id,
            [](const rows::Device& d, std::int64_t id) { return d.chainId < id; });
        for (auto it = first; it != model_.devices.end() && it->chainId == c.id; ++it) {
            const Entry* e = entryFor(it->id);
            if (e == nullptr || e->retired) continue;   // a rack, or gone
            out.push_back(&devices_.nodeAt(e->hostIndex));
        }
    }
    if (chainsOnTrack > 1) {
        const std::string note = "tracks#" + std::to_string(trackId) + ": " +
                                 std::to_string(chainsOnTrack) +
                                 " chains directly on one track; concatenated in ord order";
        if (std::find(sessionProblems_.begin(), sessionProblems_.end(), note) ==
            sessionProblems_.end())
            sessionProblems_.push_back(note);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Resolving rows into instances
// ---------------------------------------------------------------------------

std::unique_ptr<device::DeviceInstance> Session::makePlaceholder(
    const Store& store, const rows::Device& row, const rows::PluginRef* ref) {
    device::DeviceIdentity id;
    if (ref != nullptr) {
        id.format = ref->format;
        id.uid = ref->uid;
        id.name = ref->name;
        id.vendor = ref->vendor;
        id.version = ref->version;
    } else {
        id.format = "unknown";
        id.name = row.name;
    }
    auto m = std::make_unique<device::MissingDevice>(id);

    // SPEC §7.1 rule 3: the parameters are the answers a placeholder gives, so
    // an automation lane bound to one still reads a value and a save writes
    // the same mirror back out.
    for (const rows::PluginParam& p : model_.pluginParams) {
        if (p.deviceId != row.id) continue;
        device::ParamDescriptor d;
        d.id = p.paramId;
        d.name = p.name;
        d.unit = p.unit;
        d.flags = static_cast<std::uint32_t>(p.flags);
        d.domain = p.real ? device::ParamDomain::Real : device::ParamDomain::Normalized;
        m->addParam(std::move(d), valueOf(p));
    }

    // Rule 1: the state, byte for byte. A blob the project does not hold is a
    // problem with a name, not an empty state -- saving would otherwise write
    // a row whose hash points at nothing, which is how a corrupt project
    // becomes a corrupt project that validates.
    for (const rows::PluginState& s : model_.pluginState) {
        if (s.deviceId != row.id) continue;
        const auto bytes = store.getStateBlob(s.hash);
        if (!bytes) {
            sessionProblems_.push_back(deviceRef(row) + ": state '" + s.role +
                                       "' names blob " + s.hash +
                                       ", which the project does not hold");
            continue;
        }
        m->keepState(s.role, toU8(*bytes));
    }
    return m;
}

void Session::restoreState(const Store& store, const rows::Device& row,
                           device::DeviceInstance& inst) {
    // State first, then every mirror row the plugin does not already hold
    // (ADR-0142, replacing ADR-0122's "the mirror only when no state
    // loaded"). A chunk is now written when the plugin signals, not only at
    // save, so a knob turned after a preset is a row NEWER than the chunk --
    // and skipping the rows lost it. The other way round cannot happen: a
    // snapshot rewrites every row of its device to match (param_ops.hpp,
    // decision 7), so a row that differs from the loaded chunk is an edit
    // made after it. A row the chunk already agrees with is not pushed,
    // which is what keeps this from fighting a plugin whose parameters are
    // derived from its chunk (a sampler's zone count, a modular's patch).
    bool any = false;
    for (const rows::PluginState& s : model_.pluginState) {
        if (s.deviceId != row.id) continue;
        const auto bytes = store.getStateBlob(s.hash);
        if (!bytes) {
            sessionProblems_.push_back(deviceRef(row) + ": state '" + s.role +
                                       "' names blob " + s.hash +
                                       ", which the project does not hold");
            continue;
        }
        if (inst.loadState(s.role, toU8(*bytes))) {
            ++stats_.statesLoaded;
            any = true;
        } else {
            sessionProblems_.push_back(deviceRef(row) + ": the plugin refused its '" +
                                       s.role + "' state");
        }
    }
    for (const rows::PluginParam& p : model_.pluginParams) {
        if (p.deviceId != row.id) continue;
        const device::ParamValue want = valueOf(p);
        if (any && std::fabs(inst.getParam(p.paramId).normalized - want.normalized) <= 1e-6) {
            ++stats_.paramsMatched;
            continue;
        }
        if (inst.setParam(p.paramId, want)) ++stats_.paramsApplied;
    }
}

void Session::resolveOne(const Store& store, const rows::Device& row,
                         std::unique_ptr<device::DeviceInstance> preloaded) {
    const rows::DeviceChain* chain = chainOf(row.chainId);
    if (chain == nullptr) {
        sessionProblems_.push_back(deviceRef(row) + ": its chain " +
                                   std::to_string(row.chainId) +
                                   " is not in the project; not realised");
        ++stats_.skipped;
        return;
    }
    // ADR-0060 makes a rack a node that owns a nested graph. That node is not
    // built yet, so a rack and everything inside it stay out of the signal
    // path -- named, counted, and never silently. An instrument rack skipped
    // is a silent track, and the problem list is how the user learns why.
    if (chain->parentDeviceId) {
        sessionProblems_.push_back(deviceRef(row) +
                                   ": inside a rack's chain; racks are not realised yet "
                                   "(ADR-0060), so it is not in the signal path");
        ++stats_.skipped;
        return;
    }
    if (row.isRack) {
        sessionProblems_.push_back(deviceRef(row) +
                                   ": a rack; not realised yet (ADR-0060), so it is not "
                                   "in the signal path");
        ++stats_.skipped;
        return;
    }

    const rows::PluginRef* ref = refFor(row);
    Entry e;
    e.deviceId = row.id;
    e.runtimeIdentity=std::make_shared<const int>(0);
    e.resolvedPluginRef = row.pluginRefId;
    e.resolvedRemoteHost = row.remoteHostId;
    if(ref!=nullptr) {e.resolvedFormat=ref->format;e.resolvedUid=ref->uid;}
    e.trackId = chain->trackId.value_or(0);
    e.name = !row.name.empty() ? row.name
           : (ref != nullptr && !ref->name.empty()) ? ref->name
           : "devices#" + std::to_string(row.id);

    std::unique_ptr<device::DeviceInstance> inst = std::move(preloaded);
    std::string err;
    if (inst != nullptr) {
        // SC-318: a placeholder's plug-in the loader has just provided.
    } else if (ref == nullptr) {
        err = "no plugin reference";
    } else if (!loader_) {
        err = "no device loader";
    } else {
        DeviceRequest rq;
        rq.device = &row;
        rq.ref = ref;
        rq.sampleRate = spec_.sampleRate;
        rq.maxFrames = spec_.maxFrames;
        rq.channels = spec_.channels;
        rq.exporting = spec_.exporting;
        rq.offline = spec_.offline || spec_.exporting;
        rq.project = &store;
        if (spec_.exporting) {
            // SC-479: the export's second set of plug-ins and samples may not
            // fit beside the playing one. The export then stops and names the
            // device, instead of ending with an allocator's word or leaving
            // the device out of the file.
            try {
                inst = loader_(rq, err);
            } catch (const std::bad_alloc &) {
                throw std::runtime_error(e.name + ": there is not enough memory to load it for the export");
            }
        } else {
            inst = loader_(rq, err);
        }
        if (inst == nullptr && err.empty()) err = "the loader returned nothing";
    }

    if (inst == nullptr) {
        e.placeholder = true;
        e.error = err;
        inst = makePlaceholder(store, row, ref);
        ++stats_.placeholders;
    } else {
        if (row.remoteHostId && !err.empty()) sessionProblems_.push_back(deviceRef(row) + ": " + err);
        inst->setOffline(spec_.offline || spec_.exporting);
        restoreState(store, row, *inst);
        ++stats_.loaded;
        syncRoute(e, *inst);
    }

    // UNPLACED (track 0): the session places from the rows -- decision 1.
    device::DeviceNode& node = devices_.add(std::move(inst), e.name, /*trackId=*/0);
    node.setBypassed(e.placeholder || !row.enabled);
    node.setAlwaysProcess(row.alwaysProcess);
    e.hostIndex = devices_.deviceCount() - 1;
    byId_[row.id] = entries_.size();
    entries_.push_back(std::move(e));
}

void Session::resolveNewRows(const Store& store) {
    for (const rows::Device& row : model_.devices) {
        if (parkedDevice(row))
            continue;
        const auto mapped = byId_.find(row.id);
        if (mapped == byId_.end()) {
            resolveOne(store, row);
            continue;
        }

        // Plug-in references are ordered by ID. The reference row itself can
        // be replaced within the same journal step as the device.
        const rows::PluginRef* ref = nullptr;
        if (row.pluginRefId) {
            const auto found = std::lower_bound(
                model_.pluginRefs.begin(), model_.pluginRefs.end(), *row.pluginRefId,
                [](const rows::PluginRef& candidate, std::int64_t id) { return candidate.id < id; });
            if (found != model_.pluginRefs.end() && found->id == *row.pluginRefId)
                ref = &*found;
        }
        const auto compatible = [&](const Entry& candidate) {
            return candidate.deviceId == row.id && candidate.resolvedPluginRef == row.pluginRefId &&
                candidate.resolvedRemoteHost == row.remoteHostId &&
                (ref ? candidate.resolvedFormat == ref->format && candidate.resolvedUid == ref->uid
                     : candidate.resolvedFormat.empty() && candidate.resolvedUid.empty());
        };

        const auto previousIndex = mapped->second;
        const auto retireDisplaced = [&] {
            // The numeric row remains present, so retireDepartedRows cannot
            // distinguish these incarnations. Reacquire after a fresh load,
            // which can grow entries_.
            auto& previous = entries_[previousIndex];
            if (!previous.retired) {
                previous.retired = true;
                previous.trackId = 0;
                ++stats_.retired;
            }
        };

        auto index = previousIndex;
        if (!compatible(entries_[index])) {
            const auto retained = std::find_if(entries_.rbegin(), entries_.rend(), compatible);
            if (retained == entries_.rend()) {
                resolveOne(store, row);
                retireDisplaced();
                continue;
            }
            index = static_cast<std::size_t>(retained.base() - entries_.begin() - 1);
        }

        Entry& entry = entries_[index];
        if (entry.retired && entry.parked) {
            // Unfreeze restores saved state instead of old voices and delays.
            resolveOne(store, row);
            retireDisplaced();
            continue;
        }
        if (index != previousIndex)
            retireDisplaced();
        if (entry.retired) {
            // Undo and Redo revive the retained state for the restored identity.
            entry.retired = false;
            --stats_.retired;
        }
        mapped->second = index;
    }
    // A newly opened Session prepares its first graph straight after
    // resolving the devices. Give those preparations the saved key intent.
    if (!live_) syncFlags();
}

std::size_t Session::retryPlaceholders(const Store& store) {
    if (!loaded_ || !loader_ || audio::onAudioThread) return 0;
    std::size_t woke = 0;
    bool reasonChanged = false;
    for (const rows::Device& row : model_.devices) {
        if (parkedDevice(row)) continue;
        const auto mapped = byId_.find(row.id);
        if (mapped == byId_.end()) continue;
        const std::size_t previous = mapped->second;
        if (!entries_[previous].placeholder || entries_[previous].retired) continue;
        const rows::PluginRef* ref = refFor(row);
        if (ref == nullptr) continue;
        DeviceRequest rq;
        rq.device = &row;
        rq.ref = ref;
        rq.sampleRate = spec_.sampleRate;
        rq.maxFrames = spec_.maxFrames;
        rq.channels = spec_.channels;
        rq.exporting = spec_.exporting;
        rq.offline = spec_.offline || spec_.exporting;
        rq.project = &store;
        std::string err;
        auto inst = loader_(rq, err);
        if (inst == nullptr) {
            if (!err.empty() && entries_[previous].error != err) {
                entries_[previous].error = std::move(err);
                reasonChanged = true;
            }
            continue;
        }
        resolveOne(store, row, std::move(inst));
        Entry& old = entries_[previous];  // resolveOne may have grown entries_
        old.retired = true;
        old.trackId = 0;
        ++stats_.retired;
        --stats_.placeholders;
        ++woke;
    }
    if (woke != 0) {
        syncFlags();
        (void)rebuild();
    } else if (reasonChanged) refreshProblems();
    return woke;
}

void Session::retireDepartedRows() {
    for (Entry& e : entries_) {
        if (e.retired) continue;
        const bool present =
            std::any_of(model_.devices.begin(), model_.devices.end(),
                        [&](const rows::Device &d) { return d.id == e.deviceId && !parkedDevice(d); });
        if (present) continue;
        for (const auto &row : model_.devices)
            if (row.id == e.deviceId)
                e.parked = parkedDevice(row);
        e.retired = true;
        e.trackId = 0;
        ++stats_.retired;
    }
}

void Session::syncFlags() {
    std::set<std::int64_t> keyed;
    for(const auto& route:model_.routing)
        if(route.enabled && route.kind=="sidechain" && route.dstKind=="device")keyed.insert(route.dstId);
    for (Entry& e : entries_) {
        if (e.retired) continue;
        for (const rows::Device& d : model_.devices) {
            if (d.id != e.deviceId) continue;
            device::DeviceNode& node = devices_.nodeAt(e.hostIndex);
            // DeviceNode publishes these switches atomically; the graph
            // samples bypass once per block before choosing delayed dry/DSP.
            const bool bypassed = e.placeholder || !d.enabled;
            if (node.bypassed() != bypassed) node.setBypassed(bypassed);
            if (node.alwaysProcess() != d.alwaysProcess) node.setAlwaysProcess(d.alwaysProcess);
            if (const rows::DeviceChain* c = chainOf(d.chainId))
                e.trackId = c->trackId.value_or(0);
            if (!e.placeholder) {
                syncRoute(e, node.instance());
                if(!node.instance().configureSidechain(keyed.contains(e.deviceId))) {
                    const auto problem="devices#"+std::to_string(e.deviceId)+": key input is unavailable";
                    if(std::find(sessionProblems_.begin(),sessionProblems_.end(),problem)==sessionProblems_.end())
                        sessionProblems_.push_back(problem);
                }
            }
            break;
        }
    }
}

void Session::syncRoute(Entry& e, device::DeviceInstance& inst) {
    // ADR-0146, ADR-0149: the project's route, and only the project's. The
    // application registry chose it once, when the device was inserted; a
    // session never asks the registry again, or a project would play
    // differently on a machine whose registry says otherwise (ADR-0134 d7).
    engine::RouteChoice want = engine::RouteChoice::Auto;
    for (const rows::DeviceRoute& r : model_.deviceRoutes) {
        if (r.deviceId != e.deviceId) continue;
        bool known = false;
        want = engine::routeChoiceFromName(r.route, &known);
        if (!known)
            sessionProblems_.push_back("devices#" + std::to_string(e.deviceId) + " (" + e.name +
                                       "): route '" + r.route + "' is not one this build knows; played as Auto");
        break;
    }
    if (static_cast<std::uint8_t>(want) == e.route) return;
    e.route = static_cast<std::uint8_t>(want);
    if (inst.setExpressionRoute(want)) {
        if (want != engine::RouteChoice::Auto) ++stats_.routesApplied;
        return;
    }
    if (want == engine::RouteChoice::Auto) return;   // nothing was asked of it
    ++stats_.routesRefused;
    sessionProblems_.push_back("devices#" + std::to_string(e.deviceId) + " (" + e.name +
                               "): the project plays it on route '" +
                               std::string(engine::routeChoiceName(want)) +
                               "', which this device cannot take; the row is kept");
}

// ---------------------------------------------------------------------------
// The graph
// ---------------------------------------------------------------------------

struct Session::MidiHardwareNode final : Node {
    MidiHardwareNode(Session& owner, const StripNode& strip, std::int64_t track, rows::MidiOutput route,
                     std::uint64_t serial)
        : owner_(owner), strip_(strip), track_(track), route_(std::move(route)), port_(midiPortKey(route_.port)),
          serial_(serial) {}

    EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
    bool processesDouble() const noexcept override { return true; }
    const char* name() const noexcept override { return "MIDI hardware output"; }

    void process(const NodeIo& io) noexcept override {
        if (io.wide()) copyAudio(io.in64, io.out64, io.channels, io.blockOffset, io.frames);
        else copyAudio(io.in, io.out, io.channels, io.blockOffset, io.frames);
        sendMidi(io);
    }

    // The graph can sleep after notes end even while a hardware pedal is held.
    void silenceTaps(const NodeIo& io) noexcept override { sendMidi(io); }

    const rows::MidiOutput& route() const noexcept { return route_; }
    const StripNode& strip() const noexcept { return strip_; }
    std::uint64_t serial() const noexcept { return serial_; }
    // Only the owner accesses this reference. Each prepared input route
    // retains its own shared reference for audio-thread use.
    std::shared_ptr<LiveMidiInput::Voices> liveVoices;

private:
    void sendMidi(const NodeIo& io) noexcept {
        const auto* sink = owner_.midiHardwareSink_;
        if (!sink || !sink->send || io.exporting || (!releasePending_ && io.events.empty())) return;
        const auto now = owner_.midiHardwareStreamSample_;
        const auto blockEnd = io.blockOffset + io.frames;
        auto event = io.events.begin();
        const auto eventsEnd = io.events.end();
        for (auto frame = io.blockOffset; frame < blockEnd;) {
            const auto run = strip_.midiAudibleRun(io, frame);
            if (!run.audible && releasePending_) {
                sink->send(sink->context, port_, track_, now + frame, kMidiHardwareRelease);
                releasePending_ = false;
            }
            for (; event != eventsEnd && event->frame < run.endFrame; ++event) {
                if (!run.audible) continue;
                if (const auto word = midiHardwareWord(*event, route_.channel); word != 0) {
                    sink->send(sink->context, port_, track_, now + event->frame, word);
                    releasePending_ = true;
                }
            }
            if (event == eventsEnd && !releasePending_) break;
            frame = run.endFrame;
        }
    }

    template<class Sample>
    static void copyAudio(const Sample* const* input, Sample* const* output,
                          std::int32_t channels, std::int32_t offset, std::int32_t frames) noexcept {
        for (std::int32_t channel = 0; channel < channels; ++channel) {
            if (input && input[channel])
                std::copy_n(input[channel] + offset, frames, output[channel] + offset);
            else
                std::fill_n(output[channel] + offset, frames, Sample{});
        }
    }

    Session& owner_;
    const StripNode& strip_;
    std::int64_t track_;
    rows::MidiOutput route_;
    std::uint64_t port_;
    std::uint64_t serial_;
    bool releasePending_ = false;
};

void Session::attach(std::shared_ptr<const TimingView> timing) {
    device::DeviceHost::RebuildSpec rs;
    rs.transportState=timing;
    rs.model = [this] { return &model_; };
    if (!frozenGroupChildren_.empty())
        rs.transformPlan = [this](GraphPlan &plan) {
            std::set<std::int64_t> roots;
            for (const auto &source : frozenSources_)
                roots.insert(source.first);
            freeze::pruneGroupPlan(plan, frozenGroupChildren_, roots);
        };
    rs.channels = spec_.channels;
    rs.sampleRate = spec_.sampleRate;
    rs.maxFrames = spec_.maxFrames;
    rs.devicesFor = [this, timing](std::int64_t trackId) { return graphTrackChain(trackId, *timing); };
    rs.keyTapFor = [this](std::int64_t track,Tap tap)->std::optional<Node*> {
        if(tap==Tap::PreFx && frozenSources_.contains(track))return std::nullopt;
        return tapFor(track,tap);
    };
    rs.keyDeviceFor = [this](std::int64_t device)->Node* {
        const auto* entry=entryFor(device);auto* instance=instanceFor(device);
        if(!entry || entry->retired || entry->parked || entry->placeholder || !instance ||
           !instance->loaded() || instance->sidechainInputChannels()<=0)return nullptr;
        return nodeFor(device);
    };
    // ADR-0203 d3: a send leaves its track at its tap and plays through the
    // node the strips keep for its row, then, into a summing group, through
    // the channel half the summing keeps for it (ADR-0174). A Post send's
    // node plays the strip's gain itself, without its solo (SendNode), so it
    // reads where a Pre send does, after the effects: a track soloed away
    // then still reaches a soloed return.
    rs.tapFor = [this](std::int64_t trackId, Tap tap) {
        return tapFor(trackId, tap == Tap::PostFader ? Tap::PostFx : tap);
    };
    rs.sendFor = [this](std::int64_t routingId) -> Node* { return strips_.sendFor(routingId); };
    rs.sendTailFor = [this](std::int64_t routingId) { return summing_.sendTailFor(routingId); };
    // A return's send into itself ends in its loop's writer, and the loop's
    // reader feeds the return a block later (Live's feedback loop).
    rs.feedbackFor = [this](std::int64_t routingId) {
        FeedbackLoop* loop = strips_.loopFor(routingId);
        return loop == nullptr ? FeedbackNodes{} : FeedbackNodes{&loop->writer(), &loop->reader()};
    };
    rs.sourcesFor = playbackSources(clips(), midi_.get(), std::move(timing));
    rs.monitors=cueMonitor_.points([this](std::int64_t id,Tap tap){return tapFor(id,tap);});
    devices_.attachHost(graph_, std::move(rs));
}

SourceFn Session::playbackSources(ClipPlayback* clipSource, MidiClips* midiSource,
                                  std::shared_ptr<const TimingView> timing, bool requireEmptyExternal) {
    return [this, clipSource, midiSource, timing=std::move(timing), requireEmptyExternal](std::int64_t id) {
        auto nodes = sources_ && !frozenSources_.contains(id) ? sources_(id) : std::vector<Node *>{};
        if (!nodes.empty()) {
            if (requireEmptyExternal) throw std::runtime_error("terminal Warp source exchange requires no external nodes");
            timing->externalSourcesSupplied = true;
        }
        if (auto* monitor = timing->inputMonitorSource(id)) nodes.push_back(monitor);
        if (clipSource) {
            const auto frozen = frozenSources_.find(id);
            auto audio = clipSource->sourcesFor(frozen == frozenSources_.end() ? id : frozen->second.first);
            nodes.insert(nodes.end(), audio.begin(), audio.end());
        }
        if (midiSource) {
            auto notes = midiSource->sourcesFor(id);
            nodes.insert(nodes.end(), notes.begin(), notes.end());
        }
        return nodes;
    };
}

bool Session::validateRouting(const rows::Model& candidate,std::string& error) {
    RealizeOptions options;options.channels=spec_.channels;
    options.devicesFor=[this](std::int64_t track){return trackChain(track);};
    options.keyTapFor=[this](std::int64_t track,Tap tap)->std::optional<Node*> {
        if(tap==Tap::PreFx && frozenSources_.contains(track))return std::nullopt;
        return tapFor(track,tap);
    };
    options.keyDeviceFor=[this](std::int64_t device)->Node* {
        const auto* e=entryFor(device);auto* i=instanceFor(device);
        return e && !e->retired && !e->parked && !e->placeholder && i && i->loaded() && i->sidechainInputChannels()>0?nodeFor(device):nullptr;
    };
    options.tapFor=[this](std::int64_t track,Tap tap){return tapFor(track,tap==Tap::PostFader?Tap::PostFx:tap);};
    options.sendFor=[this](std::int64_t id)->Node*{return strips_.sendFor(id);};
    options.sendTailFor=[this](std::int64_t id){return summing_.sendTailFor(id);};
    options.feedbackFor=[this](std::int64_t id){auto* loop=strips_.loopFor(id);return loop?FeedbackNodes{&loop->writer(),&loop->reader()}:FeedbackNodes{};};
    auto draft=realize(planGraph(candidate),options);
    if(!draft->ok()){error=draft->error();return false;}
    if(!draft->problems().empty()) {
        const auto baseline=realize(planGraph(model_),options);
        for(const auto& problem:draft->problems())
            if(std::find(baseline->problems().begin(),baseline->problems().end(),problem)==baseline->problems().end()) {
                error=problem;return false;
            }
    }
    if(!draft->graph().validateTopology()){error=draft->graph().error();return false;}
    return true;
}

Node* Session::TimingView::inputMonitorSource(std::int64_t track) const noexcept {
    if (!inputMonitors) return nullptr;
    const auto found = inputMonitors->tracks.find(track);
    return found == inputMonitors->tracks.end() ? nullptr : found->second.get();
}

TimedSceneLatency Session::timedSceneLatency(const TimingView& timing, const rows::Model& model,
                                               const LaunchAudioProject* bank) const noexcept {
    using Origin = TimedSceneLatency::Origin;
    const auto& spec = timing.spec;
    const auto audioTracks = std::ranges::count(model.tracks, "audio", &rows::Track::kind);
    const bool wideMixer = audioTracks == 3 || audioTracks == 4;
    // Default top-level audio routes. A single early mixer strip can account
    // for two to four raw tracks. The launch-overlay shape has two.
    if (!spec.performanceState || spec.offline || spec.exporting || spec.channels != 2 ||
        !spec.delayCompensation || spec.launchAudio || sources_ || !model.clips.empty() ||
        !model.devices.empty() || !model.automationLanes.empty() || timing.settings.metronome ||
        (audioTracks != 2 && !wideMixer) || model.tracks.size() != static_cast<std::size_t>(audioTracks + 1) ||
        !model.routing.empty() ||
        std::ranges::count(model.tracks, "master", &rows::Track::kind) != 1 ||
        std::ranges::any_of(model.tracks, [](const auto& track) {
            return track.parentId || track.inputRef || track.monitorMode != 0 || track.frozen || track.recordArmed;
        })) return {};
    const auto hasDelay = [](const auto& strip) { return strip.delaySamples != 0; };
    const auto stripDelays = std::ranges::count_if(model.strips,hasDelay);
    if (stripDelays == 0 && !wideMixer && bank && bank->stored()) {
        const auto view = bank->view();
        if (view.tracks.size() != 2 || std::ranges::any_of(view.tracks,[&](auto track) {
                return bank->isMidiTrack(track);
            })) return {};

        TimedSceneLatency overlay;
        for (const auto& slot : view.slots) {
            if (!slot.clip) continue;
            const auto* clip = bank->clip(slot.clip);
            if (!clip || slot.fade || slot.mode != LaunchMode::Trigger ||
                (bank->followPlayer() && bank->followPlayer()->hasClipOrSceneActions(slot.clip))) return {};
            const auto frames = clip->latencySamples();
            if (frames == 0) {
                if (!hasReadyPhysicalSource(clip,slot) || slot.physicalLoopEndFrame != 0) return {};
                continue;
            }
            const auto stored = std::ranges::find(model.audioClips,slot.clip,&rows::AudioClip::clipId);
            if (overlay.frames != 0 || frames < 0 || frames > GraphHost::kDefaultLatencyHeadroom ||
                frames > graph_.latencyHeadroom() || !clip->pageReader() ||
                slot.physicalLoopEndFrame != 0 || slot.loopEndTick > slot.loopStartTick ||
                stored == model.audioClips.end() || !stored->warpEnabled || stored->reverse ||
                stored->warpMode != "complex") return {};
            overlay = {Origin::LaunchOverlay,frames,slot.track,slot.clip};
        }
        return overlay;
    }
    if (stripDelays != 1) return {};
    if (wideMixer) {
        if (!bank || !bank->stored() || bank->view().tracks.size() != static_cast<std::size_t>(audioTracks)) return {};
        for (const auto& slot : bank->view().slots) {
            if (!slot.clip) continue;
            if (!hasReadyPhysicalSource(bank->clip(slot.clip),slot) || slot.fade ||
                slot.mode != LaunchMode::Trigger || slot.physicalLoopEndFrame != 0 ||
                (bank->followPlayer() && bank->followPlayer()->hasClipOrSceneActions(slot.clip))) return {};
        }
    }
    const auto& strip = *std::ranges::find_if(model.strips, hasDelay);
    if (!std::ranges::any_of(model.tracks, [&](const auto& track) {
            return track.kind == "audio" && track.id == strip.trackId;
        })) return {};
    const auto delay = StripNode::delayLatency(strip.delaySamples, model.project.sampleRate, timing.sampleRate);
    auto origin = Origin::Mixer;
    if (wideMixer) origin = audioTracks == 3 ? Origin::MixerThreeTracks : Origin::MixerFourTracks;
    return delay > 0 && delay <= GraphHost::kDefaultLatencyHeadroom && delay <= graph_.latencyHeadroom()
        ? TimedSceneLatency{origin,delay,strip.trackId} : TimedSceneLatency{};
}

bool Session::canPrepareTimedRawScene(const TimingView& timing, const rows::Model& model,
                                         TimedSceneLatency compensation) const noexcept {
    const auto& spec = timing.spec;
    const auto& settings = timing.settings;
    const auto midi = midiInputCapture_->state();
    if (!spec.performanceState || spec.offline || spec.exporting || spec.channels != 2 || !spec.delayCompensation ||
        sources_ || !model.clips.empty() || !model.devices.empty() || !model.automationLanes.empty() ||
        settings.loopEnabled || settings.punchIn || settings.punchOut || recording_->pending() ||
        midi == MidiCaptureState::Waiting || midi == MidiCaptureState::Recording || graph_.fadeFrames() != 0)
        return false;
    const auto latency = graph_.renderedLatency();
    return latency == 0 || (latency > 0 && graph_.keepHistory() && compensation.frames == latency);
}

bool Session::sceneTempoBanksFit(const TempoMap& clock) const noexcept {
    if (!sceneTempoBanks_ || sceneTempoBanks_->periods.empty()) return false;
    const auto& periods = sceneTempoBanks_->periods;
    for (std::size_t i = 0; i < periods.size(); ++i) {
        const auto& period = periods[i];
        const auto next = i+1 < periods.size() ? periods[i+1].posTicks : std::numeric_limits<std::int64_t>::max();
        if (clock.bpmAt(period.posTicks) != period.bpm || std::ranges::any_of(clock.events,[&](const TempoEvent& event) {
                return event.posTicks > period.posTicks && event.posTicks < next && event.bpm != period.bpm;
            })) return false;
    }
    return true;
}

std::vector<LaunchTempoBank> Session::prepareSceneTempoBanks(const TimingView& timing, const rows::Model& model) {
    auto periods = std::span<const TempoEvent>{sceneTempoBanks_->periods};
    const auto* previous = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!previous || previous->sampleRate != timing.sampleRate || previous->spec.channels != timing.spec.channels ||
        previous->spec.maxFrames != timing.spec.maxFrames)
        throw std::runtime_error("a prepared Session tempo handover needs its original audio format");
    const bool reuse = previous->launchAudio && previous->launchSource &&
        sameLaunchSource(*previous->launchSource,*clipProject_);
    if (!reuse && sceneClockPending())
        throw std::runtime_error("a Session scene clock needs its current launch source image");
    // Rebuilding the prepared banks still tolerates known unavailable cells.
    // A new cell or one that previously played must have PCM in each bank.
    std::set<std::pair<std::int64_t,std::int64_t>> unavailable;
    if (previous->launchAudio) {
        const auto& lastBank = previous->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max());
        for (const auto& slot : lastBank->view().slots)
            if (slot.clip != 0 && !lastBank->clip(slot.clip)) unavailable.emplace(slot.track,slot.clip);
    }
    const auto rate = static_cast<std::uint32_t>(timing.sampleRate);
    const auto channels = static_cast<std::uint16_t>(timing.spec.channels);
    auto budget = kSessionResidentPcmBudget;
    auto diagnostics = model.slotProblems;
    std::map<double,std::shared_ptr<const LaunchAudioProject>> prepared;
    const auto prepareBank = [&](const TempoEvent& period) -> const std::shared_ptr<const LaunchAudioProject>& {
        auto& bank = prepared[period.bpm];
        if (!bank) {
            if (reuse) bank = previous->launchAudio->bankAtTempo(period.bpm);
            // A native Warp source uses absolute timeline frames. A flattened
            // period clock is suitable only for fixed source projections.
            if (bank && std::ranges::any_of(bank->view().slots,[&](const LaunchSlot& slot) {
                    const auto* pcm = bank->clip(slot.clip);
                    return pcm && pcm->followsTempo();
                })) bank.reset();
            if (!bank) {
                const TempoMap clock{{{0,period.bpm,0}}};
                bank = prepareStoredLaunchHistoryBank(*clipProject_,clock,rate,channels,timing.spec.maxFrames,
                    storedLaunchIncarnation_,diagnostics,budget);
            }
            if (!bank || bank->residentBytes() > budget || std::ranges::any_of(model.slotClips,[&](const rows::Clip& clip) {
                    return clip.kind == "audio" && !clip.muted && !bank->clip(clip.id) &&
                        !unavailable.contains({clip.trackId,clip.id});
                })) throw std::runtime_error("cannot prepare the complete Session media banks within the resident audio budget");
            if (bank->view().tracks.size() > kMaximumStoredLaunchTracks)
                throw std::runtime_error("Session launch track capacity exceeded");
            budget -= bank->residentBytes();
        }
        return bank;
    };
    // An ordinary RAM Off refresh needs only the preceding and current page
    // banks. Probe the current bank before preparing any earlier periods.
    if (periods.size() > 2 && !sceneClockPending() && prepareBank(periods.back())->hasPagedAudio())
        periods = periods.last(2);
    std::vector<LaunchTempoBank> result;
    result.reserve(periods.size());
    for (std::size_t i = 0; i < periods.size(); ++i) {
        const auto& period = periods[i];
        const auto sample = i == 0 ? 0 : timing.sampleForTick(period.posTicks);
        if ((!result.empty() && sample <= result.back().startSample) || sample == std::numeric_limits<std::int64_t>::max())
            throw std::runtime_error("Session tempo bank boundaries need distinct samples");
        const auto& bank = prepareBank(period);
        if (periods.size() > 2 && bank->hasPagedAudio())
            throw std::runtime_error("retained Session tempo history needs resident audio banks");
        result.push_back({sample,bank});
    }
    if (sceneClockPending() && result.size() >= 2 && periods.back().posTicks == preparedScene_->tick) {
        const auto& before = *result[result.size()-2].media;
        const auto& after = *result.back().media;
        const auto from = before.view();
        const auto to = after.view();
        for (const auto& clip : model.slotClips) {
            if (clip.kind != "audio" || clip.muted || !retainsTrack(from,clip.trackId,preparedScene_->scene))
                continue;
            const auto oldSlot = std::ranges::find(from.slots,clip.id,&LaunchSlot::clip);
            if (oldSlot == from.slots.end())
                throw std::runtime_error("a retained Session clip needs a prepared source window");
            if (!sameNativeOneShotWindow(before,*oldSlot,after,sceneCell(to,clip.trackId,oldSlot->scene)))
                throw std::runtime_error("a retained Session clip needs the same native frame window across tempo banks");
        }
    }
    if (!launchFilesCurrent(*clipProject_))
        throw std::runtime_error("Session media changed during tempo bank preparation");
    return result;
}

void Session::prepareLaunchAudio(TimingView& timing, const rows::Model& model, ClipPlayback& clips) {
    const bool pendingScene = sceneClockPending();
    const auto requiredWorkerPair = pendingScene ? preparedScene_->requiredWorkerPair : std::nullopt;
    const auto requiredNativeContinuation = pendingScene ? preparedScene_->requiredNativeContinuation : std::nullopt;
    const bool requiredPair = requiredWorkerPair.has_value() || requiredNativeContinuation.has_value();
    constexpr auto pairCutError = "a paired timed Scene needs its adopted two-track graph and saved cells";
    const auto* prior = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (prior && prior->pausedRawRate && prior->sampleRate == timing.sampleRate) {
        // The owner may supersede the published rate graph before the driver
        // sees it. Carry the address, then certify this candidate's backing.
        timing.pausedRawRate = prior->pausedRawRate;
        timing.pausedRawRate->sameBacking = false;
    }
    if (!timing.spec.performanceState || timing.spec.exporting || !launchAudioDriver_) {
        if (requiredPair) throw std::runtime_error(pairCutError);
        return;
    }
    launchAudioDriver_->collectSourceEdit();
    auto project = timing.spec.launchAudio;
    std::vector<LaunchTempoBank> banks;
    std::shared_ptr<const LaunchAudioProject> beforeClock;
    std::int64_t clockSample = 0;
    bool timedRaw = false;
    TimedSceneLatency requiredPairLatency;
    auto timedRawPreviousGeneration = std::uint64_t{0};
    bool sameBankSources = false;
    bool mixerShrink = false;
    if (!project && clipProject_ && storedLaunchIncarnation_ != 0 && sceneTempoBanksFit(timing.tempo)) {
        banks = prepareSceneTempoBanks(timing,model);
        project = banks.back().media;
        timing.launchSource = clipProject_;
        sameBankSources = prior && prior->launchSource && sameStoredLaunchSources(*prior->launchSource,*clipProject_);
    } else if (!project && clipProject_ && storedLaunchIncarnation_ != 0) {
        if (sceneTempoBanks_ && !sceneTempoBanks_->periods.empty() && sceneClockPending())
            throw std::runtime_error("a committed Session scene needs its prepared tempo map");
        const auto rate = static_cast<std::uint32_t>(timing.sampleRate);
        const auto channels = static_cast<std::uint16_t>(timing.spec.channels);
        std::optional<double> preparedBpm;
        std::span<const std::int64_t> warmWarpClips;
        auto budget = kSessionResidentPcmBudget;
        if (sceneTempoBanks_ && sceneTempoBanks_->before &&
            timing.tempo.bpmAt(sceneTempoBanks_->tick) == sceneTempoBanks_->bpm &&
            std::ranges::none_of(timing.tempo.events, [&](const TempoEvent& event) {
                return event.posTicks > sceneTempoBanks_->tick && event.bpm != sceneTempoBanks_->bpm;
            })) {
            beforeClock = sceneTempoBanks_->before;
            clockSample = timing.sampleForTick(sceneTempoBanks_->tick);
            // The actual historical bank served the prior publication's
            // larger callbacks. A pending cut keeps its reserved format.
            const bool smallerSettledBlock = !pendingScene && timing.spec.maxFrames > 0 &&
                timing.spec.maxFrames < storedLaunchBlockFrames_ && prior && prior->launchAudio &&
                prior->spec.maxFrames == storedLaunchBlockFrames_ &&
                prior->launchAudio->mediaAt(clockSample-1) == beforeClock;
            if (!beforeClock->supportsRate(timing.sampleRate) || channels != storedLaunchChannels_ ||
                (timing.spec.maxFrames != storedLaunchBlockFrames_ && !smallerSettledBlock))
                throw std::runtime_error("a prepared Session tempo handover needs its original audio format");
            preparedBpm = sceneTempoBanks_->bpm;
            warmWarpClips = sceneTempoBanks_->warmWarpClips;
            budget -= beforeClock->residentBytes();
        }
        const auto hasCompatibleFormat = [&](const TimingView* clock) {
            return clock && clock->session == this && clock->launchAudio && clock->launchSource &&
                clock->launchAudio->incarnation() == storedLaunchIncarnation_ &&
                clock->sampleRate == timing.sampleRate && clock->spec.channels == timing.spec.channels &&
                clock->spec.maxFrames == timing.spec.maxFrames;
        };
        const auto* adopted = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
        const bool priorCompatible = hasCompatibleFormat(prior);
        const bool adoptedCompatible = hasCompatibleFormat(adopted);
        timing.protectCompatiblePinnedPages = priorCompatible || adoptedCompatible;
        const bool sameCachedBank = storedLaunchSource_ == clipProject_ && rate == storedLaunchRate_ &&
            channels == storedLaunchChannels_ && storedLaunchTempo_ == timing.tempo.events &&
            storedLaunchPreparedBpm_ == preparedBpm && std::ranges::equal(storedLaunchWarmWarpClips_,warmWarpClips);
        // The intermediate format may never reach the driver. The earlier
        // publication must already refer to this exact adopted mixer.
        const bool pendingFormat = prior && adopted && prior != adopted &&
            prior->mixerFormatSourceGeneration == adopted->gestureGeneration && prior->timedCutSample < 0 &&
            !prior->protectExternalSessionAudio && prior->timedCutLatency == adopted->timedCutLatency;
        const bool pendingWidth = pendingFormat && prior->spec.precision != adopted->spec.precision &&
            prior->spec.precision == timing.spec.precision && prior->compatibleNativeClock(*adopted,true);
        const bool pendingShrink = pendingFormat && !prior->mixerFormatPendingGeneration &&
            prior->spec.precision == adopted->spec.precision && prior->spec.precision != timing.spec.precision &&
            prior->spec.maxFrames == timing.spec.maxFrames && prior->spec.maxFrames < adopted->spec.maxFrames &&
            prior->sampleRate == adopted->sampleRate && prior->spec.channels == adopted->spec.channels &&
            prior->spec.delayCompensation == adopted->spec.delayCompensation && prior->tempoRevision == adopted->tempoRevision;
        mixerShrink = !pendingScene && sameCachedBank && beforeClock && prior && adopted &&
            (prior == adopted || pendingWidth || pendingShrink) && prior->launchAudio && adopted->launchAudio &&
            prior->launchSource == clipProject_ && adopted->launchSource == clipProject_ && storedLaunchProject_ &&
            prior->launchAudio->mediaAt(clockSample-1) == beforeClock &&
            adopted->launchAudio->mediaAt(clockSample-1) == beforeClock &&
            prior->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max()) == storedLaunchProject_ &&
            adopted->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max()) == storedLaunchProject_ &&
            adopted->sampleRate == timing.sampleRate && adopted->spec.channels == timing.spec.channels &&
            (prior->spec.precision == timing.spec.precision || pendingShrink) &&
            adopted->spec.delayCompensation == timing.spec.delayCompensation &&
            adopted->tempo.events == timing.tempo.events && timing.spec.maxFrames > 0 &&
            timing.spec.maxFrames < adopted->spec.maxFrames && timing.spec.maxFrames <= storedLaunchBlockFrames_ &&
            adopted->timedCutLatency.origin == TimedSceneLatency::Origin::Mixer && graph_.keepHistory() &&
            graph_.fadeFrames() == 0 &&
            timedNativeContinuationTrack(model,timing.sampleRate,adopted->timedCutLatency,graph_.renderedLatency());
        sameBankSources = priorCompatible && sameStoredLaunchSources(*prior->launchSource,*clipProject_);
        if (mixerShrink) {
            timing.mixerFormatSourceGeneration = adopted->gestureGeneration;
            if (pendingShrink) timing.mixerFormatPendingGeneration = prior->gestureGeneration;
        } else if (adoptedCompatible && adopted->spec.precision != timing.spec.precision &&
            adopted->timedCutLatency.origin == TimedSceneLatency::Origin::Mixer &&
            timedNativeContinuationTrack(model,timing.sampleRate,adopted->timedCutLatency,graph_.renderedLatency()) &&
            ((adopted == prior && sameBankSources) || sameStoredLaunchSources(*adopted->launchSource,*clipProject_))) {
            timing.mixerFormatSourceGeneration = adopted->gestureGeneration;
            // The current same-width graph may adopt while the owner prepares this width.
            if (priorCompatible && prior != adopted && prior->timedCutSample < 0 && !prior->protectExternalSessionAudio &&
                prior->launchSource == clipProject_ && adopted->launchSource == clipProject_ &&
                prior->compatibleNativeClock(*adopted,false) && prior->timedCutLatency == adopted->timedCutLatency)
                timing.mixerFormatPendingGeneration = prior->gestureGeneration;
        }
        const bool preparedHandover = beforeClock && sceneClockPending() && preparedScene_->tempoBpm > 0 &&
            sceneTempoBanks_->tick == preparedScene_->tick;
        const auto beforeLatency = timedSceneLatency(timing,model,beforeClock.get());
        const auto timedEligible = preparedHandover && canPrepareTimedRawScene(timing,model,beforeLatency) &&
            preparedScene_->signatureNumerator == 0 && adoptedCompatible &&
            adopted->mapsTimedCut(preparedScene_->tick,clockSample) &&
            timing.mapsTimedCut(preparedScene_->tick,clockSample);
        const auto renderedLatency = graph_.renderedLatency();
        const auto native = timedEligible && (beforeLatency.origin == TimedSceneLatency::Origin::None ||
            beforeLatency.origin == TimedSceneLatency::Origin::Mixer)
            ? timedNativeLegatoTarget(*beforeClock,preparedScene_->scene,renderedLatency == 0,
                timedNativeContinuationTrack(model,timing.sampleRate,beforeLatency,renderedLatency)) : TimedNativeTarget{};
        const auto timedNative = native.clip;
        const bool pinnedLegato = timedNative || (preparedHandover &&
            std::ranges::any_of(beforeClock->view().slots,[&](const LaunchSlot& slot) {
                return pinnedLegatoTarget(slot,preparedScene_->scene) ||
                    retainedPinnedLegatoLoop(slot,beforeClock->view().slots,preparedScene_->scene);
            }));
        const bool verifyBanks = pinnedLegato || requiredPair;
        std::optional<TimedWorkerPair> workerPair;
        timedRaw = timedEligible && verifyBanks &&
            (timedNative || timedRawScene(*beforeClock,preparedScene_->scene,beforeLatency,model,&workerPair));
        const auto nativeContinuation = native.continuesRaw
            ? std::optional{TimedNativeContinuation{timedNative,beforeLatency}} : std::nullopt;
        if (workerPair != requiredWorkerPair || nativeContinuation != requiredNativeContinuation)
            throw std::runtime_error(pairCutError);
        if (requiredPair) {
            if (adopted->timedCutLatency != beforeLatency ||
                !sameStoredLaunchSources(*adopted->launchSource,*clipProject_)) throw std::runtime_error(pairCutError);
            requiredPairLatency = beforeLatency;
        }
        const auto timedWorker = requiredWorkerPair ? requiredWorkerPair->worker :
            timedRaw ? timedOverlayWorkerTarget(*beforeClock,preparedScene_->scene,beforeLatency,model) : 0;
        if (timedRaw) timedRawPreviousGeneration = adopted->gestureGeneration;
        // The driver may replace its outgoing run before the scene bar.
        // Each publication while the cut is pending must keep the same
        // saved sources as the publication that admitted the scene.
        if (verifyBanks && !sameBankSources)
            throw std::runtime_error("a pinned Session Legato scene needs unchanged saved source audio and gain");
        if (!sameCachedBank || (storedLaunchBlockFrames_ != timing.spec.maxFrames && !mixerShrink)) {
            auto diagnostics = model.slotProblems;
            const bool hasPriorBank = (storedLaunchProject_ && storedLaunchProject_->incarnation() == storedLaunchIncarnation_) ||
                (prior && prior->launchAudio && prior->launchAudio->incarnation() == storedLaunchIncarnation_);
            // A superseded publication can have a different clock from the
            // one still rendering. Prepare an ordinary replacement against
            // the driver's exact clock, including a restoration of that clock.
            const bool sameAdoptedTempo = adoptedCompatible && adopted->tempo.events == timing.tempo.events;
            timing.preparedPinnedRestart = sameAdoptedTempo && !primeExternalAt_;
            const auto* reuse = sameAdoptedTempo ? adopted : (priorCompatible ? prior : nullptr);
            const auto priorPinnedPages = reuse
                ? StoredLaunchPageReuse{reuse->launchSource.get(),
                    reuse->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max()).get()}
                : StoredLaunchPageReuse{};
            DriverClock position;
            const auto adoptedRawBank = adoptedCompatible && readDriverClock(position)
                ? StoredLaunchPageReuse{adopted->launchSource.get(),adopted->launchAudio->mediaAt(position.sample).get()}
                : StoredLaunchPageReuse{};
            auto prepared = prepareStoredLaunchProject(*clipProject_, timing.tempo, rate, channels, timing.spec.maxFrames,
                storedLaunchIncarnation_, diagnostics, budget, preparedBpm, warmWarpClips, priorPinnedPages,
                !hasPriorBank || (adoptedCompatible && !primeExternalAt_), adoptedRawBank);
            if (prepared && prepared->view().tracks.size() > kMaximumStoredLaunchTracks)
                throw std::runtime_error("Session launch track capacity exceeded");
            if (beforeClock) {
                if (!prepared) throw std::runtime_error("cannot prepare the Session media bank at the scene tempo");
                for (const auto& slot : prepared->view().slots)
                    if (beforeClock->clip(slot.clip) && !prepared->clip(slot.clip))
                        throw std::runtime_error("Session clips#" + std::to_string(slot.clip) +
                                                 ": cannot prepare media at the scene tempo");
            }
            storedLaunchTempo_ = timing.tempo.events;
            storedLaunchPreparedBpm_ = preparedBpm;
            storedLaunchWarmWarpClips_.assign(warmWarpClips.begin(),warmWarpClips.end());
            storedLaunchSource_ = clipProject_;
            storedLaunchRate_ = rate;
            storedLaunchChannels_ = channels;
            storedLaunchBlockFrames_ = timing.spec.maxFrames;
            storedLaunchProject_ = std::move(prepared);
            launchProblems_ = std::move(diagnostics);
        } else if (priorCompatible && prior->preparedPinnedRestart &&
                   prior->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max()) == storedLaunchProject_) {
            timing.preparedPinnedRestart = true;
        }
        if (verifyBanks) {
            const bool adoptedBefore = adoptedCompatible &&
                adopted->launchAudio->mediaAt(clockSample - 1) == beforeClock;
            if (timedRaw && !adoptedBefore)
                throw std::runtime_error("a timed raw Scene waits for the adopted outgoing bank");
            const auto before = beforeClock->view().slots;
            const auto after = storedLaunchProject_ ? storedLaunchProject_->view().slots : std::span<const LaunchSlot>{};
            for (const auto& target : before) {
                const bool retained = retainedPinnedLegatoLoop(target,before,preparedScene_->scene);
                const bool timedEmpty = timedRaw && target.scene == preparedScene_->scene && !target.clip;
                const bool nativeTarget = timedNative && target.clip == timedNative;
                const bool workerTarget = timedWorker && target.clip == timedWorker;
                if (!retained && !timedEmpty && !nativeTarget && !workerTarget &&
                    !pinnedLegatoTarget(target,preparedScene_->scene)) continue;
                for (const auto& oldSlot : before) {
                    if (!oldSlot.clip || oldSlot.track != target.track || (retained && oldSlot.clip != target.clip)) continue;
                    const auto newSlot = std::ranges::find(after,oldSlot.clip,&LaunchSlot::clip);
                    const auto* oldAudio = beforeClock->clip(oldSlot.clip);
                    const auto* newAudio = storedLaunchProject_ ? storedLaunchProject_->clip(oldSlot.clip) : nullptr;
                    if (nativeTarget) {
                        if (newSlot == after.end() || !sameNativeWarpWindow(oldAudio,oldSlot,newAudio,*newSlot))
                            throw std::runtime_error("a mixed timed Scene needs the same native Warp source window");
                        continue;
                    }
                    const bool samePhysical = newSlot != after.end() && samePhysicalWindow(oldSlot,*newSlot) &&
                        hasReadyPhysicalSource(oldAudio,oldSlot) && hasReadyPhysicalSource(newAudio,*newSlot) &&
                        oldAudio->pageReader() == newAudio->pageReader();
                    if (workerTarget) {
                        const bool compatible = oldSlot.clip == target.clip
                            ? newSlot != after.end() && samePreparedWarpWindow(oldAudio,oldSlot,newAudio,*newSlot) &&
                                !newAudio->followsTempo() && newAudio->pageReader() &&
                                newAudio->pageReader()->workerSourceRateMatches(target.clip) &&
                                oldAudio->pageReader() != newAudio->pageReader()
                            : samePhysical && sameLogicalWarpWindow(oldSlot,*newSlot);
                        if (!compatible)
                            throw std::runtime_error("a timed Complex Scene needs the prepared target and unchanged raw sources");
                        continue;
                    }
                    const bool sameWarp = !retained && newSlot != after.end() &&
                        sameNativeWarpWindow(oldAudio,oldSlot,newAudio,*newSlot);
                    const bool samePrepared = !retained && newSlot != after.end() &&
                        samePreparedWarpWindow(oldAudio,oldSlot,newAudio,*newSlot);
                    if (!samePhysical && !sameWarp && !samePrepared)
                        throw std::runtime_error("a pinned Session Legato scene needs unchanged outgoing source windows");
                    if (samePrepared && !adoptedBefore)
                        throw std::runtime_error("a pinned Session Legato prepared Warp scene waits for the adopted outgoing bank");
                    // An unadopted replacement pager may only have pages
                    // around Start and Loop Begin.
                    if (sameWarp && oldAudio->usesPages() && !adoptedBefore && !oldAudio->allWarpPhasesPrimed())
                        throw std::runtime_error("a pinned Session Legato scene waits for the adopted outgoing bank");
                    if (oldSlot.clip == target.clip) {
                        const bool hasSceneSlot = retained
                            ? retainedPinnedLegatoLoop(*newSlot,after,preparedScene_->scene)
                            : pinnedLegatoTarget(*newSlot,preparedScene_->scene);
                        if (!hasSceneSlot || (!timedRaw && !hasCompletePhysicalWindow(*storedLaunchProject_,*newSlot)))
                            throw std::runtime_error("a pinned Session Legato scene needs the clip's complete physical window");
                    }
                }
            }
        }
        project = storedLaunchProject_;
        if (launchFilesCurrent(*clipProject_)) timing.launchSource = clipProject_;
    }
    const bool timedScenePending = requiredPair || sceneClockPending();
    if (!project || !project->supportsRate(timing.sampleRate) || (!project->stored() &&
        std::ranges::any_of(timing.tempo.events, [&](const TempoEvent& event) { return event.bpm != project->bpm(); }))) {
        if (timedScenePending) throw std::runtime_error("a committed Session scene needs its prepared project");
        return;
    }
    std::vector<std::int64_t> tracks;
    for (const auto id : project->view().tracks) {
        const auto track = std::find_if(model.tracks.begin(), model.tracks.end(),
            [id](const rows::Track& row) { return row.id == id; });
        if (track == model.tracks.end()) continue;
        const bool audio = track->kind == "audio";
        const bool midi = track->kind == "midi" || track->kind == "instrument";
        if ((audio || midi) && track->monitorMode != 1 && !track->frozen &&
             !frozenGroupChildren_.contains(id) && !frozenSources_.contains(id))
            tracks.push_back(id);
    }
    std::uint64_t gainRevision = 0;
    if (prior && prior->launchAudio && prior->launchAudio->incarnation() == project->incarnation()) {
        const auto& priorProject = prior->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max());
        // A retimed generation gets fresh page and tail identities. Carry
        // the gain baseline for an identical bank, its outgoing clock bank,
        // or a reprojection of the same stored audio, settings and driver format.
        // The gain driver clears the multiplier when the launch run changes.
        if (project == priorProject || beforeClock == priorProject || sameBankSources)
            gainRevision = prior->launchAudio->gainRevision();
    }
    timing.timedCutLatency = timedSceneLatency(timing,model,project.get());
    if (requiredPair && (!timedRaw || tracks.size() != 2 || timing.timedCutLatency != requiredPairLatency))
        throw std::runtime_error(pairCutError);
    if (banks.empty()) {
        timing.launchAudio = std::make_shared<LaunchAudioRuntime>(project, tracks, timing.spec.maxFrames, beforeClock,
                                                                 clockSample, gainRevision, launchAudioDriver_.get(), timedRaw);
    } else {
        timing.launchAudio = std::make_shared<LaunchAudioRuntime>(project, tracks, timing.spec.maxFrames, std::move(banks),
                                                                 gainRevision, launchAudioDriver_.get());
    }
    if (mixerShrink) storedLaunchBlockFrames_ = timing.spec.maxFrames;
    if (timedScenePending) {
        if (!timing.launchAudio->hasScene(preparedScene_->scene))
            throw std::runtime_error("a committed Session scene must remain available until launch");
        timing.preparedScene = preparedScene_;
        if (timedRaw) {
            DriverClock clock;
            if (!readDriverClock(clock) || !supportsTimedRawSceneTrackCount(tracks.size()) ||
                timing.settings.punchIn || timing.settings.punchOut)
                throw std::runtime_error("a timed raw Scene needs a current unpunched clock and a bounded audio track catalog");
            timing.timedCutSample = clockSample;
            timing.timedCutRevision = clock.revision;
            timing.timedCutPreviousGeneration = timedRawPreviousGeneration;
        }
    }
    for (const auto id : tracks) {
        const bool createAudioSource = !project->isMidiTrack(id) ||
            std::ranges::any_of(project->view().slots, [&](const LaunchSlot& slot) {
                return slot.track == id && (project->clip(slot.clip) || (beforeClock && beforeClock->clip(slot.clip)));
            });
        clips.attachLaunchAudio(id, timing.launchAudio, createAudioSource, clips_.get());
    }
    if (timing.timedCutRollbackGeneration && timing.timedCutLatency.origin == TimedSceneLatency::Origin::LaunchOverlay) {
        const auto* adopted = graph_.adoptedGraph();
        const auto* source = adopted ? graph_.launchOverlaySource(*adopted,timing.timedCutLatency.track) : nullptr;
        if (!source || !clips.reuseLaunchOverlay(*source))
            throw std::runtime_error("a timed Scene restoration needs its adopted launch delay history");
    }
    if (timing.pausedRawRate)
        preparePausedRawRate(timing,*timing.pausedRawRate);
}

void Session::prepareInputMonitors(TimingView& timing, const rows::Model& model, ClipPlayback& clips) {
    if (!timing.spec.performanceState || timing.spec.exporting) return;
    for (const auto& track : model.tracks) {
        if (track.kind != "audio" || track.frozen || frozenSources_.contains(track.id) ||
            frozenGroupChildren_.contains(track.id))
            continue;
        const bool inputOnly = track.monitorMode == 1;
        const bool armed = recordArmed(track);
        const bool armedAuto = track.monitorMode == 2 && armed;
        const bool armedOff = track.monitorMode == 0 && armed;
        if (armedAuto || (armedOff && kMonitorOffMutesPreviousTake))
            clips.muteWhileRecording(track.id, recordingAudioTracks_);
        if (!inputOnly && !armedAuto) continue;
        const auto binding = monitorInputs_.find(track.id);
        if (binding == monitorInputs_.end()) continue;
        if (!timing.inputMonitors) timing.inputMonitors = std::make_shared<InputMonitors>();
        auto ranges = armedAuto ? clips.arrangementRanges(track.id) : std::vector<ClipPlayback::SampleRange>{};
        timing.inputMonitors->tracks.emplace(track.id, std::make_unique<InputMonitors::Source>(
            *timing.inputMonitors, transport_, recordingAudioTracks_, track.id, binding->second, std::move(ranges)));
        if (inputOnly) clips.useMonitoredInput(track.id);
    }
}

std::vector<Node*> Session::trackChain(std::int64_t trackId) {
    std::vector<Node*> nodes;
    // ADR-0174: a summing group's buss half is first, right after its sum.
    if (!frozenSources_.contains(trackId))
        if (Node *buss = summing_.headFor(trackId))
            nodes.push_back(buss);
    if (const auto frozen = frozenSources_.find(trackId); frozen != frozenSources_.end()) {
        auto wet = clips_->sourcesFor(frozen->second.second);
        nodes.insert(nodes.end(), wet.begin(), wet.end());
        if (StripNode *strip = strips_.stripFor(trackId))
            nodes.push_back(strip);
        if (Node *channel = summing_.tailFor(trackId))
            nodes.push_back(channel);
        return nodes;
    }
    const auto chain = chainFor(trackId);
    std::size_t firstAudio = 0;
    for (std::size_t i = 0; i < chain.size(); ++i)
        if (chain[i]->eventFlow() == EventFlow::Consume) firstAudio = i + 1;
    for (std::size_t i = 0; i <= chain.size(); ++i) {
        if (i == firstAudio) {
            const auto gain = inputGains_.find(trackId);
            if (gain != inputGains_.end()) nodes.push_back(gain->second.get());
        }
        if (i < chain.size()) nodes.push_back(chain[i]);
    }
    // ADR-0163: the strip is the last node of every chain, after the
    // devices, so whatever the track feeds takes its output.
    if (StripNode* strip = strips_.stripFor(trackId)) nodes.push_back(strip);
    // ADR-0174: and a child of a summing group leaves through its
    // channel half, after the strip, on its way into the group's sum.
    if (Node* channel = summing_.tailFor(trackId)) nodes.push_back(channel);
    return nodes;
}

Node* Session::tapFor(std::int64_t trackId, Tap tap) {
    StripNode* strip = strips_.stripFor(trackId);
    const std::vector<Node*> nodes = trackChain(trackId);
    std::size_t at = nodes.size();   // the strip's place
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i] == strip) at = i;
    switch (tap) {
        case Tap::Tail:
            return nodes.empty() ? nullptr : nodes.back();
        case Tap::PostFader:
            return strip;
        case Tap::PostMixer:
            return at + 1 < nodes.size() ? nodes[at + 1] : strip;
        case Tap::PostFx:
            return at > 0 && at <= nodes.size() ? nodes[at - 1] : nullptr;
        case Tap::PreFx: {
            if (frozenSources_.contains(trackId))
                return nullptr;
            // After the instrument, before the first audio effect: the last
            // node that plays the track's notes, or what comes before them.
            Node* last = summing_.headFor(trackId);
            for (Node* n : chainFor(trackId))
                if (n->eventFlow() == EventFlow::Consume) last = n;
            return last;
        }
    }
    return strip;
}

std::optional<double> Session::offlineTempoAtSample(std::int64_t sample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || timing->spec.performanceState || sample < 0) return std::nullopt;
    return timing->tempoClock.bpmAt(timing->scheduledTickAt(sample));
}

std::optional<OfflineOutput> Session::offlineOutput(std::int64_t trackId, OfflineTap point) {
    if (point != OfflineTap::PreFader && point != OfflineTap::PostFader)
        return std::nullopt;
    return offlineTapOutput(trackId, point == OfflineTap::PreFader ? Tap::PostFx : Tap::PostFader);
}
std::optional<OfflineOutput> Session::offlineTapOutput(std::int64_t trackId, Tap point) {
    if (point != Tap::PreFx && point != Tap::PostFx && point != Tap::PostFader && point != Tap::PostMixer &&
        point != Tap::Tail)
        return std::nullopt;
    const auto track = std::find_if(model_.tracks.begin(), model_.tracks.end(),
                                    [trackId](const rows::Track &row) { return row.id == trackId; });
    if (track == model_.tracks.end() ||
        (track->kind != "audio" && track->kind != "midi" && track->kind != "instrument" &&
         track->kind != "group" && track->kind != "return" && track->kind != "master"))
        return std::nullopt;
    auto *realized = graph_.current();
    if (!realized)
        return std::nullopt;
    auto &graph = realized->graph();
    Node *node = tapFor(trackId, point);
    const NodeId id = node ? graph.find(*node) : realized->inputFor(trackId);
    const auto latency = graph.outputLatencyOf(id);
    if (!latency)
        return std::nullopt;
    return OfflineOutput{id, *latency};
}
std::optional<OfflineSourceInfo> Session::offlineSourceInfo(std::int64_t trackId) {
    if (frozenSources_.contains(trackId) || !offlineTapOutput(trackId, Tap::PostFx))
        return std::nullopt;
    const auto chain = chainFor(trackId);
    std::size_t prefix = 0;
    for (std::size_t i = 0; i < chain.size(); ++i)
        if (chain[i]->eventFlow() == EventFlow::Consume)
            prefix = i + 1;
    OfflineSourceInfo info;
    info.track = trackId;
    for (std::size_t i = 0; i < chain.size(); ++i)
        for (const auto &entry : entries_) {
            if (entry.retired || &devices_.nodeAt(entry.hostIndex) != chain[i])
                continue;
            if (entry.placeholder || !devices_.deviceAt(entry.hostIndex).loaded())
                return std::nullopt;
            info.devices.push_back({entry.deviceId, devices_.deviceAt(entry.hostIndex).identity()});
            if (i < prefix)
                info.prefixDevices.push_back(entry.deviceId);
            break;
        }
    return info;
}

std::vector<Node*> Session::graphTrackChain(std::int64_t track, const TimingView& timing) {
    auto chain = trackChain(track);
    if (const auto output = timing.midiHardware.find(track); output != timing.midiHardware.end()) {
        const auto stopsMidi = std::find_if(chain.begin(), chain.end(),
            [](const Node* node) { return node->eventFlow() != EventFlow::Through; });
        chain.insert(stopsMidi, output->second.get());
    }
    return chain;
}

DeviceChainFn Session::eventPathFor(const rows::Model& model, const TimingView& timing) {
    return [this, &timing, plan = std::make_shared<const GraphPlan>(planGraph(model))](std::int64_t track) {
        std::vector<Node*> result;
        const auto start = plan->indexOf(track);
        if (!start) return result;
        std::vector<bool> visited(plan->nodes.size(), false);
        std::vector<std::size_t> pending{*start};
        for (std::size_t at = 0; at < pending.size(); ++at) {
            const auto index = pending[at];
            if (visited[index]) continue;
            visited[index] = true;
            if (plan->nodes[index].kind == PlannedKind::Vca) continue;
            const auto trackId = plan->nodes[index].trackId;
            MidiHardwareNode* output = nullptr;
            if (const auto found = timing.midiHardware.find(trackId); found != timing.midiHardware.end())
                output = found->second.get();
            bool through = true;
            for (auto* node : chainFor(trackId)) {
                const bool passesMidi = node->eventFlow() == EventFlow::Through;
                if (output && !passesMidi) break;
                result.push_back(node);
                if (!passesMidi) { through = false; break; }
            }
            if (!through) continue;
            if (output) {
                result.push_back(output);
                continue;
            }
            // Sends stop notes and sidechains carry only audio. An
            // unconsumed main path can reach more than one instrument;
            // retain every destination identity, never its later audio FX.
            for (const auto& edge : plan->edges)
                if (edge.from == index && edge.to < plan->nodes.size() &&
                    edge.bus == Bus::Main && edge.routingId == 0 && !edge.feedback)
                    pending.push_back(edge.to);
        }
        return result;
    };
}

void Session::prepareMidiHardware(TimingView& timing, const rows::Model& model, const TimingView* previous) {
    for (const auto& route : model.routing) {
        if (!route.enabled || !route.midiOutput || timing.midiHardware.contains(route.srcId)) continue;
        const auto track = std::find_if(model.tracks.begin(), model.tracks.end(),
            [&](const rows::Track& row) { return row.id == route.srcId; });
        if (track == model.tracks.end() || (track->kind != "midi" && track->kind != "instrument") ||
            track->frozen || frozenGroupChildren_.contains(track->id)) continue;
        const auto* strip = strips_.stripFor(track->id);
        if (!strip) continue;
        std::shared_ptr<MidiHardwareNode> output;
        if (previous) {
            const auto found = previous->midiHardware.find(track->id);
            if (found != previous->midiHardware.end() && found->second->route() == *route.midiOutput &&
                &found->second->strip() == strip)
                output = found->second;
        }
        if (!output)
            output = std::make_shared<MidiHardwareNode>(*this, *strip, track->id, *route.midiOutput,
                                                        ++midiHardwareNodeSerial_);
        timing.midiHardware.emplace(track->id, std::move(output));
    }
    if (timing.midiHardware.empty()) return;

    // Reused nodes keep their sounding voices through an unrelated rebuild.
    // A new node may replace one that has sent notes even when its wire
    // address is the same (for example a removed and restored track).
    auto key = std::uint64_t{14695981039346656037ull};
    constexpr std::uint64_t prime = 1099511628211ull;
    for (const auto& [track, output] : timing.midiHardware) {
        key = (key ^ static_cast<std::uint64_t>(track)) * prime;
        key = (key ^ output->serial()) * prime;
    }
    timing.midiHardwareRouting = key != 0 ? key : 1;
}

void Session::prepareMidiInput(TimingView& timing, const rows::Model& model, const MidiClips& clips) {
    if (!timing.spec.performanceState || timing.spec.exporting) return;
    struct Target {
        std::int64_t track;
        std::span<const MidiMonitorRange> blockedRanges;
        MidiInputFilter filter;
        std::int64_t playGrid;
        std::int64_t playForgiveness;
    };
    std::map<const Node*, Target> monitored;
    const auto setTarget = [&clips](LiveMidiInput::Route& route, const Target& target) {
        route.monitorTrack = target.track;
        route.filter = target.filter;
        route.playGrid = target.playGrid;
        route.playForgiveness = target.playForgiveness;
        if (!target.blockedRanges.empty()) {
            route.blockedRanges.assign(target.blockedRanges.begin(), target.blockedRanges.end());
            route.authoredPitchChase = clips.pitchChaseFor(target.track);
        }
    };
    const auto firstMidiEffect = [this](std::int64_t track, Node* output) {
        const auto chain = chainFor(track);
        return !chain.empty() && chain.front()->eventFlow() == EventFlow::Through ? chain.front() : output;
    };
    decltype(midiHistories_) histories;
    const bool validPlayRate = std::isfinite(timing.sampleRate) && timing.sampleRate >= 1 &&
                               timing.sampleRate <= std::numeric_limits<std::uint32_t>::max();
    for (const auto& track : model.tracks) {
        const bool midi = track.kind == "midi" || track.kind == "instrument";
        const bool armed = recordArmed(track);
        const auto filter = midi ? midiInputFilter(track.inputRef) : MidiInputFilter{};
        if (midi && !track.locked && !track.frozen && !frozenGroupChildren_.contains(track.id) &&
            (armed || track.monitorMode == 1) && timing.sampleRate >= 8000 && timing.sampleRate <= 768000) {
            const auto rate = static_cast<std::uint32_t>(std::lround(timing.sampleRate));
            const auto found = midiHistories_.find(track.id);
            std::shared_ptr<LiveMidiInput::History> history;
            if (found != midiHistories_.end() && found->second->sampleRate == rate && found->second->filter == filter) {
                history = found->second;
            } else {
                if (lastMidiHistoryId_ == std::numeric_limits<std::int64_t>::max())
                    throw std::overflow_error("MIDI history identifiers exhausted");
                history = std::make_shared<LiveMidiInput::History>(++lastMidiHistoryId_, track.id, rate, filter);
            }
            timing.midiHistories.push_back(history);
            histories.emplace(track.id, std::move(history));
        }
        const bool monitorMidi = midi && (track.monitorMode == 1 || (track.monitorMode == 2 && armed));
        if (!monitorMidi && !(track.kind == "audio" && armed))
            continue;
        const auto blocked = midi && track.monitorMode == 2 ? clips.monitorRanges(track.id)
                                                           : std::span<const MidiMonitorRange>{};
        const auto& recording = track.recording;
        const auto playGrid = midi && recording.playEnabled && validPlayRate
            ? trackRecordingGridTicks(recording.playGrid) * playQuantizePpq / textproj::kPPQ : 0;
        const auto playForgiveness = playGrid != 0 && std::isfinite(recording.playForgivenessMs)
            ? std::llround(std::clamp(recording.playForgivenessMs, 0., 1000.) * timing.sampleRate / 1000.) : 0;
        const Target target{track.id, blocked, filter, playGrid, playForgiveness};
        if (const auto output = timing.midiHardware.find(track.id); output != timing.midiHardware.end()) {
            auto& voices = output->second->liveVoices;
            if (!voices) voices = std::make_shared<LiveMidiInput::Voices>();
            LiveMidiInput::Route route;
            route.node = firstMidiEffect(track.id, output->second.get());
            route.voices = voices;
            route.processes = true;
            setTarget(route, target);
            timing.midiInputRoutes.push_back(std::move(route));
            continue;
        }
        for (const auto* node : chainFor(track.id)) {
            if (node->eventFlow() == EventFlow::Consume) {
                monitored.emplace(node, target);
                break;
            }
        }
    }
    for (const auto& entry : entries_) {
        if (entry.retired || entry.placeholder) {
            midiInputVoices_.erase(entry.hostIndex);
            continue;
        }
        auto& instance = devices_.deviceAt(entry.hostIndex);
        if (instance.eventFlow() != EventFlow::Consume) continue;
        auto& node = devices_.nodeAt(entry.hostIndex);
        const auto target = monitored.find(&node);
        // Keep a disarmed or parked instrument's state until it can render
        // its releases. A retired instance's last graph still owns its state.
        auto voices = midiInputVoices_.find(entry.hostIndex);
        if (target == monitored.end() && voices == midiInputVoices_.end()) continue;
        if (voices == midiInputVoices_.end())
            voices = midiInputVoices_.emplace(entry.hostIndex, std::make_shared<LiveMidiInput::Voices>()).first;
        LiveMidiInput::Route route;
        route.node = &node;
        route.voices = voices->second;
        route.processes = node.eventFlow() == EventFlow::Consume;
        if (target != monitored.end()) setTarget(route, target->second);
        timing.midiInputRoutes.push_back(std::move(route));
    }
    for (const auto& [track, output] : timing.midiHardware) {
        const auto* voice = output->liveVoices.get();
        if (!voice || std::any_of(timing.midiInputRoutes.begin(), timing.midiInputRoutes.end(),
                                  [voice](const auto& route) { return route.voices.get() == voice; })) continue;
        LiveMidiInput::Route route;
        route.node = firstMidiEffect(track, output.get());
        route.voices = output->liveVoices;
        route.processes = true;
        timing.midiInputRoutes.push_back(std::move(route));
    }
    midiHistories_.swap(histories);
    prepareMidiPreview(timing, model);
}

void Session::prepareMidiPreview(TimingView& timing, const rows::Model& model) {
    std::map<const Node*, std::int64_t> targets;
    for (const auto& track : model.tracks) {
        if ((track.kind != "midi" && track.kind != "instrument" && track.kind != "audio") ||
            track.frozen || frozenGroupChildren_.contains(track.id))
            continue;
        for (const auto* node : chainFor(track.id)) {
            if (node->eventFlow() != EventFlow::Consume)
                continue;
            targets.emplace(node, track.id);
            midiPreviewVoices_.try_emplace(node);
            break;
        }
    }
    timing.midiPreviewRoutes.reserve(midiPreviewVoices_.size());
    for (auto& [node, voice] : midiPreviewVoices_) {
        const auto target = targets.find(node);
        timing.midiPreviewRoutes.push_back({node, &voice, target == targets.end() ? 0 : target->second});
    }
}

const device::DeviceInstance* Session::resolvedAutomationDevice(
    std::int64_t id, const rows::Model& model, bool requireAudioEffect) const noexcept {
    const auto* entry = entryFor(id);
    if (!entry || entry->retired || entry->parked || entry->placeholder)
        return nullptr;

    // A preview can propose different rows with the same numeric device ID.
    const auto row = std::find_if(model.devices.begin(), model.devices.end(),
        [id](const auto& candidate) { return candidate.id == id; });
    if (row == model.devices.end() || !row->pluginRefId || row->pluginRefId != entry->resolvedPluginRef)
        return nullptr;
    const auto reference = std::find_if(model.pluginRefs.begin(), model.pluginRefs.end(),
        [&](const auto& candidate) { return candidate.id == *row->pluginRefId; });
    if (reference == model.pluginRefs.end() || reference->format != entry->resolvedFormat ||
        reference->uid != entry->resolvedUid)
        return nullptr;

    const auto& instance = devices_.deviceAt(entry->hostIndex);
    if (!instance.loaded())
        return nullptr;
    // Switching a note processor off also needs a protocol to release notes
    // it holds or generated. Until that exists, only audio effects can play
    // an Activator lane.
    if (requireAudioEffect && (reference->subtype != "effect" || instance.eventFlow() != EventFlow::Through))
        return nullptr;
    return &instance;
}

std::shared_ptr<DeviceAutomationBinding> Session::bindResolvedDeviceAutomation(
    std::shared_ptr<const AutomationProgram> program, const std::set<std::int64_t>& suspended,
    const rows::Model& model) {
    return bindDeviceAutomation(std::move(program), suspended, transport_, spec_.sampleRate,
        [&](std::int64_t id, std::uint32_t parameter) -> std::optional<DeviceParameterSteps> {
            const auto* instance = resolvedAutomationDevice(id, model);
            if (!instance) return DeviceParameterSteps{};
            const auto native = entryFor(id)->resolvedFormat == "clap" ? device::ClapDevice::paramIdToText(parameter)
                                                                     : std::to_string(parameter);
            const auto* descriptor = instance->findParam(native);
            if (!descriptor) return DeviceParameterSteps{};
            if (!descriptor->automatable) return std::nullopt;
            if (descriptor->missing) return DeviceParameterSteps{};
            if (descriptor->shape == device::ParamShape::Switch)
                return DeviceParameterSteps{true, 2};
            const bool stepped = descriptor->shape == device::ParamShape::Menu || descriptor->stepCount > 1;
            return DeviceParameterSteps{stepped, descriptor->stepCount};
        }, [&](std::int64_t id) {
            const auto* entry = entryFor(id);
            if (entry && entry->placeholder && !entry->retired && !entry->parked)
                return DeviceActivatorTarget::WaitingForPlugin;
            return resolvedAutomationDevice(id, model, true) ? DeviceActivatorTarget::Available
                                                              : DeviceActivatorTarget::Unsupported;
        });
}

bool Session::primeExternalSources(ClipPlayback& clips, const TimingView& timing,
                                   std::int64_t primeTick, bool followDriver) {
    // Warp construction and automation compilation can take much longer
    // than a physical callback. Prime at a freshly published driver sample,
    // not the older packet boundary. Never copy/read the live Transport on
    // the owner. Only this unpublished candidate has a request producer.
    std::optional<DriverClock> origin;
    bool ready = false;
    const auto requestedAt = [&](const DriverClock& clock) {
        const bool following = clock.playing && followDriver;
        const auto sample = following ? clock.sample : timing.sampleForTick(primeTick);
        // On a continuous unlooped run, preserve enough driver history
        // for the source delay. A bare locate starts a new pipeline and
        // asks for pages later than the samples this graph will render.
        const auto elapsed = following && clock.loopEnd == 0 && !timing.settings.loopEnabled
            ? static_cast<std::int32_t>(std::min({clock.streamedFrames, sample,
                static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())}))
            : 0;
        Transport requested;
        requested.locate(sample - elapsed);
        if (timing.settings.hasLoop)
            requested.loop(timing.loopBegin, timing.loopEnd, timing.settings.loopEnabled);
        requested.play();
        requested.advance(elapsed);
        return requested;
    };
    const auto prime = [&](const Transport& requested, std::chrono::milliseconds timeout) {
        if (!timing.settings.hasLoop || !timing.settings.loopEnabled)
            return clips.primeAt(requested, timeout);
        Transport loopHead = requested;
        loopHead.locate(timing.loopBegin);
        // One request protects the union until the candidate is published;
        // two separate requests would let the worker evict the loop head.
        return clips.primeAt(requested, loopHead, timeout);
    };
    for (unsigned attempt = 0; attempt < 8 && !ready; ++attempt) {
        DriverClock before;
        if (!readDriverClock(before)) continue;
        if (!origin) origin = before;
        if (before.revision != origin->revision || before.playing != origin->playing) break;
        if (!prime(requestedAt(before), std::chrono::milliseconds(100))) continue;
        DriverClock after;
        if (!readDriverClock(after)) continue;
        if (after.revision != origin->revision || after.playing != origin->playing) break;
        ready = prime(requestedAt(after), std::chrono::milliseconds(0));
    }
    if (!ready) {
        error_ = "external tempo source pages could not catch the current driver position";
        return false;
    }
    return true;
}

bool Session::rebuild() {
    return rebuildWithPreimage(std::nullopt);
}

bool Session::rebuildWithPreimage(std::optional<AuthoredPreimage> preimage,
                                 std::optional<FormatCursor> formatCursor) {
    if (!settleDeferredLinkDraft(true)) return false;
    if (const auto* store = adi::detail::appliedSourceStore(appliedSource_))
        if (const auto settled = reconcileTimedSceneOwner(*store,true)) return *settled;
    if (const auto preview = rebuildGestureRuntime(gestureRuntime_)) {
        if (*preview) publishPreparedDeviceFormat(formatCursor);
        return *preview;
    }
    error_.clear();
    if (!loaded_) {
        error_ = "no project loaded";
        return false;
    }
    (void)mainLoudness_.prepare(spec_.sampleRate,spec_.channels);
    auto timing = std::make_shared<TimingView>(TempoMap::fromRows(playbackModel_.tempo),spec_.sampleRate);
    timing->session=this;
    timing->gestureAudio=gestureAudio_;
    timing->gestureGeneration=gestureAudio_->reserveGeneration();
    if (externalPublishGuard_ && !preparedScene_) {
        const auto* rejected = graph_.currentTransportState();
        if (rejected) timing->timedCutRollbackGeneration = graph_.rejectedTimedCutGeneration(*rejected);
    }
    const auto gestureGeneration=timing->gestureGeneration;
    timing->spec = spec_;
    timing->sourceProviderRevision = sourceProviderRevision_;
    timing->settings=spec_.performanceState ? transportSettings_ : TransportSettings{};
    timing->authoredPreimage = std::move(preimage);
    timing->inputSlice.resize(64);
    timing->outputSlice.resize(static_cast<std::size_t>(std::max(64, spec_.channels)));
    timing->outputSlice64.resize(timing->outputSlice.size());
    const auto loopSample = [&](std::int64_t ticks) { return timing->sampleForTick(ticks); };
    timing->setBraceSamples(loopSample(transportSettings_.loopStartTicks), loopSample(transportSettings_.loopEndTicks));
    // Snapshot has tempo but no meter data. rows::readModel reads this vector
    // from time_signature_map, sorted by position and id.
    timing->signatures = playbackSignatures(model_);
    timing->prepareDeviceClockChanges();
    std::shared_ptr<ClipPlayback> nextClips;
    const auto* retry = timing->settings.loopEnabled ? nullptr : activeLinkSourceRetry_;
    const bool prepareReverseTerminal = spec_.performanceState &&
        !activeLinkSourceRetry_ && !primeExternalAt_ && reverseTerminalCanBorrowGraph() &&
        !sceneClockPending() && !spec_.externalTempoBpm && performedTempo_.empty() &&
        !spec_.synchronousClipReads && !spec_.offline && !spec_.exporting && !spec_.launchAudio &&
        spec_.sampleRate == 96000 && spec_.channels == 2 && !timing->settings.loopEnabled &&
        model_.slotClips.empty();
    if (prepareReverseTerminal) {
        reverseTerminal_.formatEpoch = runtimeEpoch_;
        reverseTerminal_.precision = spec_.precision;
        reverseTerminal_.intent = ClipPlayback::ReverseTerminalPrepare::Intent::QueueOnly;
    } else {
        reverseTerminal_.state.reset();
    }
    const auto retryStillCurrent = [&] {
        if (!retry) return false;
        const auto current = linkSourceRetryKey(retry->store);
        return current && retry->key.matches(*current);
    };
    bool reused = false;
    try {
        if (retry && retry->retry.clips && retryStillCurrent() && retry->retry.clips->currentRetryBacking()) {
            nextClips = std::move(retry->retry.clips);
            reused = true;
        }
        if (activeLinkSourceRetry_) activeLinkSourceRetry_->retry = {};
        if (!nextClips && retry && retry->ordinaryClips && retryStillCurrent())
            nextClips = std::move(retry->ordinaryClips);
        if (!nextClips && retry) {
            nextClips.reset(new ClipPlayback(clipProject_, transport_, spec_.sampleRate,
                                            spec_.channels, spec_.maxFrames, spec_.progressiveDecoder,
                                            spec_.synchronousClipReads, ClipPlayback::WarpPlayback::Streaming,
                                            ClipPlayback::Backing::CheckRetry));
        }
        if (!nextClips && prepareReverseTerminal) {
            nextClips.reset(new ClipPlayback(clipProject_,transport_,spec_.sampleRate,spec_.channels,spec_.maxFrames,
                spec_.progressiveDecoder,spec_.synchronousClipReads,ClipPlayback::WarpPlayback::Streaming,
                ClipPlayback::Backing::Ordinary,&reverseTerminal_));
        }
        if (!nextClips)
            nextClips = std::make_shared<ClipPlayback>(clipProject_, transport_, spec_.sampleRate,
                spec_.channels, spec_.maxFrames, spec_.progressiveDecoder, spec_.synchronousClipReads);
        if (retry && (reused || retry->probeForTest))
            nextClips->setRequestSnapshotProbeForTest(retry->probeForTest);
        prepareInputMonitors(*timing, model_, *nextClips);
        prepareLaunchAudio(*timing, model_, *nextClips);
        if (formatCursor && formatCursor->pausedRawRate)
            preparePausedRawRate(*timing,*formatCursor->pausedRawRate);
    } catch (const std::exception& e) { error_ = e.what(); return false; }
    // ADR-0164: the automation this graph plays, bound to strips, less every
    // lane the user overrode. An override of a lane that is gone goes with it.
    const std::shared_ptr<const AutomationProgram> program =
        compileAutomation(playbackModel_, spec_.sampleRate);
    if (primeExternalAt_) {
        if (!primeExternalSources(*nextClips, *timing, *primeExternalAt_, primeExternalFollowDriver_)) {
            if (retryStillCurrent() && externalPublishGuard_ && *externalPublishGuard_ &&
                (*externalPublishGuard_)() && nextClips->currentRetryBacking()) {
                retry->retry.key = retry->key;
                retry->retry.clips = std::move(nextClips);
            }
            return false;
        }
    } else {
        primeWhilePlaying(*nextClips, *timing);
    }
    timing->protectExternalSessionAudio = primeExternalAt_.has_value() && !timing->preparedScene;
    if (timing->protectExternalSessionAudio) {
        const auto* prior = dynamic_cast<const TimingView*>(graph_.currentTransportState());
        const auto* adopted = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
        const auto* residentBefore = adopted && adopted->session == this && adopted->launchAudio ? adopted : prior;
        if (prior && prior->launchAudio) {
            DriverClock clock;
            std::array<LaunchTrackStatus,kMaximumStoredLaunchTracks> tracks{};
            LaunchStatusHeader status;
            if (readDriverClock(clock) && clock.playing && readLaunchStatus(tracks,status) &&
                status.transportPlaying && status.incarnation == prior->launchAudio->incarnation()) {
                for (const auto& track : std::span(tracks).first(status.trackCount)) {
                    const auto dropsWarp = prior->launchAudio->dropsWorkerWarp(timing->launchAudio.get(),clock.sample,
                                                                             track.track,track.clip);
                    const auto dropsResident = residentBefore && residentBefore->launchAudio &&
                        residentBefore->launchAudio->incarnation() == status.incarnation &&
                        residentBefore->launchAudio->dropsResidentRaw(timing->launchAudio.get(),clock.sample,track.track,track.clip);
                    const auto dropsPages = prior->launchAudio->dropsPinnedPages(timing->launchAudio.get(),clock.sample,
                        track.track,track.clip) && !prior->launchAudio->canRetainLegacyPages(timing->launchAudio.get(),clock.sample,
                                                                                           track.track,track.clip);
                    if (!dropsWarp && !dropsResident && !dropsPages) continue;
                    error_ = "Session clips#" + std::to_string(track.clip) + (dropsWarp
                        ? ": external tempo has no source for the running worker-stretched slot"
                        : dropsResident ? ": external tempo needs the active unwarped resident bank"
                                        : ": external tempo needs the active unwarped page bank");
                    return false;
                }
            }
        }
    }
    if ((reused && (!retryStillCurrent() || !nextClips->currentRetryBacking())) ||
        (externalPublishGuard_ && *externalPublishGuard_ && !(*externalPublishGuard_)())) {
        error_ = "external tempo preparation became stale";
        return false;
    }
    if (retry && retry->probeForTest) nextClips->setRequestSnapshotProbeForTest(nullptr);
    prepareSourceReadiness(*timing, *nextClips);
    clips_ = std::move(nextClips);
    auto suspended = overridden_;
    suspended.insert(writingAutomation_.begin(), writingAutomation_.end());
    stripAutomation_ = bindStripAutomation(program, suspended);
    deviceAutomation_ = bindResolvedDeviceAutomation(program, suspended, model_);
    for (auto it = overridden_.begin(); it != overridden_.end();) {
        bool known = false;
        for (const auto& [key, laneId] : stripAutomation_->laneFor) known = known || laneId == *it;
        for (const auto& [key, laneId] : stripAutomation_->sendLaneFor) known = known || laneId == *it;
        for (const auto& [key, laneId] : deviceAutomation_->laneFor) known = known || laneId == *it;
        it = known ? std::next(it) : overridden_.erase(it);
    }
    for (auto it = writingAutomation_.begin(); it != writingAutomation_.end();) {
        bool known = false;
        for (const auto& [key, laneId] : stripAutomation_->laneFor) known = known || laneId == *it;
        for (const auto& [key, laneId] : stripAutomation_->sendLaneFor) known = known || laneId == *it;
        for (const auto& [key, laneId] : deviceAutomation_->laneFor) known = known || laneId == *it;
        it = known ? std::next(it) : writingAutomation_.erase(it);
    }
    for (const auto& track : model_.tracks) {
        double db = 0.0;
        for (const auto& strip : model_.strips)
            if (strip.trackId == track.id) db = strip.inputGainDb;
        if (db != 0.0 || inputGains_.contains(track.id)) {
            auto& gain = inputGains_[track.id];
            if (!gain) gain = std::make_unique<InputGainNode>();
            gain->setDb(db);
        }
    }
    strips_.setFormat(spec_.channels, spec_.maxFrames);    // a return's loop, for the graph built here
    HearingFlags hearingFlags;hearingFlags.soloInPlace=cueSettings_.soloInPlace;
    hearingFlags.soloIsCue=spec_.performanceState && cueSettings_.cueMode;hearingFlags.referenceTrack=cueSettings_.projectReferenceTrack;
    strips_.sync(model_, &transport_, stripAutomation_,spec_.delayCompensation,hearingFlags);   // ADR-0163: before the graph names them
    summing_.sync(model_);                                 // ADR-0174: likewise
    bindDeviceSources();                                   // ADR-0165: likewise
    cueMonitor_.configure(model_,cueSettings_,&transport_,stripAutomation_,spec_.performanceState);
    auto laneBindings = strips_.captureLanes();
    cueMonitor_.captureLanes(*laneBindings);
    timing->stripLanes = std::move(laneBindings);
    timing->generationControls=nativeGestureControls(*this);
    try {
        const auto* previousTiming =
            dynamic_cast<const TimingView*>(devices_.rebuildSpec().transportState.get());
        prepareMidiHardware(*timing, model_, previousTiming);
        const auto eventPath = eventPathFor(model_, *timing);
        auto nextMidi = std::make_shared<MidiClips>(playbackModel_, transport_, spec_.sampleRate, midiState_,
                                              eventPath, clipNoteExpressions(*clipProject_),
                                              spec_.performanceState && !spec_.exporting);
        if (timing->launchAudio) nextMidi->attachLaunchPlayback(timing->launchAudio);
        midi_ = std::move(nextMidi);
    } catch (const std::exception& e) { error_ = e.what(); return false; }
    prepareMidiInput(*timing, model_, *midi_);
    const auto retainedSceneBanks = timing->launchAudio && sceneTempoBanks_ && !sceneTempoBanks_->periods.empty()
        ? timing->launchAudio->tempoBankCount() : 0;
    const auto terminalTiming = prepareReverseTerminal ? timing : std::shared_ptr<TimingView>{};
    attach(std::move(timing)); // publish the matching clock with this graph
    gestureAudio_->stageReset(gestureGeneration); // tagged, inert until this graph is adopted
    ++stats_.rebuilds;
    const bool ok = devices_.rebuildNow();
    if (!ok) error_ = devices_.lastRebuildError();
    else {
        if (terminalTiming && !terminalTiming->externalSourcesSupplied)
            terminalTiming->reverseTerminalSourcePublication = graph_.stats().published;
        publishPreparedDeviceFormat(formatCursor); // durable publication precedes auxiliary work
        if (sceneTempoBanks_ && !sceneTempoBanks_->periods.empty()) {
            if (retainedSceneBanks) {
                auto& periods = sceneTempoBanks_->periods;
                if (retainedSceneBanks < periods.size())
                    periods.erase(periods.begin(),periods.end()-static_cast<std::ptrdiff_t>(retainedSceneBanks));
                storedLaunchProject_.reset();
                storedLaunchSource_.reset();
            } else {
                sceneTempoBanks_.reset();
            }
        }
        gestureAudio_->publishedGeneration(gestureGeneration);
        presentationPending_=!cueMonitor_.publish(cueSettings_,spec_.sampleRate,spec_.maxFrames,spec_.channels,spec_.performanceState,graph_.currentGraph());
    }
    try {
    attachTaps();   // ADR-0175: the new graph's latencies

    refreshProblems();
    } catch(const std::exception&) {
        // The graph may already be audible. Preserve that fact and let the
        // presentation owner retry; never report an untouched failed preview.
        if(!ok)return false;
        presentationPending_=true;
    }
    return ok;
}

void Session::refreshProblems() {
    problems_ = collectProblems(true);
}

std::vector<std::string> Session::exportBlockingProblems() {
    auto problems = collectProblems(false);
    // A range of leading silence can finish without rendering a graph block.
    if (auto remote = offlineRemoteIssue(); !remote.empty())
        problems.push_back(std::move(remote));
    return problems;
}

std::vector<std::string> Session::collectProblems(bool includeUnavailable) {
    auto problems = model_.problems;
    const auto append = [&](const auto& found) {
        problems.insert(problems.end(), found.begin(), found.end());
    };
    if (midi_) append(midi_->problems());
    if (auto* c = clips()) {
        if (includeUnavailable) c->appendPlaybackProblems(problems);
        else c->appendExportBlockingProblems(problems);
    }
    append(sessionProblems_);
    if (includeUnavailable) {
        append(launchProblems_);
        for (const auto& row : model_.devices) {
            const auto* entry = entryFor(row.id);
            if (entry && entry->placeholder && !entry->retired)
                problems.push_back(deviceRef(row) + ": kept as a placeholder (ADR-0011): " + entry->error);
        }
    }
    append(strips_.problems());
    append(summing_.problems());
    // The program's own findings only when there is automation to find them in:
    // a project with a tempo ramp and no lanes has no automation problem.
    if (stripAutomation_ && stripAutomation_->program && !model_.automationLanes.empty()) {
        append(stripAutomation_->program->problems());
        append(stripAutomation_->problems);
    }
    if (deviceAutomation_) {
        append(deviceAutomation_->problems);
        if (includeUnavailable) append(deviceAutomation_->waitingForPlugins);
    }
    append(deviceSourceProblems_);
    if (includeUnavailable) append(placeholderAutomationProblems_);
    append(graph_.problems());
    return problems;
}

bool Session::parkedDevice(const rows::Device &device) const {
    const auto *chain = chainOf(device.chainId);
    return chain && chain->trackId &&
           (frozenSources_.contains(*chain->trackId) || frozenGroupChildren_.contains(*chain->trackId));
}
namespace {
TempoRampSpan tempoSpan(const rows::TempoEvent& left, const rows::TempoEvent& right) {
    return left.rampSpan.value_or(TempoRampSpan{left.posTicks, right.posTicks, left.bpm, right.bpm});
}

void appendAuthoredTempo(std::vector<rows::TempoEvent>& result,
                         const std::vector<rows::TempoEvent>& authored, std::int64_t boundary) {
    const auto next = std::upper_bound(authored.begin(), authored.end(), boundary,
        [](auto tick, const auto& event) { return tick < event.posTicks; });
    rows::TempoEvent resume{boundary, TempoMap::fromRows(authored).bpmAt(boundary), 0, 0};
    if (next != authored.begin() && next != authored.end()) {
        const auto& previous = *std::prev(next);
        resume.curve = previous.curve;
        resume.tension = previous.tension;
        if (resume.curve != 0 && previous.posTicks != boundary) resume.rampSpan = tempoSpan(previous, *next);
    }
    result.push_back(resume);
    result.insert(result.end(), next, authored.end());
}
}  // namespace

std::vector<rows::TempoEvent> Session::playbackTempo(const rows::Model& model) const {
    if (performedTempo_.empty()) {
        if (spec_.externalTempoBpm) return {rows::TempoEvent{0, *spec_.externalTempoBpm, 0, 0}};
        return model.tempo;
    }
    auto result = performedTempo_;
    if (authoredResumeAt_) {
        const auto boundary = *authoredResumeAt_;
        std::erase_if(result, [boundary](const auto& event) { return event.posTicks >= boundary; });
        appendAuthoredTempo(result, model.tempo, boundary);
        if (result.size() > 4096)
            throw std::runtime_error("performed tempo history exceeds 4096 boundaries");
    }
    return result;
}

const std::vector<rows::TimeSignature>& Session::playbackSignatures(const rows::Model& model) const noexcept {
    return performedSignatures_.empty() ? model.signatures : performedSignatures_;
}
std::optional<Session::AuthoredPreimage> Session::authoredPreimage(const Store& store) {
    if (sqlite3_get_autocommit(store.db().getHandle()) == 0) return {};
    const auto stamp = gesture::detail::storeWriteStamp(store);
    if (!stamp) return {};
    auto source = adi::appliedSource(store);
    const auto sequence = source.sequence();
    return AuthoredPreimage{std::move(source), sequence, *stamp};
}

bool Session::readPlayback(const Store &store) {
    try {
        auto& db = const_cast<SQLite::Database&>(store.db());
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        if (auto problem = store.essentialExtensionProblem(kSessionSchemaUserVersion); !problem.empty())
            throw std::runtime_error(problem);
        model_ = rows::readModel(store);
        transportSettings_ = readTransportSettings(store);
        cueSettings_ = readCueSettings(store);
        // A malformed/stale cache never falls back to a different live sound.
        freeze::validate(const_cast<Store &>(store));
        freeze::remember(const_cast<Store &>(store));
        const auto cached = freeze::renders(const_cast<SQLite::Database &>(store.db()));
        if((spec_.externalTempoBpm || !performedTempo_.empty()) && !cached.empty())
            throw std::runtime_error("unfreeze cached tracks before preparing an external tempo generation");
        std::set<std::int64_t> before, after;
        for (const auto &entry : frozenSources_)
            before.insert(entry.first);
        for (const auto &row : cached)
            after.insert(adi::detail::signedInteger(row.at("track_id")));
        if (loaded_ && playbackRunning_.load(std::memory_order_acquire) && before != after)
            throw std::runtime_error("stop playback before freezing or unfreezing");
        playbackModel_ = model_;
        playbackModel_.tempo = playbackTempo(model_);
        frozenSources_.clear();
        frozenGroupChildren_.clear();
        for (const auto &[root, members] : freeze::groups(const_cast<SQLite::Database &>(store.db()))) {
            (void)root;
            for (const auto &member : members)
                frozenGroupChildren_.insert(member.id);
        }
        std::erase_if(playbackModel_.clips,
                      [&](const auto &clip) { return frozenGroupChildren_.contains(clip.trackId); });
        std::int64_t ordinal = 0;
        std::set<std::int64_t> used;
        for (const auto &clip : model_.clips)
            used.insert(clip.id);
        for (const auto &track : model_.tracks)
            used.insert(track.id);
        auto synthetic = [&] {
            while (used.contains(-1 - ordinal))
                ++ordinal;
            const auto id = -1 - ordinal++;
            used.insert(id);
            return id;
        };
        for (const auto &render : cached) {
            const auto id = adi::detail::signedInteger(render.at("track_id"));
            for (const auto *field : {"pre_media_id", "post_media_id"}) {
                const auto mediaId = adi::detail::signedInteger(render.at(field));
                SQLite::Statement q(
                    store.db(),
                    "SELECT hash_blake3,rel_path,abs_path_hint,orig_name FROM media_files WHERE id=?");
                q.bind(1, mediaId);
                if (!q.executeStep())
                    throw std::runtime_error("freeze cache media is missing");
                Payload row = {
                    {"orig_name", q.getColumn(3).getString()},
                    {"hash_blake3", q.getColumn(0).getString()},
                    {"rel_path", q.getColumn(1).isNull() ? Payload() : Payload(q.getColumn(1).getString())},
                    {"abs_path_hint",
                     q.getColumn(2).isNull() ? Payload() : Payload(q.getColumn(2).getString())}};
                const auto key = row.dump();
                auto &verified = verifiedFrozenMedia_[mediaId];
                std::error_code statusError;
                const auto size = std::filesystem::file_size(verified.file, statusError);
                bool current = !statusError && verified.row == key && verified.size == size;
                const auto modified = std::filesystem::last_write_time(verified.file, statusError);
                current = current && !statusError && modified == verified.modified;
                if (!current) {
                    std::string error;
                    const auto resolved = media::resolveMedia(media::projectFolder(store), row, error);
                    if (resolved.empty())
                        throw std::runtime_error("freeze cache media: " + error);
                    verified = {key, resolved, std::filesystem::file_size(resolved),
                                std::filesystem::last_write_time(resolved)};
                }
                // Use the verified resolution in this private playback model;
                // a missing relative path can have a valid original/collected fallback.
                const auto entry = std::find_if(playbackModel_.media.begin(), playbackModel_.media.end(),
                                                [mediaId](const auto &item) { return item.id == mediaId; });
                if (entry == playbackModel_.media.end())
                    throw std::runtime_error("freeze cache has no playback media row");
                entry->relPath = media::pathUtf8(verified.file);
            }
            const auto dry = synthetic(), wet = synthetic();
            frozenSources_.emplace(id, std::pair{dry, wet});
            std::erase_if(playbackModel_.clips, [id](const auto &clip) { return clip.trackId == id; });
            const auto frames = adi::detail::signedInteger(render.at("frames"));
            const auto rate = adi::detail::signedInteger(render.at("sample_rate"));
            if (static_cast<long double>(frames) * 1000000000.0L / static_cast<long double>(rate) >
                static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
                throw std::runtime_error("freeze duration exceeds project clock range");
            for (unsigned point = 0; point < 2; ++point) {
                rows::Clip clip;
                clip.id = point ? wet : dry;
                clip.trackId = clip.id;
                clip.kind = "audio";
                clip.timeBase = 1;
                clip.posNs = 0;
                clip.lengthNs = static_cast<std::int64_t>(
                    std::llround(static_cast<long double>(frames) * 1000000000.0L / static_cast<long double>(rate)));
                playbackModel_.clips.push_back(clip);
                rows::AudioClip audio;
                audio.clipId = clip.id;
                audio.mediaId = adi::detail::signedInteger(render.at(point ? "post_media_id" : "pre_media_id"));
                audio.srcLenFrames = frames;
                audio.warpEnabled = false;
                playbackModel_.audioClips.push_back(audio);
            }
        }
        for (const auto &track : model_.tracks)
            if (track.frozen && !frozenSources_.contains(track.id))
                throw std::runtime_error("legacy frozen flag has no verified cache; unfreeze first");
        std::erase_if(playbackModel_.automationLanes, [&](const auto &lane) {
            if (lane.ownerKind == "device") {
                for (const auto &device : model_.devices)
                    if (device.id == lane.ownerId)
                        return parkedDevice(device);
            }
            return lane.ownerKind == "track" && frozenSources_.contains(lane.ownerId) &&
                   lane.paramRef == "input_gain";
        });
        std::erase_if(auditionedTakeLanes_, [&](const auto& selection) {
            return frozenSources_.contains(selection.first) || frozenGroupChildren_.contains(selection.first) ||
                   std::none_of(model_.lanes.begin(), model_.lanes.end(), [&](const auto& lane) {
                return lane.trackId == selection.first && lane.id == selection.second &&
                       lane.kind == "take" && !lane.muted;
            });
        });
        playbackModel_.auditionedTakeLanes = auditionedTakeLanes_;
        reverseTerminal_.state.reset();
        clipProject_ = readClipProject(store, playbackModel_, storedLaunchIncarnation_ != 0);
        if (read) read->commit();
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

struct SessionEndpoint::KeyRoutes final : AppliedObserver {
    AppliedSubscription subscription;
    std::uint64_t applied = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> image;
    std::shared_ptr<const AppliedBatch> latest;
    void committed(std::shared_ptr<const AppliedBatch> batch) override {
        latest.reset();
        image.reset();
        if (batch->operations().empty()) return;
        for (const auto& op : batch->operations())
            if (op.dispatchedType != "routing.setKeyTap" && op.dispatchedType != "routing.connect" &&
                op.dispatchedType != "routing.disconnect") return;
        latest = std::move(batch);
    }
    void sourceInvalidated(const AppliedSource&, AppliedSourceInvalidation) override { latest.reset(); }
};

void Session::observeKeyRoutes() {
    auto routes = std::make_shared<SessionEndpoint::KeyRoutes>();
    auto observed = appliedSource_.observe(routes);
    routes->subscription = std::move(observed.subscription);
    endpoint_->keyRoutes_ = std::move(routes);
}

struct Session::LaunchAudit final : AppliedObserver {
    std::weak_ptr<const SessionEndpoint> endpoint;
    AppliedSubscription subscription;

    void committed(std::shared_ptr<const AppliedBatch> batch) override {
        const auto session = endpoint.lock();
        if (session && session->get() && session->get()->launchIncarnation() != 0)
            (void)dispatchLaunchOperations(*session->get(), *batch);
    }
    void sourceInvalidated(const AppliedSource&, AppliedSourceInvalidation) override {
        subscription.reset();
    }
};

void Session::observeLaunchAudits(bool readOnly) {
    launchAudit_.reset();
    if (readOnly || !spec_.performanceState || spec_.exporting || spec_.launchAudio)
        return;
    auto audit = std::make_shared<LaunchAudit>();
    audit->endpoint = endpoint_;
    audit->subscription = std::move(appliedSource_.observe(audit).subscription);
    launchAudit_ = std::move(audit);
}

std::optional<bool> Session::refreshDeviceKeys(const Store& store, const std::shared_ptr<const std::vector<std::uint8_t>>& image) {
    const auto& receipts = endpoint_->keyRoutes_;
    if (!live_ || !receipts || !receipts->latest ||
        gestureHoldsExternalTempo(gestureRuntime_)) return {};
    const auto& batch = *receipts->latest;
    if (!batch.source().sameConnection(adi::appliedSource(store)) ||
        batch.sequence() != appliedSource_.sequence()) return {};
    if (receipts->applied == batch.sequence() && appliedSequence_ == receipts->applied) {
        if (image && receipts->image && (image == receipts->image || *image == *receipts->image)) return true;
        return {};
    }
    if (batch.sequence() != appliedSequence_ + 1) return {};
    auto next = rows::readModel(store);
    if (!next.problems.empty()) return {};
    const auto isKey = [](const rows::Routing& row) {
        return row.srcKind == "track" && row.dstKind == "device" && row.kind == "sidechain";
    };
    std::set<std::int64_t> recipients;
    for (const auto& op : batch.operations()) {
        const auto id = op.payload.at("id").get<std::int64_t>();
        const auto& routes = op.dispatchedType == "routing.disconnect" ? model_.routing : next.routing;
        const auto route = std::find_if(routes.begin(), routes.end(), [&](const auto& row) {
            return row.id == id && isKey(row);
        });
        if (route == routes.end()) return {};
        recipients.insert(route->dstId);
    }
    const auto needsKey = [&](const auto& routes, std::int64_t id) {
        return std::any_of(routes.begin(), routes.end(), [&](const auto& row) {
            return row.enabled && row.dstId == id && isKey(row);
        });
    };
    struct ChangedIntent {
        device::DeviceInstance* instance;
        bool previous;
    };
    std::vector<ChangedIntent> changedIntents;
    changedIntents.reserve(recipients.size());
    auto playbackRoutes = next.routing;
    std::vector<std::string> previousProblems;
    const auto diagnosticCount = sessionProblems_.size();
    bool stagedRoutes = false;
    const auto rollback = [&] {
        if (stagedRoutes) {
            model_.routing.swap(next.routing);
            playbackModel_.routing.swap(playbackRoutes);
            problems_.swap(previousProblems);
        }
        sessionProblems_.resize(diagnosticCount);
        for (auto change = changedIntents.rbegin(); change != changedIntents.rend(); ++change) {
            try { (void)change->instance->configureSidechain(change->previous); }
            catch (const std::exception&) { /* keep the original preparation error */ }
        }
    };

    bool shapeChanged = false;
    try {
        for (const auto id : recipients) {
            const auto before = needsKey(model_.routing, id);
            const auto after = needsKey(next.routing, id);
            if (before == after) continue;
            const auto* entry = entryFor(id);
            if (!entry || entry->retired || entry->parked || entry->placeholder) continue;
            auto* instance = instanceFor(id);
            if (!instance || !instance->loaded()) continue;
            const auto shape = instance->preparationShapeEpoch();
            const auto width = instance->sidechainInputChannels();
            changedIntents.push_back({instance, before});
            if (!instance->configureSidechain(after)) {
                const auto problem = "devices#" + std::to_string(id) + ": key input is unavailable";
                if (std::find(sessionProblems_.begin(), sessionProblems_.end(), problem) == sessionProblems_.end())
                    sessionProblems_.push_back(problem);
            }
            shapeChanged = shapeChanged || shape != instance->preparationShapeEpoch() ||
                           width != instance->sidechainInputChannels();
        }

        if (shapeChanged) {
            // The adapter cannot activate a dormant bus in a preserved graph.
            // The full path prepares it behind its existing reactivation gate.
            // Keep the authored receipt pending if preparation refuses.
            model_.routing.swap(next.routing);
            playbackModel_.routing.swap(playbackRoutes);
            problems_.swap(previousProblems);
            stagedRoutes = true;
            // As on an ordinary refresh, release a completed preview's
            // reader selection before building a new timing generation.
            if (gestureClips(gestureRuntime_))
                (void)refreshGestureRuntime(gestureRuntime_, store);
            if (!rebuild()) {
                rollback();
                return false;
            }
        } else {
            // Source and tap changes against an already prepared shape keep
            // the current readers, timing view and device DSP running.
            if (!devices_.publishDeviceKeys(next, [this] { return &model_; })) {
                error_ = devices_.lastRebuildError();
                rollback();
                return false;
            }
            model_.routing.swap(next.routing);
            playbackModel_.routing.swap(playbackRoutes);
            ++stats_.rebuilds;
            try {
                presentationPending_ = !cueMonitor_.publish(cueSettings_, spec_.sampleRate, spec_.maxFrames,
                                                            spec_.channels, spec_.performanceState, graph_.currentGraph());
                attachTaps();
                refreshProblems();
            } catch (const std::exception&) {
                presentationPending_ = true;
            }
        }
    } catch (const std::exception& failure) {
        rollback();
        error_ = failure.what();
        return false;
    }

    appliedSequence_ = receipts->applied = batch.sequence();
    receipts->image = image;
    error_.clear();
    return true;
}

bool Session::load(const Store& store, DeviceLoader loader, SessionSpec spec) {
    if (!prepareLoad(store, std::move(loader), spec, LoadMode::synchronous)) return false;
    while (pendingLoad_->next < pendingLoad_->deviceRows.size())
        if (!loadNextDevice(store)) return false;
    return finishLoad(store);
}

bool Session::beginLoad(const Store& store, DeviceLoader loader, SessionSpec spec) {
    return prepareLoad(store, std::move(loader), spec, LoadMode::current);
}

bool Session::beginLoadFromSnapshot(const Store& store, DeviceLoader loader, SessionSpec spec) {
    return prepareLoad(store, std::move(loader), spec, LoadMode::borrowedSnapshot);
}

bool Session::prepareLoad(const Store& store, DeviceLoader loader, SessionSpec spec, LoadMode mode) {
    if (!settleDeferredLinkDraft(true)) return false;
    if(audio::onAudioThread)return false;
    error_.clear();
    if (loaded_ || pendingLoad_) {
        // One session, one project. A second project is a second session --
        // the instances this one holds are in a graph that may be rendering.
        error_ = "a project is already loaded in this session";
        return false;
    }
    launchAudioDriver_.reset();
    storedLaunchIncarnation_ = 0;
    if(spec.externalTempoBpm && (!spec.performanceState || !std::isfinite(*spec.externalTempoBpm) ||
       *spec.externalTempoBpm<20 || *spec.externalTempoBpm>999)) {
        error_="external tempo needs a performance generation and finite 20..999 BPM";
        return false;
    }
    const bool borrowedSnapshot = mode == LoadMode::borrowedSnapshot;
    if (borrowedSnapshot && (!store.readOnly() || sqlite3_get_autocommit(store.db().getHandle()) != 0)) {
        error_ = "offline loading needs a read-only project snapshot transaction";
        return false;
    }
    if (spec.launchAudio && spec.performanceState && !spec.exporting) {
        if (spec.launchAudio->stored()) {
            error_ = "stored launch media has a private driver and cannot be injected";
            return false;
        }
        if (!spec.launchAudio->supportsRate(spec.sampleRate)) {
            error_ = "Session clip PCM rate differs from the session rate";
            return false;
        }
        launchAudioDriver_ = std::make_unique<LaunchAudioDriver>(spec.launchAudio->view().tracks.size());
    } else if (spec.performanceState && !spec.exporting && store.db().tableExists("clip_slots")) {
        launchAudioDriver_ = std::make_unique<LaunchAudioDriver>(kMaximumStoredLaunchTracks);
        storedLaunchIncarnation_ = nextLaunchIncarnation.fetch_add(1, std::memory_order_relaxed);
    }
    loader_ = std::move(loader);
    appliedSource_ = adi::appliedSource(store);
    const auto sequence = appliedSource_.sequence();
    // A staged open may yield to another owner turn. Synchronous load uses
    // the coherent playback image read in readPlayback, including a caller's
    // pinned transaction when present.
    const auto revision = mode == LoadMode::current ? gesture::detail::storeWriteStamp(store) : std::nullopt;
    if (mode == LoadMode::current && !revision) {
        error_ = "cannot capture the project revision for opening";
        return false;
    }
    // Offline rendering loads a coherent read-only project. It retains its
    // source identity without entering the editable gesture domain.
    if(!store.readOnly()) {
        observeKeyRoutes();
        const auto registered=gesture::detail::registerSessionEndpoint(appliedSource_,endpoint_);
        if(!registered.ok()) {error_=registered.message;return false;}
    }
    spec_ = spec;
    graph_.setPrecision(spec_.precision);   // ADR-0207 d2
    graph_.setDelayCompensation(spec_.delayCompensation);
    stats_ = Stats{};
    recordingProject_ = recordingIdentity(store);
    auto preimage = authoredPreimage(store);
    if (!readPlayback(store))
        return false;
    if (revision && (gesture::detail::storeWriteStamp(store) != revision || appliedSource_.sequence() != sequence)) {
        error_ = "the project changed while it was opening";
        return false;
    }
    auto pending = std::make_unique<PendingLoad>();
    pending->store = &store;
    pending->owner = std::this_thread::get_id();
    pending->stamp = revision;
    pending->preimage = std::move(preimage);
    pending->sequence = sequence;
    pending->borrowedSnapshot = borrowedSnapshot;
    pending->deviceRows.reserve(model_.devices.size());
    for (std::size_t index = 0; index < model_.devices.size(); ++index)
        if (!parkedDevice(model_.devices[index])) pending->deviceRows.push_back(index);
    pendingLoad_ = std::move(pending);
    return true;
}

Session::LoadProgress Session::loadProgress() const noexcept {
    if (!pendingLoad_) return {};
    const auto& pending = *pendingLoad_;
    LoadProgress result{pending.next, pending.deviceRows.size(), {}};
    if (pending.next < pending.deviceRows.size()) {
        const auto& row = model_.devices[pending.deviceRows[pending.next]];
        result.nextDevice = row.name;
        if (result.nextDevice.empty()) {
            if (const auto* ref = refFor(row)) result.nextDevice = ref->name;
        }
    }
    return result;
}

bool Session::checkLoadRevision(const Store& store) {
    if (audio::onAudioThread) return false;
    if (!pendingLoad_) {
        error_ = "no project opening is in progress";
        return false;
    }
    auto& pending = *pendingLoad_;
    if (pending.owner != std::this_thread::get_id() || pending.failed) return false;
    if (pending.borrowedSnapshot && sqlite3_get_autocommit(store.db().getHandle()) != 0) {
        pending.failed = true;
        error_ = "the offline project snapshot ended during loading";
        return false;
    }
    if (pending.store != &store || !appliedSource_.sameConnection(adi::appliedSource(store)) ||
        (pending.stamp && (appliedSource_.sequence() != pending.sequence ||
                           gesture::detail::storeWriteStamp(store) != pending.stamp))) {
        pending.failed = true;
        error_ = "the project changed while it was opening";
        return false;
    }
    return true;
}

bool Session::loadNextDevice(const Store& store) {
    if (!checkLoadRevision(store)) return false;
    auto& pending = *pendingLoad_;
    if (pending.next == pending.deviceRows.size()) return true;
    try {
        // SDK construction and state restoration stay on the owner. Only
        // offline loads hold a caller-owned read transaction across turns.
        resolveOne(store, model_.devices[pending.deviceRows[pending.next]]);
        if (!checkLoadRevision(store)) return false;
        ++pending.next;
        error_.clear();
        return true;
    } catch (const std::exception& exception) {
        pending.failed = true;
        error_ = exception.what();
        return false;
    }
}

bool Session::finishLoad(const Store& store) {
    if (!checkLoadRevision(store)) return false;
    auto& pending = *pendingLoad_;
    if (pending.next != pending.deviceRows.size()) {
        error_ = "project devices are still opening";
        return false;
    }
    try {
        // Initial device preparation uses the saved sidechain/routing flags.
        syncFlags();
        loaded_ = true;
        if (!rebuildWithPreimage(pending.preimage)) {
            pending.failed = true;
            return false;
        }
        if (!checkLoadRevision(store)) {
            loaded_ = false;
            return false;
        }
        appliedSequence_ = pending.stamp ? pending.sequence : appliedSource_.sequence();
        observeLaunchAudits(store.readOnly());
        pendingLoad_.reset();
        return true;
    } catch (const std::exception& exception) {
        pending.failed = true;
        error_ = exception.what();
        return false;
    }
}

std::optional<std::string> automationParamRef(const std::string& format, const std::string& id) {
    if (format != "clap") return id;
    std::uint32_t numeric = 0;
    if (!device::ClapDevice::paramIdFromText(id,numeric)) return {};
    return std::to_string(numeric); // ADR-0165: lane refs stay decimal for every format
}

namespace {
// What a user can move on a strip, per track: what an override compares.
struct StripValues {
    double volume = 0.0, pan = 0.0, panLeft = -1.0, panRight = 1.0;
    bool muted = false;
};
bool knownNonAutomatable(const device::DeviceInstance* instance,const std::string& parameter,bool laneReference) {
    if (!instance || !instance->loaded()) return false;
    for (std::int32_t i=0;i<instance->paramCount();++i) {
        const auto* descriptor=instance->paramAt(i);
        if (!descriptor || descriptor->missing) continue;
        const auto reference=laneReference ? automationParamRef(instance->identity().format,descriptor->id)
                                           : std::optional<std::string>{descriptor->id};
        if (reference && *reference==parameter) return !descriptor->automatable;
    }
    // Unknown and temporarily missing declarations keep their existing waiting
    // semantics. Only a live, explicit non-automatable declaration rejects it.
    return false;
}
std::map<std::pair<std::int64_t, std::string>, double> paramValues(const rows::Model& m) {
    std::map<std::pair<std::int64_t, std::string>, double> v;
    std::set<std::int64_t> clapRefs, clapDevices;
    for (const auto& reference : m.pluginRefs) if (reference.format == "clap") clapRefs.insert(reference.id);
    for (const auto& item : m.devices) {
        if (item.pluginRefId && clapRefs.contains(*item.pluginRefId)) clapDevices.insert(item.id);
        v[{item.id, std::string(kDeviceActivatorParamRef)}] = item.enabled ? 1.0 : 0.0;
    }
    for (const rows::PluginParam& p : m.pluginParams) {
        const auto ref = automationParamRef(clapDevices.contains(p.deviceId) ? "clap" : "",p.paramId);
        if (ref && *ref != kDeviceActivatorParamRef) v[{p.deviceId,*ref}] = p.normalized;
    }
    return v;
}

std::map<std::int64_t, StripValues> stripValues(const rows::Model& m) {
    std::map<std::int64_t, StripValues> v;
    for (const rows::Track& t : m.tracks) v[t.id].muted = t.muted;
    for (const rows::MixerStrip& s : m.strips) {
        v[s.trackId].volume = s.volumeDb;
        v[s.trackId].pan = s.pan;
        v[s.trackId].panLeft = s.panLeft;
        v[s.trackId].panRight = s.panRight;
    }
    return v;
}
}  // namespace

std::optional<bool> Session::refreshLocalEdit(const Store& store, const ProjectView& view) {
    using Kind = ProjectView::LocalEdit::Kind;
    const auto& delta = view.localEdit();
    const auto source = adi::appliedSource(store);
    if (!delta || !live_ || !appliedSource_.sameConnection(source) || !view.storeCurrent(store) ||
        gestureHoldsExternalTempo(gestureRuntime_) || !model_.problems.empty()) return {};
    if (delta->kind == Kind::TrackName) {
        const auto byId = [&](const rows::Track& track) { return track.id == delta->id; };
        const auto authored = std::find_if(model_.tracks.begin(), model_.tracks.end(), byId);
        const auto playback = std::find_if(playbackModel_.tracks.begin(), playbackModel_.tracks.end(), byId);
        if (authored == model_.tracks.end() || playback == playbackModel_.tracks.end()) return {};
        auto name = delta->name;
        auto playbackName = delta->name;
        authored->name.swap(name);
        playback->name.swap(playbackName);
        appliedSequence_ = source.sequence();
        error_.clear();
        return true;
    }
    if (delta->kind == Kind::Transport || !midi_ || !clipProject_ || gestureClips(gestureRuntime_) ||
        !frozenSources_.empty() || !frozenGroupChildren_.empty()) return {};
    const auto timing = std::dynamic_pointer_cast<const TimingView>(devices_.rebuildSpec().transportState);
    if (!timing) return {};
    if (!playbackModel_.controllers.empty() &&
        std::any_of(timing->midiInputRoutes.begin(), timing->midiInputRoutes.end(),
                    [](const auto& route) { return route.authoredPitchChase != nullptr; })) {
        // With controller material the MIDI compiler replaces every source.
        // An Auto route in this timing view still points at its old source's pitch chase.
        return {};
    }
    const auto byId = [&](const rows::Clip& clip) { return clip.id == delta->id && clip.kind == "midi"; };
    const auto authored = std::find_if(model_.clips.begin(), model_.clips.end(), byId);
    if (authored == model_.clips.end()) return {};
    if (delta->kind == Kind::MidiPlacement && spec_.performanceState && !spec_.exporting &&
        std::any_of(model_.tracks.begin(), model_.tracks.end(), [&](const rows::Track& track) {
            return (track.id == delta->fromTrack || track.id == delta->toTrack) && recordArmed(track) &&
                   track.monitorMode == 2 && (track.kind == "midi" || track.kind == "instrument");
        })) {
        // Auto monitoring copies the Arrangement ranges into the audio
        // timing view. A move needs those bindings rebuilt with the sources.
        return {};
    }
    try {
        auto candidate = playbackModel_;
        const auto clip = std::find_if(candidate.clips.begin(), candidate.clips.end(), byId);
        if (clip == candidate.clips.end()) return {};
        std::set<std::int64_t> affected{clip->trackId};
        std::vector<rows::Note> authoredNotes;
        if (delta->kind == Kind::MidiPlacement) {
            // A clip-local automation stream moves with the clip. Its clock
            // changes the existing full automation generation as well.
            if (authored->trackId != delta->fromTrack || clip->trackId != delta->fromTrack ||
                std::any_of(model_.automationData.begin(), model_.automationData.end(),
                            [&](const auto& data) { return data.clipId == delta->id; })) return {};
            clip->trackId = delta->toTrack;
            clip->posTicks = delta->position;
            affected.insert(delta->toTrack);
        } else {
            rows::Model material;
            rows::readClipNotes(material, store, delta->id);
            if (material.notes.empty() || !material.problems.empty()) return {};
            const auto replaceNotes = [&](std::vector<rows::Note>& notes) {
                const auto byClip = [](const rows::Note& note, std::int64_t id) { return note.clipId < id; };
                const auto first = std::lower_bound(notes.begin(), notes.end(), delta->id, byClip);
                const auto last = std::find_if(first, notes.end(), [&](const auto& note) { return note.clipId != delta->id; });
                notes.insert(notes.erase(first, last), material.notes.begin(), material.notes.end());
            };
            const auto byClipOrder = [](const rows::Note& a, const rows::Note& b) { return a.clipId < b.clipId; };
            if (!std::is_sorted(candidate.notes.begin(), candidate.notes.end(), byClipOrder) ||
                !std::is_sorted(model_.notes.begin(), model_.notes.end(), byClipOrder)) return {};
            replaceNotes(candidate.notes);
            authoredNotes = candidate.notes;
        }
        auto midi = std::make_shared<MidiClips>(candidate, transport_, spec_.sampleRate, midiState_,
            eventPathFor(model_, *timing), clipNoteExpressions(*clipProject_), midi_.get(), affected);
        if (!view.storeCurrent(store)) return {};
        if (!devices_.publishSources(candidate, playbackSources(clips_.get(), midi.get(), timing))) return {};
        // The graph now owns the affected MIDI sources and the old timing.
        // No subsequent housekeeping failure can roll back that publication.
        midi_ = std::move(midi);
        if (delta->kind == Kind::MidiPlacement) {
            authored->trackId = delta->toTrack;
            authored->posTicks = delta->position;
        } else model_.notes.swap(authoredNotes);
        playbackModel_ = std::move(candidate);
        appliedSequence_ = source.sequence();
        ++stats_.rebuilds;
        error_.clear();
    } catch (const std::exception&) { return {}; }
    try {
        presentationPending_ = !cueMonitor_.publish(cueSettings_, spec_.sampleRate, spec_.maxFrames, spec_.channels,
                                                    spec_.performanceState, graph_.currentGraph());
        attachTaps();
        refreshProblems();
    } catch (const std::exception&) { presentationPending_ = true; }
    return true;
}

bool Session::refresh(const Store& store) {
    if (!settleDeferredLinkDraft(true,&store)) return false;
    if (const auto settled = reconcileTimedSceneOwner(store,true)) return *settled;
    if(const auto handled=refreshGestureRuntime(gestureRuntime_,store))return *handled;
    error_.clear();
    if (!loaded_) {
        error_ = "no project loaded";
        return false;
    }
    const auto source = adi::appliedSource(store);
    const bool replaced = !appliedSource_.sameConnection(source);
    if (replaced) appliedSequence_ = 0;
    appliedSource_ = source;
    // Save As switched the store to its new file: a take recorded from now on is stamped with it, or
    // it would be refused as another project's when it lands (walk-A A18). A capture running at the
    // switch kept its stamp and has landed in the old file first (PD06-SAVEAS-GUARD).
    if (replaced) recordingProject_ = recordingIdentity(store);
    if (replaced && !store.readOnly()) observeKeyRoutes();
    // The Session is already registered on this connection. A committed
    // scene audit may rebuild its clock during read-only observer delivery.
    const bool sceneAuditRefresh = !replaced && externalPublishGuard_ && adi::detail::appliedDispatchActive(store);
    if(!store.readOnly() && !sceneAuditRefresh && !isGestureCommittedRefresh(gestureRuntime_)) {
        const auto registered=gesture::detail::registerSessionEndpoint(appliedSource_,endpoint_);
        if(!registered.ok()) {error_=registered.message;return false;}
    }
    const std::map<std::int64_t, StripValues> before = stripValues(model_);
    const std::map<std::pair<std::int64_t, std::string>, double> paramsBefore = paramValues(model_);
    std::map<std::int64_t, double> sendsBefore;
    for (const auto& route : model_.routing) if (route.kind == "send") sendsBefore[route.id] = route.gainDb;
    auto preimage = authoredPreimage(store);
    if (!readPlayback(store))
        return false;
    // ADR-0162: an automated strip value that changed is overridden. Compared
    // BEFORE the rebuild, so the new graph already plays the manual value.
    if (stripAutomation_) {
        const std::map<std::int64_t, StripValues> after = stripValues(model_);
        for (const auto& [key, laneId] : stripAutomation_->laneFor) {
            if (overridden_.count(laneId) || writingAutomation_.count(laneId)) continue;
            const auto b = before.find(key.first);
            const auto a = after.find(key.first);
            if (b == before.end() || a == after.end()) continue;
            const bool changed = key.second == StripParam::Volume ? b->second.volume != a->second.volume
                               : key.second == StripParam::Pan    ? b->second.pan != a->second.pan
                               : key.second == StripParam::PanLeft ? b->second.panLeft != a->second.panLeft
                               : key.second == StripParam::PanRight ? b->second.panRight != a->second.panRight
                                                                  : b->second.muted != a->second.muted;
            if (changed) overridden_.insert(laneId);
        }
        std::map<std::int64_t, double> sendsAfter;
        for (const auto& route : model_.routing) if (route.kind == "send") sendsAfter[route.id] = route.gainDb;
        for (const auto& [route, laneId] : stripAutomation_->sendLaneFor) {
            if (overridden_.contains(laneId) || writingAutomation_.contains(laneId)) continue;
            const auto beforeSend = sendsBefore.find(route), afterSend = sendsAfter.find(route);
            if (beforeSend != sendsBefore.end() && afterSend != sendsAfter.end() && beforeSend->second != afterSend->second)
                overridden_.insert(laneId);
        }
    }
    // ADR-0162 for a plug-in's parameters (ADR-0165): a changed stored value --
    // an op, a knob in ADI, a gesture in the plug-in's own window turned into
    // an op by ParamOps (ADR-0124) -- overrides that parameter's lane. A row
    // that appears or disappears is a change too.
    if (deviceAutomation_) {
        const std::map<std::pair<std::int64_t, std::string>, double> paramsAfter = paramValues(model_);
        for (const auto& [key, laneId] : deviceAutomation_->laneFor) {
            if (overridden_.count(laneId) || writingAutomation_.count(laneId)) continue;
            if (key.second == kDeviceActivatorParamRef) {
                if (!deviceActivatorAvailable(key.first)) continue;
            } else if (knownNonAutomatable(instanceFor(key.first),key.second,true)) continue;
            const auto b = paramsBefore.find(key);
            const auto a = paramsAfter.find(key);
            const bool had = b != paramsBefore.end(), has = a != paramsAfter.end();
            if (had != has || (had && b->second != a->second)) overridden_.insert(laneId);
        }
    }
    resolveNewRows(store);
    retireDepartedRows();
    syncFlags();
    const bool rebuilt = rebuildWithPreimage(std::move(preimage));
    if (rebuilt) {
        appliedSequence_ = appliedSource_.sequence();
        if (replaced)
            observeLaunchAudits(store.readOnly());
    }
    return rebuilt;
}

bool Session::sceneClockPending() const noexcept {
    return launchAudioDriver_ && preparedScene_ && preparedScene_->token > launchAudioDriver_->performedSceneToken();
}

bool Session::auditionTakeLane(const Store& store, std::int64_t track, std::int64_t lane) {
    if (audio::onAudioThread)
        return false;
    if (!loaded_ || gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "take audition needs an open session with no active gesture";
        return false;
    }
    if (lane != 0 && (frozenSources_.contains(track) || frozenGroupChildren_.contains(track) ||
        std::none_of(model_.lanes.begin(), model_.lanes.end(), [track, lane](const auto& candidate) {
            return candidate.trackId == track && candidate.id == lane && candidate.kind == "take" && !candidate.muted;
        }))) {
        error_ = "that take lane cannot be auditioned";
        return false;
    }
    const auto previous = auditionedTakeLanes_.find(track);
    const auto prior = previous != auditionedTakeLanes_.end() ? previous->second : 0;
    if (prior == lane)
        return true;
    if (lane != 0)
        auditionedTakeLanes_[track] = lane;
    else
        auditionedTakeLanes_.erase(track);
    if (refresh(store))
        return true;
    if (prior != 0)
        auditionedTakeLanes_[track] = prior;
    else
        auditionedTakeLanes_.erase(track);
    playbackModel_.auditionedTakeLanes = auditionedTakeLanes_;
    return false;
}

bool Session::stageExternalTempo(const Store& store, std::optional<double> bpm,
                                 std::vector<rows::TempoEvent>& history, std::optional<std::int64_t> authoredResume,
                                 std::int64_t primeTick, bool followDriver, const std::function<bool()>& publishGuard,
                                 LinkSourceRetry& retry, const ClipPlayback::RequestSnapshotProbeForTest* probeForTest,
                                 std::shared_ptr<LinkFirstSlice> receipt,
                                 std::shared_ptr<ClipPlayback>& ordinaryClips) {
    error_.clear();
    try {
        auto rebuild = devices_.rebuildSpec();
        const auto previous = std::dynamic_pointer_cast<const TimingView>(rebuild.transportState);
        const auto predecessor = receipt ? std::optional{receipt->request.generation} : std::nullopt;
        const auto samePreimage = [&] {
            if (!previous || !previous->authoredPreimage || graph_.currentTransportState() != previous.get() ||
                (predecessor && !graph_.isAnnouncedCurrent(*previous, *predecessor)))
                return false;
            const auto& expected = *previous->authoredPreimage;
            const auto current = authoredPreimage(store);
            return current && appliedSequence_ == expected.sequence && current->sequence == expected.sequence &&
                   current->source.sameConnection(expected.source) && appliedSource_.sameConnection(expected.source) &&
                   current->stamp == expected.stamp;
        };
        if ((receipt && previous && (previous->timedCutSample>=0 ||
                (previous->launchAudio && !canStageIdleLinkBank(*previous)))) ||
            !frozenSources_.empty() || !frozenGroupChildren_.empty() || gestureClips(gestureRuntime_) ||
            !samePreimage()) {
            error_ = "external tempo requires the current authored Arrangement generation";
            return false;
        }

        auto spec = spec_;
        spec.externalTempoBpm = bpm;
        auto playback = playbackModel_;
        if (!history.empty()) playback.tempo = history;
        else if (bpm) playback.tempo = {rows::TempoEvent{0, *bpm, 0, 0}};
        else playback.tempo = model_.tempo;

        std::shared_ptr<const ClipProject> project;
        {
            SQLite::Transaction read(const_cast<SQLite::Database&>(store.db()), SQLite::TransactionBehavior::DEFERRED);
            project = readClipProject(store, playback, storedLaunchIncarnation_ != 0);
            read.commit();
        }
        const auto* launchBank = receipt && previous->launchAudio ? storedLaunchProject_.get() : nullptr;
        const auto launchSlots = launchBank ? launchBank->view().slots : std::span<const LaunchSlot>{};
        const auto* launchClip = launchSlots.size()==1 ? launchBank->clip(launchSlots.front().clip) : nullptr;
        const auto* nativePages = launchClip ? launchClip->pageReader() : nullptr;
        const auto* launchSourceImage = project.get();
        const auto launchSourceCurrent = [&] {
            return !nativePages || (previous->launchSource && sameLaunchSource(*previous->launchSource,*launchSourceImage) &&
                launchFilesCurrent(*launchSourceImage) && currentNativeLaunchPageSource(*launchSourceImage,launchClip->clip(),*nativePages));
        };
        if (!launchSourceCurrent()) {
            error_ = "external tempo source authority changed while preparing playback";
            retry = {};
            return false;
        }
        auto clips = retry.clips;
        if (!clips) {
            clips.reset(new ClipPlayback(project, transport_, spec.sampleRate, spec.channels, spec.maxFrames,
                                         spec.progressiveDecoder, spec.synchronousClipReads,
                                         ClipPlayback::WarpPlayback::Streaming, ClipPlayback::Backing::CheckRetry));
            if (!clips->hasRetryBackingShape()) {
                ordinaryClips = std::move(clips);
                return false;
            }
        }
        if (!clips->currentRetryBacking()) {
            error_ = "external tempo source authority changed while preparing playback";
            retry = {};
            return false;
        }
        auto timing = std::make_shared<TimingView>(TempoMap::fromRows(playback.tempo), spec.sampleRate);
        timing->session = this;
        timing->spec = spec;
        timing->settings = previous->settings;
        timing->gestureAudio = gestureAudio_;
        timing->gestureGeneration = gestureAudio_->reserveGeneration();
        timing->authoredPreimage = previous->authoredPreimage;
        timing->linkFirstSlice = std::move(receipt);
        timing->linkBaseTiming = previous->gestureGeneration;
        timing->linkBaseTransport = retry.key->transportRevision;
        timing->linkActiveRawRun = retry.key->activeRawRun;
        timing->inputSlice.resize(64);
        timing->outputSlice.resize(static_cast<std::size_t>(std::max(64, spec.channels)));
        timing->outputSlice64.resize(timing->outputSlice.size());
        timing->setBraceSamples(timing->sampleForTick(transportSettings_.loopStartTicks),
                                timing->sampleForTick(transportSettings_.loopEndTicks));
        timing->signatures = playbackSignatures(model_);
        timing->prepareDeviceClockChanges();

        const auto candidateCurrent = [&] {
            const auto key = linkSourceRetryKey(store);
            return key && retry.key && key->matches(*retry.key) && clips->currentRetryBacking() && launchSourceCurrent();
        };
        if (timing->linkFirstSlice) {
            timing->deferredLinkClips = clips;
            if (previous->launchAudio) {
                timing->launchSource = previous->launchSource;
                timing->launchAudio = previous->launchAudio->cloneIdleClockBank();
                const auto& bank = *storedLaunchProject_;
                for (const auto track : timing->launchAudio->routedTracks())
                    clips->attachLaunchAudio(track, timing->launchAudio, !bank.isMidiTrack(track), clips_.get());
            }
        }
        clips->setRequestSnapshotProbeForTest(probeForTest);
        prepareInputMonitors(*timing, model_, *clips);
        timing->midiHardware = previous->midiHardware;
        timing->midiHardwareRouting = previous->midiHardwareRouting;
        auto midiState = stageMidiClipState(*midiState_);
        auto midi = std::make_shared<MidiClips>(playback, transport_, spec.sampleRate, midiState,
                                               eventPathFor(model_, *timing), clipNoteExpressions(*project),
                                               spec.performanceState && !spec.exporting);
        timing->midiHistories = previous->midiHistories;
        // Routes contain callback-owned graph slot caches. Copy only the
        // immutable owner bindings and reproject the Auto monitor ranges.
        timing->midiInputRoutes.reserve(previous->midiInputRoutes.size());
        for (const auto& old : previous->midiInputRoutes) {
            LiveMidiInput::Route route;
            route.node = old.node;
            route.voices = old.voices;
            route.monitorTrack = old.monitorTrack;
            route.processes = old.processes;
            route.filter = old.filter;
            route.playGrid = old.playGrid;
            route.playForgiveness = old.playForgiveness;
            const auto track = std::find_if(model_.tracks.begin(), model_.tracks.end(),
                [&](const auto& row) { return row.id == route.monitorTrack; });
            if (track != model_.tracks.end() && track->monitorMode == 2 &&
                (track->kind == "midi" || track->kind == "instrument")) {
                const auto blocked = midi->monitorRanges(track->id);
                route.blockedRanges.assign(blocked.begin(), blocked.end());
                if (!blocked.empty()) route.authoredPitchChase = midi->pitchChaseFor(track->id);
            }
            timing->midiInputRoutes.push_back(std::move(route));
        }
        timing->midiPreviewRoutes.reserve(previous->midiPreviewRoutes.size());
        for (const auto& old : previous->midiPreviewRoutes)
            timing->midiPreviewRoutes.push_back({old.node, old.voice, old.track});

        const auto program = compileAutomation(playback, spec.sampleRate);
        auto suspended = overridden_;
        suspended.insert(writingAutomation_.begin(), writingAutomation_.end());
        auto strips = bindStripAutomation(program, suspended);
        auto deviceAutomation = bindResolvedDeviceAutomation(program, suspended, model_);
        timing->generationControls = nativeGestureControls(*this, strips);
        timing->stripLanes = std::shared_ptr<const StripLaneBindings>(
            timing->generationControls, timing->generationControls->laneBindings());
        if (!primeExternalSources(*clips, *timing, primeTick, followDriver)) {
            if (samePreimage() && candidateCurrent() && publishGuard()) retry.clips = std::move(clips);
            else retry = {};
            return false;
        }
        if (probeForTest) clips->setRequestSnapshotProbeForTest(nullptr);
        timing->sourceReadiness = clips->readiness();
        timing->tempoRevision = previous->tempo.events == timing->tempo.events
            ? previous->tempoRevision : timing->gestureGeneration;

        rebuild.transportState = timing;
        rebuild.devicesFor = [this, timing](std::int64_t track) { return graphTrackChain(track, *timing); };
        rebuild.sourcesFor = playbackSources(clips.get(), midi.get(), timing);
        rebuild.eventSourceFor = [this, binding = deviceAutomation](const Node& node) -> std::optional<EventSourceBinding> {
            for (const auto& entry : entries_) {
                if (&devices_.nodeAt(entry.hostIndex) != &node) continue;
                const auto source = binding->byDevice.find(entry.deviceId);
                if (entry.retired || source == binding->byDevice.end()) return EventSourceBinding{};
                return EventSourceBinding{source->second.get(), binding};
            }
            return std::nullopt;
        };
        const auto rebuildPolicy = rebuild.nodePreparation;
        rebuild.nodePreparation = NodePreparePolicy::PreservePrepared;
        auto ready = devices_.prepareCandidate(model_, rebuild);
        rebuild.nodePreparation = rebuildPolicy;
        if (!ready.ok()) {
            error_ = std::move(ready.error);
            return false;
        }
        ExternalTempoDraft draft{spec, std::move(history), authoredResume, std::move(playback),
            std::move(project), clips, std::move(midi), std::move(midiState), std::move(strips),
            std::move(deviceAutomation), timing, std::move(rebuild), std::chrono::steady_clock::now()};
        auto pending = timing->linkFirstSlice ? std::make_unique<ExternalTempoDraft>(std::move(draft)) : nullptr;
        bool changed = false, sourceChanged = false, stale = false;
        const auto admit = [&] {
            changed = !samePreimage();
            if (changed) return false;
            sourceChanged = !candidateCurrent();
            if (sourceChanged) return false;
            stale = !publishGuard();
            return !stale;
        };
        const auto selection = pending ? GraphHost::Selection::DriverFirstSlice : GraphHost::Selection::OnAcquire;
        if (!graph_.publishCandidate(*ready.graph, admit, error_, selection)) {
            retry = {};
            if (changed) error_ = "authored Arrangement changed while preparing an external tempo";
            if (sourceChanged) error_ = "external tempo source authority changed while preparing playback";
            if (stale) error_ = "external tempo preparation became stale";
            return false;
        }

        retry = {};
        if (pending) deferredLinkDraft_ = std::move(pending);
        else installExternalTempoDraft(draft, &store);
        return true;
    } catch (const std::exception& failure) {
        error_ = failure.what();
    } catch (...) {
        error_ = "external tempo preparation failed";
    }
    return false;
}

void Session::installExternalTempoDraft(ExternalTempoDraft& draft, const Store* store) {
    reverseTerminal_.state.reset();
    spec_ = draft.spec;
    performedTempo_ = std::move(draft.history);
    authoredResumeAt_ = draft.authoredResume;
    playbackModel_ = std::move(draft.playback);
    clipProject_ = std::move(draft.project);
    clips_ = std::move(draft.clips);
    midi_ = std::move(draft.midi);
    midiState_ = std::move(draft.midiState);
    stripAutomation_ = std::move(draft.strips);
    deviceAutomation_ = std::move(draft.deviceAutomation);
    devices_.attachHost(graph_, std::move(draft.rebuild));
    gestureAudio_->publishedGeneration(draft.timing->gestureGeneration);
    ++stats_.rebuilds;
    collectMidiClipVersions(*midiState_);
    try {
        if (store) (void)refreshGestureRuntime(gestureRuntime_, *store);
        presentationPending_ = !cueMonitor_.publish(cueSettings_, spec_.sampleRate, spec_.maxFrames,
                                                    spec_.channels, spec_.performanceState, graph_.currentGraph());
        attachTaps();
        refreshProblems();
    } catch (...) {
        presentationPending_ = true;
    }
}

bool Session::settleDeferredLinkDraft(bool revokeWaiting, const Store* store) {
    if (!deferredLinkDraft_) return true;
    auto& draft = *deferredLinkDraft_;
    auto& receipt = *draft.timing->linkFirstSlice;
    // No driver callback is needed to expire a published private draft.
    if (revokeWaiting || std::chrono::steady_clock::now() - draft.stagedAt >
        std::chrono::microseconds(maximumLinkPreparationAge))
        (void)receipt.reject();
    switch (receipt.state()) {
    case LinkFirstSlice::State::Waiting:
    case LinkFirstSlice::State::Rendering:
        return false;
    case LinkFirstSlice::State::Rendered: {
        auto rendered = std::move(deferredLinkDraft_);
        installExternalTempoDraft(*rendered, store);
        return true;
    }
    case LinkFirstSlice::State::Rejected:
        break;
    }

    if (graph_.currentTransportState() == draft.timing.get() &&
        !graph_.withdrawDriverCandidate(*draft.timing, receipt.request.generation, error_))
        return false;
    deferredLinkDraft_.reset();
    return true;
}

bool Session::setExternalTempo(const Store& store, std::optional<double> bpm,
                               const std::function<bool()>& publishGuard, std::int64_t primeTick) {
    if (audio::onAudioThread || !settleDeferredLinkDraft(true,&store)) return false;
    if (!loaded_ || !spec_.performanceState || primeTick < 0 ||
        (bpm && (!std::isfinite(*bpm) || *bpm < 20 || *bpm > 999))) {
        error_ = "external tempo needs a loaded performance session and finite 20..999 BPM";
        return false;
    }
    if (gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "external tempo waits for the active gesture";
        return false;
    }
    if (const auto settled = reconcileTimedSceneOwner(store,false); settled && !*settled) return false;
    if (sceneClockPending()) {
        error_ = "external tempo waits for the committed Session scene boundary";
        return false;
    }
    auto previousPlayback = playbackModel_;
    auto previousProject = clipProject_;
    const auto previousBpm = spec_.externalTempoBpm;
    auto previousHistory = performedTempo_;
    const auto previousResume = authoredResumeAt_;
    auto previousBanks = std::exchange(sceneTempoBanks_, std::nullopt);
    spec_.externalTempoBpm = bpm;
    performedTempo_.clear();
    authoredResumeAt_.reset();
    primeExternalAt_ = primeTick;
    primeExternalFollowDriver_ = false;
    externalPublishGuard_ = &publishGuard;
    bool ok = false;
    try { ok = refresh(store); }
    catch (const std::exception& failure) { error_ = failure.what(); }
    catch (...) { error_ = "external tempo preparation failed"; }
    externalPublishGuard_ = nullptr;
    primeExternalAt_.reset();
    if (!ok) {
        playbackModel_ = std::move(previousPlayback);
        clipProject_ = std::move(previousProject);
        spec_.externalTempoBpm = previousBpm;
        performedTempo_ = std::move(previousHistory);
        authoredResumeAt_ = previousResume;
        sceneTempoBanks_ = std::move(previousBanks);
    }
    return ok;
}

bool Session::setExternalTempoAt(const Store& store, std::optional<double> bpm, std::int64_t tick,
                                 const std::function<bool()>& publishGuard) {
    return setExternalTempoAt(store, bpm, tick, publishGuard, nullptr, nullptr);
}

bool Session::canStageIdleLinkBank(const TimingView& timing,std::uint64_t* activeRawRun) const noexcept {
    if (activeRawRun) *activeRawRun = 0;
    const auto& audio = timing.launchAudio;
    if (!launchAudioDriver_ || !storedLaunchProject_ || !audio || timing.preparedScene || preparedScene_ ||
        timing.timedCutSample>=0 || audio->mediaAt(std::numeric_limits<std::int64_t>::max())!=storedLaunchProject_)
        return false;
    if (audio->hasIndependentIdleClockBank()) return true;
    if (!audio->hasIndependentIdleClockBank(true)) return false;
    const auto slots = storedLaunchProject_->view().slots;
    const auto& slot = slots.front();
    std::array<LaunchTrackStatus,kMaximumStoredLaunchTracks> tracks{};
    LaunchStatusHeader status;
    if (!readLaunchStatus(tracks,status) || !status.transportPlaying || status.incarnation!=audio->incarnation())
        return false;
    const auto completed = std::span(tracks).first(status.trackCount);
    const auto active = std::ranges::find(completed,slot.track,&LaunchTrackStatus::track);
    if (active==completed.end() || active->source!=LaunchTrackSource::Session || !active->run ||
        active->clip!=slot.clip || active->scene!=slot.scene || active->hasLiveRegion)
        return false;
    if (activeRawRun) *activeRawRun = active->run;
    return true;
}

std::optional<Session::LinkSourceRetry::Key> Session::linkSourceRetryKey(const Store& store) const {
    if (spec_.offline || spec_.exporting || spec_.synchronousClipReads || !live_ ||
        selectionArmedTrack_ || !monitorInputs_.empty() || sqlite3_get_autocommit(store.db().getHandle()) == 0)
        return std::nullopt;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    std::uint64_t activeRawRun = 0;
    if (!timing || (timing->launchAudio && !canStageIdleLinkBank(*timing,&activeRawRun))) return std::nullopt;
    DriverClock clock;
    if (!readDriverClock(clock) || !clock.playing || clock.loopEnd != 0) return std::nullopt;
    const auto preimage = authoredPreimage(store);
    if (!preimage || !appliedSource_.sameConnection(preimage->source)) return std::nullopt;
    return LinkSourceRetry::Key{preimage->source, preimage->sequence, runtimeEpoch_, clock.revision,
        graph_.configurationRevision(), activeRawRun, graph_.stats().published, preimage->stamp};
}

bool Session::setExternalTempoAt(const Store& store, std::optional<double> bpm, std::int64_t tick,
                                 const std::function<bool()>& publishGuard, LinkSourceRetry* retry,
                                 const ClipPlayback::RequestSnapshotProbeForTest* probeForTest,
                                 std::shared_ptr<LinkFirstSlice> receipt,bool* submitted) {
    if (submitted) *submitted = false;
    if (audio::onAudioThread || !settleDeferredLinkDraft(true,&store)) return false;
    if (const auto settled = reconcileTimedSceneOwner(store,false); settled && !*settled) return false;
    if (sceneClockPending()) {
        error_ = "external tempo waits for the committed Session scene boundary";
        return false;
    }
    auto previousBanks = std::exchange(sceneTempoBanks_, std::nullopt);
    if (applyPerformedTempoAt(store, bpm, tick, publishGuard, retry, probeForTest, std::move(receipt), submitted))
        return true;
    sceneTempoBanks_ = std::move(previousBanks);
    return false;
}

bool Session::applyPerformedTempoAt(const Store& store, std::optional<double> bpm, std::int64_t tick,
                                    const std::function<bool()>& publishGuard, LinkSourceRetry* retry,
                                    const ClipPlayback::RequestSnapshotProbeForTest* probeForTest,
                                    std::shared_ptr<LinkFirstSlice> receipt, bool* submitted) {
    if (!loaded_ || !spec_.performanceState || tick < 0 ||
        (bpm && (!std::isfinite(*bpm) || *bpm < 20 || *bpm > 999))) {
        error_ = "performed tempo needs a loaded performance session, nonnegative tick and finite 20..999 BPM";
        return false;
    }
    if (gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "external tempo waits for the active gesture";
        return false;
    }
    const auto* audible = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
    const auto* protectedSlot = receipt && bpm && audible && audible->session==this && audible->launchAudio &&
        audible->timedCutSample<0 && audible->launchAudio->tempoBankCount()==0 && *bpm!=audible->tempoClock.bpmAt(0)
        ? residentLinearRePitchTrigger(*audible->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max()))
        : nullptr;
    if (protectedSlot) {
        DriverClock before, after;
        std::array<LaunchTrackStatus,kMaximumStoredLaunchTracks> tracks{};
        LaunchStatusHeader status;
        const bool current = readDriverClock(before) && readLaunchStatus(tracks,status) && readDriverClock(after) &&
            before.revision==after.revision && before.sample==after.sample && before.playing==after.playing &&
            status.transportPlaying==after.playing && status.endSample==after.sample &&
            status.incarnation==audible->launchAudio->incarnation() &&
            graph_.isAnnouncedCurrent(*audible,receipt->request.generation);
        // Launch status is published before the physical callback completes.
        // A mismatched snapshot cannot establish that the protected slot is idle.
        if (!current || std::ranges::any_of(std::span(tracks).first(status.trackCount),
            [&](const LaunchTrackStatus& track) {
                return track.source==LaunchTrackSource::Session && track.track==protectedSlot->track &&
                    track.clip==protectedSlot->clip && track.scene==protectedSlot->scene && track.run!=0;
            })) {
            if (retry) *retry = {};
            error_ = "captured tempo waits for the exact active resident Re-Pitch phase";
            return false;
        }
    }
    const auto split = std::lower_bound(playbackModel_.tempo.begin(), playbackModel_.tempo.end(), tick,
        [](const auto& event, auto at) { return event.posTicks < at; });
    std::vector<rows::TempoEvent> candidate(playbackModel_.tempo.begin(), split);
    if (!candidate.empty() && candidate.back().curve != 0) {
        auto& tail = candidate.back();
        if (split != playbackModel_.tempo.end()) tail.rampSpan = tempoSpan(tail, *split);
        else {
            // The previous clock held its final BPM. A private performed point
            // must not give the last saved row a new outgoing ramp.
            tail.curve = 0;
            tail.rampSpan.reset();
        }
    }
    if (candidate.empty() && tick > 0) {
        // Before the first stored point the shared clock holds its BPM.
        const auto firstBpm = TempoMap::fromRows(playbackModel_.tempo).bpmAt(0);
        candidate.push_back({0, firstBpm, 0, 0});
    }
    if (bpm) candidate.push_back({tick, *bpm, 0, 0});
    else appendAuthoredTempo(candidate, model_.tempo, tick);
    if (candidate.size() > 4096) {
        error_ = "performed tempo history exceeds 4096 boundaries";
        return false;
    }
    std::shared_ptr<ClipPlayback> ordinaryClips;
    const auto key = retry ? linkSourceRetryKey(store) : std::nullopt;
    if (retry && key && publishGuard) {
        const auto* selected = dynamic_cast<const TimingView*>(graph_.currentTransportState());
        const auto mark = authoredPreimage(store);
        const bool stable = selected && selected->authoredPreimage && mark &&
            mark->source.sameConnection(selected->authoredPreimage->source) &&
            mark->sequence == selected->authoredPreimage->sequence && mark->stamp == selected->authoredPreimage->stamp &&
            !gestureClips(gestureRuntime_) && !selected->settings.loopEnabled;
        const bool retained = retry->clips && retry->key && key->matches(*retry->key) &&
            retry->clips->currentRetryBacking();
        const bool fresh = !retry->clips && receipt && selected && selected->timedCutSample < 0 &&
            (!selected->launchAudio || canStageIdleLinkBank(*selected)) &&
            graph_.isAnnouncedCurrent(*selected, receipt->request.generation) &&
            !selected->settings.hasLoop && !selected->settings.punchIn && !selected->settings.punchOut &&
            !recording_->pending() && !recordingForDevices_.load(std::memory_order_acquire) &&
            frozenSources_.empty() && frozenGroupChildren_.empty();
        if (stable && (retained || fresh)) {
            if (fresh) retry->key = key;
            const bool deferred = static_cast<bool>(receipt);
            const bool ready = stageExternalTempo(store, bpm, candidate, bpm ? std::nullopt : std::optional{tick},
                                                  tick, true, publishGuard, *retry, probeForTest,
                                                  std::move(receipt), ordinaryClips);
            if (!ordinaryClips) {
                if (submitted) *submitted = deferred && ready;
                return ready;
            }
        }
        *retry = {};
    }
    auto previousPlayback = playbackModel_;
    auto previousProject = clipProject_;
    const auto previousBpm = spec_.externalTempoBpm;
    auto previousHistory = std::move(performedTempo_);
    const auto previousResume = authoredResumeAt_;
    spec_.externalTempoBpm = bpm;
    performedTempo_ = std::move(candidate);
    authoredResumeAt_ = bpm ? std::nullopt : std::optional<std::int64_t>{tick};
    primeExternalAt_ = tick;
    primeExternalFollowDriver_ = true;
    externalPublishGuard_ = &publishGuard;
    if (retry && (!key || !retry->key || !key->matches(*retry->key))) *retry = {};
    std::optional<ActiveLinkSourceRetry> active;
    if (retry && key) active.emplace(store, *retry, *key, probeForTest, ordinaryClips);
    activeLinkSourceRetry_ = active ? &*active : nullptr;
    bool ok = false;
    try { ok = refresh(store); }
    catch (const std::exception& failure) { error_ = failure.what(); }
    catch (...) { error_ = "external tempo preparation failed"; }
    activeLinkSourceRetry_ = nullptr;
    externalPublishGuard_ = nullptr;
    primeExternalAt_.reset();
    if (!ok) {
        playbackModel_ = std::move(previousPlayback);
        clipProject_ = std::move(previousProject);
        spec_.externalTempoBpm = previousBpm;
        performedTempo_ = std::move(previousHistory);
        authoredResumeAt_ = previousResume;
    }
    return ok;
}

bool Session::prepareSceneLaunch(const Store& store, std::int64_t scene, std::int64_t tick, float velocity) {
    if (audio::onAudioThread || !settleDeferredLinkDraft(true, &store)) return false;
    if (const auto settled = reconcileTimedSceneOwner(store,false); settled && !*settled) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    const auto* clock = timing && timing->launchAudio ? timing->launchAudio->sceneClock(scene) : nullptr;
    if (!loaded_ || !launchAudioDriver_ || !clock || !appliedSource_.sameConnection(adi::appliedSource(store)) ||
        tick < 0 || !std::isfinite(velocity) || velocity < 0.0f || velocity > 1.0f ||
        gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "a committed launch needs a loaded scene clock, project, boundary and normalized velocity";
        return false;
    }
    if (sceneClockPending()) {
        error_ = "wait for the committed Session scene boundary";
        return false;
    }
    const auto grid = timing->settings.launchQuantization.value_or(timing->launchAudio->globalQuantization());
    const auto sample = timing->sampleForTick(tick);
    const auto arrangementLoops = [&](const DriverClock& position) {
        return position.loopEnd > position.loopBegin ||
            (timing->settings.hasLoop && timing->settings.loopEnabled && position.sample < timing->loopEnd);
    };
    DriverClock origin;
    if (launch_quantize::nextGridTick(tick, grid, timing->signatures) != tick ||
        sample == std::numeric_limits<std::int64_t>::max() || !readDriverClock(origin) ||
        origin.sample > sample || arrangementLoops(origin)) {
        error_ = "the Session scene boundary must be reachable on the current Global grid without an Arrangement loop";
        return false;
    }
    const auto bpm = clock->bpm;
    auto signature = clock->signature;
    auto nextBanks = sceneTempoBanks_;
    std::optional<TimedWorkerPair> requiredWorkerPair;
    std::optional<TimedNativeContinuation> requiredNativeContinuation;
    const auto hasAudio = [&](const rows::Clip& clip) {
        return clip.kind == "audio" && !clip.muted && timing->launchAudio->hasTrack(clip.trackId);
    };
    const auto followsSceneTempo = [&](const LaunchAudioProject& project) {
        return project.stored() && std::ranges::all_of(model_.slotClips, [&](const rows::Clip& clip) {
            if (!hasAudio(clip)) return true;
            const auto* source=project.clip(clip.id);
            return source && source->followsTempo();
        });
    };
    bool keepStreamingBank = false;
    bool missingWorkerLegato = false;
    std::vector<std::int64_t> workerLegatoTargets;
    constexpr auto legatoReadinessError = "a tempo scene needs the Legato R3 target's complete bounded playback window";
    const LaunchAudioProject* mixedBefore = nullptr;
    std::vector<std::int64_t> continuingWarp;
    std::vector<std::int64_t> retainedWarp;
    std::vector<std::int64_t> retainedPinned;
    std::vector<std::int64_t> retainedNative;
    std::vector<std::int64_t> nativeTracks;
    bool changedNative = false;
    bool missingNative = false;
    std::optional<std::int64_t> missingWarp;
    std::optional<std::int64_t> changedWarp;
    std::optional<std::int64_t> missingPin;
    std::optional<std::int64_t> changedPin;
    if (bpm && tick > 0) {
        const auto renderedLatency = graph_.renderedLatency();
        const bool allowNativeWithStop = renderedLatency == 0;
        const auto* audible = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
        const auto* outgoing = timing;
        // A retry in the same owner call can supersede its restoration graph
        // before it renders. Keep the actual previous source bank in that case.
        if (timing->timedCutRollbackGeneration != 0 && audible && audible != timing && audible->launchAudio &&
            audible->launchSource && timing->launchSource && !signature &&
            canPrepareTimedRawScene(*timing,model_,audible->timedCutLatency) &&
            audible->sampleRate == timing->sampleRate && audible->spec.channels == timing->spec.channels &&
            audible->spec.maxFrames == timing->spec.maxFrames &&
            audible->launchAudio->incarnation() == timing->launchAudio->incarnation() &&
            audible->tempo.events == timing->tempo.events && audible->mapsTimedCut(tick,sample) &&
            sameStoredLaunchSources(*audible->launchSource,*timing->launchSource) &&
            (timedRawScene(*audible->launchAudio->mediaAt(sample - 1),scene,audible->timedCutLatency,model_) ||
             timedNativeLegatoTarget(*audible->launchAudio->mediaAt(sample - 1),scene,allowNativeWithStop,
                timedNativeContinuationTrack(model_,audible->sampleRate,audible->timedCutLatency,renderedLatency)).clip))
            outgoing = audible;
        const auto& before = outgoing->launchAudio->mediaAt(sample - 1);
        if ((*bpm != before->bpm() || *bpm != timing->tempo.bpmAt(tick)) &&
            std::ranges::any_of(model_.slotClips, hasAudio)) {
            keepStreamingBank = followsSceneTempo(*before);
            if (keepStreamingBank) {
                // The performed clock carries the same prefix and the new
                // tempo after the scene. Resident Warp keeps its source
                // phase and run identity on that clock.
                nextBanks.reset();
            } else {
                const auto view = before->view();
                const auto beforeLatency = timedSceneLatency(*timing,model_,before.get());
                const auto timedEligible = !signature && canPrepareTimedRawScene(*timing,model_,beforeLatency) &&
                    timing->mapsTimedCut(tick,sample);
                const auto native = timedEligible && (beforeLatency.origin == TimedSceneLatency::Origin::None ||
                    beforeLatency.origin == TimedSceneLatency::Origin::Mixer)
                    ? timedNativeLegatoTarget(*before,scene,allowNativeWithStop,
                        timedNativeContinuationTrack(model_,timing->sampleRate,beforeLatency,renderedLatency)) : TimedNativeTarget{};
                const auto nativeTarget = native.clip;
                if (native.continuesRaw) requiredNativeContinuation = TimedNativeContinuation{nativeTarget,beforeLatency};
                const auto timedRaw = timedEligible &&
                    (nativeTarget || timedRawScene(*before,scene,beforeLatency,model_,&requiredWorkerPair));
                const auto workerTarget = requiredWorkerPair ? requiredWorkerPair->worker :
                    timedRaw ? timedOverlayWorkerTarget(*before,scene,beforeLatency,model_) : 0;
                const auto continuesWarp = [&](std::int64_t id) {
                    const auto* source = before->clip(id);
                    if (!source || !source->followsTempo()) return false;
                    continuingWarp.push_back(id);
                    return true;
                };
                const auto needsRestart = [&](const rows::Clip& clip) {
                    if (!hasAudio(clip)) return false;
                    const auto cell = std::ranges::find_if(view.slots, [&](const LaunchSlot& slot) {
                        return slot.track == clip.trackId && slot.scene == scene;
                    });
                    if (cell == view.slots.end()) return false;
                    if (!cell->clip) {
                        if (cell->hasStop) return false;
                        const auto old = std::ranges::find(view.slots,clip.id,&LaunchSlot::clip);
                        if (old != view.slots.end() && old->physicalFrames > 0 && before->clip(clip.id) &&
                            (!pinnedLegatoLoop(*old) || hasCompletePhysicalWindow(*before,*old))) {
                            retainedPinned.push_back(clip.id);
                            return false;
                        }
                        if (old != view.slots.end() && unpinnedNativeOneShot(*before,*old)) {
                            retainedNative.push_back(clip.id);
                            nativeTracks.push_back(clip.trackId);
                            return false;
                        }
                        if (!continuesWarp(clip.id)) return true;
                        retainedWarp.push_back(clip.id);
                        return false;
                    }
                    if (!cell->legato || cell->clip == nativeTarget || cell->clip == workerTarget) return false;
                    if (continuesWarp(cell->clip)) return false;
                    if (pinnedLegatoTarget(*cell,scene)) return !timedRaw && !hasCompletePhysicalWindow(*before,*cell);
                    const auto* target = before->clip(cell->clip);
                    if (!target || target->latencySamples() == 0) return true;
                    if (!target->allWorkerPhasesPrimed() && !retainsPreparedSceneWorkerLoop(*before,*cell,model_)) {
                        missingWorkerLegato = true;
                        return true;
                    }
                    if (std::ranges::find(workerLegatoTargets,cell->clip) == workerLegatoTargets.end())
                        workerLegatoTargets.push_back(cell->clip);
                    return false;
                };
                const auto since = sceneTempoBanks_ ? sceneTempoBanks_->tick : 0;
                const auto crossesPriorTempo = std::ranges::any_of(timing->tempo.events, [&](const TempoEvent& event) {
                    return event.posTicks > since && event.posTicks < tick && event.bpm != before->bpm();
                });
                // A pinned raw Start requires timed admission even if the
                // candidate shape changes while preparing its new bank.
                const auto exactNativeHistory = crossesPriorTempo && nativeTarget && audible == timing &&
                    !sceneTempoBanks_ && performedTempo_.empty() && !timing->spec.externalTempoBpm &&
                    beforeLatency.origin == TimedSceneLatency::Origin::None &&
                    !timing->tempoClock.rampTickAtFrame(static_cast<double>(sample)) &&
                    std::ranges::any_of(view.slots,[&](const LaunchSlot& slot) {
                        return pinnedLegatoTarget(slot,scene);
                    }) && std::ranges::all_of(view.slots,[&](const LaunchSlot& slot) {
                        const auto* pcm = before->clip(slot.clip);
                        if (!pcm || !pcm->followsTempo()) return true;
                        const auto* player = pcm->warpPlayer();
                        return player && player->linearRePitchExtent(slot.endTick).has_value();
                    });
                if (!before->stored() || (since && origin.sample < timing->sampleForTick(since)) ||
                    (crossesPriorTempo && !exactNativeHistory) || std::ranges::any_of(model_.slotClips, needsRestart)) {
                    error_ = missingWorkerLegato ? legatoReadinessError :
                        "a tempo scene needs fixed-tempo source audio and a Stop or non-legato clip on each audio track";
                    return false;
                }
                std::ranges::sort(continuingWarp);
                const auto uniqueEnd = std::unique(continuingWarp.begin(),continuingWarp.end());
                continuingWarp.erase(uniqueEnd,continuingWarp.end());
                // Retain clock history for ordinary resident clips. A paged,
                // continuing Warp, worker, or physical Legato run instead
                // needs the exact outgoing source and phase across the cut.
                const bool retainHistory = (!timedRaw || (nextBanks && !nextBanks->periods.empty())) &&
                    !before->hasPagedAudio() && continuingWarp.empty() &&
                    workerLegatoTargets.empty() && retainedPinned.empty() &&
                    std::ranges::none_of(view.slots, [&](const LaunchSlot& slot) { return pinnedLegatoTarget(slot,scene); });
                if (!nativeTracks.empty()) {
                    if (launchAudioDriver_->sourceEditReserved()) {
                        error_ = "a tempo scene cannot retain a clip while a live source replacement is reserved";
                        return false;
                    }
                    LaunchStatusHeader status;
                    if (!launchAudioDriver_->regionEditsSettled(status,nativeTracks)) {
                        std::vector<LaunchTrackStatus> tracks(kMaximumStoredLaunchTracks);
                        if (!readLaunchStatus(tracks,status) || status.incarnation != before->incarnation() ||
                            !launchAudioDriver_->regionEditsSettled(status,nativeTracks) ||
                            std::ranges::any_of(std::span(tracks).first(status.trackCount),[&](const auto& track) {
                                return track.hasLiveRegion && before->clip(track.clip) &&
                                    std::ranges::find(nativeTracks,track.track) != nativeTracks.end();
                            })) {
                            error_ = "a tempo scene needs unedited playback bounds on retained Session clips";
                            return false;
                        }
                    }
                }
                if (retainHistory) {
                    auto periods = nextBanks && !nextBanks->periods.empty() && nextBanks->periods.front().posTicks == 0
                        ? nextBanks->periods : std::vector<TempoEvent>{{since,before->bpm(),0}};
                    periods.push_back({tick,*bpm,0});
                    nextBanks = SceneTempoBanks{{},tick,*bpm,{},std::move(periods)};
                } else {
                    mixedBefore = before.get();
                    nextBanks = SceneTempoBanks{before,tick,*bpm,continuingWarp,{}};
                }
            }
        }
    } else if (bpm) {
        nextBanks.reset();
    }
    // The candidate already carries this exact scene action. Publication is
    // the only admission point: a full audit queue cannot orphan the clock.
    const auto maxFrames = timing->spec.maxFrames;
    const std::function<bool()> guard = [&] {
        // A ratio or memory bound in the retimed clock may refuse a source.
        // Leave the old graph playing rather than publish an incomplete bank.
        if (keepStreamingBank && (!storedLaunchProject_ || !followsSceneTempo(*storedLaunchProject_))) return false;
        if (std::ranges::any_of(workerLegatoTargets,[&](const auto id) {
                const auto* target = storedLaunchProject_ ? storedLaunchProject_->clip(id) : nullptr;
                const auto* previous = mixedBefore ? mixedBefore->clip(id) : nullptr;
                if (!target || !previous) return true;
                if (previous->allWorkerPhasesPrimed() && target->allWorkerPhasesPrimed()) return false;
                // The ordinary Scene has no per-callback lease. Certify the
                // same saved loop with distinct, fully retained fixed banks.
                const bool warpedArrangement=std::ranges::any_of(model_.audioClips,[&](const auto& clip) {
                    return clip.warpEnabled && std::ranges::find(model_.clips,clip.clipId,&rows::Clip::id)!=model_.clips.end();
                });
                if (workerLegatoTargets.size()!=1 || signature || warpedArrangement || sources_ || !model_.devices.empty() ||
                    !timing->spec.delayCompensation || !graph_.keepHistory() || graph_.fadeFrames()!=0 ||
                    graph_.adoptedTransportState()!=timing || !timing->mapsTimedCut(tick,sample) ||
                    !timing->launchSource || !storedLaunchSource_ ||
                    !sameLaunchSource(*timing->launchSource,*storedLaunchSource_) || !launchFilesCurrent(*storedLaunchSource_) ||
                    !keepsRetainedSceneWorkerDelays(*timing->launchAudio,*mixedBefore,*storedLaunchProject_))
                    return true;
                const auto oldSlots=mixedBefore->view().slots;
                const auto newSlots=storedLaunchProject_->view().slots;
                const auto oldSlot=std::ranges::find(oldSlots,id,&LaunchSlot::clip);
                const auto newSlot=std::ranges::find(newSlots,id,&LaunchSlot::clip);
                return oldSlot==oldSlots.end() || newSlot==newSlots.end() ||
                    previous->pageReader()==target->pageReader() ||
                    !samePreparedWarpWindow(previous,*oldSlot,target,*newSlot) ||
                    !retainsPreparedSceneWorkerLoop(*mixedBefore,*oldSlot,model_) ||
                    !retainsPreparedSceneWorkerLoop(*storedLaunchProject_,*newSlot,model_);
            })) {
            missingWorkerLegato = true;
            return false;
        }
        for (const auto id : continuingWarp) {
            const auto* target = storedLaunchProject_ ? storedLaunchProject_->clip(id) : nullptr;
            if (!target || !target->allWarpPhasesPrimed()) {
                missingWarp = id;
                return false;
            }
        }
        if (mixedBefore && !retainedNative.empty()) {
            changedNative = !timing->launchSource || !storedLaunchSource_ ||
                !sameLaunchSource(*timing->launchSource,*storedLaunchSource_) || !launchFilesCurrent(*storedLaunchSource_);
            if (changedNative || !storedLaunchProject_) return false;
            const auto from = mixedBefore->view();
            const auto to = storedLaunchProject_->view();
            for (const auto id : retainedNative) {
                const auto oldSlot = std::ranges::find(from.slots,id,&LaunchSlot::clip);
                if (oldSlot == from.slots.end() || !sameNativeOneShotWindow(*mixedBefore,*oldSlot,*storedLaunchProject_,
                        sceneCell(to,oldSlot->track,oldSlot->scene))) {
                    missingNative = true;
                    return false;
                }
            }
        }
        if (mixedBefore && (!retainedWarp.empty() || !retainedPinned.empty())) {
            const auto before = mixedBefore->view().slots;
            const auto after = storedLaunchProject_ ? storedLaunchProject_->view().slots : std::span<const LaunchSlot>{};
            // No Stop may retain any slot on this track after a queued or
            // Follow action. Its live gain belongs to the old source baseline.
            const bool sameBank = timing->launchSource && storedLaunchSource_ &&
                sameStoredLaunchSources(*timing->launchSource,*storedLaunchSource_);
            if (!retainedPinned.empty() && !sameBank) {
                changedPin = retainedPinned.front();
                return false;
            }
            for (const auto id : retainedPinned) {
                const auto oldSlot = std::ranges::find(before,id,&LaunchSlot::clip);
                const auto newSlot = std::ranges::find(after,id,&LaunchSlot::clip);
                const auto* oldSource = mixedBefore->clip(id);
                const auto* newSource = storedLaunchProject_ ? storedLaunchProject_->clip(id) : nullptr;
                if (oldSlot == before.end() || newSlot == after.end() || !oldSource || !newSource ||
                    !samePhysicalWindow(*oldSlot,*newSlot) || oldSource->pageReader() != newSource->pageReader() ||
                    (pinnedLegatoLoop(*oldSlot) && !hasCompletePhysicalWindow(*storedLaunchProject_,*newSlot))) {
                    missingPin = id;
                    return false;
                }
            }
            for (const auto id : retainedWarp) {
                const auto oldSlot = std::ranges::find(before,id,&LaunchSlot::clip);
                const auto newSlot = std::ranges::find(after,id,&LaunchSlot::clip);
                if (oldSlot == before.end() || newSlot == after.end() ||
                    oldSlot->track != newSlot->track || oldSlot->startTick != newSlot->startTick ||
                    oldSlot->endTick != newSlot->endTick || oldSlot->loopStartTick != newSlot->loopStartTick ||
                    oldSlot->loopEndTick != newSlot->loopEndTick) {
                    missingWarp = id;
                    return false;
                }
                if (!sameBank && (!timing->launchSource || !storedLaunchSource_ ||
                    !sameStoredWarpSource(*timing->launchSource,*storedLaunchSource_,id))) {
                    changedWarp = id;
                    return false;
                }
            }
        }
        DriverClock latest;
        return readDriverClock(latest) && latest.revision == origin.revision && latest.sample <= sample &&
            !arrangementLoops(latest) && (!latest.playing || sample - latest.sample >= maxFrames);
    };
    const auto previousScene = preparedScene_;
    const auto previousBanks = sceneTempoBanks_;
    auto previousSignatures = performedSignatures_;
    auto previousClock = SceneClockRollback{performedTempo_, previousSignatures, previousBanks,
        spec_.externalTempoBpm, authoredResumeAt_};
    auto staged = std::make_shared<const PreparedScene>(PreparedScene{{scene, tick, velocity,
        ++preparedSceneToken_, bpm.value_or(0), signature ? static_cast<std::int32_t>(signature->numerator) : 0,
        signature ? static_cast<std::int32_t>(signature->denominator) : 0}, requiredWorkerPair, requiredNativeContinuation});
    if (signature) {
        auto meters = timing->signatures;
        std::erase_if(meters, [&](const rows::TimeSignature& event) { return event.posTicks >= tick; });
        signature->posTicks = tick;
        meters.push_back(*signature);
        performedSignatures_ = std::move(meters);
    }
    preparedScene_ = std::move(staged);
    sceneTempoBanks_ = std::move(nextBanks);
    bool admitted = false;
    if (bpm)
        admitted = applyPerformedTempoAt(store, bpm, tick, guard);
    else {
        primeExternalAt_ = tick;
        primeExternalFollowDriver_ = true;
        externalPublishGuard_ = &guard;
        try { admitted = refresh(store); }
        catch (const std::exception& failure) { error_ = failure.what(); }
        catch (...) { error_ = "Session scene meter preparation failed"; }
        externalPublishGuard_ = nullptr;
        primeExternalAt_.reset();
    }
    if (!admitted) {
        performedSignatures_ = std::move(previousSignatures);
        preparedScene_ = previousScene;
        sceneTempoBanks_ = previousBanks;
        if (missingWorkerLegato) error_ = legatoReadinessError;
        else if (changedNative) error_ = "a Session scene clock needs its current launch source image";
        else if (missingNative) error_ = "a retained Session clip needs the same native frame window across tempo banks";
        else if (missingWarp) error_ = "Session clips#" + std::to_string(*missingWarp) +
                                       ": a continuing tempo scene needs the same Warp region and warm source pages";
        else if (changedWarp) error_ = "Session clips#" + std::to_string(*changedWarp) +
                                       ": No Stop needs unchanged Warp source audio and clip gain at the scene tempo";
        else if (missingPin) error_ = "Session clips#" + std::to_string(*missingPin) +
                                      ": No Stop needs the same physical region and ready unwarped source";
        else if (changedPin) error_ = "Session clips#" + std::to_string(*changedPin) +
                                      ": No Stop needs unchanged unwarped source audio and clip gain at the scene tempo";
        else if (keepStreamingBank && storedLaunchProject_ && !followsSceneTempo(*storedLaunchProject_) && !launchProblems_.empty())
            error_ = launchProblems_.front();
    } else sceneClockRollback_ = std::move(previousClock);
    return admitted;
}

std::optional<bool> Session::reconcileTimedSceneOwner(const Store& store, bool supersede) {
    if (externalPublishGuard_ || !preparedScene_ || !appliedSource_.sameConnection(adi::appliedSource(store))) return {};
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || timing->timedCutSample < 0 || timing->preparedScene != preparedScene_) return {};
    if (graph_.committingTimedCut(*timing)) {
        error_ = "wait for the timed Scene's driver receipt";
        return false;
    }
    if (!sceneClockPending()) return {};
    if (graph_.rejectedTimedCutGeneration(*timing)) return cancelPreparedScene(store,preparedScene_->scene);
    if (!supersede) return {};
    if (graph_.cancelTimedCut(*timing)) return cancelPreparedScene(store,preparedScene_->scene);
    if (graph_.committingTimedCut(*timing)) {
        error_ = "wait for the timed Scene's driver receipt";
        return false;
    }
    return {};
}

bool Session::cancelPreparedScene(const Store& store, std::int64_t scene) {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || !sceneClockRollback_ || !preparedScene_ || preparedScene_->scene != scene) return false;
    const auto staged = preparedScene_;
    const auto sample = timing->sampleForTick(staged->tick);
    const auto maxFrames = timing->spec.maxFrames;
    const bool timed = timing->timedCutSample >= 0;
    if (timed && !sceneClockPending()) return false;
    DriverClock origin;
    if (!timed && !readDriverClock(origin)) return false;
    const std::function<bool()> guard = [&] {
        if (timed) return graph_.rejectedTimedCutGeneration(*timing) != 0;
        DriverClock latest;
        return launchAudioDriver_->performedSceneToken() < staged->token && readDriverClock(latest) &&
            latest.revision == origin.revision && latest.sample <= sample &&
            (!latest.playing || sample - latest.sample >= maxFrames);
    };
    auto previousPlaybackTempo = timed ? playbackModel_.tempo : std::vector<rows::TempoEvent>{};
    const auto previousProject = timed ? clipProject_ : nullptr;
    if (timed && !graph_.cancelTimedCut(*timing)) return false;
    if (!guard()) return false;
    auto& prior = *sceneClockRollback_;
    performedTempo_.swap(prior.tempo);
    performedSignatures_.swap(prior.signatures);
    std::swap(sceneTempoBanks_, prior.banks);
    std::swap(spec_.externalTempoBpm, prior.externalBpm);
    std::swap(authoredResumeAt_, prior.authoredResume);
    preparedScene_.reset();
    primeExternalAt_ = staged->tick;
    primeExternalFollowDriver_ = true;
    externalPublishGuard_ = &guard;
    bool canceled = false;
    std::exception_ptr failure;
    try { canceled = refresh(store); }
    catch (...) { failure = std::current_exception(); }
    externalPublishGuard_ = nullptr;
    primeExternalAt_.reset();
    if (timed) canceled = graph_.currentTransportState() != timing;
    if (!canceled) {
        performedTempo_.swap(prior.tempo);
        performedSignatures_.swap(prior.signatures);
        std::swap(sceneTempoBanks_, prior.banks);
        std::swap(spec_.externalTempoBpm, prior.externalBpm);
        std::swap(authoredResumeAt_, prior.authoredResume);
        preparedScene_ = staged;
        if (timed) {
            playbackModel_.tempo = std::move(previousPlaybackTempo);
            clipProject_ = previousProject;
        }
    } else sceneClockRollback_.reset();
    if (failure && !canceled) {
        try { std::rethrow_exception(failure); }
        catch (const std::exception& reason) { error_ = reason.what(); }
        catch (...) { error_ = "Session scene cancellation failed"; }
    }
    return canceled;
}

void Session::setSourcesFor(SourceFn fn) {
    sources_ = std::move(fn);
    ++sourceProviderRevision_;
}

bool Session::setAudioMonitorInputs(std::span<const RecordingTarget> targets) {
    if (!loaded_) {
        error_ = "audio monitoring needs a loaded project";
        return false;
    }
    decltype(monitorInputs_) selected;
    for (const auto& source : targets) {
        const auto track = std::find_if(model_.tracks.begin(), model_.tracks.end(),
            [&](const rows::Track& t) { return t.id == source.trackId && t.kind == "audio"; });
        const auto& channels = source.channels;
        if (track == model_.tracks.end() || channels.empty() || channels.size() > 2 ||
            channels.front() >= 64 || channels.back() >= 64 ||
            (channels.size() == 2 && channels.front() == channels.back())) {
            error_ = "audio monitoring needs an audio track and one input channel or a distinct pair";
            return false;
        }
        if (!selected.emplace(source.trackId, std::array{static_cast<std::int32_t>(channels.front()),
                                                       static_cast<std::int32_t>(channels.back())}).second) {
            error_ = "duplicate audio monitor input for the same track";
            return false;
        }
    }
    if (selected == monitorInputs_) {
        error_.clear();
        return true;
    }
    monitorInputs_.swap(selected);
    if (rebuild()) return true;
    const auto failure = error_;
    monitorInputs_.swap(selected);
    (void)rebuild();
    error_ = failure;
    return false;
}

std::int32_t Session::feedbackTrip(std::int64_t routingId) {
    FeedbackLoop* loop = strips_.loopFor(routingId);
    SendNode* send = strips_.sendFor(routingId);
    Graph* g = graph_.currentGraph();
    if (loop == nullptr || send == nullptr || g == nullptr) return -1;
    const NodeId sendAt = g->find(*send);
    if (sendAt == kInvalidNode || g->find(loop->reader()) == kInvalidNode) return -1;
    std::int64_t trackId = 0;
    for (const rows::Routing& r : model_.routing)
        if (r.id == routingId) trackId = r.srcId;
    // The send's arrival is when its tap's output is ready; the chain's first
    // node takes the junction's output as it is, so its arrival is the
    // junction's. Every return's chain has its strip, so it has a first node.
    const std::vector<Node*> chain = trackChain(trackId);
    const NodeId first = chain.empty() ? kInvalidNode : g->find(*chain.front());
    if (first == kInvalidNode) return -1;
    return loop->delay() + g->arrivalOf(sendAt) - g->arrivalOf(first);
}

// ---------------------------------------------------------------------------
// The scope's taps (ADR-0175)
// ---------------------------------------------------------------------------

std::shared_ptr<const ScopeTap> Session::openScope(std::int64_t trackId, double seconds, ScopePoint point) {
    if (strips_.stripFor(trackId) == nullptr || !std::isfinite(seconds) || seconds <= 0 ||
        point == ScopePoint::DeviceInput || point == ScopePoint::DeviceOutput) return {};
    const ScopeSource source{trackId, point, 0};
    // Preserve the legacy idempotent open contract: repeat calls keep the first
    // demand, even if a caller omits its earlier custom history argument.
    scopeRuntime_->legacy.try_emplace(source, seconds);
    attachTaps();
    const auto it = scopeRuntime_->bySource.find(source);
    return it != scopeRuntime_->bySource.end() ? it->second : nullptr;
}

void Session::closeScope(std::int64_t trackId, ScopePoint point) {
    if (scopeRuntime_->legacy.erase({trackId, point, 0}) != 0) attachTaps();
}

ScopeLease Session::requestScope(const ScopeRequest& request) {
    if (request.source.track <= 0 || !std::isfinite(request.seconds) || request.seconds <= 0 ||
        !std::isfinite(request.seconds * spec_.sampleRate) ||
        request.seconds * spec_.sampleRate > static_cast<double>(std::int64_t{1} << 24)) return {};
    const bool device = request.source.point == ScopePoint::DeviceInput ||
                        request.source.point == ScopePoint::DeviceOutput;
    if (device != (request.source.device > 0)) return {};
    auto state = std::make_shared<ScopeLease::State>();
    const auto id = ++scopeRuntime_->next;
    state->release = [this, id] {
        scopeRuntime_->requests.erase(id);
        attachTaps();
    };
    scopeRuntime_->requests.emplace(id, ScopeRuntime::Request{request.source, request.seconds, state});
    try { attachTaps(); }
    catch (...) { scopeRuntime_->requests.erase(id); throw; }
    return ScopeLease(std::move(state));
}

std::size_t Session::collectScopeTaps() {
    if (scopeRuntime_->dirty) attachTaps();
    return scopeRuntime_->collect();
}
Session::ScopeStats Session::scopeStats() const {
    return {scopeRuntime_->requests.size() + scopeRuntime_->legacy.size(),
            scopeRuntime_->groups.size(), scopeRuntime_->publisher.retainedCount(),
            scopeRuntime_->deferred ? std::size_t{1} : std::size_t{0}, scopeRuntime_->awaitingAudio()};
}
void Session::beginScopeRead() noexcept { scopeRuntime_->adopt(); }

void Session::attachTaps() {
    scopeRuntime_->dirty = true;
    struct Demand {
        std::shared_ptr<Node::ScopePorts> ports;
        std::shared_ptr<const void> identity;
        double seconds = 0;
        std::int32_t latency = 0;
    };
    std::map<ScopeRuntime::PortKey, Demand> desired;
    std::map<ScopeSource, ScopeRuntime::PortKey> resolved;
    Graph* graph = graph_.currentGraph();
    const auto add = [&](const ScopeSource& source, double seconds) {
        auto* strip = strips_.stripFor(source.track);
        if (!strip || !graph) return;
        Node* node = strip;
        bool output = source.point == ScopePoint::PostFader;
        std::shared_ptr<const void> identity;
        if (source.point == ScopePoint::DeviceInput || source.point == ScopePoint::DeviceOutput) {
            const auto* entry = entryFor(source.device);
            if (!entry || entry->retired || entry->parked || entry->placeholder ||
                entry->trackId != source.track || !entry->runtimeIdentity) return;
            node = &devices_.nodeAt(entry->hostIndex);
            identity = entry->runtimeIdentity;
            output = source.point == ScopePoint::DeviceOutput;
        } else if (source.point == ScopePoint::ChainInput) {
            const auto chain = chainFor(source.track);
            std::size_t first = 0;
            for (std::size_t i = 0; i < chain.size(); ++i)
                if (chain[i]->eventFlow() == EventFlow::Consume) first = i + 1;
            if (first < chain.size()) node = chain[first];
            const auto gain = inputGains_.find(source.track);
            if (gain != inputGains_.end()) node = gain->second.get();
            if (frozenSources_.contains(source.track)) {
                const auto cached = trackChain(source.track);
                if (!cached.empty()) node = cached.front();
            }
        }
        const auto nodeId = graph->find(*node);
        if (nodeId == kInvalidNode) return;
        const auto ports = node->scopePorts();
        // Port identity distinguishes a replaced Node under the same authored ID;
        // aliases such as ChainInput/first DeviceInput must share one writer. The
        // format epoch distinguishes newly prepared rates, precision and runtime.
        ScopeRuntime::PortKey key{ports.get(), output, runtimeEpoch_};
        auto& demand = desired[key];
        demand.ports = ports;
        demand.identity = std::move(identity);
        demand.seconds = (std::max)(demand.seconds, seconds);
        const auto arrival = static_cast<std::int64_t>(graph->arrivalOf(nodeId));
        const auto own = graph->outputLatencyOf(nodeId).value_or(arrival) - arrival;
        const auto latency = (spec_.delayCompensation ? arrival : 0) + (output ? own : 0);
        demand.latency = static_cast<std::int32_t>(std::clamp(latency,
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()),
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())));
        resolved[source] = key;
    };
    for (const auto& [source, seconds] : scopeRuntime_->legacy) add(source, seconds);
    for (const auto& [id, request] : scopeRuntime_->requests) { (void)id; add(request.source, request.seconds); }

    std::map<ScopeRuntime::PortKey, ScopeRuntime::Binding> groups;
    std::map<ScopeSource, std::shared_ptr<ScopeTap>> bySource;
    auto plan = std::make_unique<ScopeRuntime::Bindings>();
    plan->items.reserve(desired.size());
    bool changed = desired.size() != scopeRuntime_->groups.size();
    for (const auto& [key, demand] : desired) {
        std::shared_ptr<ScopeTap> tap;
        const auto previous = scopeRuntime_->groups.find(key);
        const auto frames = std::ceil(spec_.sampleRate * demand.seconds);
        if (previous != scopeRuntime_->groups.end() &&
            previous->second.tap->sampleRate() == spec_.sampleRate &&
            static_cast<double>(previous->second.tap->capacity()) >= frames)
            tap = previous->second.tap;
        else { tap = std::make_shared<ScopeTap>(spec_.sampleRate, demand.seconds); changed = true; }
        tap->setLatency(demand.latency); // compatibility diagnostic; writes use Graph's cached values
        ScopeRuntime::Binding binding{key, demand.ports, demand.identity, tap};
        groups.emplace(key, binding);
        plan->items.push_back(std::move(binding));
    }
    for (const auto& [source, key] : resolved) bySource.emplace(source, groups.at(key).tap);
    // Acquire every potentially throwing lease lock before accepting a plan.
    // A requestScope rollback must not leave its failed request in a published
    // or deferred plan because a later lease-state lock failed.
    std::vector<std::unique_lock<std::mutex>> leaseLocks;
    leaseLocks.reserve(scopeRuntime_->requests.size());
    for (const auto& [id, request] : scopeRuntime_->requests) {
        (void)id;
        leaseLocks.emplace_back(request.state->mutex);
    }
    if (changed) scopeRuntime_->publishOrDefer(plan);
    scopeRuntime_->groups.swap(groups);
    scopeRuntime_->bySource.swap(bySource);
    for (const auto& [id, request] : scopeRuntime_->requests) {
        (void)id;
        const auto it = scopeRuntime_->bySource.find(request.source);
        request.state->current = it != scopeRuntime_->bySource.end() ? it->second : nullptr;
    }
    scopeRuntime_->dirty = false;
}

void Session::bindDeviceSources() {
    deviceSourceProblems_.clear();
    placeholderAutomationProblems_.clear();
    std::set<std::int64_t> attached;
    for (Entry& e : entries_) {
        device::DeviceNode& node = devices_.nodeAt(e.hostIndex);
        DeviceAutomation* source = nullptr;
        if (!e.retired && deviceAutomation_) {
            const auto it = deviceAutomation_->byDevice.find(e.deviceId);
            if (it != deviceAutomation_->byDevice.end()) source = it->second.get();
        }
        // The binding itself is the keepAlive: the realiser keeps it with the
        // graph, so a retired graph never calls a freed source.
        node.setEventSource(source, source != nullptr ? std::shared_ptr<void>(deviceAutomation_)
                                                      : std::shared_ptr<void>{});
        if (source != nullptr) {
            attached.insert(e.deviceId);
            if (e.placeholder)
                placeholderAutomationProblems_.push_back("devices#" + std::to_string(e.deviceId) +
                                                ": a placeholder; its automation waits for the plug-in");
        }
    }
    if (deviceAutomation_)
        for (const auto& [id, source] : deviceAutomation_->byDevice)
            if (!attached.count(id))
                deviceSourceProblems_.push_back("devices#" + std::to_string(id) +
                                                ": has automation but is in no chain; not played");
}

bool Session::reenableAutomation() {
    if (overridden_.empty()) return true;
    overridden_.clear();
    return rebuild();
}

void Session::setAutomationWriteState(bool armed, bool recording) noexcept {
    automationArmed_ = armed;
    automationRecording_ = recording;
}

bool Session::beginAutomationWrite(std::int64_t laneId) {
    if (!loaded_ || !automationArmed_ || !automationRecording_) return false;
    if (writingAutomation_.contains(laneId)) return true;
    bool known = false;
    if (stripAutomation_)
        for (const auto& [key, id] : stripAutomation_->laneFor) known = known || id == laneId;
    if (stripAutomation_)
        for (const auto& [key, id] : stripAutomation_->sendLaneFor) known = known || id == laneId;
    if (deviceAutomation_)
        for (const auto& [key, id] : deviceAutomation_->laneFor) known = known || id == laneId;
    if (!known) return false;
    overridden_.erase(laneId);
    writingAutomation_.insert(laneId);
    return rebuild();
}

bool Session::finishAutomationWrite(std::int64_t laneId, bool follow) {
    if (writingAutomation_.erase(laneId) == 0) return false;
    if (!follow) overridden_.insert(laneId);
    return rebuild();
}

bool Session::reenableAutomation(std::int64_t laneId) {
    if (overridden_.erase(laneId) == 0) return false;
    return rebuild();
}

bool Session::deviceActivatorAvailable(std::int64_t deviceId) const noexcept {
    return resolvedAutomationDevice(deviceId, model_, true) != nullptr;
}

std::optional<bool> Session::deviceActivatorPlaying(std::int64_t deviceId) const noexcept {
    if (!deviceAutomation_) return std::nullopt;
    const auto source = deviceAutomation_->byDevice.find(deviceId);
    return source == deviceAutomation_->byDevice.end() ? std::nullopt : source->second->playingEnabled();
}

bool Session::overrideDeviceActivator(std::int64_t deviceId) {
    if (!deviceAutomation_ || !deviceActivatorAvailable(deviceId)) return true;
    const auto lane = deviceAutomation_->laneFor.find({deviceId, std::string(kDeviceActivatorParamRef)});
    if (lane == deviceAutomation_->laneFor.end() || overridden_.contains(lane->second) ||
        writingAutomation_.contains(lane->second)) return true;
    overridden_.insert(lane->second);
    return rebuild();
}

bool Session::overrideDeviceAutomation(std::int64_t deviceId, const std::string& paramId) {
    if (!deviceAutomation_) return true;
    const auto* instance = instanceFor(deviceId);
    if (knownNonAutomatable(instance,paramId,false)) return true;
    const auto ref = automationParamRef(instance ? instance->identity().format : "",paramId);
    if (!ref || *ref == kDeviceActivatorParamRef) return true;
    const auto lane = deviceAutomation_->laneFor.find({deviceId,*ref});
    if (lane == deviceAutomation_->laneFor.end() || overridden_.contains(lane->second) ||
        writingAutomation_.contains(lane->second)) return true;
    overridden_.insert(lane->second);
    return rebuild();
}

bool Session::reverseTerminalCanBorrowGraph() const noexcept {
    return graph_.fadeFrames() == 0 && model_.devices.empty() && model_.routing.empty() &&
        std::ranges::none_of(model_.strips, [](const auto& strip) { return strip.delaySamples != 0; });
}

void Session::publishReadyReverseTerminal() {
    if (!live_ || !clips_ || !midi_ || !clipProject_ || pendingLoad_ || deferredLinkDraft_ ||
        activeLinkSourceRetry_ || spec_.externalTempoBpm || !performedTempo_.empty() ||
        transportSettings_.loopEnabled || gestureClips(gestureRuntime_) || gestureHoldsExternalTempo(gestureRuntime_) ||
        !frozenSources_.empty() || !frozenGroupChildren_.empty() || recording_->pending() ||
        recordingForDevices_.load(std::memory_order_acquire) || !deviceFormatReady(spec_.sampleRate,spec_.maxFrames) ||
        !reverseTerminalCanBorrowGraph() ||
        !ClipPlayback::reverseTerminalReady(reverseTerminal_)) return;
    try {
        auto rebuild = devices_.rebuildSpec();
        const auto previous = std::dynamic_pointer_cast<const TimingView>(rebuild.transportState);
        auto* const incumbent = graph_.currentGraph();
        const auto publication = graph_.stats().published;
        if (!previous || !incumbent || graph_.currentTransportState() != previous.get() ||
            graph_.adoptedTransportState() != previous.get() ||
            previous->reverseTerminalSourcePublication != publication || previous->externalSourcesSupplied ||
            !rebuild.monitors.empty() || incumbent->latencySamples() != 0 ||
            previous->inputMonitors || !previous->midiInputRoutes.empty() || !previous->midiHardware.empty() ||
            !previous->midiHistories.empty() || !previous->midiPreviewRoutes.empty() ||
            previous->preparedScene || previous->linkFirstSlice || previous->timedCutSample >= 0 ||
            previous->timedCutRollbackGeneration || previous->pausedRawRate || previous->pausedRawRefreshGeneration ||
            previous->mixerFormatSourceGeneration || previous->mixerFormatPendingGeneration ||
            previous->settings.loopEnabled ||
            previous->spec.sampleRate != spec_.sampleRate || previous->spec.maxFrames != spec_.maxFrames ||
            previous->spec.channels != spec_.channels || previous->spec.precision != spec_.precision ||
            reverseTerminal_.formatEpoch != runtimeEpoch_ || reverseTerminal_.precision != spec_.precision ||
            previous->sourceProviderRevision != sourceProviderRevision_ ||
            appliedSource_.sequence() != appliedSequence_) return;
        // Keep the same driver and catalog, including queued Stop or Back
        // on an ordinary untimed scene without occupied slots.
        if (const auto& launch = previous->launchAudio) {
            const auto& bank = launch->mediaAt(0);
            if (!launchAudioDriver_ || launchAudioDriver_->sourceEditReserved() || !bank->stored() || launch->tempoBankCount() != 0 ||
                !bank->view().slots.empty()) return;
        }
        const auto project = clipProject_;
        const auto ordinary = clips_;
        const auto midi = midi_;
        const auto epoch = runtimeEpoch_, config = graph_.configurationRevision();
        const auto authored = appliedSequence_;
        const auto sourceProvider = sourceProviderRevision_;
        auto ticket = reverseTerminal_;
        // A failed candidate leaves the ordinary graph installed. Offer
        // each ready result once, without realizing it again on every tick.
        reverseTerminal_.state.reset();
        ticket.intent = ClipPlayback::ReverseTerminalPrepare::Intent::CandidateOnly;
        auto candidate = std::shared_ptr<ClipPlayback>(new ClipPlayback(project,transport_,spec_.sampleRate,spec_.channels,
            spec_.maxFrames,spec_.progressiveDecoder,false,ClipPlayback::WarpPlayback::Streaming,
            ClipPlayback::Backing::Ordinary,&ticket));
        if (!candidate->currentReverseTerminalBacking() ||
            !candidate->retainTerminalLaunchAttachments(*ordinary)) return;

        auto timing = std::make_shared<TimingView>(previous->tempo,previous->sampleRate);
        timing->session = this;
        timing->generationControls = previous->generationControls;
        timing->gestureAudio = previous->gestureAudio;
        timing->gestureGeneration = previous->gestureGeneration;
        timing->settings = previous->settings;
        timing->spec = previous->spec;
        timing->authoredPreimage = previous->authoredPreimage;
        timing->signatures = previous->signatures;
        timing->deviceClockChanges = previous->deviceClockChanges;
        timing->lastTickSeconds = previous->lastTickSeconds;
        timing->loopBegin = previous->loopBegin;
        timing->loopEnd = previous->loopEnd;
        timing->punchOutSample = previous->punchOutSample;
        timing->stripLanes = previous->stripLanes;
        timing->inputSlice.resize(64);
        timing->outputSlice.resize(static_cast<std::size_t>(std::max(64,spec_.channels)));
        timing->outputSlice64.resize(timing->outputSlice.size());
        timing->sourceReadiness = candidate->readiness();
        timing->tempoRevision = previous->tempoRevision;
        timing->sourceProviderRevision = sourceProvider;
        timing->midiHardwareRouting = previous->midiHardwareRouting;
        timing->launchAudio = previous->launchAudio;
        timing->launchSource = previous->launchSource;
        timing->protectExternalSessionAudio = previous->protectExternalSessionAudio;
        timing->protectCompatiblePinnedPages = previous->protectCompatiblePinnedPages;
        timing->preparedPinnedRestart = previous->preparedPinnedRestart;
        timing->authoredPerformanceTempo = previous->authoredPerformanceTempo;
        if (timing->authoredPerformanceTempo)
            timing->delayedSourceReadiness = candidate->readiness(ClipPlayback::ReadinessScope::Delayed);
        rebuild.transportState = timing;
        rebuild.devicesFor = [this,timing](std::int64_t track) { return graphTrackChain(track,*timing); };
        auto installedSources = playbackSources(candidate.get(),midi.get(),timing);
        rebuild.sourcesFor = playbackSources(candidate.get(),midi.get(),timing,true);
        const auto policy = rebuild.nodePreparation;
        rebuild.nodePreparation = NodePreparePolicy::PreservePrepared;
        const auto ready = devices_.prepareCandidate(model_,rebuild);
        if (!ready.ok() || ready.graph->graph()->graph().latencySamples() != 0) return;
        rebuild.sourcesFor = std::move(installedSources);
        std::string error;
        const auto current = [&] {
            return live_ && clipProject_ == project && clips_ == ordinary && midi_ == midi &&
                runtimeEpoch_ == epoch && graph_.configurationRevision() == config &&
                graph_.stats().published == publication && reverseTerminalCanBorrowGraph() &&
                graph_.currentGraph() == incumbent && graph_.adoptedTransportState() == previous.get() &&
                devices_.rebuildSpec().transportState == previous && appliedSequence_ == authored &&
                appliedSource_.sequence() == authored && sourceProviderRevision_ == sourceProvider &&
                candidate->currentReverseTerminalBacking();
        };
        if (!graph_.publishCandidate(*ready.graph,current,error)) return;
        rebuild.nodePreparation = policy;
        clips_ = std::move(candidate);
        devices_.attachHost(graph_,std::move(rebuild));
        ++stats_.rebuilds;
        attachTaps();
        refreshProblems();
    } catch (const std::exception&) {
        // Any refused optional candidate leaves the installed ordinary
        // source and its owner bindings in charge.
    }
}

bool Session::tick(std::int64_t nowMs) {
    const bool ownerCurrent = settleDeferredLinkDraft(false);
    if(ownerCurrent && presentationPending_ && cueMonitor_.publish(cueSettings_,spec_.sampleRate,spec_.maxFrames,spec_.channels,spec_.performanceState,graph_.currentGraph())) {
        presentationPending_=false;error_.clear();
    }
    collectScopeTaps();
    if (launchAudioDriver_) launchAudioDriver_->collectSourceEdit();
    if(gestureAudio_)gestureAudio_->collect();
    if(auto* playback=clips())playback->collectPitchComparisons();
    mainLoudness_.collect();
    cueMonitor_.collect();
    const auto clients=runtimeClients_;
    for(const auto& client:clients)client->pump(nowMs);
    std::erase_if(runtimeClients_,[](const auto& client){return client->releasable();});
    pumpGestureCoordinator(*this,nowMs);
    if (auto* playback = clips(); playback && playback->pollDecodeProblems())
        refreshProblems();
    if (ownerCurrent) publishReadyReverseTerminal();
    return ownerCurrent && devices_.tick(nowMs);
}

// ---------------------------------------------------------------------------
// BlockProcessor
// ---------------------------------------------------------------------------

void Session::prepare(double sampleRate, std::int32_t maxFrames) {
    prepareFormat(sampleRate, maxFrames, false);
}

void Session::publishDeviceFormat(double sampleRate, std::int32_t maxFrames) noexcept {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<std::int32_t>::is_always_lock_free);
    const auto rate = std::bit_cast<std::uint64_t>(sampleRate);
    // The owner is the sole writer. Preserve the stamp on same-format swaps
    // so a concurrent callback still sees the existing grant as ready.
    if (deviceFormatRate_.load(std::memory_order_relaxed) == rate &&
        deviceFormatFrames_.load(std::memory_order_relaxed) == maxFrames) return;
    deviceFormatSequence_.fetch_add(1);
    deviceFormatRate_.store(rate);
    deviceFormatFrames_.store(maxFrames);
    deviceFormatSequence_.fetch_add(1);
}

static std::int64_t reprojectCursor(std::int64_t sample, double oldRate, double newRate) noexcept {
    if (oldRate == newRate) return sample;
    constexpr auto last = std::numeric_limits<std::int64_t>::max();
    constexpr auto maximumWholeRate = std::numeric_limits<std::uint32_t>::max();
    if (oldRate >= 1 && oldRate <= maximumWholeRate && oldRate == std::floor(oldRate) &&
        newRate >= 1 && newRate <= maximumWholeRate && newRate == std::floor(newRate)) {
        // Transport positions are nonnegative. Split the product to preserve
        // exact hardware-rate rounding even with 53-bit long double.
        const auto position = static_cast<std::uint64_t>(sample);
        const auto from = static_cast<std::uint64_t>(oldRate);
        const auto to = static_cast<std::uint64_t>(newRate);
        const auto whole = position / from;
        const auto tail = ((position % from) * to + from / 2) / from;
        if (whole > (static_cast<std::uint64_t>(last) - tail) / to) return last;
        return static_cast<std::int64_t>(whole * to + tail);
    }
    const auto projected = static_cast<long double>(sample) * newRate / oldRate;
    return projected >= static_cast<long double>(last) ? last : std::llround(projected);
}

void Session::publishPreparedDeviceFormat(std::optional<FormatCursor> formatCursor) noexcept {
    const auto [sampleRate,maxFrames] = graph_.publishedFormat();
    auto cursorRate = installedCursorRate_;
    if (formatCursor)
        cursorRate = transport_.lastLocateRevision() == formatCursor->locateRevision
            ? formatCursor->sampleRate : sampleRate;
    if (stoppedRateChange_ && sampleRate == spec_.sampleRate && maxFrames == spec_.maxFrames) {
        const auto change = std::exchange(stoppedRateChange_, std::nullopt);
        rejectedStoppedRate_.reset();
        // This graph completed publication, but the hardware grant is still
        // closed. The device is between callbacks until prepare() returns.
        const bool stopped = !transport_.playing() && transport_.countInRemaining() == 0;
        if (stopped) {
            // Re-read after a non-locate transport edit. A newer locate
            // already expressed the cursor in the accepted grant's frames.
            if (transport_.lastLocateRevision() == change->locateRevision) {
                const auto held = transport_.revision() == change->revision
                    ? change->origin : transport_.position();
                const auto projected = reprojectCursor(held, change->originRate, sampleRate);
                if (projected != transport_.position())
                    transport_.rebaseStoppedPosition(projected);
            }
            const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
            if (timing) timing->applyLoop();
            if (auto* playback = clips(); timing && playback) {
                try {
                    primeAtTimelineSample(*playback, *timing, transport_.position());
                } catch (const std::exception&) {
                    // Published graph remains valid. The driver-side source
                    // gate can warm asynchronously as for a normal timeout.
                }
            }
        }
        publishDriverClock();
    } else if (cursorRate > 0.0 && sampleRate > 0.0 && cursorRate != sampleRate) {
        // SC-382: carry song time across a successful rate change. The
        // hardware grant stays closed while the cursor is still in old frames.
        const auto position = reprojectCursor(transport_.position(), cursorRate, sampleRate);
        if (position != transport_.position())
            transport_.locate(position);
        if (const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState()))
            timing->applyLoop();
        publishDriverClock();
    }
    installedCursorRate_ = sampleRate;
    live_ = true;
    // The outgoing graph remains selected while a timed offer is pending.
    if (maxFrames > 0) publishDeviceFormat(sampleRate,maxFrames);
}

bool Session::deviceFormatReady(double sampleRate, std::int32_t maxFrames) const noexcept {
    const auto sequence = deviceFormatSequence_.load();
    if (sequence % 2 != 0 || maxFrames <= 0) return false;
    const auto rate = deviceFormatRate_.load();
    const auto frames = deviceFormatFrames_.load();
    return sequence == deviceFormatSequence_.load() &&
           rate == std::bit_cast<std::uint64_t>(sampleRate) && frames == maxFrames;
}

void Session::prepareWithGraphWorkers(double sampleRate, std::int32_t maxFrames,
                                     std::uint32_t workers, std::int32_t minimumFrames) {
    if (!settleDeferredLinkDraft(true)) return;
    constexpr std::uint32_t minimumNodes = 2;
    const auto revision = graph_.configurationRevision();
    const bool configured = graph_.setParallelRendering(workers, minimumFrames, minimumNodes);
    const auto fallback = configured && workers != 0 ? std::optional{minimumFrames} : std::nullopt;
    prepareFormat(sampleRate, maxFrames, graph_.configurationRevision() != revision, fallback);
}

std::optional<Session::PausedRawRate> Session::pausedRawRateFor(double rate,std::int32_t maxFrames) const noexcept {
    const bool doublesRate = installedCursorRate_ == 48000 && rate == 96000;
    const bool supportedPair = projectPausedRawRateFrame(0,installedCursorRate_,rate).has_value();
    const auto* adopted = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
    if (!adopted || adopted != graph_.currentTransportState() || !adopted->launchAudio || !adopted->launchSource ||
        !loaded_ || !spec_.performanceState || spec_.offline || spec_.exporting || spec_.launchAudio ||
        spec_.externalTempoBpm || !performedTempo_.empty() || gestureHoldsExternalTempo(gestureRuntime_) ||
        sceneClockPending() || primeExternalAt_ || transport_.playing() || transport_.looping() ||
        transport_.countInRemaining() || transport_.position() <= 0 ||
        (doublesRate && !projectPausedRawRateFrame(transport_.position(),installedCursorRate_,rate)) ||
        recording_->armedOnDriver() || recordingForDevices_.load(std::memory_order_acquire) ||
        graph_.renderedLatency() != 0 || graph_.fadeFrames() != 0 ||
        rejectedStoppedRate_ || !supportedPair || adopted->sampleRate != installedCursorRate_ ||
        adopted->spec.maxFrames != maxFrames || adopted->spec.channels != 2 ||
        adopted->launchAudio->tempoBankCount() != 0 || adopted->launchAudio->routedTracks().size() != 1)
        return {};
    std::array<LaunchTrackStatus,1> status{};
    LaunchStatusHeader header;
    if (!readLaunchStatus(status,header) || header.trackCount != 1 || header.transportPlaying ||
        header.endSample != transport_.position() || header.incarnation != adopted->launchAudio->incarnation())
        return {};
    const auto& active = status.front();
    if (!active.run || !active.clip || active.hasLiveRegion || active.remainingSamples <= 0) return {};
    const auto& bank = *adopted->launchAudio->mediaAt(header.endSample);
    const auto slots = bank.view().slots;
    const auto old = std::ranges::find(slots,active.clip,&LaunchSlot::clip);
    const auto* audio = bank.clip(active.clip);
    const auto source = std::ranges::find(playbackModel_.audioClips,active.clip,&rows::AudioClip::clipId);
    if (source == playbackModel_.audioClips.end() || source->reverse || source->warpEnabled ||
        source->transposeSemis != 0 || source->formantShift != 0 ||
        old == slots.end() || !bank.stored() || !audio || !audio->pageReader() || audio->latencySamples() ||
        old->track != active.track || old->scene != active.scene || !old->nativePcmClock || old->mode != LaunchMode::Trigger || old->fade || old->legato ||
        old->physicalStartFrame < 0 || old->physicalFrames <= active.remainingSamples ||
        old->physicalLoopEndFrame || old->loopEndTick ||
        (bank.followPlayer() && bank.followPlayer()->hasClipOrSceneActions(active.clip)))
        return {};
    return PausedRawRate{header.endSample,active.track,active.clip,
        old->physicalFrames-active.remainingSamples,active.run,header.incarnation,adopted->gestureGeneration,
        transport_.revision(),transport_.lastLocateRevision()};
}

void Session::preparePausedRawRate(TimingView& next,PausedRawRate ticket) const {
    const auto* prior = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
    if (prior && prior->launchAudio && next.launchAudio && next.launchSource &&
        prior->launchSource && sameLaunchSource(*prior->launchSource,*next.launchSource) &&
        prior->tempo.events == next.tempo.events && !next.settings.loopEnabled &&
        !next.settings.punchIn && !next.settings.punchOut && !next.preparedScene && next.launchAudio->tempoBankCount() == 0) {
        if (prior->gestureGeneration == ticket.previousGeneration) {
            const auto projected = projectPausedRawRateFrame(ticket.sample,prior->sampleRate,next.sampleRate);
            if (projected) {
                const auto* old = prior->launchAudio->mediaAt(ticket.sample)->clip(ticket.clip);
                const auto* audio = next.launchAudio->mediaAt(*projected)->clip(ticket.clip);
                if (old && audio && old->pageReader() && audio->pageReader())
                    ticket.sameBacking = old->pageReader()->samePausedRateBacking(ticket.clip,*audio->pageReader());
            }
        } else if (prior->sampleRate == next.sampleRate) {
            next.pausedRawRefreshGeneration = prior->gestureGeneration;
        }
    }
    next.pausedRawRate = ticket;
}

bool Session::prepareFormat(double sampleRate, std::int32_t maxFrames, bool workerPolicyChanged,
                            std::optional<std::int32_t> serialFallback) {
    if (!settleDeferredLinkDraft(true)) return false;
    ++stats_.prepares;
    const bool changed = (sampleRate != spec_.sampleRate) || (maxFrames != spec_.maxFrames);
    // A same-format live restart keeps the existing graph and its state.
    if (!changed && !workerPolicyChanged && !rejectedStoppedRate_ && live_ &&
        deviceFormatReady(sampleRate,maxFrames)) return true;
    const auto oldRate = spec_.sampleRate;
    const auto oldFrames = spec_.maxFrames;
    // A paused launcher can hold a performed run and an ingress command.
    // Both the current catalog and the adopted graph must be Arrangement-only.
    const auto* currentTiming = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    const auto* adoptedTiming = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
    const bool arrangementOnly = !spec_.launchAudio && !sceneClockPending() &&
        currentTiming && !currentTiming->launchAudio && (!adoptedTiming || !adoptedTiming->launchAudio);
    const auto pausedRawRate = pausedRawRateFor(sampleRate,maxFrames);
    const bool projectStoppedCursor = loaded_ && spec_.performanceState && !spec_.offline && !spec_.exporting &&
        !spec_.externalTempoBpm && performedTempo_.empty() && !primeExternalAt_ &&
        !gestureHoldsExternalTempo(gestureRuntime_) && (arrangementOnly || pausedRawRate) &&
        !transport_.playing() && transport_.countInRemaining() == 0 && installedCursorRate_ > 0.0 &&
        (installedCursorRate_ != sampleRate || rejectedStoppedRate_) &&
        std::isfinite(sampleRate) && sampleRate > 0.0 && maxFrames > 0;
    std::optional<device::DeviceHost::RebuildSpec> previousRebuild;
    std::shared_ptr<ClipPlayback> previousClips;
    std::shared_ptr<MidiClips> previousMidi;
    const auto locateRevision = transport_.lastLocateRevision();
    auto originRate = installedCursorRate_;
    // A later explicit locate uses the most recently accepted hardware frame
    // domain, even if that grant did not have a renderable graph.
    if (const auto rejected = rejectedStoppedRate_)
        originRate = rejected->locateRevision == locateRevision ? rejected->cursorRate : rejected->requestedRate;
    const FormatCursor formatCursor{originRate,locateRevision,pausedRawRate};
    const auto previousProject = pausedRawRate ? clipProject_ : nullptr;
    if (projectStoppedCursor) {
        previousRebuild = devices_.rebuildSpec();
        previousClips = clips_;
        previousMidi = midi_;
        stoppedRateChange_ = StoppedRateChange{originRate, transport_.position(), transport_.revision(), locateRevision};
    }
    const auto finish = [&](bool ok) {
        if (!ok && stoppedRateChange_) {
            const auto currentLocate = transport_.lastLocateRevision();
            const auto cursorRate = currentLocate == stoppedRateChange_->locateRevision
                ? stoppedRateChange_->originRate : sampleRate;
            rejectedStoppedRate_ = RejectedRateChange{sampleRate, cursorRate, currentLocate};
            // Keep an ordinary off-cycle rebuild on the installed format.
            spec_.sampleRate = oldRate;
            spec_.maxFrames = oldFrames;
            clips_ = std::move(previousClips);
            midi_ = std::move(previousMidi);
            if (previousProject) clipProject_ = previousProject;
            devices_.attachHost(graph_, std::move(*previousRebuild));
        }
        if (ok) rejectedStoppedRate_.reset();
        stoppedRateChange_.reset();
        return ok;
    };
    try {
        publishDeviceFormat(0.0,0);
        if (changed) {
            recording_->stop();
            midiInputCapture_->deviceStopped();
            resetMidiInput();
            clearMidiPreviewDevice();
            if (transport_.countInRemaining() > 0)
                transport_.play(false);
            countInTail_ = false;
            clickCaptureEdgeCount_ = 0;
            clickEnvelope_ = 0;
            clickWasPlaying_ = false;
        }

        if (changed) {
            ++runtimeEpoch_;
            ++stats_.formatChanges;
            spec_.sampleRate = sampleRate;
            spec_.maxFrames = maxFrames;
        }
        if (!loaded_) return finish(true);
        if (pausedRawRate && !launchFilesCurrent(*clipProject_))
            clipProject_ = refreshLaunchFileRevisions(*clipProject_);
        if (rebuildWithPreimage({},formatCursor) && deviceFormatReady(sampleRate,maxFrames)) return finish(true);
        if (serialFallback) {
            // The second graph uses the original cursor transaction and the
            // same actual grant. No position was committed by the first failure.
            graph_.setParallelRendering(0, *serialFallback, 2);
            return finish(rebuildWithPreimage({},formatCursor) && deviceFormatReady(sampleRate,maxFrames));
        }
        return finish(false);
    } catch (...) {
        finish(false);
        throw;
    }
}

bool Session::setParallelRendering(std::uint32_t workers,std::int32_t minimumFrames,std::uint32_t minimumNodes,RenderWorkers::Initializer initialize,void* context) {
    if(!graph_.setParallelRendering(workers,minimumFrames,minimumNodes,initialize,context))return false;
    if(!loaded_)return true;
    return rebuild();
}

bool Session::setPrecision(Precision p) {
    if (p == spec_.precision) return true;
    // A format change of its own: every buffer, sum and ring changes width,
    // so it is a new graph, never a change to the playing one (ADR-0207 d2).
    ++stats_.formatChanges;
    ++runtimeEpoch_;
    spec_.precision = p;
    graph_.setPrecision(p);
    if (!loaded_) return true;
    return rebuild();
}

bool Session::setDelayCompensation(bool on) {
    if(on==spec_.delayCompensation)return true;
    spec_.delayCompensation=on;graph_.setDelayCompensation(on);
    if(!loaded_)return true;
    return rebuild();
}

TransportInfo Session::TimingView::at(const Transport& transport) const noexcept {
    TransportInfo info;
    info.stripLanes = stripLanes.get();
    info.playing = transport.playing();
    info.transportRevision = transport.revision();
    info.timelineSample = transport.sampleAt(0);
    const auto ticks = scheduledTickAt(info.timelineSample);
    info.bpm = tempoClock.bpmAt(ticks);
    constexpr auto ppq = textproj::kPPQ; // SPEC 4.2; exact as Pd float
    constexpr auto whole = textproj::kWhole;
    info.ticksInQuarter = ticks % ppq;

    // Default 4/4 from zero. A change truncating a bar still counts that bar.
    // Driver traversal avoids MSVC Debug's locking vector iterators.
    std::int64_t start = 0, barsBefore = 0;
    std::int64_t barTicks = whole;
    for (std::size_t i = 0; i < signatures.size(); ++i) {
        const auto& meter = signatures[i];
        if (meter.posTicks > ticks) break;
        const auto span = meter.posTicks - start;
        barsBefore += span / barTicks + (span % barTicks != 0 ? 1 : 0);
        start = meter.posTicks;
        info.timeSigNumerator = static_cast<int>(meter.numerator);
        info.timeSigDenominator = static_cast<int>(meter.denominator);
        barTicks = whole * meter.numerator / meter.denominator;
    }
    const auto into = ticks - start;
    const auto beatTicks = whole / info.timeSigDenominator;
    info.bar = barsBefore + into / barTicks + 1;
    info.beat = (into % barTicks) / beatTicks + 1;
    return info;
}

std::int64_t Session::TimingView::sampleForTick(std::int64_t tick) const noexcept {
    return tempoClock.nearestSampleAtTick(tick).value_or(std::numeric_limits<std::int64_t>::max());
}

LaunchBlock Session::TimingView::launchBlock(std::int32_t frames) const noexcept {
    LaunchBlock block;
    block.frames = frames;
    block.global = settings.launchQuantization.value_or(launchAudio->globalQuantization());
    block.meters = signatures;
    block.followActionsEnabled = settings.followActionsEnabled;
    block.preparedScenePinned = true;
    if (preparedScene) block.preparedScene = *preparedScene;
    block.sampleRate = sampleRate;
    block.preciseTickAtSample = [](const void* state, std::int64_t sample) noexcept {
        return static_cast<const TimingView*>(state)->quartersAt(sample) * static_cast<double>(textproj::kPPQ);
    };
    block.notePositionAtSample = [](const void* state, std::int64_t sample) noexcept {
        const auto& timing = *static_cast<const TimingView*>(state);
        const auto position = timing.tempoClock.positionAtFrameExact(sample);
        return MidiNotePosition{position.wholeTick,position.fraction};
    };
    block.clock = this;
    block.tickAtSample = [](const void* state, std::int64_t sample) noexcept {
        const auto& timing = *static_cast<const TimingView*>(state);
        return timing.tempoClock.secondsToTicks(static_cast<double>(sample) / timing.sampleRate);
    };
    block.sampleAtTick = [](const void* state, std::int64_t tick) noexcept {
        return static_cast<const TimingView*>(state)->sampleForTick(tick);
    };
    return block;
}

void Session::TimingView::setBraceSamples(std::int64_t begin, std::int64_t end) noexcept {
    loopBegin = begin;
    punchOutSample = end;
    // A sub-sample loop plays one frame. Linear capture uses the original boundary.
    loopEnd = end <= begin && begin < std::numeric_limits<std::int64_t>::max() ? begin + 1 : end;
}

void Session::TimingView::prepareDeviceClockChanges() {
    lastTickSeconds = tempoClock.ticksToSeconds(std::numeric_limits<std::int64_t>::max());
    deviceClockChanges.clear();
    deviceClockChanges.reserve(tempo.events.size() + signatures.size());
    const auto add = [&](std::int64_t tick) {
        deviceClockChanges.emplace_back(sampleForTick(tick), tick);
    };
    for (const auto& event : tempo.events) add(event.posTicks);
    for (const auto& meter : signatures) add(meter.posTicks);
    std::sort(deviceClockChanges.begin(), deviceClockChanges.end());
}

double Session::TimingView::quartersAt(std::int64_t sample, std::optional<double>* activeRampTick) const noexcept {
    const double seconds = static_cast<double>(sample) / sampleRate;
    if (sample <= 0)
        return seconds * tempoClock.bpmAt(0) / 60.0;
    constexpr auto maximumTick = std::numeric_limits<std::int64_t>::max();
    constexpr double ppq = static_cast<double>(textproj::kPPQ);
    if (seconds >= lastTickSeconds)
        return static_cast<double>(maximumTick) / ppq;
    if (const auto rampTick = tempoClock.rampTickAtFrame(static_cast<double>(sample))) {
        if (activeRampTick) *activeRampTick = rampTick;
        return *rampTick / ppq;
    }
    const auto wholeTick = tempoClock.secondsToTicks(seconds);
    const double remainder = seconds - tempoClock.ticksToSeconds(wholeTick);
    return static_cast<double>(wholeTick) / ppq + remainder * tempoClock.bpmAt(wholeTick) / 60.0;
}

const std::pair<std::int64_t, std::int64_t>* Session::TimingView::nextDeviceClockChange(std::int64_t sample) const noexcept {
    const auto* changes = deviceClockChanges.data();
    return std::upper_bound(changes, changes + deviceClockChanges.size(), sample,
        [](std::int64_t value, const auto& change) { return value < change.first; });
}

std::int64_t Session::TimingView::scheduledTickAt(std::int64_t sample) const noexcept {
    const auto tick = tempoClock.secondsToTicks(static_cast<double>(sample) / sampleRate);
    const auto* next = nextDeviceClockChange(sample);
    return next == deviceClockChanges.data() ? tick : std::max(tick,(next - 1)->second);
}

DeviceTransport Session::TimingView::deviceAt(std::int64_t sample) const noexcept {
    constexpr double ppq = static_cast<double>(textproj::kPPQ);
    DeviceTransport result;
    result.sample = sample;
    std::optional<double> activeRampTick;
    result.quarterNotes = quartersAt(sample, &activeRampTick);
    const auto* changes = deviceClockChanges.data();
    const auto* endOfChanges = changes + deviceClockChanges.size();
    const auto* next = nextDeviceClockChange(sample);
    if (next != endOfChanges) result.nextChange = next->first;
    constexpr auto maximumTick = std::numeric_limits<std::int64_t>::max();
    const auto seconds = static_cast<double>(sample) / sampleRate;
    auto tick = seconds >= lastTickSeconds ? maximumTick : tempoClock.secondsToTicks(seconds);
    if (next != changes) {
        const auto changeTick = (next - 1)->second;
        tick = std::max(tick, changeTick);
        result.quarterNotes = std::max(result.quarterNotes, static_cast<double>(changeTick) / ppq);
        // An authored change can own the sample before its continuous position.
        if (activeRampTick && *activeRampTick < static_cast<long double>(changeTick))
            activeRampTick.reset();
    }
    result.bpm = activeRampTick ? tempoClock.bpmAtPosition(*activeRampTick) : tempoClock.bpmAt(tick);
    const auto& transport = session->transport_;
    result.playing = transport.playing();
    result.recording = result.playing && session->recordingForDevices_.load(std::memory_order_acquire);
    result.looping = transport.looping();
    if (result.looping) {
        result.loopBegin = transport.loopBegin();
        result.loopEnd = transport.loopEnd();
        result.loopBeginQuarterNotes = quartersAt(result.loopBegin);
        result.loopEndQuarterNotes = quartersAt(result.loopEnd);
    }

    std::int64_t start = 0;
    std::int64_t barsBefore = 0;
    std::int64_t barTicks = textproj::kWhole;
    for (std::size_t i = 0; i < signatures.size(); ++i) {
        const auto& meter = signatures[i];
        if (meter.posTicks > tick) break;
        const auto span = meter.posTicks - start;
        barsBefore += span / barTicks + (span % barTicks != 0 ? 1 : 0);
        start = meter.posTicks;
        result.numerator = static_cast<int>(meter.numerator);
        result.denominator = static_cast<int>(meter.denominator);
        barTicks = textproj::kWhole * meter.numerator / meter.denominator;
    }
    const double startQuarters = static_cast<double>(start) / ppq;
    const double barQuarters = static_cast<double>(barTicks) / ppq;
    const auto barsIntoMeter = sample < 0
        ? static_cast<std::int64_t>(std::floor(result.quarterNotes / barQuarters))
        : (tick - start) / barTicks;
    result.bar = barsBefore + barsIntoMeter;
    result.barStart = startQuarters + static_cast<double>(barsIntoMeter) * barQuarters;
    return result;
}

bool Session::TimingView::projectLoop(Transport& transport) const noexcept {
    const bool sameLoop = session->loopApplied_ && session->loopOn_ == settings.loopEnabled &&
                          session->loopStartTick_ == settings.loopStartTicks && session->loopEndTick_ == settings.loopEndTicks;
    if (!settings.hasLoop || (sameLoop && session->loopBegin_==loopBegin && session->loopEnd_==loopEnd)) return false;
    if (sameLoop) transport.retimeLoop(loopBegin,loopEnd,settings.loopEnabled);
    else transport.loop(loopBegin,loopEnd,settings.loopEnabled);
    return true;
}

void Session::TimingView::applyLoop() const noexcept {
    if (!projectLoop(session->transport_)) return;
    session->loopApplied_=true;session->loopOn_=settings.loopEnabled;session->loopBegin_=loopBegin;session->loopEnd_=loopEnd;
    session->loopStartTick_ = settings.loopStartTicks; session->loopEndTick_ = settings.loopEndTicks;
}

void Session::prepareSourceReadiness(TimingView& timing, const ClipPlayback& clips) {
    timing.sourceReadiness = clips.readiness();
    const auto* previous = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    // Use the publication's unique owner-assigned generation for each changed
    // tempo. Equal clocks carry the same revision through superseding edits.
    timing.tempoRevision = previous && previous->tempo.events == timing.tempo.events
        ? previous->tempoRevision : timing.gestureGeneration;
    timing.authoredPerformanceTempo = timing.spec.performanceState && !timing.spec.offline &&
        !timing.spec.exporting && !primeExternalAt_ && !timing.spec.externalTempoBpm && performedTempo_.empty();
    if (timing.authoredPerformanceTempo)
        timing.delayedSourceReadiness = clips.readiness(ClipPlayback::ReadinessScope::Delayed);
}

bool Session::TimingView::samePausedTempo(const TimingView& previous) const noexcept {
    if (previous.tempoRevision == tempoRevision) return true;
    if (comparedPausedTempo != previous.tempoRevision) {
        const auto& left = previous.tempo.events;
        const auto& right = tempo.events;
        matchesComparedPausedTempo = left.size() == right.size() &&
            (left.empty() || std::equal(left.data(),left.data() + left.size(),right.data()));
        comparedPausedTempo = previous.tempoRevision;
    }
    return matchesComparedPausedTempo;
}

void Session::TimingView::collectRetiredSources() const noexcept {
    if (auto* driver = session->launchAudioDriver_.get()) driver->collectPinnedSourceOwners();
}

bool Session::TimingView::mayPublishTimedAdoption() const noexcept {
    const auto* driver = session->launchAudioDriver_.get();
    return driver && preparedScene && preparedScene->token > driver->performedSceneToken();
}

bool Session::TimingView::mapsTimedCut(std::int64_t tick, std::int64_t sample) const noexcept {
    return tick > 0 && sample > 0 && sampleForTick(tick) == sample;
}

bool Session::TimingView::readyForTimedCut(const TimingView& previous) const noexcept {
    return preparedScene && previous.gestureGeneration == timedCutPreviousGeneration &&
        previous.session == session && sampleRate == previous.sampleRate &&
        spec.channels == previous.spec.channels && spec.maxFrames == previous.spec.maxFrames &&
        spec.precision == previous.spec.precision && spec.delayCompensation == previous.spec.delayCompensation &&
        (timedCutLatency.frames == 0 || timedCutLatency == previous.timedCutLatency) &&
        launchAudio && previous.launchAudio && launchAudio->incarnation() == previous.launchAudio->incarnation();
}

bool Session::TimingView::compatibleNativeClock(const TimingView& previous, bool zeroDelay) const noexcept {
    // A retained native reader interpolates float PCM at the same source clock
    // regardless of output width. The mixer route has a separate history proof.
    return previous.sampleRate == sampleRate && previous.spec.channels == spec.channels &&
        previous.spec.maxFrames == spec.maxFrames && previous.tempoRevision == tempoRevision &&
        previous.spec.delayCompensation == spec.delayCompensation &&
        (previous.spec.precision == spec.precision || zeroDelay);
}

TimedSceneLatency Session::TimingView::pausedMixerFormatLatency(const GraphTransportState* before) const noexcept {
    const auto* previous = dynamic_cast<const TimingView*>(before);
    auto* driver = session->launchAudioDriver_.get();
    if (!previous || previous->session != session || !driver || !launchAudio || !mixerFormatSourceGeneration ||
        previous->gestureGeneration == 0 ||
        (previous->gestureGeneration != mixerFormatSourceGeneration &&
         previous->gestureGeneration != mixerFormatPendingGeneration) ||
        timedCutLatency.origin != TimedSceneLatency::Origin::Mixer || timedCutLatency != previous->timedCutLatency) return {};
    const bool changedWidth = previous->spec.precision != spec.precision;
    const bool smaller = previous->sampleRate == sampleRate &&
        previous->spec.channels == spec.channels && previous->spec.delayCompensation == spec.delayCompensation &&
        previous->tempoRevision == tempoRevision && spec.maxFrames > 0 && spec.maxFrames < previous->spec.maxFrames &&
        previous->launchAudio && previous->launchAudio->mediaAt(session->transport_.position()) ==
            launchAudio->mediaAt(session->transport_.position()) &&
        previous->launchAudio->gainRevision() == launchAudio->gainRevision();
    if (!smaller && (!changedWidth || !compatibleNativeClock(*previous,true))) return {};
    const auto resolved = driver->performedSceneToken();
    const auto mixer = smaller ? LaunchAudioDriver::MixerReblock{previous->gestureGeneration,gestureGeneration} :
        LaunchAudioDriver::MixerReblock{};
    if ((preparedScene && preparedScene->token > resolved) ||
        (previous->preparedScene && previous->preparedScene->token > resolved) ||
        !driver->canRetainPausedMixerNative(*launchAudio,session->transport_,timedCutLatency.track,mixer)) return {};
    return timedCutLatency;
}

bool Session::TimingView::admitPhysicalCandidate(const void* object,const GraphTransportState* old,
                                                    const GraphTransportState* next) noexcept {
    // The direct engine entry already has the whole physical input. Do not
    // reserve delayed pages or select this clock on a malformed callback.
    const auto* before = dynamic_cast<const TimingView*>(old);
    const auto* after = dynamic_cast<const TimingView*>(next);
    if (!before || !after || before->session!=after->session || !after->session ||
        !before->authoredPerformanceTempo || !after->authoredPerformanceTempo || !after->delayedSourceReadiness ||
        before->tempoRevision==after->tempoRevision || before->spec.sampleRate!=after->spec.sampleRate ||
        before->spec.channels!=after->spec.channels || before->spec.maxFrames!=after->spec.maxFrames ||
        before->spec.precision!=after->spec.precision || before->spec.delayCompensation!=after->spec.delayCompensation)
        return true;
    const auto& owner = *after->session;
    auto clock = owner.transport_;
    if (before->preparedScene || after->preparedScene || before->timedCutSample>=0 || after->timedCutSample>=0 ||
        owner.recording_->armedOnDriver() || owner.recordingForDevices_.load(std::memory_order_acquire) ||
        !clock.playing() || clock.countInRemaining()!=0 || before->settings.punchIn || before->settings.punchOut ||
        after->settings.punchIn || after->settings.punchOut || before->settings.hasLoop!=after->settings.hasLoop ||
        before->settings.loopEnabled!=after->settings.loopEnabled ||
        before->settings.loopStartTicks!=after->settings.loopStartTicks ||
        before->settings.loopEndTicks!=after->settings.loopEndTicks ||
        before->loopBegin!=after->loopBegin || before->loopEnd!=after->loopEnd || after->projectLoop(clock))
        return true;
    const auto& physical = *static_cast<const PhysicalInputAdmission*>(object);
    const auto& io = physical.io;
    physical.refused = io.frames<=0 || io.frames>after->spec.maxFrames || io.numIn<0 || io.numOut<0;
    return !physical.refused;
}

GraphTransportState::DriverOfferState Session::TimingView::driverOfferState() const noexcept {
    if (linkFirstSlice) {
        const auto state = linkFirstSlice->state();
        if (state==LinkFirstSlice::State::Rendered) return DriverOfferState::Rendered;
        if (state==LinkFirstSlice::State::Rejected) return DriverOfferState::Rejected;
    }
    return DriverOfferState::Outstanding;
}

bool Session::TimingView::admitLink(const void* context, const PublishedGraph& oldGraph,
                                     const PublishedGraph& newGraph, std::uint64_t physicalBlock) noexcept {
    const auto* next = dynamic_cast<const TimingView*>(newGraph.transportState());
    if (!next || !next->linkFirstSlice || !next->deferredLinkClips) return false;
    const auto* current = dynamic_cast<const TimingView*>(oldGraph.transportState());
    if (!current || current->session != next->session || !next->session ||
        current->timedCutSample>=0 || next->timedCutSample>=0) return false;
    auto* launcher = next->launchAudio ? next->session->launchAudioDriver_.get() : nullptr;
    if (static_cast<bool>(current->launchAudio) != static_cast<bool>(next->launchAudio) ||
        (next->launchAudio && !launcher)) return false;
    auto& receipt = *next->linkFirstSlice;
    const auto& offer = *static_cast<const LinkDriverOffer*>(context);
    const auto state = receipt.state();
    if (state == LinkFirstSlice::State::Rejected) offer.noteRejection(receipt.request);
    if (state != LinkFirstSlice::State::Waiting) return false;
    const auto& transport = next->session->transport_;
    const auto& io = offer.io;
    if (io.exporting || io.frames <= 0 || io.frames > newGraph.maxFrames() || io.frames > oldGraph.maxFrames() ||
        io.numIn < 0 || io.numOut < 0 || static_cast<std::size_t>(io.numIn) > next->inputSlice.size() ||
        static_cast<std::size_t>(io.numOut) > next->outputSlice.size() || io.streamTimeSamples < 0 ||
        io.streamTimeSamples > std::numeric_limits<std::int64_t>::max() - io.frames)
        return false;
    const LinkDeferredIdentity identity{receipt.request,
        {receipt.request.generation, next->linkBaseTiming, next->linkBaseTransport}};
    const auto decision = offer.decide(identity, {oldGraph.seq, current->gestureGeneration, transport.revision()});
    if (decision == LinkDriverDecision::Reject && receipt.reject()) offer.noteRejection(receipt.request);
    if (decision != LinkDriverDecision::Admit || !transport.playing() || transport.looping() ||
        transport.countInRemaining() != 0 || next->settings.punchIn || next->settings.punchOut ||
        current->spec.sampleRate != next->spec.sampleRate || current->spec.channels != next->spec.channels ||
        current->spec.maxFrames != next->spec.maxFrames || current->spec.precision != next->spec.precision ||
        current->spec.delayCompensation != next->spec.delayCompensation ||
        next->session->recording_->armedOnDriver() ||
        next->session->recordingForDevices_.load(std::memory_order_acquire))
        return false;
    switch (GraphHost::comparePhysicalCompensation(oldGraph,newGraph,physicalBlock)) {
    case Graph::PhysicalCompensation::Mismatch:
        if (receipt.reject()) offer.noteRejection(receipt.request);
        return false;
    case Graph::PhysicalCompensation::Settling:
        return false;
    case Graph::PhysicalCompensation::Match:
        break;
    }
    if (!next->sourceReadiness(transport, io.frames)) return false;
    if (launcher) {
        const auto freeze = next->launchAudio->freezeIdleClock(*launcher,*current->launchAudio,
            current->launchBlock(io.frames),transport,next->linkActiveRawRun);
        if (freeze != LaunchAudioRuntime::LinkFreeze::Ready) {
            next->deferredLinkClips->releaseReadiness();
            if (freeze == LaunchAudioRuntime::LinkFreeze::Reject && receipt.reject())
                offer.noteRejection(receipt.request);
            return false;
        }
    }
    if (receipt.claim()) return true;
    if (launcher) next->launchAudio->releaseIdleClock(*launcher,next->linkActiveRawRun!=0);
    next->deferredLinkClips->releaseReadiness();
    offer.noteRejection(receipt.request);
    return false;
}

bool Session::TimingView::readyToAdopt(const GraphTransportState* before, bool zeroDelay,
                                      std::int64_t mixerNativeTrack) const noexcept {
    const auto* previous = dynamic_cast<const TimingView*>(before);
    if (!previous || previous->session != session) return true;
    const auto playing = session->transport_.playing();
    const auto position = session->transport_.position();
    const auto protectExternal = playing && protectExternalSessionAudio;
    // Compare with the graph that actually played. The owner's prior publication
    // can have been superseded before its page reader ever reached the driver.
    // A global pause preserves the old slot run on the same clock.
    const bool compatibleFormat = previous->sampleRate == sampleRate && previous->spec.channels == spec.channels &&
        previous->spec.maxFrames == spec.maxFrames;
    const bool protectPinned = (protectExternal || protectCompatiblePinnedPages) && compatibleFormat;
    const bool protectResident = playing && compatibleFormat && !preparedScene &&
        (protectExternal || previous->tempoRevision != tempoRevision);
    auto* driver = session->launchAudioDriver_.get();
    const bool dropped = (protectExternal || protectPinned || protectResident) && previous->launchAudio && driver &&
        driver->dropsRunningProtectedAudio(*previous->launchAudio,launchAudio.get(),
            position,protectExternal,protectPinned,protectResident);
    if (dropped && (playing || preparedPinnedRestart || samePausedTempo(*previous))) return false;
    if (protectPinned && !preparedScene && previous->launchAudio && launchSource && driver &&
        driver->blocksPinnedExtentEdit(*previous->launchAudio,launchAudio.get(),*launchSource,session->transport_,
                                        !playing && !preparedPinnedRestart && !samePausedTempo(*previous) &&
                                        previous->spec.precision == spec.precision &&
                                        previous->spec.delayCompensation == spec.delayCompensation)) return false;
    if (playing && delayedSourceReadiness && previous->authoredPerformanceTempo &&
        previous->tempoRevision != tempoRevision && compatibleFormat &&
        previous->spec.precision == spec.precision && previous->spec.delayCompensation == spec.delayCompensation) {
        // The driver owns this clock. Its elapsed and loop history select the
        // page that will actually be heard after this generation's source delay.
        auto requested = session->transport_;
        (void)projectLoop(requested);
        if (!delayedSourceReadiness(requested,spec.maxFrames,true)) return false;
    }
    if (driver) {
        if (const auto& ticket = pausedRawRate; ticket && sampleRate != previous->sampleRate) {
            auto& transport = session->transport_;
            const auto rebasedRevision = ticket->transportRevision + 1;
            const auto resumeRevision = rebasedRevision + 1;
            const auto projected = projectPausedRawRateFrame(ticket->sample,previous->sampleRate,sampleRate);
            const bool cursor = projected && position == *projected && transport.lastLocateRevision() == ticket->locateRevision &&
                !transport.looping() && !transport.countInRemaining() && !transport.streamedFrames() &&
                transport.revision() == (transport.playing() ? resumeRevision : rebasedRevision);
            bool carried = false;
            if (previous->gestureGeneration == ticket->previousGeneration && ticket->sameBacking && cursor &&
                zeroDelay && session->graph_.fadeFrames() == 0 &&
                previous->launchAudio && launchAudio && previous->launchAudio->incarnation() == ticket->incarnation &&
                launchAudio->incarnation() == ticket->incarnation && !session->recording_->armedOnDriver()) {
                auto from = previous->launchBlock(previous->spec.maxFrames);
                auto to = launchBlock(spec.maxFrames);
                from.sample = ticket->sample;
                from.transportRevision = ticket->transportRevision;
                from.incarnation = to.incarnation = ticket->incarnation;
                to.sample = position;
                carried = launchAudio->rebasePausedRawOneShot(*driver,*previous->launchAudio,from,to,
                    ticket->track,ticket->clip,ticket->run,ticket->age,resumeRevision);
            }
            if (!carried) driver->retirePausedRawOneShot(ticket->track,ticket->clip,ticket->run);
        }
        const auto resolved = driver->performedSceneToken();
        const bool nativeReblock = (zeroDelay || mixerNativeTrack > 0) && spec.maxFrames > 0 &&
            spec.maxFrames < previous->spec.maxFrames && sampleRate == previous->sampleRate &&
            spec.channels == previous->spec.channels &&
            spec.delayCompensation == previous->spec.delayCompensation && tempoRevision == previous->tempoRevision &&
            (!preparedScene || preparedScene->token <= resolved) &&
            (!previous->preparedScene || previous->preparedScene->token <= resolved);
        const auto mixer = nativeReblock && mixerNativeTrack > 0 ?
            LaunchAudioDriver::MixerReblock{previous->gestureGeneration,gestureGeneration} :
            LaunchAudioDriver::MixerReblock{};
        if (!driver->adoptPinnedRuns(compatibleFormat || nativeReblock ? launchAudio.get() : nullptr,
                                     session->transport_,compatibleNativeClock(*previous,zeroDelay),
                                     mixerNativeTrack,nativeReblock ? spec.maxFrames : 0,mixer)) return false;
        // A prepared Scene already owns its outgoing bank through the cut.
        // Only an ordinary handover needs a separate lease for the running pager.
        if (compatibleFormat && previous->launchAudio && launchAudio && (dropped || !preparedScene))
            driver->retainPinnedRuns(*previous->launchAudio,*launchAudio,session->transport_,dropped);
        if (previous->launchAudio)
            previous->launchAudio->handoverPausedRateCue(*driver,launchAudio.get(),session->transport_,
                zeroDelay && compatibleFormat && session->graph_.fadeFrames() == 0 &&
                pausedRawRefreshGeneration == previous->gestureGeneration);
    }
    return true;
}

const TransportInfo* Session::TimingView::beginBlock()const noexcept {
    if(generationControls)generationControls->apply();
    const StripLaneBindings* overlay=gestureAudio?gestureAudio->apply(gestureGeneration):nullptr;
    applyLoop();
    blockInfo=at(session->transport_);
    blockInfo.deviceClock = &session->transport_;
    blockInfo.deviceClockContext = this;
    blockInfo.devicePosition = [](const void* context, std::int64_t sample) noexcept {
        return static_cast<const TimingView*>(context)->deviceAt(sample);
    };
    if(overlay)blockInfo.stripLanes=overlay;
    return &blockInfo;
}

void Session::publishDriverClock() noexcept {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);
    // All fields and the sequence use one sequentially-consistent order. This
    // is a bounded atomic snapshot, never an audio-side lock or retry loop.
    driverClockSequence_.fetch_add(1);
    driverSample_.store(transport_.position());
    driverStreamed_.store(transport_.streamedFrames());
    driverLoopBegin_.store(transport_.looping() ? transport_.loopBegin() : 0);
    driverLoopEnd_.store(transport_.looping() ? transport_.loopEnd() : 0);
    driverRevision_.store(transport_.revision());
    driverPlaying_.store(transport_.playing());
    driverClockSequence_.fetch_add(1);
}
bool Session::readDriverClock(DriverClock& result) const noexcept {
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const auto before = driverClockSequence_.load();
        if ((before & 1U) != 0) continue;
        DriverClock candidate;
        candidate.sample = driverSample_.load();
        candidate.streamedFrames = driverStreamed_.load();
        candidate.loopBegin = driverLoopBegin_.load();
        candidate.loopEnd = driverLoopEnd_.load();
        candidate.revision = driverRevision_.load();
        candidate.playing = driverPlaying_.load();
        if (driverClockSequence_.load() == before) { result = candidate; return true; }
    }
    return false;
}
// Live: an edit committed during playback never interrupts it (walk-A A21). Every new
// generation's readers start cold, so while the driver plays, read the pages at its
// playhead (and the loop head) before the graph is published; priming waits for the
// two pages of look-ahead too. A timeout publishes anyway: the readers catch up.
// Stopped, the pages at the playhead are read too, where Play starts (walk-B B12): Space
// commits `transport.play` before it posts Play, and the generation that commit builds
// while stopped could be published just after the driver started, cold, so the second
// block of playback was silent. Only while a driver runs: with no device nothing plays.
// An unfinished Warp render must not hold the owner here. Prime the other
// sources and post the Warp page requests so its worker can join when ready.
void Session::primeWhilePlaying(ClipPlayback& clips, const TimingView& timing) {
    // The quiescent format transaction primes its final approved coordinate
    // after durable graph publication and before the device grant can render.
    if (stoppedRateChange_) return;
    DriverClock clock;
    if (driverClockSequence_.load() == 0 || !readDriverClock(clock)) return;
    primeAtTimelineSample(clips, timing, clock.sample);
}

void Session::primeAtTimelineSample(ClipPlayback& clips, const TimingView& timing, std::int64_t sample) {
    Transport requested;
    requested.locate(sample);
    if (timing.settings.hasLoop) requested.loop(timing.loopBegin, timing.loopEnd, timing.settings.loopEnabled);
    requested.play();
    constexpr auto timeout = std::chrono::milliseconds(100);
    if (!timing.settings.hasLoop || !timing.settings.loopEnabled) {
        (void)clips.primeAt(requested, timeout, false);
        return;
    }
    Transport loopHead = requested;
    loopHead.locate(timing.loopBegin);
    (void)clips.primeAt(requested, loopHead, timeout, false);
}

Session::RenderBlock::RenderBlock(Session& session) noexcept : RenderBlock(session,nullptr) {}

Session::RenderBlock::RenderBlock(Session& session,const PhysicalInputAdmission* physical) noexcept
    : session_(session), graph_(physical ? session.graph_.beginRender(physical,TimingView::admitPhysicalCandidate)
                                        : session.graph_.beginRender()) {
    session_.beginScopeRead();
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    if (timing && (!physical || !physical->refused)) timing->applyLoop();
    session_.publishDriverClock();
}

Session::RenderBlock::~RenderBlock() {
    if (!linkReceipt_ || !graph_.valid() || linkReceipt_->state()!=LinkFirstSlice::State::Rendering) return;
    const auto* timing = static_cast<const TimingView*>(graph_.transportState());
    if (timing->linkActiveRawRun && timing->launchAudio && session_.launchAudioDriver_)
        timing->launchAudio->releaseIdleClock(*session_.launchAudioDriver_,true);
}

void Session::RenderBlock::offerLink(const LinkDriverOffer& offer) noexcept {
    if (!graph_.offerDriverCandidate(&offer, TimingView::admitLink)) return;
    const auto* timing = static_cast<const TimingView*>(graph_.transportState());
    linkReceipt_ = timing->linkFirstSlice.get();
    linkStreamSample_ = offer.io.streamTimeSamples;
    linkFrames_ = offer.io.frames;
}

double Session::RenderBlock::sampleRate() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->sampleRate : 0;
}
std::int32_t Session::RenderBlock::maxFrames() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->spec.maxFrames : 0;
}
Precision Session::RenderBlock::precision() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->spec.precision : Precision::Float32;
}
std::optional<double> Session::RenderBlock::externalTempoBpm() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->spec.externalTempoBpm : std::nullopt;
}
bool Session::RenderBlock::constantExternalTempo() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && timing->spec.externalTempoBpm && timing->tempo.events.size() == 1 &&
           timing->tempo.events.front().posTicks == 0 &&
           timing->tempo.events.front().bpm == *timing->spec.externalTempoBpm;
}
std::optional<std::int64_t> Session::RenderBlock::loopBeginTick() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && timing->settings.hasLoop ? std::optional<std::int64_t>{timing->settings.loopStartTicks} : std::nullopt;
}
std::optional<std::int64_t> Session::RenderBlock::loopEndTick() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && timing->settings.hasLoop ? std::optional<std::int64_t>{timing->settings.loopEndTicks} : std::nullopt;
}
std::int64_t Session::RenderBlock::tick() const noexcept {
    return tickAtSample(session_.transport_.position());
}
std::int64_t Session::RenderBlock::tickAtSample(std::int64_t sample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->tempoClock.secondsToTicks(static_cast<double>(sample) / timing->sampleRate) : 0;
}
double Session::RenderBlock::beatAtSample(std::int64_t sample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && sample > 0 ? timing->quartersAt(sample) : 0;
}
bool Session::RenderBlock::sourcesReadyAt(std::int64_t sample, std::int32_t frames,
                                         bool allowFailedSources) const noexcept {
    if (sample < 0) return false;
    Transport requested = session_.transport_; // this is the single driver, not the owner
    const auto intent=requested.playing() ? ClipPlayback::ReadinessIntent::CurrentBlock :
                                          ClipPlayback::ReadinessIntent::LocalPlay;
    requested.locate(sample);
    requested.play();
    return admitSources(requested,frames,allowFailedSources,intent);
}
bool Session::RenderBlock::sourcesReady(const Transport& requested, std::int32_t frames,
                                        bool allowFailedSources) const noexcept {
    return admitSources(requested,frames,allowFailedSources,ClipPlayback::ReadinessIntent::CurrentBlock);
}
bool Session::RenderBlock::admitSources(const Transport& requested,std::int32_t frames,bool allowFailedSources,
                                         ClipPlayback::ReadinessIntent intent) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    if (!timing || frames <= 0 || frames > timing->spec.maxFrames || !timing->sourceReadiness)
        return false;
    Transport target = requested;
    if (timing->settings.hasLoop)
        target.retimeLoop(timing->loopBegin, timing->loopEnd, timing->settings.loopEnabled);
    return timing->sourceReadiness(target,frames,allowFailedSources,intent);
}
std::int64_t Session::RenderBlock::sampleAtTick(std::int64_t tick) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->sampleForTick(tick) : 0;
}
double Session::RenderBlock::bpmAtTick(std::int64_t tick) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->tempoClock.bpmAt(tick) : 0;
}
double Session::RenderBlock::scheduledBpm() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->tempoClock.bpmAt(timing->scheduledTickAt(session_.transport_.sampleAt(0))) : 0;
}

bool Session::RenderBlock::startPlayback(std::int64_t insertMarkerTick, bool recording) noexcept {
    const auto *timing = dynamic_cast<const TimingView *>(graph_.transportState());
    if (!timing || insertMarkerTick < 0)
        return false;
    const auto tick = timing->settings.songStartTicks.value_or(insertMarkerTick);
    const auto sample = sampleAtTick(tick);
    if (sample == std::numeric_limits<std::int64_t>::max())
        return false;
    std::int64_t numerator = 4, denominator = 4;
    for (std::size_t i = 0; i < timing->signatures.size(); ++i) {
        const auto& meter = timing->signatures[i];
        if (meter.posTicks > tick)
            break;
        numerator = meter.numerator;
        denominator = meter.denominator;
    }
    const double beatSamples = timing->sampleRate * 60.0 / timing->tempoClock.bpmAt(tick) * 4.0 /
                               static_cast<double>(denominator);
    const long double frames = static_cast<long double>(beatSamples) *
                               static_cast<long double>(numerator) *
                               static_cast<long double>(timing->settings.countInBars);
    if (!std::isfinite(beatSamples) || beatSamples <= 0 || numerator <= 0 ||
        frames > static_cast<long double>(std::int64_t{1} << 50))
        return false;
    timing->applyLoop();
    session_.transport_.locate(sample);
    session_.countInTail_ = false;
    if (recording && timing->settings.countInBars > 0) {
        session_.countInBeatSamples_ = beatSamples;
        session_.countInBeatsPerBar_ = numerator;
        session_.countInBars_ = timing->settings.countInBars;
        session_.countInDivisionsPerBeat_ = static_cast<std::int32_t>(std::max<std::int64_t>(1, 16 / denominator));
        session_.clickEnvelope_ = 0;
        session_.clickWasPlaying_ = false;
        session_.transport_.countIn(
            std::max<std::int64_t>(1, static_cast<std::int64_t>(std::llround(frames))));
    } else
        session_.transport_.play();
    session_.publishDriverClock();
    return true;
}
CountInPosition Session::RenderBlock::countInPosition() const noexcept {
    if (session_.transport_.countInRemaining() == 0 || session_.countInBars_ == 0)
        return {};
    const auto divisions = session_.countInDivisionsPerBeat_;
    const auto perBar = session_.countInBeatsPerBar_ * divisions;
    const auto elapsed = session_.transport_.countInElapsed();
    // Find the last display boundary reached on the sample clock. At a beat
    // boundary the rounding is the same as for the click's unshifted grid.
    std::int64_t step = 0;
    auto end = perBar * session_.countInBars_;
    while (step + 1 < end) {
        const auto middle = step + (end - step) / 2;
        const auto boundary = std::llround(static_cast<double>(middle) / divisions * session_.countInBeatSamples_);
        if (boundary <= elapsed)
            step = middle;
        else
            end = middle;
    }
    return {static_cast<int>(step / perBar) - session_.countInBars_,
            static_cast<int>((step % perBar) / divisions) + 1,
            static_cast<int>(step % divisions) + 1};
}
bool Session::RenderBlock::process(const AudioIo& io, bool captureRecording) noexcept {
    const bool rendered = processSlice(io,captureRecording,true);
    if (rendered && linkReceipt_ && io.frames==linkFrames_ && io.streamTimeSamples==linkStreamSample_)
        (void)linkReceipt_->completed();
    return rendered;
}

bool Session::RenderBlock::processSlice(const AudioIo& io, bool captureRecording, bool timedCut) noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    if (!graph_.valid() || io.frames <= 0 || io.numIn < 0 || io.numOut < 0 ||
        (timing && io.frames > timing->spec.maxFrames)) {
        // A stopped device uses an empty callback to consume the meter's
        // pending reset. It renders no graph and advances no transport.
        if (io.frames == 0) session_.mainLoudness_.process(io);
        if (io.frames > 0) {
            SilenceProcessor silence;
            silence.process(io);
        }
        return false;
    }
    auto* launchAudio = timing ? timing->launchAudio.get() : nullptr;
    auto* launchDriver = session_.launchAudioDriver_.get();
    if (const auto offer = timedCut ? graph_.pendingTimedCut() : std::nullopt;
        offer && timing && launchAudio && launchDriver) {
        const auto* after = dynamic_cast<const TimingView*>(offer->state);
        const auto& transport = session_.transport_;
        const auto position = transport.position();
        const auto capturing = [&] {
            const auto midi = session_.midiInputCapture_->state();
            return session_.recording_->armedOnDriver() || launchCapture_ ||
                session_.recordingForDevices_.load(std::memory_order_acquire) ||
                midi == MidiCaptureState::Waiting || midi == MidiCaptureState::Recording;
        };
        if (!after || after->timedCutRevision != transport.revision() || !transport.playing() || capturing() ||
            transport.looping() || transport.countInRemaining() != 0 || position < 0 || offer->sample < position ||
            io.exporting || io.streamTimeSamples < 0 ||
            io.streamTimeSamples > std::numeric_limits<std::int64_t>::max() - io.frames) {
            graph_.rejectTimedCut(*offer);
        } else if (offer->sample - position < io.frames) {
            const auto prefix = static_cast<std::int32_t>(offer->sample - position);
            const AudioIoSlice suffix(io,prefix,io.frames - prefix);
            if (!suffix.valid()) graph_.rejectTimedCut(*offer);
            else {
                if (prefix != 0) {
                    auto lead = io;
                    lead.frames = prefix;
                    if (!processSlice(lead,captureRecording,false)) {
                        graph_.rejectTimedCut(*offer);
                        return false;
                    }
                }
                auto* incoming = after->launchAudio.get();
                const auto tailFrames = suffix.io().frames;
                if (!capturing() && after->readyForTimedCut(*timing) &&
                    incoming->reserveTimedRawScene(*launchDriver,*launchAudio,
                        timing->launchBlock(tailFrames),after->launchBlock(tailFrames),transport,
                        after->timedCutLatency)) {
                    if (!capturing() && graph_.commitTimedCut(*offer,transport.position(),after->timedCutLatency)) {
                        const auto token = after->preparedScene->token;
                        const auto rendered = processSlice(suffix.io(),captureRecording,false);
                        const bool received = launchDriver->performedSceneToken() == token;
                        if (!rendered || !received) incoming->finish();
                        if (!received) launchDriver->abandonSelectedScene(token);
                        const bool completed = graph_.completeTimedCut(*offer);
                        return rendered && received && completed;
                    }
                    incoming->finish();
                }
                graph_.rejectTimedCut(*offer);
                return processSlice(suffix.io(),captureRecording,false);
            }
        }
    }
    if (launchAudio && launchDriver)
        launchAudio->startIfQueued(*launchDriver, timing->launchBlock(io.frames), session_.transport_);
    const auto remaining = session_.transport_.countInRemaining();
    auto prefix = io.frames;
    auto punch = RecordingPunch::Within;
    RecordingPunchWindow punchWindow;
    if (remaining > 0 && remaining < prefix && timing)
        prefix = static_cast<std::int32_t>(remaining);
    const auto &transport = session_.transport_;
    if (timing && captureRecording) {
        const bool looping = transport.looping();
        if (timing->settings.punchIn) {
            const auto begin = looping ? transport.loopBegin() : timing->loopBegin;
            punchWindow.in = RecordingPunchWindow::Boundary{begin, timing->settings.loopStartTicks};
        }
        // Loop already wraps at this end. Let the recorder keep every pass.
        if (timing->settings.punchOut && !looping)
            punchWindow.out = RecordingPunchWindow::Boundary{timing->punchOutSample, timing->settings.loopEndTicks};
        if (transport.playing() && punchWindow.active()) {
            const auto position = transport.sampleAt(0);
            if (punchWindow.out && position >= punchWindow.out->sample)
                punch = RecordingPunch::After;
            else if (punchWindow.in && position < punchWindow.in->sample)
                punch = RecordingPunch::Before;
            const auto &boundary = punch == RecordingPunch::Before ? punchWindow.in : punchWindow.out;
            if (boundary && boundary->sample > position && boundary->sample - position < prefix)
                prefix = static_cast<std::int32_t>(boundary->sample - position);
        }
        if (looping)
            punchWindow = {}; // only linear takes use these bounds for placement
    }
    if ((remaining > 0 || prefix < io.frames) && timing &&
        (static_cast<std::size_t>(io.numIn) > timing->inputSlice.size() ||
         static_cast<std::size_t>(io.numOut) > timing->outputSlice.size() ||
         io.streamTimeSamples < 0 ||
         io.streamTimeSamples > std::numeric_limits<std::int64_t>::max() - io.frames)) {
        SilenceProcessor silence;
        silence.process(io);
        return false;
    }
    if (prefix < io.frames && timing) {
        // Bounds and the whole physical stream interval were validated before
        // rendering either half. No heap work or new graph acquisition.
        AudioIo lead = io;
        lead.frames = prefix;
        if (!processSlice(lead,captureRecording,false))
            return false;
        for (std::int32_t channel = 0; channel < io.numIn; ++channel)
            timing->inputSlice[static_cast<std::size_t>(channel)] =
                io.in && io.in[channel] ? io.in[channel] + prefix : nullptr;
        for (std::int32_t channel = 0; channel < io.numOut; ++channel) {
            const auto c = static_cast<std::size_t>(channel);
            timing->outputSlice[c] = io.out && io.out[channel] ? io.out[channel] + prefix : nullptr;
            timing->outputSlice64[c] =
                io.out64 && io.out64[channel] ? io.out64[channel] + prefix : nullptr;
        }
        AudioIo tail = io;
        tail.frames -= prefix;
        tail.streamTimeSamples += prefix;
        tail.in = io.in ? timing->inputSlice.data() : nullptr;
        tail.out = io.out ? timing->outputSlice.data() : nullptr;
        tail.out64 = io.out64 ? timing->outputSlice64.data() : nullptr;
        return processSlice(tail,captureRecording,false);
    }
    session_.playbackRunning_.store(session_.transport_.playing(), std::memory_order_release);
    AudioIo block = io;
    if (timing) {
        block.transport = &timing->blockInfo;
        block.exporting = timing->spec.exporting;
        auto* capture = captureRecording && timing->spec.performanceState && !timing->spec.exporting
            ? session_.midiInputCapture_.get() : nullptr;
        const auto* playClock = &timing->tempoClock;
        session_.midiInput_->render(graph_, io, timing->midiInputRoutes, timing->midiHistories, session_.transport_,
                                    {{}, 0, playClock}, capture, punch, punchWindow);
        session_.midiInput_->renderPreview(graph_, io.frames, timing->midiPreviewRoutes, timing->sampleRate);
    }
    const auto* midiSink = timing && timing->spec.performanceState && !block.exporting && !io.exporting &&
                           io.streamTimeSamples >= 0 &&
                           io.streamTimeSamples <= std::numeric_limits<std::int64_t>::max() - io.frames
        ? io.midiHardware : nullptr;
    if (midiSink && session_.midiHardwareRouting_ != timing->midiHardwareRouting) {
        session_.midiHardwareRouting_ = timing->midiHardwareRouting;
        if (midiSink->reset) midiSink->reset(midiSink->context);
    }
    struct RenderContext {
        RenderBlock& driver;
        const AudioIo& block;
        const TimingView* timing;
        InputMonitors* monitors;
        const MidiHardwareSink* midi;
    };
    RenderContext renderContext{*this, block, timing, timing ? timing->inputMonitors.get() : nullptr, midiSink};
    const auto render = [](void* raw, std::span<const std::int64_t> tracks,
                           std::span<const std::int64_t> resampling, const AudioIo* mainOutput) noexcept {
        const auto& call = *static_cast<RenderContext*>(raw);
        auto& liveSession = call.driver.session_;
        liveSession.recordingAudioTracks_ = tracks;
        if (call.monitors) {
            call.monitors->input = call.block.in;
            call.monitors->channels = call.block.numIn;
        }
        liveSession.midiHardwareSink_ = call.midi;
        liveSession.midiHardwareStreamSample_ = call.block.streamTimeSamples;
        auto* runtime = call.timing ? call.timing->launchAudio.get() : nullptr;
        auto* launcher = liveSession.launchAudioDriver_.get();
        if (runtime && launcher) {
            const auto& events = call.timing->tempo.events;
            const auto bpm = events.empty() || (events.size() == 1 && events.data()[0].posTicks == 0)
                ? call.timing->tempoClock.bpmAt(0) : 0.0;
            const auto wholeBpm = bpm >= 20 && bpm <= 999 ? static_cast<std::uint32_t>(bpm) : 0u;
            runtime->begin(*launcher, call.timing->launchBlock(call.block.frames), liveSession.transport_,
                           call.block.streamTimeSamples, call.driver.launchObserverContext_, call.driver.launchObserver_,
                           call.driver.sceneObserverContext_, call.driver.sceneObserver_, call.driver.launchCapture_,
                           bpm == wholeBpm ? wholeBpm : 0u);
        } else if (launcher) {
            launcher->suspend();
        }
        const bool rendered = call.driver.graph_.process(call.block, resampling);
        if (runtime && launcher) runtime->finish(*launcher);
        liveSession.midiHardwareSink_ = nullptr;
        liveSession.recordingAudioTracks_ = {};
        if (call.monitors) {
            call.monitors->input = nullptr;
            call.monitors->channels = 0;
        }
        return rendered && (!mainOutput || call.driver.graph_.copyMainOutput(*mainOutput));
    };
    const auto slice = captureRecording
        ? session_.recording_->captureAndRender(io, transport, punch, punchWindow,
                                               timing ? &timing->tempo : nullptr, graph_.generation(),
                                               {&renderContext, render})
        : AudioInputRecorder::SliceResult{render(&renderContext, {}, {}, nullptr), false};
    // MIDI can still report Recording after a locate outside the punch. Only
    // a playing slice inside the punch can contribute to the capture gate.
    const bool capturing = captureRecording
        ? slice.captured || (transport.playing() && punch == RecordingPunch::Within &&
                             session_.midiInputCapture_->state() == MidiCaptureState::Recording)
        : transport.playing() && session_.recordingForDevices_.load(std::memory_order_acquire);
    if (!slice.rendered) return false;
    session_.noteClickCapture(capturing);
    session_.mainLoudness_.process(block);
    const bool rollingClick = timing && timing->settings.metronome && session_.transport_.playing() &&
                              (!timing->settings.metronomeOptions.recordingOnly || session_.recordingClickPending());
    struct ClickContext { Session* session; const TimingView* timing; bool rolling; };
    ClickContext click{&session_, timing, rollingClick};
    CueMonitor::Click renderClick;
    if (timing && (session_.transport_.countInRemaining() > 0 || session_.countInTailActive() || rollingClick)) {
        renderClick.context = &click;
        renderClick.render = [](void* context, const AudioIo& cueIo) noexcept {
            const auto& call = *static_cast<ClickContext*>(context);
            if (call.session->transport_.countInRemaining() > 0)
                call.session->renderCountIn(*call.timing, cueIo);
            else
                call.session->renderMetronome(*call.timing, cueIo, call.rolling);
        };
    } else if (timing)
        session_.renderMetronome(*timing, AudioIo{}, false);
    session_.cueMonitor_.process(session_.graph_, block, renderClick);
    session_.transport_.advance(io.frames);
    if (remaining > 0 && session_.transport_.countInRemaining() == 0 &&
        session_.transport_.playing()) {
        // This callback ended the count-in (a crossing callback was split
        // there). Its delayed grid may owe clicks to the start of the roll.
        session_.countInTail_ = true;
        session_.countInTailRevision_ = session_.transport_.revision();
        session_.countInTailTotal_ = session_.transport_.countInElapsed();
        session_.countInTailLag_ = session_.countInLag(session_.graph_.renderedLatency());
    }
    session_.publishDriverClock();
    return true;
}
void Session::process(const AudioIo& io) noexcept {
    const PhysicalInputAdmission physical{io};
    RenderBlock block(*this,&physical);
    (void)block.process(io);
}

const Session::TimingView* Session::launchTimingForOwner() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (timing && timing->linkFirstSlice && timing->linkFirstSlice->state() != LinkFirstSlice::State::Rendered)
        return dynamic_cast<const TimingView*>(devices_.rebuildSpec().transportState.get());
    if (timing && timing->timedCutSample >= 0 && graph_.rejectedTimedCutGeneration(*timing))
        return dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
    return timing;
}

bool Session::postLaunchGesture(std::span<const LaunchRequest> requests) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = launchTimingForOwner();
    if (!launchAudioDriver_ || !timing || !timing->launchAudio) return false;
    for (const auto& request : requests)
        if (request.kind == LaunchRequestKind::ScenePress && request.scene && timing->launchAudio->sceneClock(*request.scene))
            return false;
    const auto stops = [](const LaunchRequest& request) {
        return request.kind == LaunchRequestKind::StopTrack || request.kind == LaunchRequestKind::StopAll;
    };
    if (timing->preparedScene && timing->preparedScene->token > launchAudioDriver_->performedSceneToken() &&
        std::ranges::any_of(requests, stops)) {
        std::array<LaunchRequest, LaunchGestureQueue::capacity> stamped;
        if (requests.size() > stamped.size()) return false;
        const auto gesture = std::span(stamped).first(requests.size());
        std::ranges::copy(requests, gesture.begin());
        for (auto& request : gesture)
            if (stops(request)) request.preparedSceneToken = timing->preparedScene->token;
        return launchAudioDriver_->post(gesture);
    }
    return launchAudioDriver_->post(requests);
}

bool Session::submitLaunchGesture(std::span<const LaunchRequest> requests) {
    if (audio::onAudioThread) return false;
    const auto* store = adi::detail::appliedSourceStore(appliedSource_);
    if (store) {
        if (const auto settled = reconcileTimedSceneOwner(*store,false); settled && !*settled) return false;
    }
    const auto* timing = launchTimingForOwner();
    if (!launchAudioDriver_ || !timing || !timing->launchAudio) return false;
    if (requests.size() == 1 && requests.front().kind == LaunchRequestKind::StopAll && sceneClockPending()) {
        if (requests.front().incarnation != timing->launchAudio->incarnation() ||
            !postLaunchGesture(requests)) return false;
        // Keep the stop queued even when the clock has reached its publish deadline.
        if (store) (void)cancelPreparedScene(*store, preparedScene_->scene);
        return true;
    }
    const auto cancel = std::ranges::find_if(requests, [&](const LaunchRequest& request) {
        return request.kind == LaunchRequestKind::CancelScene && preparedScene_ &&
            request.scene == preparedScene_->scene && preparedScene_->token > launchAudioDriver_->performedSceneToken();
    });
    if (cancel != requests.end())
        return requests.size() == 1 && cancel->incarnation == timing->launchAudio->incarnation() &&
            store && cancelPreparedScene(*store, *cancel->scene);
    const auto clockRequest = std::ranges::find_if(requests, [&](const LaunchRequest& request) {
        return request.kind == LaunchRequestKind::ScenePress && request.scene &&
            timing->launchAudio->sceneClock(*request.scene);
    });
    if (clockRequest == requests.end()) return postLaunchGesture(requests);
    if (requests.size() != 1 || clockRequest->incarnation != timing->launchAudio->incarnation()) return false;
    DriverClock origin;
    if (!store || !readDriverClock(origin)) return false;
    // One full driver buffer of lead allows this new clock and its media to
    // publish together. The owner preparation rechecks that against the
    // completed driver position before the candidate can publish.
    const auto lead = origin.playing ? timing->spec.maxFrames : 0;
    if (origin.sample > std::numeric_limits<std::int64_t>::max() - lead) return false;
    const auto earliest = origin.sample + lead;
    const auto grid = timing->settings.launchQuantization.value_or(timing->launchAudio->globalQuantization());
    if (grid == LaunchQuantization::None) {
        auto tick = timing->tempoClock.secondsToTicks(static_cast<double>(earliest) / timing->sampleRate);
        if (timing->sampleForTick(tick) < earliest && tick < std::numeric_limits<std::int64_t>::max()) ++tick;
        return prepareSceneLaunch(*store, *clockRequest->scene, tick, clockRequest->velocity);
    }
    const auto boundary = launch_quantize::nextRoundedGridTick(earliest,grid,timing->signatures,
        [&](std::int64_t frame) { return timing->tempoClock.secondsToTicks(static_cast<double>(frame) / timing->sampleRate); },
        [&](std::int64_t tick) { return timing->sampleForTick(tick); });
    return boundary && prepareSceneLaunch(*store, *clockRequest->scene, *boundary, clockRequest->velocity);
}

bool Session::postLaunchClipGainEdit(const LaunchClipGainEdit& edit) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = launchTimingForOwner();
    return launchAudioDriver_ && timing && timing->launchAudio &&
        timing->launchAudio->postGainEdit(*launchAudioDriver_, edit);
}

bool Session::postLaunchClipRegionEdit(const LaunchClipRegionEdit& edit) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = launchTimingForOwner();
    DriverClock clock;
    if (!launchAudioDriver_ || !timing || !timing->launchAudio || !readDriverClock(clock)) return false;
    const auto& audio = *timing->launchAudio;
    if (timing->preparedScene && sceneClockPending() && timing->preparedScene->tempoBpm > 0) {
        const auto cut = timing->sampleForTick(timing->preparedScene->tick);
        if (cut > 0) {
            const auto& before = audio.mediaAt(cut-1);
            const auto& after = audio.mediaAt(cut);
            const auto view = before->view();
            const auto slot = std::ranges::find(view.slots,edit.clip,&LaunchSlot::clip);
            if (before->bpm() != after->bpm() && slot != view.slots.end() && slot->track == edit.track &&
                unpinnedNativeOneShot(*before,*slot) && retainsTrack(view,edit.track,timing->preparedScene->scene))
                return false;
        }
    }
    return audio.postRegionEdit(*launchAudioDriver_,edit,clock.sample);
}

bool Session::postLaunchClipSourceEdit(const LaunchClipSourceEdit& edit,
                                       std::unique_ptr<LaunchAudioClip>& replacement) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    DriverClock clock;
    return launchAudioDriver_ && timing && timing->launchAudio && readDriverClock(clock) && clock.playing &&
        timing->launchAudio->postSourceEdit(*launchAudioDriver_, edit, replacement);
}

bool Session::launchSourceEditReserved() const noexcept {
    return launchAudioDriver_ && launchAudioDriver_->sourceEditReserved();
}

std::uint64_t Session::launchIncarnation() const noexcept {
    const auto* timing = launchTimingForOwner();
    return timing && timing->launchAudio ? timing->launchAudio->incarnation() : 0;
}

bool Session::readLaunchStatus(std::span<LaunchTrackStatus> tracks, LaunchStatusHeader& header) const noexcept {
    return launchAudioDriver_ && launchAudioDriver_->readStatus(tracks, header);
}

bool Session::enqueueMidiInput(std::int64_t sample, const Event& event, std::int64_t inputSample,
                               std::uint64_t port) noexcept {
    return midiInput_->push(sample, event, inputSample < 0 ? sample : inputSample, port);
}
void Session::resetMidiInput() noexcept {
    midiInput_->reset();
}

std::optional<Session::MidiRecordMonitor> Session::midiRecordMonitor(std::int64_t track) const {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    const auto* graph = graph_.currentGraph();
    if (!live_ || !timing || !graph || track <= 0) return std::nullopt;
    for (const auto& route : timing->midiInputRoutes) {
        if (route.monitorTrack != track || !route.processes) continue;
        const auto instrument = graph->find(*route.node);
        if (instrument != kInvalidNode)
            return MidiRecordMonitor{std::max(0, graph->arrivalOf(instrument)), route.blockedRanges};
    }
    return std::nullopt;
}

bool Session::midiHistoryAvailable() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!live_ || !timing) return false;
    return std::any_of(timing->midiHistories.begin(), timing->midiHistories.end(), [](const auto& history) {
        return history->memory.hasEventsAfter(history->consumed);
    });
}

bool Session::readMidiHistories(std::vector<MidiMemorySnapshot>& output, std::string& error) const {
    output.clear();
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (live_ && timing) {
        const auto before = midiInput_->historyRevision();
        if ((before & 1) != 0) {
            error = "A MIDI input block is arriving. Try Capture MIDI again.";
            return false;
        }
        for (const auto& history : timing->midiHistories) {
            if (!history->memory.hasEventsAfter(history->consumed)) continue;
            MidiMemorySnapshot snapshot;
            if (!history->memory.snapshot(snapshot, error)) {
                output.clear();
                return false;
            }
            std::erase_if(snapshot.events, [&](const auto& event) { return event.serial < history->consumed; });
            if (!snapshot.events.empty()) output.push_back(std::move(snapshot));
        }
        if (midiInput_->historyRevision() != before) {
            output.clear();
            error = "MIDI input changed during Capture. Try Capture MIDI again.";
            return false;
        }
    }
    if (!output.empty()) return true;
    error = "No recent MIDI input on an armed or input-monitored track.";
    return false;
}

void Session::consumeMidiHistories(std::span<const MidiMemorySnapshot> snapshots) noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing) return;
    for (const auto& snapshot : snapshots) {
        if (snapshot.events.empty()) continue;
        const auto found = std::find_if(timing->midiHistories.begin(), timing->midiHistories.end(), [&](const auto& history) {
            return history->inputId == snapshot.inputId;
        });
        if (found != timing->midiHistories.end())
            (*found)->consumed = std::max((*found)->consumed, snapshot.events.back().serial + 1);
    }
}

const LiveMidiInput::PreviewRoute* Session::midiPreviewRoute(std::int64_t track) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!live_ || !timing || track <= 0)
        return nullptr;
    for (const auto& route : timing->midiPreviewRoutes)
        if (route.track == track)
            return &route;
    return nullptr;
}

bool Session::previewMidiNote(std::int64_t track, int key, int velocity, bool held) noexcept {
    const auto* route = midiPreviewRoute(track);
    return route && midiInput_->preview(*route, key, velocity, held);
}

void Session::stopMidiPreview() noexcept { midiInput_->stopPreview(); }

std::array<std::uint64_t, 2> Session::midiKeysSounding(std::int64_t track) const noexcept {
    const auto* route = midiPreviewRoute(track);
    return route ? route->node->heldNotes().keyMask() : std::array<std::uint64_t, 2>{};
}

void Session::clearMidiPreviewDevice() noexcept {
    midiInput_->clearPreviewDevice();
    for (auto& [node, voice] : midiPreviewVoices_) {
        (void)node;
        voice = {};
    }
}

bool Session::startMidiInputCapture(std::span<const std::int64_t> tracks, std::string& error, bool overdub) {
    if (!loaded_ || !spec_.performanceState || spec_.exporting || tracks.empty() || tracks.size() > 256) {
        error = "MIDI capture needs a live project and between 1 and 256 armed tracks";
        return false;
    }
    std::set<std::int64_t> seen;
    for (const auto id : tracks) {
        const auto track = std::find_if(model_.tracks.begin(), model_.tracks.end(),
            [id](const rows::Track& t) { return t.id == id; });
        if (id <= 0 || track == model_.tracks.end() || !recordArmed(*track) ||
            (track->kind != "midi" && track->kind != "instrument") || !seen.insert(id).second) {
            error = "MIDI capture needs distinct armed MIDI or instrument tracks";
            return false;
        }
    }
    if (!midiInputCapture_->start({tracks.begin(), tracks.end()}, spec_.sampleRate, overdub)) {
        error = "finish and drain the previous MIDI capture first";
        return false;
    }
    error.clear();
    return true;
}

void Session::finishMidiInputCapture() noexcept {
    midiInputCapture_->deviceStopped();
}

// DF-E6 (a). The count-in clicks on the clock the listener hears, the same
// latency-compensated clock as the rolling metronome: with L samples of
// render latency every count-in beat sounds L samples late, as bar one's
// program and accent do, so the last count-in beat and bar one are exactly
// one beat apart. Delay compensation keeps every track in sync, and the
// count-in runs up to bar one, where recording starts; the transport and the
// recorded take still start when the count-in ends, unchanged.
// DF-E6 (b) is the director's decision: when L is more than one beat the
// count-in keeps today's immediate grid (no lag here) and the roll's
// metronome waits for the compensated bar one, as before.
std::int64_t Session::countInLag(std::int32_t latency) const noexcept {
    return latency > 0 && static_cast<double>(latency) <= countInBeatSamples_ ? latency : 0;
}
bool Session::countInTailActive() const noexcept {
    return countInTail_ && transport_.playing() &&
           transport_.revision() == countInTailRevision_ &&
           transport_.streamedFrames() < countInTailLag_;
}
namespace {
double clickDecay(MetronomeSound sound, double rate) noexcept {
    const double seconds = sound == MetronomeSound::Wood ? 0.002 : sound == MetronomeSound::Bell ? 0.016 : 0.004;
    return std::exp(-1.0 / (seconds * rate));
}
}
void Session::triggerClick(bool accent, MetronomeSound sound) noexcept {
    clickPhase_ = 0;
    clickEnvelope_ = 0.2;
    switch (sound) {
    case MetronomeSound::Wood: clickFrequency_ = accent ? 1200 : 690; break;
    case MetronomeSound::Bell: clickFrequency_ = accent ? 1280 : 960; break;
    case MetronomeSound::Classic: clickFrequency_ = accent ? 1760 : 880; break;
    }
}
double Session::nextClickSample(double rate, double decay, MetronomeSound sound) noexcept {
    const double fundamental = std::sin(clickPhase_);
    double shape = fundamental;
    if (sound == MetronomeSound::Wood)
        shape = 0.6 * fundamental - 0.4 * std::sin(3 * clickPhase_);
    else if (sound == MetronomeSound::Bell)
        shape = 0.65 * fundamental + 0.25 * std::sin(2 * clickPhase_) + 0.1 * std::sin(3 * clickPhase_);
    clickPhase_ += 2 * std::numbers::pi * clickFrequency_ / rate;
    if (clickPhase_ >= 2 * std::numbers::pi)
        clickPhase_ -= 2 * std::numbers::pi;
    const double value = shape * clickEnvelope_;
    clickEnvelope_ *= decay;
    return value;
}
// One count-in frame at `heard` frames after the first heard count-in beat;
// before that beat it only carries the (silent) envelope on.
double Session::countInClick(std::int64_t heard, double rate, double decay, MetronomeSound sound) noexcept {
    if (heard >= 0) {
        const auto beat = static_cast<std::int64_t>(
            std::llround(static_cast<double>(heard) / countInBeatSamples_));
        const auto boundary = static_cast<std::int64_t>(
            std::llround(static_cast<double>(beat) * countInBeatSamples_));
        if (heard == boundary)
            triggerClick(beat % countInBeatsPerBar_ == 0, sound);
    }
    return nextClickSample(rate, decay, sound);
}
void Session::renderCountIn(const TimingView &timing, const AudioIo &io) noexcept {
    const auto heard = transport_.countInElapsed() - countInLag(graph_.renderedLatency());
    const auto sound = timing.settings.metronomeOptions.sound;
    const double decay = clickDecay(sound, timing.sampleRate);
    for (std::int32_t frame = 0; frame < io.frames; ++frame) {
        const double value = countInClick(heard + frame, timing.sampleRate, decay, sound);
        for (std::int32_t channel = 0; channel < io.numOut; ++channel) {
            if (io.out && io.out[channel])
                io.out[channel][frame] += static_cast<float>(value);
            if (io.out64 && io.out64[channel])
                io.out64[channel][frame] += value;
        }
    }
}
void Session::noteClickCapture(bool capturing) noexcept {
    if (clickCaptureRevision_ != transport_.revision()) {
        clickCaptureRevision_ = transport_.revision();
        clickCaptureEdgeCount_ = 0;
    }
    const bool wasCapturing = clickCaptureEdgeCount_ && clickCaptureEdges_[clickCaptureEdgeCount_ - 1].capturing;
    if (capturing == wasCapturing)
        return;
    if (clickCaptureEdgeCount_ == clickCaptureEdges_.size()) {
        // If more than 32 takes fit inside the delay, drop the earliest edge.
        // An unheard frame older than the retained history is treated as silent.
        std::move(clickCaptureEdges_.begin() + 1, clickCaptureEdges_.end(), clickCaptureEdges_.begin());
        --clickCaptureEdgeCount_;
    }
    clickCaptureEdges_[clickCaptureEdgeCount_++] = {transport_.streamedFrames(), capturing};
}

bool Session::recordingClickPending() const noexcept {
    if (clickCaptureEdgeCount_ == 0)
        return false;
    const auto& lastEdge = clickCaptureEdges_[clickCaptureEdgeCount_ - 1];
    return lastEdge.capturing || transport_.streamedFrames() - lastEdge.streamFrame < graph_.renderedLatency();
}

void Session::renderMetronome(const TimingView& timing, const AudioIo& io, bool rollingClick) noexcept {
    const bool tail=countInTailActive();
    if((!rollingClick && !tail) || !transport_.playing()) {
        clickEnvelope_=0;clickWasPlaying_=false;countInTail_=false;return;
    }
    const auto& tempo=timing.tempoClock;const double rate=timing.sampleRate;
    const auto latency=graph_.renderedLatency();
    const auto options = timing.settings.metronomeOptions;
    const double decay = clickDecay(options.sound, rate);
    const auto captureEdges = std::span{clickCaptureEdges_}.first(options.recordingOnly ? clickCaptureEdgeCount_ : 0);
    auto edge = captureEdges.begin();
    bool clickAllowed = !options.recordingOnly;
    const auto streamFrame = transport_.streamedFrames();
    // Heard count-in clock of this callback's first frame (DF-E6 (a)).
    const auto heard=countInTailTotal_-countInTailLag_+transport_.streamedFrames();
    std::int64_t previous = -1, beatTick = 0;
    std::int64_t boundary = 0, nextBoundary = 0;
    bool accented = false;
    const auto* firstMeter = timing.signatures.data();
    const auto* endOfMeters = firstMeter + timing.signatures.size();
    for(std::int32_t i=0;i<io.frames;++i) {
        const auto sample=transport_.delayedSample(i,latency);
        if(sample<0 && tail && heard+i<countInTailTotal_) {
            // The compensated program is not heard yet: the count-in's last
            // clicks and their decay play on, on the count-in grid.
            const double click=countInClick(heard+i,rate,decay,options.sound);
            for(std::int32_t c=0;c<std::min<std::int32_t>(io.numOut,2);++c) {
                if(io.out && io.out[c])io.out[c][i]+=static_cast<float>(click);
                if(io.out64 && io.out64[c])io.out64[c][i]+=click;
            }
            clickWasPlaying_=false;continue;
        }
        if (!rollingClick) {
            clickEnvelope_ = 0;
            clickWasPlaying_ = false;
            countInTail_ = false;
            return;
        }
        // Capture edges are stored on the undelayed driver clock.
        while (edge != captureEdges.end() && edge->streamFrame - streamFrame <= i - latency)
            clickAllowed = (edge++)->capturing;
        if (sample < 0 || !clickAllowed) {
            clickWasPlaying_ = false;
            clickEnvelope_ = 0;
            previous = -1;
            continue;
        }
        if (previous < 0 || sample - 1 != previous || sample >= nextBoundary) {
            // Meter changes and clicks use the same rounded placement as
            // other scheduled events. Multiple meter rows may share a sample.
            const auto* nextMeter = std::upper_bound(firstMeter, endOfMeters, sample,
                [&](auto at, const auto& meter) { return at < timing.sampleForTick(meter.posTicks); });
            const auto meter = nextMeter == firstMeter ? rows::TimeSignature{} : *(nextMeter - 1);
            const auto signatureBeat = textproj::kWhole / meter.denominator;
            const auto barTicks = signatureBeat * meter.numerator;
            const auto interval = options.eighthNotes && metronomeEighthNotesFit(barTicks)
                ? kMetronomeEighthNoteTicks : signatureBeat;
            const auto limitTick = nextMeter == endOfMeters ? std::numeric_limits<std::int64_t>::max()
                                                           : nextMeter->posTicks - 1;
            const auto limit = (limitTick - meter.posTicks) / interval;
            const auto edgeSeconds = (static_cast<long double>(sample) + 0.5L) / rate;
            const auto estimate = std::clamp(tempo.secondsToTicks(static_cast<double>(edgeSeconds)),
                                             meter.posTicks,limitTick);
            const auto frameAt = [&](auto index) { return timing.sampleForTick(meter.posTicks + index * interval); };
            auto index = (estimate - meter.posTicks) / interval;
            // Inversion gives a starting point. Check the canonical samples
            // too, including half ties and large positions with coarser float precision.
            if (index > 0 && frameAt(index) > sample) --index;
            else if (index < limit && frameAt(index + 1) <= sample) ++index;
            const bool ahead = frameAt(index) > sample;
            auto low = ahead ? 0 : index;
            auto high = ahead ? index - 1 :
                (index < limit && frameAt(index + 1) <= sample ? limit : index);
            while (low < high) {
                const auto middle = high - (high - low) / 2;
                if (frameAt(middle) <= sample) low = middle;
                else high = middle - 1;
            }
            beatTick = meter.posTicks + low * interval;
            accented = (beatTick - meter.posTicks) % barTicks == 0;
            boundary = frameAt(low);
            nextBoundary = low < limit ? frameAt(low + 1) :
                (nextMeter == endOfMeters ? std::numeric_limits<std::int64_t>::max()
                                         : timing.sampleForTick(nextMeter->posTicks));
        }
        previous = sample;
        const bool adjacent = clickWasPlaying_ && sample > 0 && clickLastSample_ == sample - 1;
        const bool atBoundary = sample == boundary;
        if ((adjacent && beatTick != clickLastBeat_) || (!adjacent && atBoundary))
            triggerClick(accented, options.sound);
        const double click = nextClickSample(rate, decay, options.sound);
        if (clickEnvelope_ < 1e-12) clickEnvelope_ = 0;
        // Default Cue pair until the separate Cue Out routing (N23) is built.
        for(std::int32_t c=0;c<std::min<std::int32_t>(io.numOut,2);++c) {
            if(io.out && io.out[c])io.out[c][i]+=static_cast<float>(click);
            if(io.out64 && io.out64[c])io.out64[c][i]+=click;
        }
        clickLastSample_=sample;clickLastBeat_=beatTick;clickWasPlaying_=true;
    }
}

void Session::release() {
    // The device driver is already quiescent here.
    (void)settleDeferredLinkDraft(true);
    reverseTerminal_.state.reset();
    publishDeviceFormat(0.0,0);
    ++runtimeEpoch_;
    if (launchAudioDriver_) {
        launchAudioDriver_->suspendSourceEdits();
        launchAudioDriver_->collectSourceEdit();
    }
    recording_->stop();
    midiInputCapture_->deviceStopped();
    resetMidiInput();
    clearMidiPreviewDevice();
    // A device stop cancels a pending lead-in, as a format change does in
    // prepare(): the recorder it was counting in for has just stopped, so a
    // same-format restart must not resume clicking and then start the
    // timeline with nothing recording. Nothing renders now; no race.
    if (transport_.countInRemaining() > 0)
        transport_.play(false);
    countInTail_ = false;
    clickCaptureEdgeCount_ = 0;
    clickEnvelope_ = 0;
    clickWasPlaying_ = false;
    // The device has stopped; nothing is rendering. Release the plugins so a
    // later `prepare` -- at the same format or not -- prepares them again
    // rather than finding ADR-0090 d5's guard satisfied on a released
    // instance. `live_` false is what defeats the no-op path above.
    live_ = false;
    cueMonitor_.release();
    mainLoudness_.requestReset();
    playbackRunning_.store(false, std::memory_order_release);
    if (Graph* g = graph_.currentGraph()) g->release();
}

}  // namespace adi::engine
