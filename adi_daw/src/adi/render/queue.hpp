// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/engine/session.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/render/normalization.hpp"
#include "adi/media/publish_file.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace adi::render {
class HeavyJobLease;
using JobId = std::uint64_t;
enum class JobState { Pending, Running, Completed, Failed, Cancelled };
// Single-delivery policies. Replace binds the requested ordinary file at
// preflight; an absent endpoint uses atomic no-clobber publication instead.
enum class Collision { Fail, Increment, Replace };
enum class PcmContainer { Wav, Aiff, Flac, Mp3 };
[[nodiscard]] const char* pcmSuffix(PcmContainer);

// ADR-0071/0205: application job state, never project operations. This first
// runner exports direct wet sources as WAV, or NI Stems through niStems. Noise
// shaping, dry processing and isolated through-master stems need support. Normalization
// captures the selected source once and verifies the final encoded WAV.
struct Source {
    std::int64_t trackId = 0; // zero selects the project's master at render start
    engine::OfflineTap tap = engine::OfflineTap::PostFader;
};
enum class OfflineAdmission { Foreground, Background };
// SC-691: whether a track is armed as its Arm button shows it.
using ShownArm = std::function<bool(const rows::Track&)>;
// SC-697: each track's name as its header shows it, by id. A track not in it is named as stored.
using ShownNames = std::map<std::int64_t, std::string>;
// Name live hardware outputs and monitored inputs that feed the requested taps.
// The same dependency check applies to foreground and background renders. An audio track on Monitor Auto
// counts when `armed` says so; without it, the stored arm, which ignores the Arm button's switch.
// Each track is named as `shown` holds it.
[[nodiscard]] std::string offlineAdmissionError(const rows::Model&, std::span<const Source>,
                                                 OfflineAdmission = OfflineAdmission::Foreground,
                                                 const ShownArm& armed = {}, const ShownNames& shown = {});
// The same check with each track armed as the session shows it on the Arm button (Session::buttonArmed).
// An arm that only follows the selection (Auto-arm on select) never refuses (SC-700).
[[nodiscard]] std::string offlineAdmissionError(const engine::Session&, std::span<const Source>,
                                                 OfflineAdmission = OfflineAdmission::Foreground,
                                                 const ShownNames& shown = {});
// ADR-0270 d2, before an export starts: the plug-ins the playing engine could not load that the chosen
// sources would play through, by name. The export leaves each out, as playback does (SC-395); the same
// filter the render applies when it says so afterwards.
[[nodiscard]] std::vector<std::string> unavailableForExport(const engine::Session&, std::span<const Source>);
// SC-689, before an export starts: the racks that cannot play yet (a Drum Rack in a song without its
// storage, a MIDI Effect Rack) on the tracks the chosen sources play, by name. Playback skips each with
// its chains, and the export leaves it out the same way.
[[nodiscard]] std::vector<std::string> unplayableForExport(const engine::Session&, std::span<const Source>);
struct Encoding {
    audio::WavFormat format = audio::WavFormat::Pcm24;
    audio::WavDither dither = audio::WavDither::Triangular;
    // Mixed with the stable enqueue ordinal. Retry is reproducible; different
    // jobs get separate streams. Float32 ignores dither without adding noise.
    std::uint64_t ditherSeed = 0;
};
struct NiStem {
    Source source;
    std::string name;
    std::string color; // optional #RRGGBB, NI metadata, never a Live palette index
};
struct NiStems {
    std::vector<NiStem> stems; // one to four direct wet sources; unused slots silent
    std::uint32_t bitRate = 256000; // per stereo track, one codec setting for all five
};
struct Job {
    std::filesystem::path project;
    std::filesystem::path directory;
    std::string nameTemplate = "{project} - {track}"; // extension added by the runner
    std::int64_t beginSample = 0;
    std::int64_t endSample = 0; // exclusive, at session.sampleRate
    engine::SessionSpec session;
    Source source;
    // A single cycle marker overrides begin/end, resolved when the job starts.
    // Independent jobs are not ADR-0070's continuous gapless region batch.
    std::optional<std::int64_t> regionId;
    Encoding encoding;
    std::optional<NiStems> niStems = {};
    Normalization normalization{};
    Collision collision = Collision::Fail;
    // The complete literal WAV filename chosen by the single-export save
    // dialog. It includes .wav, bypasses templates, and uses Fail or Replace.
    std::optional<std::string> exactWavFilename;
    PcmContainer container = PcmContainer::Wav;
    // The complete literal filename from a single PCM delivery's save dialog.
    std::optional<std::string> exactPcmFilename;
    // SC-479: the device rows the playing engine has loaded when Export is
    // pressed. The export loads its own instances; one of these it cannot
    // load a second time stops the export and is named, because leaving it
    // out would make the file differ from what plays. Foreground export may
    // bypass a row missing in playback after warning the caller (SC-395).
    std::vector<std::int64_t> playingDevices{};
};

// SC-479: the revision an export renders, taken on the project's owner when
// Export is pressed. Every job of that export (each track of a batch) renders
// this one copy, so an edit made while the export runs reaches the song and
// never the files. The copy is a hidden file beside the project, so its media
// resolve exactly as the project's do; it is removed when the last holder lets
// go of it. Taking it reads the whole project file once.
// The copy is held under a shared lease while it lives. A copy that an export
// left when it never ended (the app was killed, the power went) is held by
// nobody; the next capture in that folder removes it.
class PinnedProject {
public:
    // Throws when no copy can be made; nothing is left behind then.
    [[nodiscard]] static std::shared_ptr<const PinnedProject> capture(Store& live);
    ~PinnedProject();
    PinnedProject(const PinnedProject&) = delete;
    PinnedProject& operator=(const PinnedProject&) = delete;
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
private:
    explicit PinnedProject(std::filesystem::path path) : path_(std::move(path)) {}
    std::filesystem::path path_;
    std::shared_ptr<media::ProjectFileLease> lease_;
};
struct PublicationReport {
    bool durabilityConfirmed = false;
    bool usedFallback = false;
    std::string warning;
};
struct StageCleanupFailure {
    std::filesystem::path directory;
    std::error_code error;
};
struct NameContext {
    std::string project, track, group, bpm;
    std::uint64_t counter = 1;
    std::string region = "";
};
struct RenderSnapshot {
    // Zero represents the captured SQL NULL head before any journal operation.
    // An absent Result::snapshot, not zero, means the snapshot is unavailable.
    std::int64_t journalHead = 0;
    Source source; // resolved track ID (including the actual Main ID), and tap
    std::int64_t beginSample = 0, endSample = 0; // resolved output range, exclusive end
    double sampleRate = 0;
    std::optional<std::int64_t> regionId{};
    NameContext names; // the values used to resolve this output's name
};
struct MediaReference {
    std::int64_t clipId = 0, mediaId = 0;
    std::filesystem::path selectedPath;
    std::string storedBlake3;
    // Null means the legacy row does not contain a comparable 64-digit digest.
    std::optional<bool> matchesStored{};
    friend bool operator==(const MediaReference&, const MediaReference&) = default;
};
struct MediaIdentity {
    std::filesystem::path path;
    media::FileIdentity nativeIdentity{}; // run-local alias/rebinding check, not a portable digest
    std::string blake3AtStart;
    std::optional<std::string> blake3BeforePublication{};
    std::vector<MediaReference> references;
};
struct MediaVerification {
    // Covers this generation's external audio-clip inputs, not plugin samples.
    // One identity per resolved file, even when many clips/media rows use it.
    std::vector<MediaIdentity> identities;
    bool startComplete = false;
    bool publicationVerified = false;
};
struct ReplacementBinding {
    std::filesystem::path target;
    std::optional<media::FileIdentity> existing{};
    std::string blake3; // Detect in-place edits as well as changed native identity.
    std::vector<std::string> foldedNames; // Exact spellings in the colliding set.
};
struct Result {
    JobState state = JobState::Pending;
    std::filesystem::path output;
    std::uint64_t framesWritten = 0;
    std::string error;
    std::optional<NormalizationReport> normalization{};
    // Absent means no successful publication. A warning never changes Completed
    // to Failed; durability is distinct from verified publication.
    std::optional<PublicationReport> publication{};
    // Captured inside the same read transaction as the graph and output names.
    // May exist on a later failed/cancelled attempt; it does not mean published.
    std::optional<RenderSnapshot> snapshot{};
    // NI's actual supplied stems, in stream order; unused silent slots have no
    // project source. Main is snapshot above. All share its revision and range.
    std::vector<RenderSnapshot> stemSnapshots{};
    // External input verification for the final WAV or NI delivery. Empty
    // identities plus both flags true means no external clip inputs.
    std::optional<MediaVerification> mediaVerification{};
    // A private staging directory could not be completely removed. Delivery
    // already committed, if any, and the primary state and error still stand.
    std::optional<StageCleanupFailure> stageCleanup{};
    // Present only for explicit Replace, including an absent preflight target.
    // This is a run-local observation, not a reservation or reusable permission.
    std::optional<ReplacementBinding> replacement{};
    // A foreground render can play past a device that was already unavailable.
    std::vector<std::string> warnings{};
    bool projectStale = false;
    // Public job receipt text from admission checks. Contains authored names
    // and fixed messages only. Full diagnostics stay in error.
    std::string admissionError{};
};
struct Entry { JobId id = 0; Job job; Result result; };
struct RunMember {
    JobId id = 0;
    bool started = false;
    bool removedBeforeStart = false;
    JobState state = JobState::Pending;
    std::optional<Job> job{};
    bool jobCapturedAtStart = false;
    std::optional<Result> result{};
};
struct RunReport {
    std::size_t plannedCount = 0;
    // Best-effort copies cannot fail a render or interrupt queue controls.
    // False means some report fields/members could not be copied.
    bool captureComplete = true;
    std::vector<RunMember> members;
};
// Caller-owned serialization/persistence; no sidecar is written by the queue.
// May throw (allocation, invalid UTF-8). Never changes queue or output state.
// Version 1 captures requested values plus available resolved revision/results;
// external clip-media identities are captured when available.
[[nodiscard]] std::string serializeRunManifest(const RunReport&);
// Strict brace expansion, {{ / }} for literals; returns one portable filename
// component without an extension. Unknown/malformed tokens and empty names throw.
[[nodiscard]] std::string resolveName(const std::string&, const NameContext&);
// A filename (UTF-8, one component) as the renderer compares names for a clash: Unicode composition and case
// folding (utf8proc STABLE + COMPOSE + CASEFOLD), so "Straße.wav" and "STRASSE.wav" are one name. Only for
// comparing; throws on invalid UTF-8.
[[nodiscard]] std::string foldedFileName(std::string_view);
// Check the 200 UTF-8 byte budget on the final filename component, after
// resolveName's escaping and the actual output format's complete suffix.
// Does not rename, truncate or otherwise change the resolved component.
void validateOutputName(const std::filesystem::path&);
namespace detail { struct DeferredDelivery; }
struct Control {
    std::stop_token stop;
    // Work in sample frames; NI Stems spans five encoded streams.
    std::function<void(JobId, std::uint64_t written, std::uint64_t total)> progress;
    // Called between blocks on the host owner.
    std::function<void()> serviceHost;
    // Per-call, off-callback diagnostic hooks; only the final user output.
    media::PublishHooks publicationHooks{};
    // Synchronously execute on the host owner, including shutdown after a
    // cancelled job. Without it the caller is the owner. Rendering always
    // processes on the caller's thread and never overlaps an owner action.
    std::function<void(std::function<void()>)> onHost{};
    // WAV work fraction, including preroll and normalization. 1.0 means the
    // delivery has been published. The written-frame callback above is separate.
    std::function<void(JobId, double)> wavProgress{};
    // An already pinned batch source. The Job keeps its authored project path.
    std::shared_ptr<const PinnedProject> pinnedProject{};
    OfflineAdmission offlineAdmission = OfflineAdmission::Foreground;
    // SC-697: the tracks as their headers show them, for the check before a render.
    ShownNames shownNames{};
    // Called on the render worker before it starts PCM for a delivery.
    // Foreground export may bypass an unavailable device after reporting it
    // here. With no observer a missing participating device fails admission.
    std::function<void(const std::string&)> onWarning{};
    // Optional application admission held through worker and owner completion.
    // The caller passes its cancellation token in stop or bridges the tokens.
    std::shared_ptr<HeavyJobLease> heavyJob{};
    // Optional background result admission before the final file publication.
    std::function<bool(JobId, const RenderSnapshot&)> revisionCurrent{};
    detail::DeferredDelivery* deferredDelivery{}; // internal Queue run ownership
};
[[nodiscard]] Result renderMasterWav(Job, engine::DeviceLoader,
                                    Control = {}, JobId = 0,
                                    std::uint64_t counter = 1);
[[nodiscard]] Result renderWav(Job, engine::DeviceLoader,
                              Control = {}, JobId = 0,
                              std::uint64_t counter = 1);

[[nodiscard]] Result renderNiStems(Job, engine::DeviceLoader, Control = {},
                                    JobId = 0, std::uint64_t counter = 1);
void validateNiStems(const Job&);
namespace detail {
struct Cancelled {};
// Acquire a single managed render, or continue an already admitted job.
// Call before opening source/destination files or handing work to the host.
void admitHeavyRender(Control&, const char* label);
// Offline cleanup runs on the owner even after cancellation.
void destroyOfflineSession(engine::Session*, const Control&);
// The caller pins the read-only store through every owner turn. The model
// hook runs after rows are read and before loading any SDK instances.
void loadOfflineSession(engine::Session&, const Store&, engine::DeviceLoader, engine::SessionSpec,
                        const Control&, const std::function<void(const engine::Session&)>& afterModel = {});
// NI binds its final delivery after Main metadata/name resolution, before any
// Main audio is processed. Ordinary callers use renderWav without this hook.
Result renderWavPrepared(Job, engine::DeviceLoader, Control, JobId, std::uint64_t,
                        const std::function<void(const Result&)>&);
void discardStage(std::filesystem::path&&, std::optional<StageCleanupFailure>&) noexcept;
void retainIntermediateMedia(Result& delivery, Result& intermediate);
void publishVerifiedOutput(const std::filesystem::path& stage, Result&, const Control&,
                           const char* collisionMessage, JobId = 0);
void deliverStagedOutput(const std::filesystem::path& source, std::filesystem::path& stage,
                         Result&, const Control&, const char* collisionMessage, JobId, bool wav = false);
// Select once before rendering/encoding the final delivery. Increment inserts
// " (2)", " (3)", ... before the complete suffix. Never renumbers at publication.
// Compare complete filenames with pinned Unicode composition/case folding,
// plus native lookup for aliases. Fail/Increment use one candidate inventory.
// The caller sets result.output to its original complete filename first.
// Replace separately binds the requested ordinary file and collision spellings;
// absent targets retain no-clobber behavior, fold-only alternate names refuse.
void prepareOutput(Result&, Collision, const char* suffix, const char* collisionMessage,
                   const DeferredDelivery* = nullptr);
// Shared WAV/NI commit point. Allocate warning storage before publication;
// recheck folded collisions first. Replace also checks its preflight identity
// and contents under the exclusive lease. No cross-process namespace CAS or
// folded-name reservation is claimed; see ENGINE-EXPORT-QUEUE.md.
// nothing after successful publication can throw and turn it into Failed.
void publishOutput(const std::filesystem::path& stage, Result&, media::PublishHooks,
                   const char* collisionMessage, const std::function<void()>& beforePublish = {});
}

// Single-owner synchronous queue. The caller chooses its execution thread;
// snapshots are independent values for posting to a UI. No callback runs on an
// audio driver. A running job is immutable; callbacks may edit pending jobs.
struct QueueObserver {
    // At the job's start, return its individual stop token. No token means
    // the producer cancelled the pending job, so it is removed without rendering.
    std::function<std::optional<std::stop_token>(JobId)> start;
    // The renderer has settled and any successful publication already happened.
    // In cancellable multi-job runs successful renders settle at batch delivery.
    // Observers run on the queue owner and may not mutate the queue.
    std::function<void(JobId, const Result&)> finished;
    // Resolve an already captured batch snapshot, or fail this member.
    std::function<std::shared_ptr<const PinnedProject>(JobId)> pinnedProject{};
};

class Queue {
public:
    JobId add(Job);
    bool update(JobId, Job);
    bool remove(JobId);
    bool retry(JobId); // only Failed/Cancelled, never silently rerender completed files
    [[nodiscard]] std::vector<Entry> snapshot() const { return jobs_; }
    // Valid until the next run/destruction; copy it for longer retention.
    // Unstarted run members remain Pending in the queue (not Cancelled).
    [[nodiscard]] const RunReport& lastRun() const noexcept { return lastRun_; }
    void run(engine::DeviceLoader = {}, Control = {}, const QueueObserver& = {});
private:
    std::vector<Entry> jobs_;
    JobId next_ = 1;
    bool running_ = false;
    RunReport lastRun_;
};
} // namespace adi::render
