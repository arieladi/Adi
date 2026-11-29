// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/clip_playback.hpp"
#include "adi/media/publish_file.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace adi::engine {

struct LaunchPagedSource {
    std::int64_t clip = 0, sourceTrack = 0;
    std::int64_t firstFrame = 0, loopBeginFrame = 0, loopEndFrame = 0;
    std::int64_t endFrame = 0;
    bool warmPhysicalWindow = false, keepPhysicalStartWarm = false;
    // An inferred attachment must match the opened native file before priming.
    std::optional<std::uint64_t> nativeFileFrames{};
    bool legato = false;
    // The independently sampled saved source, also checked against the opened WAV at prime.
    std::optional<media::FileRevision> rawRevision{};
    bool retainRawFollowWindow = false;
};

/// One paged player for a published collection of unrolled slot sources. A
/// source has a private track ID unique to its clip. The existing ClipPlayback
/// worker group serves every slot; the driver changes only a sample cursor and
/// a preallocated planar buffer. The graph's serial source path owns read().
class LaunchPagedAudio {
public:
    LaunchPagedAudio(std::shared_ptr<const ClipProject>, std::span<const LaunchPagedSource>,
                     std::uint32_t sampleRate,std::int32_t channels,std::int32_t maxFrames,bool certifyStreamingRaw);
    LaunchPagedAudio(const LaunchPagedAudio&) = delete;
    LaunchPagedAudio& operator=(const LaunchPagedAudio&) = delete;

    /// Owner/worker before publication. Each first/loop phase must be warm at
    /// admission. No Store or future file callback survives into the driver.
    [[nodiscard]] bool prime(std::chrono::milliseconds timeout = std::chrono::seconds(10));
    [[nodiscard]] bool matchesFormat(std::uint32_t rate, std::int32_t channels, std::int32_t blockFrames) const noexcept {
        return sampleRate_ == rate && channels_ == channels && blockFrames_ == blockFrames;
    }
    [[nodiscard]] bool hasClip(std::int64_t clip) const noexcept;
    [[nodiscard]] std::int64_t firstFrame(std::int64_t clip) const noexcept;
    [[nodiscard]] std::int64_t nativeRawEnd(std::int64_t clip) const noexcept; // owner only
    /// Owner only. Normal pager reuse requires the same observed revision.
    /// Native WAVs also verify the parsed and currently opened stream.
    [[nodiscard]] bool canReuseSavedRaw(std::int64_t clip, const media::FileRevision&) const;
    /// The owner primed this reader with an independently verified native WAV revision.
    [[nodiscard]] bool hasPreparedNativeRawRevision(std::int64_t clip) const noexcept;
    [[nodiscard]] bool currentNativeRawRevision(std::int64_t clip, const media::FileRevision&) const;
    /// Owner only. Both output-rate readers must have parsed the same original opened WAV.
    [[nodiscard]] bool samePausedRateBacking(std::int64_t clip,const LaunchPagedAudio& next) const;
    /// An existing decoded cache lease must not acquire a new source revision.
    [[nodiscard]] bool convertedRawRevisionChanged(std::int64_t clip,
                                                   const std::optional<media::FileRevision>&) const;
    [[nodiscard]] bool coversNativeStart(std::int64_t clip,std::int64_t newStart) const noexcept; // owner only
    [[nodiscard]] std::int32_t latencySamples(std::int64_t clip) const noexcept;
    /// Owner query after prime for a newly published worker-backed bank.
    [[nodiscard]] bool allWorkerPhasesPrimed(std::int64_t clip) const noexcept;
    /// Owner-side check against the opened worker source, including decoded media.
    [[nodiscard]] bool workerSourceRateMatches(std::int64_t clip) const noexcept;
    /// A published raw slot that admitted its entire physical window.
    [[nodiscard]] bool allPhysicalPhasesPrimed(std::int64_t clip) const noexcept;
    /// Immutable after publication. Ordinary streaming pages cannot prove
    /// coverage because subsequent worker requests can recycle them.
    [[nodiscard]] bool retainsRange(std::int64_t clip, std::int64_t first, std::int64_t end) const noexcept;
    struct RawFollowWindow { std::int64_t start, head, end; };
    /// Published only after the complete raw source window is primed from its checked native WAV.
    [[nodiscard]] std::optional<RawFollowWindow> retainedRawFollowWindow(std::int64_t clip) const noexcept;
    [[nodiscard]] bool hasCheckedStreamingRawPages(std::int64_t clip) const noexcept;
    [[nodiscard]] ClipPlayback::RawCue reserveCheckedRawCue(std::int64_t clip,std::int64_t frame,
                                                           std::int32_t frames) noexcept;
    /// Driver only. Queue an idle clip's upcoming source phase while keeping
    /// its ordinary start and loop head in the same bounded worker request.
    void prefetch(std::int64_t clip, std::int64_t firstFrame) noexcept;

    /// Driver only. A successful reservation pins the initial physical cue
    /// and any first wrap across scheduling and overlay until releaseCue().
    /// By default a cold cue queues the worker. A ready-only check does not
    /// request pages, and a refused gesture leaves the outgoing run intact.
    /// A held Repeat also protects a return to saved Start at the first lap.
    [[nodiscard]] bool reserveCue(std::int64_t clip, std::int64_t frame, std::int32_t frames,
                                  bool requestAhead = true, bool repeatAtEnd = false) noexcept;
    struct WorkerRepeatCue {
        std::int32_t inheritedFrames;
        std::int32_t savedStartFrames;
    };
    // Output-frame head and wrap offsets measured from the inherited cue.
    struct WorkerLoopCue {
        std::int64_t sourceHead;
        std::span<const std::int64_t> wrapOffsets;
        std::int64_t firstWrap = 0;
        std::int64_t integralLapFrames = 0;
    };

    /// Driver only. Pin the already requested aligned PCM and, if this
    /// callback can wrap, the loop head. Prepare a held Repeat's saved Start
    /// as read-ahead, and lease it too if the retrigger is in this callback.
    [[nodiscard]] bool reserveWorkerCue(std::int64_t clip, std::int64_t frame, std::int32_t frames,
                                        bool includeLoopHead, std::optional<std::int64_t> restartFrame = {},
                                        bool restartInBlock = false,
                                        std::optional<WorkerLoopCue> loopCue = {},
                                        std::optional<WorkerRepeatCue> repeatCue = {}) noexcept;
    void releaseCue(std::int64_t clip) noexcept;

    /// Driver only. Missing pages emit silence and report the normal reader
    /// underrun count. Planar channels remain valid until the next read.
    [[nodiscard]] bool read(std::int64_t clip, std::int64_t firstFrame,
                            std::int32_t frames, bool allowLoop = true) noexcept;
    [[nodiscard]] std::span<const float> channel(std::int32_t channel) const noexcept;
    [[nodiscard]] std::uint32_t underrunSamples() const noexcept;
    [[nodiscard]] std::uint64_t pageBytesCeiling() const noexcept { return pages_.pageBytesCeiling(); }
    [[nodiscard]] const std::vector<std::string>& problems() const noexcept;
    void setRequestSnapshotProbeForTest(const ClipPlayback::RequestSnapshotProbeForTest* probe) noexcept {
        pages_.setRequestSnapshotProbeForTest(probe);
    }

private:
    struct Entry {
        LaunchPagedSource source;
        Node* playback;
        std::int32_t latency;
        bool primesAllPhases;
        std::optional<ClipPlayback::SampleRange> retained{};
        bool preparedNativeRawRevision = false, checksStreamingRawPages = false;
    };
    [[nodiscard]] const Entry* find(std::int64_t clip) const noexcept;
    Transport clock_;
    ClipPlayback pages_;
    std::vector<Entry> sources_;
    std::vector<float> output_;
    std::vector<std::string> problems_;
    std::int32_t channels_, blockFrames_, readFrames_ = 0;
    std::uint32_t sampleRate_;
};

} // namespace adi::engine
