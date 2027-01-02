// SPDX-License-Identifier: GPL-3.0-or-later
//
// The .adi store — create, open, close, and blob persistence. SPEC §2, §3, §11.
//
// This is the persistence layer and nothing else. It has no audio, no threads
// and no JUCE, and the audio thread never reaches it (ADR-0010). What it owns
// is the part of the format that is easy to get subtly wrong:
//
//   SPEC §2    application_id is verified before any table is trusted
//   SPEC §3.1  the pragmas a new file is created with
//   SPEC §3.2  local WAL and synchronized project journaling
//   SPEC §3.3  THE CLOSE POLICY -- a cleanly closed .adi is exactly ONE file
//   SPEC §11   a newer major schema opens read-only, never read-write
//   ADR-0009   one blob per editable object, never wider

#pragma once

#include "adi/blob.hpp"
#include "adi/media/publish_file.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace SQLite {
class Database;
}

namespace adi {
namespace media { struct FileIdentity; class ProjectFileLease; }
namespace plugin_editor_save { struct Image; }
class RackAutoSelect;
class Store;
struct OpRequest;
namespace ui { class ProjectDocument; }
namespace control { [[nodiscard]] std::string projectFileConsentBinding(const Store&); }
namespace freeze {
bool validated(Store&) noexcept;
void remember(Store&) noexcept;
void validate(Store&, bool source);
std::vector<std::int64_t> staleVolumeTracks(Store&);
bool liveControlsOutsideSources(Store&, std::span<const OpRequest>);
}
namespace detail {struct AppliedDomain; struct AppliedSourceAccess; void hardenProjectDatabase(SQLite::Database&) noexcept;}
namespace gesture::detail {struct Domain; struct DomainAccess; class NavigationPermit;}

// SPEC §2. 0x41444931 == 'ADI1'.
inline constexpr std::int32_t kApplicationId = 1094994225;
inline constexpr char kExportEditRefusal[] = "Wait for the export to finish before changing the project.";
inline constexpr char kProjectMoved[] = "The project moved while it was open. Reopen it from its new location.";
inline constexpr int kSchemaMajor = 1;
inline constexpr int kSchemaMinor = 34;   // 1.1: ADR-0136; 1.2: remarks (ADR-0131); 1.3: history snapshots (ADR-0128); 1.4: routes, agent requests (ADR-0146); 1.5: the plug-in panel (ADR-0154); 1.6: op clients and clocks (ADR-0161); 1.7: group summing (ADR-0174); 1.8: tuning systems (ADR-0178); 1.9: 44.1 kHz project default (ADR-0203 d18); 1.10: marker notes/prompts (N25); 1.11: split stereo pan (N12); 1.13: retained musical Warp fade domains; 1.14: track recording options; 1.15: return send taps (ADR-0203 d3); 1.16: local clip properties (N33); 1.18: whole-group freeze scope; 1.19: undo checkpoint (ADR-0203 d13); 1.20: content-addressed checkpoint rows (HI-02); 1.21: stored history baselines (HI-02); 1.22: device key taps (DEV-05/MX-24); 1.23: individual send taps (ADR-0245 d10); 1.24: the fade system's stored part: clip volume, Auto Fades, authored fade shapes (ADR-0272, ADR-0278); 1.25: Session View's data: scenes, clip slots, launch settings (TM-SV-02, ADR-0318 d12); 1.28: the MPE zone sent to a hardware MIDI output, optional keys of its channel_map (SC-406, ADR-0309 d6); 1.30: a clip's own Warp settings and its beat origin for Set 1.1.1 Here (SC-211, SC-210, TM-WT-02); 1.31: a track's Audio From another track or a plug-in output, and Audio To Sends Only or Ext. Out (SC-277, SC-331, ADR-0288, ADR-0292); 1.33: a MIDI clip's Bank, Sub-Bank and Program (SC-56, ADR-0299); 1.34: a clip's RAM flag (SC-219). 1.26, 1.27, 1.29 and 1.32 stay empty (ADR-0318 d12)
inline constexpr int kUserVersion = kSchemaMajor * 1000 + kSchemaMinor;
inline constexpr int kSessionSchemaUserVersion = 1025; // TM-SV-02: the first format that stores Session View (ADR-0278, ADR-0318 d12)
inline constexpr int kMidiMpeSchemaUserVersion = 1028; // SC-406: the first format whose MIDI output row may hold an MPE zone (ADR-0309 d6)
// ADR-0318 d12: numbers no format uses. A step is never written for them and
// no file carries them. tools/validate_schema.py has the same list as
// EMPTY_MINORS; adi_migrate_tests and check 9h compare the two.
inline constexpr std::array<int, 6> kEmptySchemaMinors{26, 27, 29, 32, 40, 49};
[[nodiscard]] constexpr bool emptySchemaMinor(int minor) noexcept {
    for (const int empty : kEmptySchemaMinors)
        if (empty == minor) return true;
    return false;
}
inline constexpr int kClipBeatOriginSchemaUserVersion = 1030; // SC-210, SC-211: the first format that stores a clip's beat origin and its own Warp settings (TM-WT-02)
/// The id of the essential marker org.adidaw.clip-warp/settings. No
/// allocator hands out 0: RowIds and the Session marker take ids above 0, and
/// SQLite gives a row with no id max(id)+1. Under 0 the marker leaves max(id)
/// as the song had it, so every id an edit gets is the one 1.28 gave, and a
/// saved inverse, a replayed edit or a copied row never meets the marker.
inline constexpr std::int64_t kClipWarpMarkerId = 0;
inline constexpr int kTrackRoutingSchemaUserVersion = 1031; // SC-277, SC-331: the first format that stores a track's Audio From and its Audio To mode (ADR-0288, ADR-0292)
/// The id of the essential marker org.adidaw.track-routing/audio_io. Every
/// 1.31 song already holds a row at id 0 or above: the 1.30 marker, or the
/// row of another tool it went below. A marker under -1031 therefore leaves
/// max(id) as it was, and every id an edit gets is the one 1.30 gave.
inline constexpr std::int64_t kTrackRoutingMarkerId = -1031;
inline constexpr int kScaleModeSchemaUserVersion = 1039; // SC-362, staged
inline constexpr int kTimeRulerSchemaUserVersion = 1038; // SC-361, staged
inline constexpr int kRecordQuantizeSchemaUserVersion = 1032; // SC-562, staged; 1.32 stays empty (ADR-0318 d12), so this table takes a free number when it lands (DF-E136, DF-E154)
/// SC-562's triplets are staged under 1.32, a number ADR-0318 d12 leaves
/// empty, so no format holds their table however far kSchemaMinor has passed
/// 1.32. They take a free number when they land (DF-E136, DF-E154).
inline constexpr bool kRecordQuantizeTripletsReleased =
    kUserVersion >= kRecordQuantizeSchemaUserVersion && !emptySchemaMinor(kRecordQuantizeSchemaUserVersion % 1000);
inline constexpr int kClipProgramSchemaUserVersion = 1033; // SC-56: the first format that stores a MIDI clip's Bank, Sub-Bank and Program; no marker (ADR-0299)
inline constexpr int kClipRamSchemaUserVersion = 1034; // SC-219: the first format that stores a clip's RAM flag; no marker, since a reader without it streams the same sound
inline constexpr int kClipModulationSchemaUserVersion = 1035; // SC-217, staged
inline constexpr int kGrooveSchemaUserVersion = 1036; // MI-05, staged
inline constexpr int kControllerLayoutSchemaUserVersion = 1037; // SC-242, staged
inline constexpr int kInfoTextSchemaUserVersion = 1041; // SC-367, staged
inline constexpr int kChainColorSchemaUserVersion = 1042; // SC-308, staged
inline constexpr int kRackChainMixSchemaUserVersion = 1043; // SC-303, staged
inline constexpr int kDrumRackSchemaUserVersion = 1044; // DEV-04, staged
inline constexpr int kNoteVariationSchemaUserVersion = 1045; // SC-230, staged
inline constexpr int kPanelAxesSchemaUserVersion = 1046; // SC-326, staged
inline constexpr int kMidiTrackOutputSchemaUserVersion = 1047; // SC-277, staged
inline constexpr int kDeviceMpeZoneSchemaUserVersion = 1048; // SC-406, staged
inline constexpr int kRackAutoSelectSchemaUserVersion = 1050; // SC-305, staged
inline constexpr int kCustomControllerLayoutSchemaUserVersion = 1051; // SC-242, staged
// Playback understands staged tables of later minors when a test installs their DDL.
inline constexpr int kPlaybackSchemaUserVersion =
    kUserVersion < kGrooveSchemaUserVersion ? kGrooveSchemaUserVersion : kUserVersion;
inline constexpr int kFadeSchemaUserVersion = 1024; // the first format that stores the fade system (ADR-0272, ADR-0278); its marker triggers leave min_reader at 0

enum class StoreError {
    Ok,
    AlreadyExists,   // create() on a path that exists -- never silently truncate
    CannotCreate,
    CannotOpen,
    ExclusiveAccessRequired,
    NotAnAdiFile,    // wrong application_id: a SQLite file, but not ours
    SchemaTooNew,    // newer major opened read-only, or a newer format refused for headless Apply
    SchemaCorrupt,
    SqlError,
    MigrationFailed, // an older 1.x file could not be upgraded; it is unchanged (ADR-0144)
    SyncJournalUnavailable, // the writable connection could not leave WAL safely
    MigrationBackupFailed, // the safety copy could not be published, so no upgrade ran
    ProjectFolderReadOnly, // SQLite requires journal files, but cannot create them here
    UnsupportedSchema, // no supported format major in the SQLite user_version
    Damaged,         // SC-165: SQLite's check found damaged pages; nothing was written to the file
};

const char* toString(StoreError);

// Discard a closed provisional project still owned by this launch, with no edits or recovery files.
bool discardUntouchedProject(const std::filesystem::path&, const media::FileIdentity&);

// ShareLibraryMedia still refuses an existing project. Only the collected
// audio may be reused by content or published under a different name.
enum class StoreFileCollision { Fail, ReplaceConfirmed, ShareLibraryMedia };

struct StoreFileResult {
    bool ok = false;
    std::string error;
    std::string warning;
};

struct ProjectBackup {
    std::filesystem::path path;
    std::int64_t createdUtc = 0; // microseconds
    media::FileRevision revision{};
    unsigned collisionIndex = 0;
    std::int64_t editSequence = 0; // latest committed project edit in the saved image
    [[nodiscard]] std::shared_ptr<media::ProjectFileLease> leaseForTrash() const;
};

namespace backup {
struct Job;
StoreFileResult prepare(Store&, std::int64_t, Job&);
StoreFileResult recover(const std::filesystem::path&, const std::filesystem::path&, std::stop_token);
}

enum class StoreSaveKind { copy, saveAs, firstSave, sessionCopy, templateInstance };
/// Backups and relocation preserve identity. Shared copies always remove private audit data.
enum class StoreCopyPolicy { share, shareWithUndo, preserve, projectTemplate };
enum class StoreSavePhase { copying, relocating, publishing };
struct StoreSaveProgress {
    StoreSavePhase phase = StoreSavePhase::copying;
    int pagesCopied = 0;
    int totalPages = 0;
};

/// One prepared save. The owner pins the source snapshot, a file worker writes
/// it, and the owner may then adopt the published copy for Save As.
class StoreFileSave {
public:
    using Progress = std::function<void(StoreSaveProgress)>;
    using ReplacementRename = decltype(media::ReplaceHooks::rename);
    StoreFileSave();
    ~StoreFileSave();
    StoreFileSave(StoreFileSave&&) noexcept;
    StoreFileSave& operator=(StoreFileSave&&) noexcept;
    StoreFileSave(const StoreFileSave&) = delete;
    StoreFileSave& operator=(const StoreFileSave&) = delete;

    // The optional rename probe uses the same seam as media::replaceFile.
    [[nodiscard]] StoreFileResult write(std::stop_token = {}, const Progress& = {},
                                        ReplacementRename = nullptr);
    /// Inspect after the file worker returns.
    [[nodiscard]] bool cancelled() const noexcept;
    /// Owner, after a refused adoption. When the only reason was that the project was written to
    /// after its snapshot was pinned, this returns the published copy's identity once. The copy
    /// stays playable while the owner prepares the same save again. Empty after any other refusal.
    [[nodiscard]] std::optional<media::FileIdentity> takeStaleCopy();
    /// File worker, after adoption. Folds the detached source's WAL.
    [[nodiscard]] std::string closeReplacedProject();

private:
    struct Data;
    std::unique_ptr<Data> data_;
    friend class Store;
    friend StoreFileResult backup::prepare(Store&, std::int64_t, backup::Job&);
    friend StoreFileResult backup::recover(const std::filesystem::path&, const std::filesystem::path&, std::stop_token);
};

/// An open `.adi`.
///
/// Non-copyable, non-movable: it owns a database handle and a close policy that
/// must run exactly once. Create it through `create()` or `open()`, which return
/// null on failure and set the out-parameter rather than throwing across the
/// API boundary — SQLiteCpp throws, and a format reader that lets those escape
/// makes every caller handle a vocabulary it did not choose.
class Store {
public:
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    /// Create a new project with its singleton project row at 44.1 kHz,
    /// before the first undoable edit. Fails if the path exists — overwriting someone's
    /// project is not a thing this function will do quietly.
    static std::unique_ptr<Store> create(const std::filesystem::path&, StoreError&);

    /// Application New: create the project row, Main, two MIDI and two audio
    /// tracks, mixer strips and 120 BPM / 4/4 maps at the history root.
    /// Returns, sends and effects can be added after New or loaded from an
    /// existing project. New adds no ops or protected UI undo step.
    static std::unique_ptr<Store> createNewProject(const std::filesystem::path&, StoreError&);
    /// Capture the caller's app recording defaults for the four initial
    /// tracks in the history root. Invalid choices create no file.
    static std::unique_ptr<Store> createNewProject(const std::filesystem::path&, StoreError&,
        std::string_view recordQuantize, bool keepMonitoringLatency,
        double defaultTempo = 120.0, int defaultTimeSigNumerator = 4, int defaultTimeSigDenominator = 4);

    /// Schema-only creation for converters and low-level fixtures that supply
    /// their own project rows. Application New commands use create().
    static std::unique_ptr<Store> createEmpty(const std::filesystem::path&, StoreError&);
    /// Test seam: the next createEmpty throws after the schema and its seed
    /// have run, before they commit, so a test can prove a failed create
    /// rolls back and leaves no file behind. One-shot; tests only.
    static void failNextCreateBeforeCommitForTest() noexcept;
    /// Test seam: how the volume treats the safety copies this thread's opens
    /// publish. Default hooks use the real volume again. Tests only.
    static void setSafetyCopyVolumeForTest(const media::PublishHooks&);

    /// Open an existing project. Verifies `application_id` before trusting any
    /// table, and downgrades to read-only if the file's major schema is newer
    /// than this build's (SPEC §11) — `err` is then `SchemaTooNew` and the
    /// returned Store is valid but `readOnly()`.
    ///
    /// An OLDER minor of the same major is upgraded in place when opened for
    /// writing: one transaction, every missing minor in order, user_version
    /// last (ADR-0144, SPEC §11). If that fails the file is unchanged, `err` is
    /// `MigrationFailed` and nothing is returned. Opened read-only, the file is
    /// never written: each table it lacks is stood in for by an empty TEMP
    /// table on this connection, so every reader sees "no rows". The same
    /// read-only state is returned when the safety copy cannot be saved or the
    /// disk has no room for the upgrade; `upgradeRefusal()` then says so.
    static std::unique_ptr<Store> open(const std::filesystem::path&, StoreError&,
                                       bool readOnly = false);
    /// The headless changeset writer must be the only holder of this project.
    /// If its format is newer than this build, return no writable Store.
    static std::unique_ptr<Store> openForHeadlessApply(const std::filesystem::path&, StoreError&);

    /// SPEC §3.3. Checkpoints the WAL and returns the journal to DELETE mode, so
    /// what is left on disk is exactly one self-contained file. Idempotent; the
    /// destructor calls it. Safe to call explicitly to find out whether it
    /// worked, which the destructor cannot tell you.
    bool close();

    /// Owner thread, outside any SQL transaction. Snapshot committed WAL data
    /// into a new file. Existing files require ReplaceConfirmed, supplied only
    /// after the save dialog's explicit confirmation. Active Store files and
    /// aliases refuse replacement. Shared copies start new undo history by default.
    [[nodiscard]] StoreFileResult saveCopy(const std::filesystem::path&, StoreFileCollision=StoreFileCollision::Fail,
                                          StoreCopyPolicy=StoreCopyPolicy::share,
                                          std::stop_token={}) const;
    /// A session works on its own project. Give the staged copy a fresh
    /// identity before publishing it and refuse an existing destination.
    [[nodiscard]] StoreFileResult saveSessionCopy(const std::filesystem::path&) const;
    /// Copy the current state into a new, unnamed Set with a fresh identity and Undo root.
    [[nodiscard]] StoreFileResult createFromTemplate(const std::filesystem::path&,
                                                      std::unique_ptr<Store>& instance) const;
    /// File-worker operations use their own read connection. The active
    /// project and the recovery source are kept in place. On success, writtenPath
    /// receives the published backup's path, including any collision suffix.
    [[nodiscard]] static StoreFileResult writeProjectBackup(const std::filesystem::path& project,
                                                           std::int64_t createdUtc, std::stop_token = {},
                                                           std::filesystem::path* writtenPath = nullptr);
    /// Managed copies for this project, by edit progress then UTC, newest first.
    /// Missing folders have no copies.
    [[nodiscard]] static std::vector<ProjectBackup> projectBackups(const std::filesystem::path& project,
                                                                   bool requireSourceIdentity = false);
    [[nodiscard]] static StoreFileResult restoreProjectBackup(const std::filesystem::path& project,
                                                             const std::filesystem::path& backup,
                                                             std::filesystem::path& restored, std::stop_token = {},
                                                             const std::filesystem::path& recoveryFolder = {});
    /// Save a copy, then switch this same Store object to the new writable file.
    /// Existing OpJournal/History references remain valid. Requires no live SQL
    /// statements. Refresh ProjectView/Session and the window's filename after
    /// success. A failed switch retains the source and a completed copy. When
    /// given, expectedTarget binds the confirmation to the existing file.
    [[nodiscard]] StoreFileResult saveAs(const std::filesystem::path&, StoreFileCollision=StoreFileCollision::Fail,
                                        const media::FileIdentity* expectedTarget=nullptr);
    /// Name a newly created, unnamed project. Project-local media and history
    /// follow the file; the original is discarded only after the switch.
    [[nodiscard]] StoreFileResult saveUntitledAs(const std::filesystem::path&,
                                                StoreFileCollision=StoreFileCollision::Fail,
                                                const media::FileIdentity* expectedTarget=nullptr);
    /// Retry releasing an unnamed project's old files once playback and
    /// waveform readers have switched away from them.
    void finishUntitledSave() noexcept;
    /// Owner preflight for a file worker. The private read connection pins the
    /// committed database (including WAL) at invocation.
    [[nodiscard]] StoreFileResult prepareFileSave(const std::filesystem::path&, StoreSaveKind, StoreFileSave&,
                                                  StoreFileCollision = StoreFileCollision::Fail,
                                                  const media::FileIdentity* expectedTarget = nullptr,
                                                  StoreCopyPolicy = StoreCopyPolicy::share,
                                                  std::shared_ptr<const plugin_editor_save::Image> openEditors = {},
                                                  const StoreFileSave* previousAttempt = nullptr,
                                                  std::shared_ptr<const RackAutoSelect> rackAutoSelect = {});
    /// Owner finalization for Save As. Retains the completed copy and the
    /// current Store if the source changed since preflight.
    [[nodiscard]] StoreFileResult adoptFileSave(StoreFileSave&);
    /// Copy current and undo/branch media into audio/, verify their hashes and
    /// save the new locations atomically. Owner thread; no live SQL statements
    /// or transaction. Refresh readers after success. No undo step is appended.
    [[nodiscard]] StoreFileResult collectAllAndSave();
    /// Portable ZIP of a committed snapshot. The destination must not exist.
    [[nodiscard]] StoreFileResult collectAndExport(const std::filesystem::path&, bool keepUndoHistory = false) const;

    [[nodiscard]] bool readOnly() const { return readOnly_; }
    /// The live owner guards its durable edits while a stopped export owns this document.
    [[nodiscard]] bool exportInProgress() const noexcept { return exportInProgress_; }
    [[nodiscard]] bool exportCaptureActive() const noexcept { return exportCaptureActive_; }
    /// SC-171: an owner that edits interactively compacts the history between edits, not inside one.
    /// With this on, an edit that takes the history over its undo cap commits without compacting it
    /// and marks the compaction due; the owner then calls `History::compactUndo` at a quiet moment.
    /// An edit past the cap by more than a tenth still compacts, so the history stays bounded even
    /// for an owner that never finds a quiet moment.
    void deferHistoryCompaction(bool defer) noexcept { deferHistoryCompaction_ = defer; }
    [[nodiscard]] bool historyCompactionDeferred() const noexcept { return deferHistoryCompaction_; }
    [[nodiscard]] bool historyCompactionDue() const noexcept { return historyCompactionDue_; }
    void setHistoryCompactionDue(bool due) noexcept { historyCompactionDue_ = due; }
    /// SC-170: while playback or recording is active, whole-file page reclamation
    /// (VACUUM) must not run; SQLite reuses freed pages until the song stops/closes.
    void setTransportActive(bool active) noexcept { transportActive_.store(active, std::memory_order_release); }
    void setTransportActiveCheck(std::function<bool()> probe) { transportActiveCheck_ = std::move(probe); }
    [[nodiscard]] bool transportActive() const noexcept {
        if (transportActive_.load(std::memory_order_acquire))
            return true;
        try {
            return transportActiveCheck_ && transportActiveCheck_();
        } catch (...) {
            return true;
        }
    }
    /// Stable across Save As and copies using the preserve policy. Empty on
    /// an unassigned read-only legacy project or a schema without an identity.
    [[nodiscard]] std::string projectUuid() const;
    // Before creating or publishing files next to the open database.
    [[nodiscard]] bool projectFileMoved() const noexcept;
    [[nodiscard]] bool synchronizedLocation() const noexcept { return synchronizedLocation_; }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
    [[nodiscard]] int schemaMajor() const { return major_; }
    [[nodiscard]] int schemaMinor() const { return minor_; }
    /// The minor the file had before this open upgraded it; nullopt when no
    /// upgrade happened (ADR-0144).
    [[nodiscard]] std::optional<int> upgradedFromMinor() const { return upgradedFrom_; }
    [[nodiscard]] const std::filesystem::path& upgradeBackupPath() const { return upgradeBackup_; }
    /// Why an older song opened read-only without its upgrade, in words for
    /// the person; empty in every other case.
    [[nodiscard]] const std::string& upgradeRefusal() const { return upgradeRefusal_; }
    /// The technical cause behind upgradeRefusal(), for a log or a test.
    [[nodiscard]] const std::string& upgradeRefusalCause() const { return upgradeRefusalCause_; }

    [[nodiscard]] SQLite::Database& db() { return *db_; }
    [[nodiscard]] const SQLite::Database& db() const { return *db_; }

    // The open document's starting state, retained only for this visit.
    // A point with no sequence refers to the original, pre-edit state.
    struct OpeningHistoryPoint { std::optional<std::int64_t> seq; };
    void retainOpeningHistory(std::optional<std::int64_t> seq) noexcept {
        openingHistory_ = OpeningHistoryPoint{seq};
    }
    [[nodiscard]] std::optional<OpeningHistoryPoint> openingHistory() const noexcept {
        return openingHistory_;
    }

    // --- blob persistence, at the ADR-0009 granularity bound -----------------
    // One blob per editable object. `clipId` scopes a note stream; a lane and an
    // optional clip scope an automation stream. Nothing here writes a blob that
    // spans two objects, and nothing should be added that does.

    bool putEventStream(std::int64_t clipId, const std::string& streamKind,
                        std::span<const std::byte> blob);
    [[nodiscard]] std::optional<std::vector<std::byte>>
    getEventStream(std::int64_t clipId, const std::string& streamKind) const;

    bool putNoteExpression(std::int64_t clipId, std::uint64_t noteId, int dimension,
                           std::span<const std::byte> blob);
    [[nodiscard]] std::optional<std::vector<std::byte>>
    getNoteExpression(std::int64_t clipId, std::uint64_t noteId, int dimension) const;

    /// Refuses a replacement when this data has retained curve ranges; use a captured row edit for data and ranges together.
    bool putAutomationData(std::int64_t laneId, std::optional<std::int64_t> clipId,
                           std::span<const std::byte> blob);
    [[nodiscard]] std::optional<std::vector<std::byte>>
    getAutomationData(std::int64_t laneId, std::optional<std::int64_t> clipId) const;

    /// One `state_blobs` row by hash: the bytes a device loader hands back to
    /// a plugin, or keeps beside a placeholder, byte for byte (SPEC §7.1 rule 1,
    /// ADR-0122). `nullopt` when no such row exists, which a loader reports
    /// rather than treats as empty state.
    [[nodiscard]] std::optional<std::vector<std::byte>>
    getStateBlob(const std::string& hashBlake3) const;

    /// Empty when the reader supports every essential extension in the file.
    /// Owner-side read before playback/render/export, with the extension names
    /// and minimum reader versions in the diagnostic.
    [[nodiscard]] std::string essentialExtensionProblem(int readerVersion = kUserVersion) const;

    /// Last operation diagnostic, including an essential-extension warning on open.
    [[nodiscard]] const std::string& lastError() const { return lastError_; }

    // --- who writes (ADR-0161) --------------------------------------------------
    // Every op this Store commits is stamped with its client and a Lamport
    // clock (`op_clocks`), so a future remote session can order and merge two
    // logs. A client is this open Store, not a person: new and random each
    // time a Store is opened; `ops.actor` still says user or agent.

    /// 32 lowercase hex characters.
    [[nodiscard]] const std::string& clientId() const noexcept { return clientId_; }
    /// Refused, returning false, unless 32 lowercase hex characters. For tests
    /// and for the sync layer that will one day hand a client its identity.
    bool setClientId(std::string id);
    /// Shown beside the client in `op_clients.label`. Takes effect for a client
    /// the file has not seen yet, so set it before the first commit.
    void setClientLabel(std::string label) { clientLabel_ = std::move(label); }
    [[nodiscard]] const std::string& clientLabel() const noexcept { return clientLabel_; }

private:
    friend std::string control::projectFileConsentBinding(const Store&);
    friend struct gesture::detail::DomainAccess;
    std::shared_ptr<gesture::detail::Domain> gestureDomain_;
    friend struct detail::AppliedSourceAccess;
    std::shared_ptr<detail::AppliedDomain> appliedDomain_;
    friend bool freeze::validated(Store&) noexcept;
    friend void freeze::remember(Store&) noexcept;
    friend void freeze::validate(Store&, bool source);
    friend std::vector<std::int64_t> freeze::staleVolumeTracks(Store&);
    friend bool freeze::liveControlsOutsideSources(Store&, std::span<const OpRequest>);
    std::int64_t frozenValidationChanges_=-1,frozenValidationDataVersion_=-1;
    std::int64_t frozenValidationSchema_=-1,frozenValidationTempSchema_=-1;
    std::vector<std::int64_t> frozenVolumeStaleTracks_;
    // Tracks a frozen render depends on whose live controls are in its source hash.
    std::vector<std::int64_t> frozenLiveSources_;

    Store(std::unique_ptr<SQLite::Database>, std::filesystem::path, bool readOnly,
          std::shared_ptr<media::ProjectFileLease>);
    static std::unique_ptr<Store> openWithLease(const std::filesystem::path&, StoreError&,
                                                 bool readOnly, bool exclusive,
                                                 const media::FileIdentity* expectedPublished = nullptr);
    struct CopyState;
    struct SafetyCopy {
        std::filesystem::path path;
        std::optional<media::FileIdentity> identity;
        bool sourceChanged = false; // the song at this path is no longer the one that was opened
        bool diskFull = false;      // no copy, because the disk or the quota is full
        void remove() noexcept;     // only the file this open published
    };
    /// Throws when no safety copy is left behind.
    static void copyBeforeMigration(SQLite::Database&, int fromMinor, std::int64_t now,
                                    const std::shared_ptr<media::ProjectFileLease>&, SafetyCopy&);
    friend class StoreFileSave;
    friend class ui::ProjectDocument;
    void adoptRecoveredUntitled(const media::FileIdentity&) noexcept;
    void inheritUntitledLease(const Store&) noexcept;
    void clearCreatedFileOwnership() noexcept;
    [[nodiscard]] bool ownsCreatedFile() const noexcept;
    friend StoreFileResult backup::prepare(Store&, std::int64_t, backup::Job&);
    [[nodiscard]] bool beginFileExport();
    void endFileExport() noexcept;
    bool exportInProgress_ = false;
    bool exportCaptureActive_ = false;
    bool deferHistoryCompaction_ = false;
    bool historyCompactionDue_ = false;
    CopyState saveCopyImpl(const std::filesystem::path&, StoreFileCollision, StoreCopyPolicy,
                           std::stop_token, StoreSaveKind = StoreSaveKind::copy) const;
    static void renewProjectUuid(SQLite::Database&);
    static CopyState writeFileCopy(const std::filesystem::path&, const std::filesystem::path&,
        const std::shared_ptr<media::ProjectFileLease>&, int, StoreFileCollision, StoreSaveKind,
        const std::function<void(SQLite::Database&)>&, std::stop_token = {}, const StoreFileSave::Progress& = {},
        const StoreFileSave* pending = nullptr, StoreCopyPolicy = StoreCopyPolicy::preserve,
        bool verifyBackup = false, StoreFileSave::ReplacementRename = nullptr, bool safetyCopy = false);
    StoreFileResult switchToCopy(const std::filesystem::path&, const CopyState&, gesture::detail::NavigationPermit&,
        std::unique_ptr<Store>& retired, const StoreFileSave* pending = nullptr);
    StoreFileResult saveAsImpl(const std::filesystem::path&,StoreFileCollision,StoreSaveKind,
                               const media::FileIdentity* expectedTarget);
    [[nodiscard]] std::function<bool()> takeUntitledCleanup() noexcept;
    void restoreUntitledCleanup(std::function<bool()> cleanup) noexcept;
    std::function<bool()> untitledCleanup_;
    bool untitledCleanupReady_=false;
    bool applySessionPragmas();
    // Source invalidation has already completed; fold WAL and release SQLite.
    std::unique_ptr<SQLite::Database> openSaveReader(const std::filesystem::path&) const;
    bool closeFinalized();

    // SQLite closes before its native shared file lease is released.
    std::shared_ptr<media::ProjectFileLease> fileLease_;
    std::unique_ptr<SQLite::Database> db_;
    std::filesystem::path path_;
    bool readOnly_ = false;
    bool closed_ = false;
    bool synchronizedLocation_ = false;
    int major_ = kSchemaMajor;
    int minor_ = kSchemaMinor;
    std::optional<int> upgradedFrom_;
    mutable std::string lastError_;
    std::string clientId_;
    std::string clientLabel_;
    std::filesystem::path upgradeBackup_;
    std::string upgradeRefusal_, upgradeRefusalCause_;
    std::optional<OpeningHistoryPoint> openingHistory_;
    std::atomic<bool> transportActive_{false};
    std::function<bool()> transportActiveCheck_;
};

// --- upgrading an older 1.x file (ADR-0144, SPEC §11) -------------------------
//
// Public so tests can drive it on a connection they instrument. Store::open is
// the only production caller.

/// One step per minor: the schema objects (tables, indexes, triggers) that
/// minor added, by name. Minor 1.9 also rebuilds project to change its default. Their DDL is taken from the embedded schema.sql, so a
/// migrated file and a fresh one are built from the same statements.
struct MigrationStep {
    int toMinor = 0;
    std::vector<std::string> objects;
};
const std::vector<MigrationStep>& migrationSteps();

/// Upgrades a major-1 file at `fromMinor` to kSchemaMinor, in ONE transaction:
/// each step's objects in order, then adi_meta.schema_minor, then user_version
/// last. On any failure everything rolls back and `error` says why.
bool migrateToCurrent(SQLite::Database&, int fromMinor, std::string& error);

/// The tables a file at `fromMinor` lacks, which a read-only open stands in for.
std::vector<std::string> tablesAddedAfter(int fromMinor);

/// Writes the markers every song of minor `minor` carries, as schema.sql and
/// the migration write them (today: org.adidaw.clip-warp/settings from 1.30
/// and org.adidaw.track-routing/audio_io from 1.31). The migration and a
/// restored history state share it, so a state saved before a minor cannot
/// leave a song of that minor without its marker. The 1.30 marker goes under
/// id 0 (kClipWarpMarkerId). Should an older song hold another row at id 0,
/// it goes one below the lowest id: that row already keeps max(id) at 0 or
/// above, so the marker still changes no id an edit gets. The 1.31 marker
/// goes under -1031 (kTrackRoutingMarkerId), written after the 1.30 marker,
/// so a row at 0 or above is always there; should another row hold -1031, it
/// too goes one below the lowest id.
void writeSchemaMarkers(SQLite::Database&, int minor);

}  // namespace adi
