// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/engine/realize.hpp"
#include "adi/engine/transport.hpp"
#include "adi/store_rows.hpp"
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <utility>
#include <vector>
namespace adi { class Store; }
namespace adi::groove { struct Pool; }
namespace adi::audio { class ProgressiveDecoder; enum class PitchCompareSide; }
namespace adi::engine {
struct ClipProject;
struct AutomationLaneProgram;
struct NoteExpressionsRead;
struct TempoMap;
class LaunchAudioRuntime;
class LaunchAudioProject;
struct ClipMediaSource {
    std::int64_t clipId = 0, mediaId = 0;
    std::filesystem::path path;
    std::string storedBlake3;
};
// Read the media hints and immutable rows off the callback. No Store survives.
std::shared_ptr<const ClipProject> readClipProject(const Store&, const rows::Model&, bool readSession = false, double rate = 48000.,
                                                   const std::set<std::int64_t>* overridden = nullptr);
/// Render editable fades into a private, native-rate copy of an unwarped one-shot source.
/// The original source layout, gain, channels, trim and direction remain editable.
void writeClipFadesIntoSource(const rows::Clip&, const rows::AudioClip&, const TempoMap&,
                              const std::filesystem::path& source, const std::filesystem::path& output,
                              std::stop_token = {});
/// Explicitly flatten one Arrangement placement through its clip playback only.
void renderClipFadesIntoAudio(const Store&, const rows::Model&, const rows::Clip&, const rows::AudioClip&,
                              const std::filesystem::path& source, const std::filesystem::path& output,
                              std::uint32_t sampleRate, std::stop_token = {});
[[nodiscard]] bool sameLaunchSource(const ClipProject&, const ClipProject&) noexcept;
[[nodiscard]] bool launchFilesCurrent(const ClipProject&);
const groove::Pool& clipGrooves(const ClipProject&) noexcept;
// Aliases the compiled program so its curve slices stay alive with reused MIDI sources.
// An overridden lane supplies only the manual default. An absent lane returns null.
std::shared_ptr<const AutomationLaneProgram> clipGrooveAmount(const ClipProject&) noexcept;
std::optional<std::int64_t> clipGrooveAmountLane(const ClipProject&) noexcept;
void detectGrooveOverride(const ClipProject* before, const ClipProject* after,
                          const std::set<std::int64_t>& writing, std::set<std::int64_t>& overridden);
std::shared_ptr<const ClipProject> reprojectClipGrooves(const std::shared_ptr<const ClipProject>& base,
                                                       const rows::Model& playbackModel, double rate,
                                                       const std::set<std::int64_t>& overridden);
const NoteExpressionsRead& clipNoteExpressions(const ClipProject&) noexcept;
bool sameStoredLaunchSources(const ClipProject&, const ClipProject&);
bool sameStoredWarpSource(const ClipProject&, const ClipProject&, std::int64_t clip);
inline constexpr std::uint64_t kSessionResidentPcmBudget = std::uint64_t{256} << 20;
struct StoredLaunchPageReuse {
    const ClipProject* source = nullptr;
    const LaunchAudioProject* bank = nullptr;
};
/// Owner-only. A scene handover can supply a flat clock for prepared media
/// and warm the native sources that may inherit an arbitrary source phase.
/// Cold start-window admission for long pinned media is only for a fresh incarnation.
std::shared_ptr<const LaunchAudioProject> prepareStoredLaunchProject(const ClipProject&, const TempoMap&,
    std::uint32_t rate, std::uint16_t channels, std::int32_t maxFrames,
    std::uint64_t incarnation, std::vector<std::string>& problems,
    std::uint64_t residentBudget = kSessionResidentPcmBudget, std::optional<double> preparedBpm = {},
    std::span<const std::int64_t> warmWarpClips = {}, StoredLaunchPageReuse priorPinnedPages = {},
    bool allowColdPinnedPages = false);
/// Each retained scene period needs a fixed audio projection on its own clock.
std::shared_ptr<const LaunchAudioProject> prepareStoredLaunchHistoryBank(const ClipProject&, const TempoMap&,
    std::uint32_t rate, std::uint16_t channels, std::int32_t maxFrames, std::uint64_t incarnation,
    std::vector<std::string>& problems, std::uint64_t residentBudget);
class ClipPlayback {
public:
    enum class WarpPlayback { Streaming, Prepared, NativePages, AlignedR3 };
    ClipPlayback(std::shared_ptr<const ClipProject>, Transport&, double rate, std::int32_t channels,
                 std::int32_t maxFrames, audio::ProgressiveDecoder* = nullptr, bool synchronousReads = false,
                 WarpPlayback = WarpPlayback::Streaming, bool automaticFades = false);
    ~ClipPlayback();
    ClipPlayback(const ClipPlayback&) = delete;
    ClipPlayback& operator=(const ClipPlayback&) = delete;
    std::vector<Node*> sourcesFor(std::int64_t trackId);
    [[nodiscard]] static constexpr std::int32_t readAheadFrames(std::uint32_t rate) noexcept {
        return static_cast<std::int32_t>((std::uint64_t{16384} * rate + 47999) / 48000);
    }
    /// Driver-only lookahead for an idle source. Each candidate is a physical
    /// source window. Queue pages with the same worker used by playback.
    static void prefetchSource(Node&, std::span<const Transport> candidates) noexcept;
    /// Driver only. One private source, reserving every page read by the first
    /// render window. Releases partial admission on refusal.
    [[nodiscard]] static bool reserveSource(Node&, const Transport&, std::int32_t frames) noexcept;
    static void releaseSource(Node&) noexcept;
    /// Owner only, before publication. Keep a private physical slot's
    /// Start in the same bounded request as the running reader.
    static void keepSourceStartWarm(Node&, std::int64_t firstFrame) noexcept;
    /// Owner-side R3 delay for a private source bank whose PCM is aligned.
    [[nodiscard]] std::int32_t warpLatencyFor(std::int64_t trackId) const noexcept;
    using SampleRange = std::pair<std::int64_t, std::int64_t>;
    /// Owner-side half-open Arrangement extents from the prepared clip clock.
    [[nodiscard]] std::vector<SampleRange> arrangementRanges(std::int64_t track) const;
    /// Owner only, before priming or publishing this source generation.
    void useMonitoredInput(std::int64_t track) noexcept;
    /// Owner only, before publishing. A launched track still needs a source
    /// when it has no Arrangement clips. Share matching delay history with
    /// the previous generation without inspecting the driver's PCM.
    void attachLaunchAudio(std::int64_t track, std::shared_ptr<const LaunchAudioRuntime>,
                           bool createIfMissing = true, const ClipPlayback* previous = nullptr);
    /// Owner only, before publishing. The span object outlives rendering of this
    /// generation. Its sorted IDs are set by the driver before rendering each slice.
    void muteWhileRecording(std::int64_t track, const std::span<const std::int64_t>& recordingTracks) noexcept;
    // Includes notices for clips that use prepared Warp audio.
    const std::vector<std::string>& problems() const noexcept;
    // Source errors for Session's export, Freeze and analysis preflight.
    [[nodiscard]] std::span<const std::string> fatalProblems() const noexcept;
    // This clip was dropped while preparing the generation or its reader failed.
    [[nodiscard]] bool clipUnavailable(std::int64_t clipId) const noexcept;
    // Whether this clip's audio file could not be opened or used. Clip settings
    // that the engine cannot play have separate diagnostics in problems().
    bool mediaUnavailable(std::int64_t clipId) const noexcept;
    // The owner polls terminal reader failures without blocking on preparation.
    // Reports whether this generation has new diagnostics to publish.
    bool pollDecodeProblems();
    void appendPlaybackProblems(std::vector<std::string>&) const;
    // A clip whose source file is absent already contributes silence.
    void appendExportBlockingProblems(std::vector<std::string>&) const;
    // Off-callback owner view of the external files successfully selected
    // by this generation, including Session's frozen-source substitutions.
    // Names the original input to decode/warp, not a second media resolver or
    // a promise about plugin-owned samples. Muted/unopened clips are absent.
    // Immutable for this generation's lifetime; callback use returns empty.
    [[nodiscard]] std::span<const ClipMediaSource> externalSources() const noexcept;
    /// Owner-only check of the original native-rate WAV reader.
    [[nodiscard]] bool readsNativePcm(std::int64_t clipId) const noexcept;

    // Off-callback owner controls. One edited clip can be compared at a time
    // in this source generation. Preparation leaves an existing comparison
    // intact on failure. Both sides use the live Arrangement transport.
    bool preparePitchComparison(std::int64_t clipId, audio::PitchCompareSide initial,
                                std::string& error, std::uint32_t crossfadeFrames = 0,
                                std::stop_token stop = {});
    bool selectPitchComparison(std::int64_t clipId, audio::PitchCompareSide) noexcept;
    void endPitchComparison();
    void collectPitchComparisons();
    // Offline/test driver support ONLY, between callbacks: request the next
    // block and wait for disk. Session::process NEVER calls this.
    bool prime(std::chrono::milliseconds timeout = std::chrono::seconds(10), std::stop_token stop = {});
    // Wait for preparation independently of the page-read timeout. Offline
    // renders use this before reading their first block of a cold Warp or pitch-edited clip.
    bool waitForWarp(std::stop_token stop = {}) const;
    // Owner only, BEFORE publishing a candidate source generation: request and
    // wait for the pages selected by an immutable, owner-owned transport value.
    // Unlike prime(), this never reads the live driver Transport. Construct the
    // value from captured sample/loop state; copying a running Transport on the
    // owner is not safe. Do not process this candidate concurrently: its request
    // slots have one producer. False on callback use, read failure, or timeout;
    // the caller must retain its previous graph on failure. Live edits can
    // request pages without waiting for Warp jobs that are still preparing.
    // keepWaiting can cancel an unpublished candidate on the owner thread.
    bool primeAt(const Transport& snapshot,
                 std::chrono::milliseconds timeout = std::chrono::seconds(10),
                 bool waitForPendingWarp = true, const std::function<bool()>& keepWaiting = {});
    // Prime two possible adoption positions under one request, e.g. the
    // current position and a retimed loop head. Refuses if their combined
    // page set cannot fit the existing bounded page slots.
    bool primeAt(const Transport& snapshot,const Transport& alternate,
                 std::chrono::milliseconds timeout = std::chrono::seconds(10),
                 bool waitForPendingWarp = true, const std::function<bool()>& keepWaiting = {});
    /// Owner, before publishing a private paged source bank. Admit just this
    /// private track's initial/loop window without replacing other requests.
    /// An unrolled Legato source can retain its whole reachable range if it
    /// fits the existing page slots, starting at retainFromFrame.
    bool primeTrackAt(std::int64_t track, const Transport& first, const Transport& loop,
                      std::chrono::milliseconds timeout, std::optional<std::int64_t> retainFromFrame = {});
    // Prime the entire bounded physical window of a private one-shot source.
    bool primeTrackWindow(std::int64_t track, const Transport& first, std::int32_t frames,
                          std::chrono::milliseconds timeout);
    /// Owner query after successfully priming a private unrolled clip.
    [[nodiscard]] std::optional<SampleRange> retainedTrackRange(std::int64_t track) const noexcept;
    struct Readiness {
        std::function<bool(const Transport&,std::int32_t,bool)> check;
        explicit operator bool() const noexcept { return static_cast<bool>(check); }
        bool operator()(const Transport& transport,std::int32_t frames,
                        bool allowFailedSources=false) const noexcept {
            return check && check(transport,frames,allowFailedSources);
        }
    };
    // Owner-created query retained with the graph's source generation. Calling
    // it on the single audio driver requests read-ahead and checks only the
    // pages needed for the given frames, without allocation, waits or I/O.
    // A true result retains actual page reservations until rendering or a
    // superseding request. Partial/refused admission releases its reservations;
    // call immediately before rendering the same transport range.
    // The closure retains its source generation even after this wrapper dies.
    // Construction on the audio callback refuses with an empty function.
    enum class ReadinessScope { All, Delayed };
    [[nodiscard]] Readiness readiness(ReadinessScope = ReadinessScope::All) const;
    // Simulates an unavailable disk worker, without stopping the audio driver.
    void stallForTest(bool stall) noexcept;
    // Owner-thread test seam. Stop a replacement before it can fill its first page.
    inline static thread_local bool stallNewReadersForTest = false;
    struct RequestSnapshotProbeForTest {
        void* context = nullptr;
        void (*afterSnapshot)(void*,std::int64_t firstPage) noexcept = nullptr;
        void (*afterService)(void*) noexcept = nullptr;
        void (*beforePageClaim)(void*,std::int64_t oldPage,std::int64_t requestedPage) noexcept = nullptr;
        void (*afterPageClaimAttempt)(void*,std::int64_t oldPage,std::int64_t requestedPage,bool claimed) noexcept = nullptr;
    };
    // Deterministic worker-race tests only. The immutable probe and its context
    // must outlive this source generation's worker (including readiness holds).
    // All hooks run on the disk worker, never the audio callback.
    void setRequestSnapshotProbeForTest(const RequestSnapshotProbeForTest*) noexcept;
    std::uint32_t underrunSamples() const noexcept;
    std::uint32_t readErrors() const noexcept;
    [[nodiscard]] std::uint64_t peakResampleFramesForTest() const noexcept;
    [[nodiscard]] std::uint64_t pageBytesCeiling() const noexcept;
    // Off-callback owner snapshot of terminal asynchronous decode diagnostics.
    // Initial construction problems remain in problems().
    std::vector<std::string> decodeProblems() const;
private:
    friend struct LaunchWarpPageBank;
    friend class Session;
    bool awaitingPrime() const noexcept;
    void setAwaitingPrime(bool) noexcept;
    bool primeTargets(const Transport&,const Transport*,std::chrono::milliseconds,bool waitForPendingWarp,
                      std::stop_token stop = {}, std::optional<std::int64_t> track = {},
                      std::int32_t windowFrames = 0, const std::function<bool()>& keepWaiting = {});
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}
