// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/launch_audio.hpp"
#include "adi/engine/launch_gain_edits.hpp"
#include "adi/engine/launcher.hpp"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <utility>

namespace adi::engine {
struct TimedSceneLatency;

struct ClipProject;
struct NodeIo;
class Transport;
class LaunchFollowPlayer;
class LaunchCaptureBuffer;
class LaunchAudioRuntime;

inline constexpr std::size_t kMaximumStoredLaunchTracks = 1024;
[[nodiscard]] constexpr bool supportsTimedRawSceneTrackCount(std::size_t tracks) noexcept {
    return tracks >= 2 && tracks <= kMaximumStoredLaunchTracks;
}

struct LaunchSceneClock {
    std::int64_t scene = 0;
    std::optional<double> bpm;
    std::optional<rows::TimeSignature> signature;
};

/// An immutable resident audio project prepared at one session tempo. Track,
/// scene and slot ordering follow LaunchView. Each occupied slot has its PCM.
class LaunchAudioProject {
public:
    LaunchAudioProject(std::uint64_t incarnation, double bpm, std::vector<std::int64_t> tracks,
                       std::vector<LaunchSlot> slots, std::vector<std::int64_t> scenes,
                       std::vector<LaunchAudioClip> clips, LaunchQuantization global = LaunchQuantization::Bar,
                       std::shared_ptr<const LaunchFollowPlayer> follow = {},
                       std::uint64_t followSeed = 0, std::vector<std::int64_t> midiTracks = {},
                       bool stored = false, std::vector<LaunchSceneClock> sceneClocks = {});
    LaunchAudioProject(const LaunchAudioProject&) = delete;
    LaunchAudioProject& operator=(const LaunchAudioProject&) = delete;

    [[nodiscard]] std::uint64_t incarnation() const noexcept { return incarnation_; }
    [[nodiscard]] std::uint64_t pcmRevision() const noexcept { return pcmRevision_; }
    [[nodiscard]] double bpm() const noexcept { return bpm_; }
    [[nodiscard]] LaunchQuantization globalQuantization() const noexcept { return global_; }
    [[nodiscard]] LaunchView view() const noexcept { return {tracks_, slots_, scenes_}; }
    [[nodiscard]] bool supportsRate(double rate) const noexcept;
    [[nodiscard]] std::uint64_t residentBytes() const noexcept;
    [[nodiscard]] const LaunchAudioClip* clip(std::int64_t id) const noexcept;
    [[nodiscard]] const LaunchFollowPlayer* followPlayer() const noexcept { return follow_.get(); }
    [[nodiscard]] std::uint64_t followSeed() const noexcept { return followSeed_; }
    [[nodiscard]] bool isMidiTrack(std::int64_t track) const noexcept;
    [[nodiscard]] bool stored() const noexcept { return stored_; }
    [[nodiscard]] const LaunchSceneClock* sceneClock(std::int64_t) const noexcept;

private:
    std::uint64_t incarnation_, pcmRevision_;
    double bpm_;
    std::vector<std::int64_t> tracks_, scenes_;
    std::vector<LaunchSlot> slots_;
    std::vector<LaunchAudioClip> clips_;
    LaunchQuantization global_;
    std::shared_ptr<const LaunchFollowPlayer> follow_;
    std::uint64_t followSeed_;
    std::vector<std::int64_t> midiTracks_;
    bool stored_;
    std::vector<LaunchSceneClock> sceneClocks_;
};

// Graph catalogs and the owner registry share these descriptors. Driver
// runs hold an atomic lease while the owner keeps the source alive.
struct LaunchPinnedSource {
    explicit LaunchPinnedSource(LaunchAudioClip source) : pcm(std::move(source)) {}
    LaunchAudioClip pcm;
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
    std::atomic<std::uint32_t> leases{0};
};

struct LaunchRenderSlice {
    LaunchSection section;
    LaunchBlock block;
    std::int32_t baseOffset = 0; // Arrangement-loop slice origin within the logical callback
};

/// Session-owned state that survives graph replacement. The gesture and gain
/// mailboxes carry live commands from the owner to the driver.
class LaunchAudioDriver {
public:
    explicit LaunchAudioDriver(std::size_t tracks) : launcher_(tracks), gains_(tracks), tails_(tracks * 2),
        retained_(tracks), retiring_(tracks * 4) {}
    [[nodiscard]] bool post(std::span<const LaunchRequest> requests) noexcept { return launcher_.post(requests); }
    [[nodiscard]] bool readStatus(std::span<LaunchTrackStatus> tracks, LaunchStatusHeader& header) const noexcept {
        return launcher_.readStatus(tracks, header);
    }
    [[nodiscard]] bool dropsRunningProtectedAudio(const LaunchAudioRuntime& before, const LaunchAudioRuntime* after,
                                              std::int64_t sample, bool externalTempo, bool pinnedPages,
                                              bool residentRaw) const noexcept;
    [[nodiscard]] bool blocksPinnedExtentEdit(const LaunchAudioRuntime& before,const LaunchAudioRuntime* after,
                                              const ClipProject&,const Transport&,bool pausedClockChange) const noexcept;
    void suspend() noexcept;
    void retainPinnedRuns(const LaunchAudioRuntime& before, const LaunchAudioRuntime& after,
                          const Transport&, bool preserveExisting) noexcept;
    struct MixerReblock {
        std::uint64_t previous, candidate;
        [[nodiscard]] explicit operator bool() const noexcept { return previous && candidate; }
        bool operator==(const MixerReblock&) const noexcept = default;
    };
    [[nodiscard]] bool adoptPinnedRuns(const LaunchAudioRuntime*,const Transport&,
                                      bool compatibleNativeClock,std::int64_t mixerNativeTrack,
                                      std::int32_t nativeReblockFrames,MixerReblock) noexcept;
    [[nodiscard]] bool canRetainPausedMixerNative(const LaunchAudioRuntime&,const Transport&,
                                                 std::int64_t track,MixerReblock) noexcept;
    void collectPinnedSourceOwners() noexcept; // owner only
    // Driver only. A selected clock is irreversible once its graph has
    // been announced. If its suffix could not emit a Scene receipt, consume
    // the offer without reporting a performed launch or permitting replay.
    void abandonSelectedScene(std::uint64_t token) noexcept;
    [[nodiscard]] std::uint64_t performedSceneToken() const noexcept {
        return resolvedScene_.load(std::memory_order_acquire);
    }

private:
    friend class LaunchAudioRuntime;
    friend struct TimedSceneOverlayTestAccess;
    struct Tail {
        std::int64_t track, clip, sourceFrame, elapsed, fadeInAtExit;
        float velocity;
        std::uint64_t media;
        LaunchWarpPosition warp;
        LaunchPinnedSource* pinned = nullptr;
        std::int64_t sourceEndFrame = -1;
        std::optional<std::array<float,2>> heldEndpoint{};
    };
    struct Retained {
        std::int64_t track = 0, clip = 0;
        std::uint64_t run = 0, incarnation = 0, gainRevision = 0;
        LaunchPinnedSource* source = nullptr;
        LaunchSlot slot;
    };
    [[nodiscard]] Retained* findRetained(std::int64_t track, std::size_t count) noexcept;
    [[nodiscard]] const Retained* retainedFor(std::int64_t, std::int64_t, std::uint64_t) const noexcept;
    void retireRun(std::int64_t, std::uint64_t) noexcept;
    void retainNativeRun(const LaunchSlot&,std::uint64_t run,std::uint64_t incarnation,
                         std::uint64_t gain,LaunchPinnedSource&) noexcept;
    void retargetPinnedRun(const LaunchSlot& previous,const LaunchSlot& next,std::uint64_t run) noexcept;
    void retire(LaunchPinnedSource*) noexcept;
    void finishRanges() noexcept;
    [[nodiscard]] std::shared_ptr<LaunchPinnedSource> ownerFor(const LaunchAudioClip&);
    [[nodiscard]] std::optional<std::uint64_t> pinnedResumeRevision(const Transport&) const noexcept;
    [[nodiscard]] static bool matchesRetainedNative(const Retained&,const LaunchAudioRuntime*,
                                                    std::int64_t sample) noexcept;
    Launcher launcher_;
    LaunchClipGainEdits gains_;
    std::vector<Tail> tails_;
    std::size_t tailCount_ = 0;
    std::vector<Retained> retained_;
    std::size_t retainedCount_ = 0;
    bool endedRetainedRun_ = false;
    std::vector<LaunchPinnedSource*> retiring_;
    std::size_t retiringCount_ = 0;
    struct SourceKey {
        const void* reader;
        std::int64_t clip;
        bool operator<(const SourceKey& other) const noexcept {
            return reader == other.reader ? clip < other.clip : std::less<const void*>{}(reader,other.reader);
        }
    };
    std::map<SourceKey,std::shared_ptr<LaunchPinnedSource>> sourceOwners_; // owner thread only
    std::uint64_t tailIncarnation_ = 0;
    std::uint64_t pass_ = 0;
    bool wasPlaying_ = false;
    std::int64_t nextTimelineSample_ = -1, loopBegin_ = -1, loopEnd_ = -1;
    std::uint64_t transportRevision_ = 0;
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::atomic<std::uint64_t> resolvedScene_{0};
    struct DeferredNativeReblock {
        std::uint64_t revision;
        MixerReblock mixer;
        std::int64_t sample, track, clip;
        std::uint64_t run;
        const LaunchPinnedSource* source; // compare only against a live retained entry
        LaunchPcmPlacement placement;
    };
    [[nodiscard]] bool matchesDeferredMixerReblock(const Transport&,MixerReblock,std::int64_t track) noexcept;
    std::optional<DeferredNativeReblock> nativeReblockResume_; // driver only
};

/// Scratch belonging to one published graph. The driver fills the current
/// slice before rendering, then each track source reads its own ranges.
class LaunchAudioRuntime {
public:
    LaunchAudioRuntime(std::shared_ptr<const LaunchAudioProject>, std::vector<std::int64_t> tracks,
                       std::int32_t maxFrames,
                       std::shared_ptr<const LaunchAudioProject> beforeClock = {},
                       std::int64_t clockSample = 0, std::uint64_t compatibleGainRevision = 0,
                       LaunchAudioDriver* owner = nullptr, bool timedRawScene = false);

    void startIfQueued(LaunchAudioDriver&, LaunchBlock, Transport&) const noexcept;
    [[nodiscard]] LaunchQuantization globalQuantization() const noexcept {
        return project_->globalQuantization();
    }
    // A nonzero fixedTempoBpm certifies the matching zero-origin integer-tempo clock.
    void begin(LaunchAudioDriver&, LaunchBlock, const Transport&, std::int64_t streamSample,
               void* observerContext,
               void (*observer)(void*, const LaunchTransition&, std::int64_t) noexcept,
               void* sceneObserverContext = nullptr,
               void (*sceneObserver)(void*, const LaunchSceneTransition&, std::int64_t) noexcept = nullptr,
               LaunchCaptureBuffer* capture = nullptr,
               std::uint32_t fixedTempoBpm = 0) noexcept;
    // Owner only. Reserve sharing for one saved physical RAM Trigger.
    [[nodiscard]] bool hasIndependentIdleClockBank() const noexcept;
    [[nodiscard]] std::shared_ptr<LaunchAudioRuntime> cloneIdleClockBank() const;
    [[nodiscard]] std::span<const std::int64_t> routedTracks() const noexcept { return tracks_; }
    [[nodiscard]] bool freezeIdleClock(LaunchAudioDriver&, const LaunchAudioRuntime& previous,
                                       LaunchBlock installed, const Transport&) const noexcept;
    void releaseIdleClock(LaunchAudioDriver&) const noexcept;
    [[nodiscard]] bool reserveTimedRawScene(LaunchAudioDriver&, const LaunchAudioRuntime& outgoing,
        LaunchBlock previous, LaunchBlock candidate, const Transport&, const TimedSceneLatency&) noexcept;
    void finish() noexcept;
    void finish(LaunchAudioDriver& driver) noexcept { finish(); driver.finishRanges(); }
    void overlay(std::int64_t track, const NodeIo&, std::span<std::uint8_t> replaces = {}) const noexcept;
    // Owner only. The source declares this latency before graph realization.
    [[nodiscard]] std::int32_t latencyForTrack(std::int64_t track) const noexcept;
    [[nodiscard]] std::uint64_t incarnation() const noexcept { return project_->incarnation(); }
    [[nodiscard]] std::uint64_t gainRevision() const noexcept;
    [[nodiscard]] const LaunchSceneClock* sceneClock(std::int64_t id) const noexcept { return project_->sceneClock(id); }
    [[nodiscard]] bool hasScene(std::int64_t scene) const noexcept;
    [[nodiscard]] bool postGainEdit(LaunchAudioDriver&, const LaunchClipGainEdit&) const noexcept;
    [[nodiscard]] bool postRegionEdit(LaunchAudioDriver&, const LaunchClipRegionEdit&, std::int64_t sample) const noexcept;
    [[nodiscard]] const std::shared_ptr<const LaunchAudioProject>& mediaAt(std::int64_t sample) const noexcept;
    [[nodiscard]] bool hasTrack(std::int64_t track) const noexcept;
    [[nodiscard]] bool dropsWorkerWarp(const LaunchAudioRuntime* after, std::int64_t sample,
                                       std::int64_t track, std::int64_t clip) const noexcept;
    [[nodiscard]] bool dropsResidentRaw(const LaunchAudioRuntime* after, std::int64_t sample,
                                        std::int64_t track, std::int64_t clip) const noexcept;
    [[nodiscard]] bool dropsPinnedPages(const LaunchAudioRuntime* after, std::int64_t sample,
                                        std::int64_t track, std::int64_t clip, bool retainedOnly = false) const noexcept;
    [[nodiscard]] bool canRetainLegacyPages(const LaunchAudioRuntime* after, std::int64_t sample,
                                          std::int64_t track, std::int64_t clip) const noexcept;
    [[nodiscard]] std::span<const LaunchRenderSlice> sectionsFor(std::int64_t track) const noexcept;

private:
    friend class LaunchAudioDriver;
    friend struct LaunchAudioCarryTestAccess;
    struct Candidate {
        LaunchSlot slot;
        std::shared_ptr<LaunchPinnedSource> source;
    };
    [[nodiscard]] const Candidate* pinnedCandidate(std::int64_t sample, std::int64_t track,
                                                   std::int64_t clip) const noexcept;
    struct Range {
        std::int32_t offset, frames;
        const LaunchAudioClip* pcm;
        std::int64_t sourceFrame;
        float velocity;
        std::int64_t fadeElapsed;
        LaunchWarpPosition warp;
        std::int64_t sourceEndFrame = -1;
        LaunchPcmPlacement exact{};
    };
    struct TrackRanges {
        std::vector<Range> items;
        std::vector<LaunchRenderSlice> midi;
        struct TailRange {
            Range range;
            std::int64_t fadeInAtExit;
        };
        std::vector<TailRange> tails;
        struct CarriedFade {
            std::size_t rangeIndex;
            std::array<float,2> endpoint;
        };
        std::optional<CarriedFade> carriedFade;
        std::int64_t carryFadeAt = -1;
        std::size_t size = 0;
        std::size_t tailCount = 0;
        LaunchPagedAudio* cuePages = nullptr;
        LaunchWarpSource* warpCuePages = nullptr;
        std::int64_t cueClip = 0;
        bool workerFollowCue = false;
        LaunchPagedAudio* secondWorkerFollowPages = nullptr;
        std::int64_t secondWorkerFollowClip = 0;
        [[nodiscard]] bool holdsPagedCue(const LaunchPagedAudio* pages, std::int64_t clip) const noexcept {
            return (cuePages == pages && cueClip == clip) ||
                   (secondWorkerFollowPages == pages && secondWorkerFollowClip == clip);
        }
        std::int64_t timedCueFrame = -1, timedWarpCueTick = -1;
        std::uint64_t timedWarpOutgoingRun = 0;
        LaunchPcmPlacement timedWarpPlacement{};
        const Candidate* timedWarpOwner = nullptr;
    };
    [[nodiscard]] TrackRanges* trackRanges(std::int64_t track) noexcept;
    [[nodiscard]] bool hasCarriedFadeCapacity(LaunchAudioDriver&, const TrackRanges&) const noexcept;
    [[nodiscard]] std::int64_t stopCaptureTrack() const noexcept;
    [[nodiscard]] bool stopCapturePair() const noexcept;
    [[nodiscard]] std::size_t stopCaptureIndex(std::int64_t track) const noexcept;
    void attachPairedStopEndpoints(LaunchAudioDriver&) noexcept;
    [[nodiscard]] bool addTail(LaunchAudioDriver::Tail&, std::int32_t offset,
                               std::int32_t frames) noexcept;
    void fadeOut(LaunchAudioDriver&, const LaunchAudioProject&, const LaunchTransition&, std::int32_t offset,
                 std::int32_t blockFrames) noexcept;
    void add(LaunchAudioDriver&, const LaunchAudioProject&, const LaunchSection&, const LaunchBlock&,
             std::int32_t blockOffset, LaunchCaptureBuffer*) noexcept;
    std::shared_ptr<const LaunchAudioProject> project_;
    std::shared_ptr<const LaunchAudioProject> beforeClock_;
    std::int64_t clockSample_;
    std::vector<Candidate> pinned_, beforePinned_;
    std::vector<std::int64_t> tracks_;
    std::vector<TrackRanges> ranges_;
    std::int32_t maxFrames_;
    bool active_ = false;
    std::array<bool,2> savedFadeTracks_{};
    bool twoTrackZeroSourceDelay_ = true;
    std::uint64_t compatibleGainRevision_;
    // Sized once from the rendered track catalog on the owner. Ordinary
    // generations do not need a timed plan buffer.
    std::vector<TimedSceneAction> timedRawPlan_;
    // Retain only a genuinely rendered, settled stereo endpoint from
    // the immediately preceding physical callback of this runtime.
    struct StopEndpoint {
        const LaunchAudioDriver* driver;
        const LaunchAudioClip* clip;
        const LaunchWarpSource* reader;
        std::uint64_t run;
        LaunchWarpPosition end;
        std::uint32_t bpm;
        float multiplier;
        std::uint64_t transportRevision;
        std::int64_t streamEnd;
        std::array<float,2> value{};
    };
    std::array<std::optional<StopEndpoint>,2> stopEndpointToObserve_{};
    mutable std::array<std::optional<StopEndpoint>,2> observedStopEndpoint_{};
    std::uint32_t stopCaptureBpm_ = 0;
    std::int32_t stopCaptureFrames_ = 0;
    std::uint64_t stopCaptureRevision_ = 0;
    std::int64_t stopCaptureStreamEnd_ = -1;
};

} // namespace adi::engine
