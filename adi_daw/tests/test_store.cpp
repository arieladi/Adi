// SPDX-License-Identifier: GPL-3.0-or-later
//
// Store tests. The one that matters most is the WAL sidecar rule (SPEC §3.3):
// a cleanly closed .adi must be exactly one file on disk. Getting that wrong is
// silent — the project still opens, just missing everything since the last
// checkpoint — so it is asserted by counting files, not by trusting a pragma.

#include "temp_directory.hpp"
#include "scoped_environment.hpp"
#include "adi/media/media_ops.hpp"

#include "adi/blob.hpp"
#include "adi/check.hpp"
#include "adi/digest.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/freeze_state.hpp"
#include "adi/history_compaction.hpp"
#include "adi/history_content.hpp"
#include "adi/store.hpp"
#include "adi/track_colours.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#undef small // rpcndr.h; a test below names a variable small
#endif

namespace {

namespace fs = std::filesystem;
using namespace adi;

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
void section(const char* s) { std::printf("[%s]\n", s); }

/// A scratch directory that cleans itself up, so a failing test does not leave
/// a .adi behind that the next run then fails to create over.
struct Scratch {
    adi::test::TempDirectory temp; // destroyed after store/file members
    fs::path dir;
    explicit Scratch(const char* name)
        : temp("store", name), dir(temp.path()) {
    }
    fs::path operator/(const char* leaf) const { return dir / leaf; }
};

std::vector<std::string> siblings(const fs::path& p) {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(p.parent_path(), ec))
        out.push_back(e.path().filename().string());
    return out;
}

// --- create / open -----------------------------------------------------------

void testCreateAndOpen() {
    section("create and open");
    Scratch s("create");
    const auto marker = s / "owner.txt";
    { std::ofstream file(marker); file << "first owner"; }
    fs::path peerPath;
    bool isolated = false;
    {
        Scratch peer("create"); // same test token, overlapping lifetime
        peerPath = peer.dir;
        isolated = peer.dir != s.dir && fs::exists(marker);
    }
    isolated &= !fs::exists(peerPath) && fs::exists(marker);
    const auto p = s / "song.adi";

    StoreError err = StoreError::Ok;
    {
        auto st = Store::create(p, err);
        check(st != nullptr && isolated, "create() returns a store; overlapping scratch scopes stay isolated and clean up only themselves");
        check(err == StoreError::Ok, "create() reports Ok");
        if (!st) return;
        check(!st->readOnly(), "a created store is writable");
        check(st->schemaMajor() == kSchemaMajor, "schema major is ours");
        check(st->close(), "close() succeeds");
    }
    check(fs::exists(p), "the file exists after close");

    {
        auto st = Store::open(p, err);
        check(st != nullptr && err == StoreError::Ok, "reopen succeeds");
        if (st) {
            check(st->schemaMajor() == kSchemaMajor, "major survives the round trip");
            check(st->schemaMinor() == kSchemaMinor, "minor survives the round trip");
        }
    }

    // create() must never quietly overwrite an existing project.
    auto again = Store::create(p, err);
    check(again == nullptr && err == StoreError::AlreadyExists,
          "create() refuses to overwrite an existing file");
}

void testNewProjectColourReplay() {
    section("SC-662 -- replay carries the new song's colour cycle across different draws");
    Scratch scratch("colour-replay");
    StoreError error{};
    auto song = Store::createNewProject(scratch / "song.adi", error);
    auto replay = Store::createNewProject(scratch / "replay.adi", error);
    check(song && replay, "create two new songs");
    if (!song || !replay) return;
    constexpr auto seedSql = "SELECT value FROM adi_meta WHERE key='track_colour_seed'";
    const int seed = song->db().execAndGet(seedSql).getInt();
    // Force a different draw even when the two random starts happen to agree.
    auto& db = replay->db();
    const int other = (seed + 1) % 136;
    SQLite::Statement draw(db, "UPDATE adi_meta SET value=? WHERE key='track_colour_seed'");
    draw.bind(1, other);
    draw.exec();
    for (int id = 1; id <= 5; ++id) {
        SQLite::Statement colour(db, "UPDATE tracks SET color=? WHERE id=?");
        colour.bind(1, trackColourAt(other, id - 2));
        colour.bind(2, id);
        colour.exec();
    }
    db.exec("INSERT INTO session_state(key,value) VALUES('selection','other')");
    const auto root = digestProject(*song).text;
    OpRequest edit;
    edit.opType = "track.setColor";
    edit.payload = {{"id", 2}, {"color", 30}};
    check(OpJournal(*song).commit(edit).ok, "recolour a starter track as the first edit");
    SQLite::Statement log(song->db(), "SELECT op_type,payload FROM ops ORDER BY seq");
    if (!log.executeStep()) { check(false, "first edit logged"); return; }
    const auto bytes = log.getColumn(1);
    std::string reason;
    auto payload = decodeFromLog({static_cast<const std::byte*>(bytes.getBlob()),
                                  static_cast<std::size_t>(bytes.getBytes())}, reason);
    if (!payload) { check(false, reason); return; }
    OpRequest recorded;
    recorded.opType = log.getColumn(0).getString();
    recorded.payload = *payload;
    recorded.payload["_rootTrackColourSeed"] = 136;
    check(!OpJournal(*replay).commit(recorded).ok && db.execAndGet(seedSql).getInt() == other,
          "reject a draw outside the eight cycles of seventeen positions");
    recorded.payload = *payload;
    check(OpJournal(*replay).commit(recorded).ok && digestProject(*replay).text == digestProject(*song).text,
          "the first logged edit restores Main and the four starter colours before applying the edit");
    check(db.execAndGet(seedSql).getInt() == seed, "the next source and return continue the original cycle");
    check(History(*replay).undo().ok && digestProject(*replay).text == root,
          "undo restores the original song's first MIDI colour, with no extra colour step");
    check(!OpJournal(*replay).commit(recorded).ok && History(*replay).redo().ok &&
              digestProject(*replay).text == digestProject(*song).text,
          "undoing to the root cannot authorize a second draw or lose redo");
}

void testNewProjectDefaults() {
    section("N1 -- New has a project row at 44.1 kHz before its first edit");
    Scratch scratch("defaults");
    StoreError error{};
    const auto path = scratch / "new.adi";
    auto store = Store::create(path, error);
    check(store && error == StoreError::Ok, "New succeeds");
    if (!store) return;
    auto& db = store->db();
    check(db.execAndGet("SELECT count(*) FROM project WHERE id=1 AND name='Untitled' "
                        "AND sample_rate=44100 AND ppq=5765760").getInt() == 1,
          "New has the singleton row, its name, sample rate and exact PPQ");
    check(engine::SnapshotBuilder::fromStore(*store)->sampleRate == 44100,
          "the window reads 44.1 kHz from the new project's snapshot");
    check(db.execAndGet("SELECT count(*) FROM ops").getInt() == 0 &&
          db.execAndGet("SELECT head_seq IS NULL FROM op_branches WHERE is_current=1").getInt() == 1,
          "initialization is at the history root, without a rename undo step");
    OpJournal journal(*store);
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Renamed"}};
    check(journal.commit(rename).ok && db.execAndGet("SELECT name FROM project").getString() == "Renamed",
          "project.setName changes a freshly created file");
    History history(*store);
    check(history.undo().ok && db.execAndGet("SELECT name FROM project").getString() == "Untitled",
          "undo of the first edit returns to the initialized row");
    check(!history.undo().ok && db.execAndGet("SELECT sample_rate FROM project").getInt() == 44100,
          "undo cannot remove the initial project row or its rate");
    check(history.redo().ok, "the first edit can be redone");
    store.reset();
    store = Store::open(path, error);
    check(store && store->db().execAndGet("SELECT name FROM project").getString() == "Renamed" &&
          engine::SnapshotBuilder::fromStore(*store)->sampleRate == 44100,
          "the name and rate survive close and reopen");
    const auto empty = Store::createEmpty(scratch / "import.adi", error);
    check(empty && empty->db().execAndGet("SELECT count(*) FROM project").getInt() == 0,
          "a converter can explicitly create only the schema");
    check(empty && engine::SnapshotBuilder::fromStore(*empty)->sampleRate == 44100,
          "the snapshot fallback also follows the new-project default");
}

void testProjectUuid() {
    section("AGT-02: create and first writable open assign a stable project identity");
    Scratch scratch("project_uuid");
    const auto path = scratch / "song.adi";
    StoreError error{};
    auto store = Store::create(path, error);
    const auto imported = Store::createEmpty(scratch / "import.adi", error);
    check(store && imported, "both independent projects are created");
    if (!store || !imported) return;

    const auto storedUuid = [](Store& project) {
        return project.db().execAndGet("SELECT value FROM adi_meta WHERE key='project_uuid'").getString();
    };
    const auto original = storedUuid(*store);
    const auto other = storedUuid(*imported);
    check(!original.empty() && !other.empty() && original != other,
          "new files carry distinct project ids, including a converter's empty store");
    store.reset();

    auto reader = Store::open(path, error, true);
    check(reader && storedUuid(*reader) == original, "the project id is durable on read-only reopen");
    reader.reset();
    {
        SQLite::Database legacy(path.string(), SQLite::OPEN_READWRITE);
        legacy.exec("UPDATE adi_meta SET value='' WHERE key='project_uuid'");
    }
    reader = Store::open(path, error, true);
    check(reader && storedUuid(*reader).empty(), "read-only open leaves a legacy project without an id");
    reader.reset();

    store = Store::open(path, error);
    check(store && !store->upgradedFromMinor(), "the legacy file is already at the current schema");
    if (!store) return;
    const auto backfilled = storedUuid(*store);
    check(!backfilled.empty() && backfilled != other && !OpJournal(*store).headSeq(),
          "first writable open fills the id without adding an undo step");
    store.reset();
    store = Store::open(path, error);
    check(store && storedUuid(*store) == backfilled, "later writable opens keep the same id");
}

void testHeadlessApplyLease() {
    section("headless Apply requires exclusive access to the project");
    Scratch scratch("headless_apply");
    const auto path = scratch / "song.adi";
    StoreError error{};
    auto editor = Store::create(path, error);
    check(editor != nullptr, "the editor owns a writable Store");
    if (!editor) return;

    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Editor"}};
    check(OpJournal(*editor).commit(rename).ok, "the editor commits a starting head");
    const auto head = OpJournal(*editor).headSeq();
    auto reader = Store::open(path, error, true);
    check(reader && reader->readOnly() && OpJournal(*reader).headSeq() == head,
          "a read-only preview can see the open editor's committed work");
    const auto refused = Store::openForHeadlessApply(path, error);
    check(!refused && error == StoreError::ExclusiveAccessRequired &&
              OpJournal(*editor).headSeq() == head,
          "headless Apply refuses the editor's shared lease and leaves its head alone");

    editor.reset();
    check(!Store::openForHeadlessApply(path, error) && error == StoreError::ExclusiveAccessRequired,
          "a remaining read-only Store also holds a shared lease");
    reader.reset();
    auto writer = Store::openForHeadlessApply(path, error);
    check(writer && error == StoreError::Ok && !writer->readOnly(),
          "headless Apply opens writable once all shared leases are released");
    if (!writer) return;
    check(!Store::open(path, error), "a competing editor cannot open during headless Apply");
    check(!Store::openForHeadlessApply(path, error) && error == StoreError::ExclusiveAccessRequired,
          "a second headless writer cannot share the exclusive lease");
    check(OpJournal(*writer).headSeq() == head, "the exclusive writer sees the same starting head");
    writer.reset();
    const auto reopened = Store::open(path, error);
    check(reopened && OpJournal(*reopened).headSeq() == head,
          "normal access resumes after the exclusive writer releases its lease");
}

// --- SPEC 3.3: the WAL sidecar rule -----------------------------------------

void testWalSidecarRule() {
    section("SPEC 3.3 WAL sidecar rule");
    Scratch s("wal");
    const auto p = s / "song.adi";

    StoreError err = StoreError::Ok;
    auto st = Store::createEmpty(p, err);
    check(st != nullptr, "created");
    if (!st) return;

    // Force real WAL traffic so the sidecars genuinely exist mid-session.
    // Without a write there may be nothing to checkpoint and the test would
    // pass for the wrong reason.
    st->db().exec("INSERT INTO project(id, name) VALUES (1, 'WAL test')");
    st->db().exec("INSERT INTO tempo_map(pos_ticks, bpm) VALUES (0, 120.0)");
    const auto journal = st->db().execAndGet("PRAGMA journal_mode").getString();
    check(journal == "wal", "journal_mode is wal while open, got '" + journal + "'");

    const auto during = siblings(p);
    const bool sawSidecar =
        std::find(during.begin(), during.end(), "song.adi-wal") != during.end();
    check(sawSidecar, "a -wal sidecar exists while the project is open");

    check(st->close(), "close() succeeds");

    // THE assertion. Not "the pragma returned delete" -- what is on disk.
    const auto after = siblings(p);
    std::string listing;
    for (const auto& f : after) listing += f + " ";
    check(after.size() == 1, "exactly one file remains after close, saw: " + listing);
    check(!fs::exists(p.string() + "-wal"), "no -wal remains");
    check(!fs::exists(p.string() + "-shm"), "no -shm remains");

    // And the data actually landed in the main file rather than being lost
    // with the sidecar -- the failure this rule exists to prevent.
    auto re = Store::open(p, err);
    check(re != nullptr, "reopens after close");
    if (re) {
        const auto name = re->db().execAndGet("SELECT name FROM project WHERE id=1").getString();
        check(name == "WAL test", "data written before close survived the checkpoint");
    }
}

void testWalWithoutSharedIndexOnProtectedStorage() {
#if !defined(_WIN32)
    section("write-protected project and WAL without a shared index");
    if (::geteuid() == 0) {
        std::printf("  SKIP POSIX permission checks require an unprivileged user\n");
        return;
    }
    Scratch s("protected-wal");
    const auto input = s / "Source.adi";
    StoreError error{};
    auto original = Store::create(input, error);
    const bool created = original && original->close();
    check(created, "create and close the project used to prepare the WAL");
    original.reset();
    if (!created)
        return;
    const auto folder = s / "Protected";
    fs::create_directory(folder);
    const auto project = folder / "Song.adi";
    const auto wal = folder / "Song.adi-wal";
    const auto shm = folder / "Song.adi-shm";
    {
        SQLite::Database writer(input.string(), SQLite::OPEN_READWRITE);
        writer.exec("PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0");
        writer.exec("UPDATE project SET name='Most recent edit in WAL'");
        // Capture a stopped writer's uncheckpointed image, leaving the transient
        // index behind as after a crash or when a song is copied with its WAL.
        fs::copy_file(input, project);
        fs::copy_file(s / "Source.adi-wal", wal);
        check(writer.execAndGet("PRAGMA journal_mode=DELETE").getString() == "delete",
              "the second fixture has a clean database before entering WAL mode");
    }
    check(fs::exists(wal) && fs::file_size(wal) > 32 && !fs::exists(shm),
          "fixture has committed WAL frames and no shared index");
    const auto closed = folder / "Closed.adi";
    fs::copy_file(input, closed); // this copy remains writable, unlike Song.adi
    struct RestorePermissions {
        fs::path folder, project, wal;
        ~RestorePermissions() {
            std::error_code ignored;
            for (const auto& path : {folder, project, wal})
                fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, ignored);
        }
    } restore{folder, project, wal};
    for (const auto& path : {project, wal, folder})
        fs::permissions(path, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                        fs::perm_options::remove);
    const bool permissionsApply = ::access(project.c_str(), W_OK) == -1 &&
                                  ::access(folder.c_str(), W_OK) == -1 &&
                                  ::access(closed.c_str(), W_OK) == 0;
    check(permissionsApply, "the protected file and its folder really refuse writes");
    if (!permissionsApply)
        return;
    auto refused = Store::open(project, error);
    const std::string protectedMessage = toString(error);
    check(!refused && protectedMessage.find("folder") != std::string::npos &&
              protectedMessage.find("journal") != std::string::npos,
          "a protected WAL without its shared index reports the folder's journal restriction");
    check(fs::exists(wal) && !fs::exists(shm), "the protected project and its WAL are left alone");
    {
        // A link from a writable folder: SQLite reads the -wal beside the
        // file the link names, so its frames still refuse a read without them.
        const auto link = s / "Link.adi";
        std::error_code linkError;
        fs::create_symlink(project, link, linkError);
        if (linkError) {
            std::printf("  SKIP this file system refuses a symbolic link\n");
        } else {
            auto linked = Store::open(link, error);
            check(!linked && std::string(toString(error)).find("folder") != std::string::npos,
                  "a link to a protected WAL with frames is refused, not opened without them");
            check(fs::exists(wal) && !fs::exists(shm), "the linked project and its WAL are left alone");
        }
    }
    const auto closedBytes = fs::file_size(closed);
    {
        // ADR-0278 d4: such a project opens read-only (the window says it is
        // write-protected and offers Save As) instead of not opening at all.
        auto closedReadOnly = Store::open(closed, error);
        check(closedReadOnly && closedReadOnly->readOnly() && error == StoreError::Ok &&
                  closedReadOnly->db().execAndGet("SELECT count(*) FROM project").getInt() >= 0,
              "a writable project in a folder that refuses new files opens read-only");
        check(closedReadOnly && closedReadOnly->close() && fs::file_size(closed) == closedBytes &&
                  !fs::exists(folder / "Closed.adi-wal") && !fs::exists(folder / "Closed.adi-shm"),
              "the read-only project leaves its file and folder unchanged");
        closedReadOnly.reset();
        auto headless = Store::openForHeadlessApply(closed, error);
        check(!headless && std::string(toString(error)).find("folder") != std::string::npos,
              "a headless writer still explains why that folder refuses writing");
    }

    fs::permissions(folder, fs::perms::owner_write, fs::perm_options::add);
    auto readable = Store::open(project, error);
    check(readable && readable->readOnly() && error == StoreError::Ok &&
              readable->db().execAndGet("SELECT name FROM project").getString() == "Most recent edit in WAL",
          "with room for its shared index, the protected project opens read-only and sees the WAL edit");
#endif
}

// A folder that refuses new files: POSIX permissions, or on Windows a deny
// entry for adding files and folders, for the current user. Undone on exit.
class RefuseNewFiles {
public:
    explicit RefuseNewFiles(fs::path folder) : folder_(std::move(folder)) {
#if defined(_WIN32)
        if (GetNamedSecurityInfoW(folder_.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                  &previous_, nullptr, &descriptor_) != ERROR_SUCCESS)
            return;
        EXPLICIT_ACCESSW deny{};
        wchar_t user[] = L"CURRENT_USER";
        BuildExplicitAccessWithNameW(&deny, user, FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY, DENY_ACCESS, NO_INHERITANCE);
        PACL updated = nullptr;
        if (SetEntriesInAclW(1, &deny, previous_, &updated) != ERROR_SUCCESS)
            return;
        applied_ = SetNamedSecurityInfoW(const_cast<wchar_t*>(folder_.c_str()), SE_FILE_OBJECT,
                                         DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr) == ERROR_SUCCESS;
        LocalFree(updated);
#else
        std::error_code error;
        fs::permissions(folder_, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                        fs::perm_options::remove, error);
        applied_ = !error;
#endif
    }
    ~RefuseNewFiles() {
#if defined(_WIN32)
        if (applied_)
            (void)SetNamedSecurityInfoW(const_cast<wchar_t*>(folder_.c_str()), SE_FILE_OBJECT,
                                        DACL_SECURITY_INFORMATION, nullptr, nullptr, previous_, nullptr);
        if (descriptor_)
            LocalFree(descriptor_);
#else
        std::error_code ignored;
        if (applied_)
            fs::permissions(folder_, fs::perms::owner_write, fs::perm_options::add, ignored);
#endif
    }
    RefuseNewFiles(const RefuseNewFiles&) = delete;
    RefuseNewFiles& operator=(const RefuseNewFiles&) = delete;
    // True only when creating a file there really fails now.
    bool refuses() const {
        if (!applied_)
            return false;
        const auto probe = folder_ / "probe.txt";
        { std::ofstream file(probe); if (file) file << "x"; }
        std::error_code error;
        return !fs::exists(probe, error);
    }

private:
    fs::path folder_;
    bool applied_ = false;
#if defined(_WIN32)
    PACL previous_ = nullptr;
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
#endif
};

void testWalProjectInFolderThatRefusesNewFiles() {
    // A project still in WAL mode on disk (copied while open, or after a crash
    // that followed its last checkpoint) with no -wal frames, in a folder that
    // cannot hold the -shm SQLite needs even to read: it opens read-only with
    // every saved change (ADR-0278 d4), and leaves the folder untouched.
    section("WAL-mode project in a folder that refuses new files");
#if !defined(_WIN32)
    if (::geteuid() == 0) {
        std::printf("  SKIP POSIX permission checks require an unprivileged user\n");
        return;
    }
#endif
    Scratch s("wal-protected-folder");
    const auto input = s / "Source.adi";
    StoreError error{};
    auto original = Store::create(input, error);
    const bool created = original && original->close();
    check(created, "create and close the project to copy");
    original.reset();
    if (!created)
        return;
    const auto folder = s / "Shared";
    fs::create_directory(folder);
    const auto project = folder / "Song.adi";
    {
        const auto utf8 = input.generic_u8string();
        SQLite::Database writer(std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()),
                                SQLite::OPEN_READWRITE);
        writer.exec("PRAGMA journal_mode=WAL");
        writer.exec("UPDATE project SET name='Saved before the copy'");
    } // the last close checkpoints and removes the sidecars; the file stays marked WAL
    fs::copy_file(input, project);
    char header[20] = {};
    {
        std::ifstream file(project, std::ios::binary);
        file.read(header, sizeof header);
    }
    const auto bytes = fs::file_size(project);
    check(header[18] == 2 && header[19] == 2 && siblings(project).size() == 1,
          "the fixture is a WAL-mode project with no sidecars");
    RefuseNewFiles refusing(folder);
    if (!refusing.refuses()) {
        std::printf("  SKIP this file system or account does not refuse new files in the folder\n");
        return;
    }
    {
        auto opened = Store::open(project, error);
        check(opened && opened->readOnly() && error == StoreError::Ok,
              std::string("a WAL-mode project in a folder that refuses new files opens read-only (") +
                  toString(error) + ")");
        check(opened && opened->db().execAndGet("SELECT name FROM project").getString() == "Saved before the copy",
              "the read-only project shows its last saved change");
        if (opened) {
            StoreFileSave pending;
            const auto prepared = opened->prepareFileSave(s / "Copy.adi", StoreSaveKind::copy, pending);
            const auto copy = prepared.ok ? pending.write() : prepared;
            check(copy.ok, "Save a Copy rescues the protected WAL song: " + copy.error);
            const auto saved = opened->saveAs(s / "Rescued.adi");
            check(saved.ok && !opened->readOnly() &&
                      opened->db().execAndGet("SELECT name FROM project").getString() == "Saved before the copy",
                  "Save As switches to the writable song with its saved change: " + saved.error);
            if (saved.ok) {
                opened->db().exec("UPDATE project SET name='More music'");
                check(opened->saveAs(s / "Again.adi").ok &&
                          opened->db().execAndGet("SELECT name FROM project").getString() == "More music",
                      "a later Save As includes new WAL edits");
            }
        }
        check(opened && opened->close(), "the read-only project closes");
    }
    check(siblings(project).size() == 1 && fs::file_size(project) == bytes,
          "reading leaves no sidecar and does not change the file");
    {
        // A relative path names the same project.
        struct WorkingDirectory {
            fs::path previous = fs::current_path();
            explicit WorkingDirectory(const fs::path& to) { fs::current_path(to); }
            ~WorkingDirectory() {
                std::error_code ignored;
                fs::current_path(previous, ignored);
            }
            WorkingDirectory(const WorkingDirectory&) = delete;
            WorkingDirectory& operator=(const WorkingDirectory&) = delete;
        } here(s.dir);
        auto relative = Store::open(fs::path("Shared") / "Song.adi", error);
        check(relative && relative->readOnly() &&
                  relative->db().execAndGet("SELECT name FROM project").getString() == "Saved before the copy",
              std::string("the project opens read-only through a relative path (") + toString(error) + ")");
        check(relative && relative->close(), "the project opened by a relative path closes");
    }
    auto headless = Store::openForHeadlessApply(project, error);
    check(!headless && std::string(toString(error)).find("folder") != std::string::npos,
          std::string("a headless writer is still refused with the folder's reason (") + toString(error) + ")");
}

// Override an actual provider root so the same path check runs on every platform.
class OneDriveRoot {
public:
    explicit OneDriveRoot(const fs::path& path) {
#if defined(_WIN32)
        wchar_t* previous = nullptr;
        std::size_t size = 0;
        if (_wdupenv_s(&previous, &size, L"OneDrive") != 0)
            throw std::runtime_error("could not read the test sync-folder root");
        const std::unique_ptr<wchar_t, decltype(&std::free)> value(previous, &std::free);
        if (value) old_ = value.get();
        if (_wputenv_s(L"OneDrive", path.c_str()) != 0)
#else
        if (const auto* previous = std::getenv("OneDrive")) old_ = previous;
        if (setenv("OneDrive", path.c_str(), 1) != 0)
#endif
            throw std::runtime_error("could not set the test sync-folder root");
    }
    ~OneDriveRoot() {
#if defined(_WIN32)
        (void)_wputenv_s(L"OneDrive", old_ ? old_->c_str() : L"");
#else
        if (old_) (void)setenv("OneDrive", old_->c_str(), 1);
        else (void)unsetenv("OneDrive");
#endif
    }
private:
    std::optional<fs::path> old_;
};

void testSyncedProjectCopies() {
    section("SC-159 copied main file includes live committed edits");
    Scratch s("synced");
    const auto syncRoot = s.dir / fs::path(u8"Synced caf\u00e9");
    const auto folder = syncRoot / "Songs";
    fs::create_directories(folder);
    adi::test::ScopedOneDrive oneDrive(syncRoot);

    StoreError err{};
    const auto path = folder / "Song.adi";
    auto store = Store::create(path, err);
    check(store != nullptr && err == StoreError::Ok, "create a project inside the sync root");
    if (!store) return;

    OpRequest edit;
    edit.opType = "project.setName";
    edit.payload = {{"name", "Latest committed name"}};
    check(OpJournal(*store).commit(edit).ok, "commit a project edit");
    const auto published = s / "Copied.adi";
    fs::copy_file(path, published);
    auto copy = Store::open(published, err, true);
    check(copy && err == StoreError::Ok &&
              copy->db().execAndGet("SELECT coalesce((SELECT name FROM project WHERE id=1), '')").getString() ==
                  "Latest committed name",
          "copying just the main file while the original is still open includes the edit");

    const auto legacyPath = folder / "Legacy.adi";
    auto established = Store::create(legacyPath, err);
    const bool closed = established && established->close();
    check(closed, "prepare a closed input from an older version");
    if (!closed) return;
    {
        SQLite::Database legacy(media::pathUtf8(legacyPath), SQLite::OPEN_READWRITE);
        // Simulate a process that left a committed WAL behind without its
        // usual checkpoint on close. This leaves the main file at Untitled.
        check(legacy.execAndGet("PRAGMA journal_mode=WAL").getString() == "wal",
              "the old writer uses WAL");
        const auto configured = sqlite3_db_config(legacy.getHandle(),
            SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, static_cast<int*>(nullptr));
        check(configured == SQLITE_OK, "keep the WAL on connection close");
        if (configured != SQLITE_OK) return;
        legacy.exec("UPDATE project SET name='Committed in legacy WAL' WHERE id=1");
    }
    auto wal = legacyPath;
    wal += "-wal";
    check(fs::exists(wal) && fs::file_size(wal) > 32, "committed changes remain in the old WAL");

    auto legacy = Store::open(legacyPath, err);
    check(legacy != nullptr && err == StoreError::Ok, "open the synced project from an older version");
    if (!legacy) return;
    check(!fs::exists(wal), "the recovered project does not keep a live WAL sidecar");
    const auto recovered = s / "Recovered.adi";
    fs::copy_file(legacyPath, recovered);
    copy = Store::open(recovered, err, true);
    check(copy && err == StoreError::Ok &&
              copy->db().execAndGet("SELECT name FROM project WHERE id=1").getString() ==
                  "Committed in legacy WAL",
          "the live main file includes changes recovered from the old WAL");
}

void testSynchronizedProject() {
    section("SC-159 every committed edit is in the synchronized project file");
    Scratch scratch("sync");
    const auto root = scratch / "configured sync root";
    const auto local = scratch / "configured sync root-other";
    fs::create_directories(root / "Documents");
    fs::create_directories(local);
    const OneDriveRoot syncRoot(root);
    StoreError error{};
    const auto path = root / "Documents" / "Song.adi";
    auto store = Store::create(path, error);
    check(store != nullptr, "create under a configured synchronized root");
    if (!store) return;

    const auto verifyCopy = [&](const char* name, const char* copyName) {
        check(siblings(path) == std::vector<std::string>{"Song.adi"},
              "the live committed project has no journal sidecars");
        const auto copyPath = local / copyName;
        fs::copy_file(path, copyPath);
        auto copy = Store::open(copyPath, error, true);
        check(copy && copy->db().execAndGet("PRAGMA quick_check").getString() == "ok" &&
              copy->db().execAndGet("SELECT COALESCE((SELECT name FROM project WHERE id=1),'')").getString() == name &&
              OpJournal(*copy).count() == OpJournal(*store).count() &&
              OpJournal(*copy).headSeq() == OpJournal(*store).headSeq(),
              "copying only the .adi from the live project retains its state and journal");
    };
    const auto rename = [&](const char* name) {
        OpRequest request;
        request.opType = "project.setName";
        request.payload = {{"name", name}};
        return OpJournal(*store).commit(request).ok;
    };
    check(store->synchronizedLocation() &&
          store->db().execAndGet("PRAGMA journal_mode").getString() == "delete" &&
          store->db().execAndGet("PRAGMA synchronous").getInt() == 3,
          "synced project uses rollback journaling and EXTRA synchronisation");
    check(rename("First committed edit") && rename("Second committed edit"), "commit two normal edits");
    verifyCopy("Second committed edit", "Commit.adi");
    check(History(*store).undo().ok, "undo the latest edit on the open project");
    verifyCopy("First committed edit", "Undo.adi");
    check(store->close(), "close the synchronized project");
    store = Store::open(path, error);
    check(store && store->db().execAndGet("PRAGMA journal_mode").getString() == "delete",
          "opening the existing project also chooses rollback journaling");
    if (!store) return;
    check(store->saveAs(local / "Local.adi").ok && !store->synchronizedLocation() &&
          store->db().execAndGet("PRAGMA journal_mode").getString() == "wal" &&
          store->db().execAndGet("PRAGMA synchronous").getInt() == 1,
          "Save As to a similarly named local sibling restores local WAL");
    check(store->saveAs(root / "Cloud.adi").ok && store->synchronizedLocation() &&
          store->db().execAndGet("PRAGMA journal_mode").getString() == "delete",
          "Save As back under the synchronized root restores rollback journaling");

    // A project moved with its live WAL should retain the work already in it.
    const auto original = local / "Legacy.adi";
    auto legacy = Store::create(original, error);
    check(legacy != nullptr, "create a local WAL project to recover in a synced folder");
    if (!legacy) return;
    legacy->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
    legacy->db().exec("PRAGMA wal_autocheckpoint=0");
    OpRequest change;
    change.opType = "project.setName";
    change.payload = {{"name", "In the previous WAL"}};
    check(OpJournal(*legacy).commit(change).ok, "write an edit to the old WAL");
    const auto moved = root / "Legacy.adi";
    fs::copy_file(original, moved);
    fs::copy_file(local / "Legacy.adi-wal", root / "Legacy.adi-wal");
    auto recovered = Store::open(moved, error);
    check(recovered && recovered->db().execAndGet("PRAGMA journal_mode").getString() == "delete" &&
          recovered->db().execAndGet("SELECT name FROM project WHERE id=1").getString() == "In the previous WAL" &&
          !fs::exists(root / "Legacy.adi-wal") && !fs::exists(root / "Legacy.adi-shm"),
          "opening in a synchronized folder recovers the existing WAL before returning to one file");
}

// --- SPEC 2 and 11: identity and version gates -------------------------------

void testIdentityAndVersionGates() {
    section("SPEC 2 / 11 identity and version");
    Scratch s("identity");

    // A perfectly good SQLite file that is not a .adi.
    const auto foreign = s / "notours.adi";
    {
        SQLite::Database db(foreign.string(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec("CREATE TABLE t(x)");
    }
    StoreError err = StoreError::Ok;
    auto bad = Store::open(foreign, err);
    check(bad == nullptr && err == StoreError::NotAnAdiFile,
          "a SQLite file with the wrong application_id is rejected, not parsed");

    for (const auto version : {0, 999, -1001}) {
        const auto unversioned = s.dir / ("unsupported-" + std::to_string(version) + ".adi");
        {
            auto store = Store::create(unversioned, err);
            check(store != nullptr, "create the unsupported-version fixture");
            if (!store)
                continue;
            store->db().exec("PRAGMA user_version = " + std::to_string(version));
        }
        for (const bool readOnly : {false, true})
            check(!Store::open(unversioned, err, readOnly),
                  "unsupported schema version " + std::to_string(version) + " refuses an ordinary open");
    }

    // Not a database at all.
    const auto garbage = s / "garbage.adi";
    {
        std::ofstream f(garbage, std::ios::binary);
        f << "this is not a database, it is a text file";
    }
    auto g = Store::open(garbage, err);
    check(g == nullptr, "a non-database file is rejected");

    // SPEC 11: a newer MAJOR opens read-only rather than read-write.
    const auto future = s / "future.adi";
    {
        auto st = Store::create(future, err);
        check(st != nullptr, "created a project to age forward");
        if (st) {
            st->db().exec("PRAGMA user_version = " + std::to_string((kSchemaMajor + 1) * 1000));
            st->close();
        }
    }
    auto fut = Store::open(future, err);
    check(fut != nullptr, "a newer-major project still opens");
    check(err == StoreError::SchemaTooNew, "and reports SchemaTooNew");
    if (fut) {
        check(fut->readOnly(), "a newer-major project is READ-ONLY, never read-write");
        check(fut->schemaMajor() == kSchemaMajor + 1, "its major is reported as found");
    }
    fut.reset();
    auto futureWriter = Store::openForHeadlessApply(future, err);
    check(!futureWriter && err == StoreError::SchemaTooNew,
          "a newer major refuses the exclusive headless writer");

    // A newer MINOR is fine and stays writable -- unknown tables and columns
    // survive because we never rewrite the file wholesale.
    const auto minorer = s / "minor.adi";
    {
        auto st = Store::create(minorer, err);
        if (st) {
            st->db().exec("PRAGMA user_version = " + std::to_string(kSchemaMajor * 1000 + 99));
            st->close();
        }
    }
    auto mn = Store::open(minorer, err);
    check(mn != nullptr && err == StoreError::Ok, "a newer minor opens normally");
    if (mn) check(!mn->readOnly(), "a newer minor stays writable");
    mn.reset();
    auto newerMinorWriter = Store::openForHeadlessApply(minorer, err);
    check(!newerMinorWriter && err == StoreError::SchemaTooNew,
          "a newer minor refuses the exclusive headless writer");
}

// --- ADR-0009 blob persistence ----------------------------------------------

void testBlobRoundTrip() {
    section("ADR-0009 blob round trip");
    Scratch s("blobs");
    const auto p = s / "song.adi";

    StoreError err = StoreError::Ok;
    auto st = Store::createEmpty(p, err);
    check(st != nullptr, "created");
    if (!st) return;

    st->db().exec("INSERT INTO project(id,name) VALUES (1,'Blobs')");
    st->db().exec("INSERT INTO tracks(id,kind,name) VALUES (1,'midi','Keys')");
    st->db().exec(
        "INSERT INTO clips(id,track_id,kind,name,time_base,pos_ticks,length_ticks) "
        "VALUES (1,1,'midi','Riff',0,0,23063040)");

    std::vector<NoteRecord> notes;
    for (int i = 0; i < 500; ++i) {
        NoteRecord n{};
        n.start_ticks = static_cast<std::int64_t>(i) * 1441440;
        n.dur_ticks = 1441440;
        n.note_id = static_cast<std::uint64_t>(i) + 1;
        n.key = static_cast<std::uint8_t>(36 + (i % 60));
        n.vel_on = static_cast<std::uint8_t>(1 + (i % 127));
        notes.push_back(n);
    }
    const auto blob = writeStream<NoteRecord>(FourCC::Notes, notes);

    check(st->putEventStream(1, "notes", blob), "put notes stream");
    const auto back = st->getEventStream(1, "notes");
    check(back.has_value(), "get notes stream");
    if (back) {
        check(*back == blob, "note blob is byte-identical through SQLite");
        StreamReader<NoteRecord> r(*back, FourCC::Notes);
        check(r.ok() && r.count() == 500, "and parses back to 500 notes");
        check(r.at(499)->note_id == 500, "last note intact");
    }

    // Upsert: writing the same object twice replaces, never duplicates. This is
    // the ADR-0009 granularity bound in practice -- one blob per editable object.
    std::vector<NoteRecord> fewer(notes.begin(), notes.begin() + 10);
    const auto small = writeStream<NoteRecord>(FourCC::Notes, fewer);
    check(st->putEventStream(1, "notes", small), "re-put notes stream");
    const auto rows =
        st->db().execAndGet("SELECT COUNT(*) FROM event_streams WHERE clip_id=1").getInt();
    check(rows == 1, "re-putting replaces rather than duplicating");
    const auto back2 = st->getEventStream(1, "notes");
    check(back2 && *back2 == small, "the replacement is what reads back");

    // Per-note expression, one row per (clip, note, dimension) -- ADR-0009 again.
    std::vector<ExpressionPoint> exp(64);
    for (std::size_t i = 0; i < exp.size(); ++i) {
        exp[i].time_ticks = static_cast<std::int64_t>(i) * 1000;
        exp[i].value = static_cast<float>(i) / 63.0f;
    }
    const auto eb = writeStream<ExpressionPoint>(FourCC::Expression, exp);
    check(st->putNoteExpression(1, 1, 1, eb), "put pressure curve for note 1");
    const auto eback = st->getNoteExpression(1, 1, 1);
    check(eback && *eback == eb, "expression blob round-trips byte-identically");
    check(!st->getNoteExpression(1, 2, 1).has_value(),
          "a note with no expression returns nullopt, not an empty blob");

    check(st->close(), "closed");
}

// --- the embedded DDL is the file on disk ------------------------------------

void testSchemaMatchesFile() {
    section("embedded schema == schema.sql");
    Scratch s("schema");
    const auto p = s / "song.adi";
    StoreError err = StoreError::Ok;
    auto st = Store::createEmpty(p, err);
    check(st != nullptr, "created");
    if (!st) return;

    // The generated header is built from docs/format/schema.sql, so the table
    // count here is a check that the generation ran and produced the real DDL
    // rather than something stale or empty.
    const auto tables = st->db()
        .execAndGet("SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                    "AND name NOT LIKE 'sqlite_%'").getInt();
    check(tables >= 37, "the created database has the full schema, got " +
                            std::to_string(tables) + " tables");

    const auto appId = st->db().execAndGet("PRAGMA application_id").getInt();
    check(appId == kApplicationId, "application_id is stamped on create");
    const auto pageSize = st->db().execAndGet("PRAGMA page_size").getInt();
    check(pageSize == 4096, "page_size is 4096 (SPEC 3.4), got " + std::to_string(pageSize));
}

// --- createEmpty runs its schema in ONE transaction ---------------------------
//
// The schema and its seed commit together (store.cpp, createEmpty). Pragmas a
// transaction would swallow must still hold afterwards, and a create that fails
// before its commit must leave nothing behind and the path reusable.

void testCreateIsOneTransaction() {
    section("createEmpty: one transaction, pragmas intact, failure rolls back");
    Scratch s("create_txn");
    const auto p = s / "song.adi";
    StoreError err = StoreError::Ok;
    {
        auto st = Store::createEmpty(p, err);
        check(st != nullptr && err == StoreError::Ok, "created");
        if (!st) return;
        auto& db = st->db();
        check(db.execAndGet("PRAGMA foreign_keys").getInt() == 1,
              "foreign_keys is ON after create (a no-op pragma inside a transaction)");
        check(db.execAndGet("PRAGMA journal_mode").getString() == "wal",
              "journal_mode is WAL after create (refused inside a transaction)");
        check(db.execAndGet("PRAGMA application_id").getInt() == kApplicationId,
              "application_id committed with the schema");
        check(db.execAndGet("PRAGMA user_version").getInt() == kSchemaMajor * 1000 + kSchemaMinor,
              "user_version committed with the schema");
        check(db.execAndGet("SELECT COUNT(*) FROM adi_meta WHERE key='created_utc' "
                            "AND value <> ''").getInt() == 1,
              "the seed rows committed with the schema");
        check(st->close(), "closed");
    }
    {
        auto st = Store::open(p, err);
        check(st != nullptr && err == StoreError::Ok, "the one-transaction file reopens");
        if (st) {
            check(st->db().execAndGet("PRAGMA foreign_keys").getInt() == 1,
                  "foreign_keys is ON after open");
            check(st->close(), "closed after reopen");
        }
    }

    const auto failed = s / "failed.adi";
    Store::failNextCreateBeforeCommitForTest();
    auto none = Store::createEmpty(failed, err);
    check(none == nullptr && err == StoreError::CannotCreate,
          "a fault after the schema, before commit, fails the create");
    check(!fs::exists(failed), "and leaves no half-built file behind");
    check(!fs::exists(fs::path(failed) += "-journal") && !fs::exists(fs::path(failed) += "-wal"),
          "and no journal sidecar either");
    {
        auto again = Store::createEmpty(failed, err);
        check(again != nullptr && err == StoreError::Ok, "the same path is reusable afterwards");
        if (again) {
            const auto tables = again->db()
                .execAndGet("SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                            "AND name NOT LIKE 'sqlite_%'").getInt();
            check(tables >= 37, "with the full schema, got " + std::to_string(tables) + " tables");
            check(again->close(), "closed");
        }
    }
}

void testCloseChecksCheckpointAndJournalMode() {
    section("closeFinalized() checks wal_checkpoint and journal_mode return values");
    Scratch s("close_check");
    StoreError err = StoreError::Ok;
    // Case 1: PRAGMA journal_mode = DELETE completes with SQLITE_OK without switching out of WAL.
    {
        const auto path = s / "stuck_wal_mode.adi";
        auto store = Store::create(path, err);
        check(store != nullptr && err == StoreError::Ok, "create writable WAL store (journal_mode check)");
        if (!store) return;
        store->db().exec("UPDATE project SET name='Edited' WHERE id=1");
        sqlite3_set_authorizer(
            store->db().getHandle(),
            [](void*, int action, const char* arg1, const char*, const char*, const char*) -> int {
                if (action == SQLITE_PRAGMA && arg1 && std::string_view(arg1) == "journal_mode")
                    return SQLITE_IGNORE;
                return SQLITE_OK;
            },
            nullptr);
        const bool closed = store->close();
        check(!closed && !store->lastError().empty(),
              "Store::close() returns false when journal_mode=DELETE does not switch to DELETE");
    }
    // Case 2: another connection pins an older WAL read snapshot, so wal_checkpoint(TRUNCATE)
    // returns busy=1 with SQLITE_OK.
    {
        const auto path = s / "busy_wal.adi";
        auto store = Store::create(path, err);
        check(store != nullptr && err == StoreError::Ok, "create writable WAL store (pinned snapshot case)");
        if (!store) return;
        store->db().exec("PRAGMA busy_timeout = 0");
        SQLite::Database reader(media::pathUtf8(path), SQLite::OPEN_READONLY);
        reader.exec("BEGIN DEFERRED");
        (void)reader.execAndGet("SELECT name FROM project WHERE id=1").getString();
        store->db().exec("UPDATE project SET name='Uncheckpointed' WHERE id=1");
        const bool closed = store->close();
        check(!closed && store->lastError().find("checkpoint") != std::string::npos,
              "Store::close() checks wal_checkpoint(TRUNCATE) result row and reports checkpoint failure");
        reader.exec("COMMIT");
    }
}

void testOpenSafetyHardening() {
    section("open safety: SQLite 3.55.0, defensive flags, views/triggers, extension/minor before writes");
    check(sqlite3_libversion_number() >= 3055000,
          std::string("linked SQLite is at least 3.55.0 (got ") + sqlite3_libversion() + ")");

    Scratch s("open_safety");
    StoreError err = StoreError::Ok;
    const auto base = s / "clean.adi";
    {
        auto st = Store::create(base, err);
        check(st != nullptr && st->close(), "create clean fixture");
    }
    {
        auto st = Store::open(base, err);
        check(st != nullptr && err == StoreError::Ok, "clean fixture opens");
        if (st) {
            int defensive = 0, trusted = 1;
            sqlite3_db_config(st->db().getHandle(), SQLITE_DBCONFIG_DEFENSIVE, -1, &defensive);
            sqlite3_db_config(st->db().getHandle(), SQLITE_DBCONFIG_TRUSTED_SCHEMA, -1, &trusted);
            check(defensive == 1, "opened project enables SQLITE_DBCONFIG_DEFENSIVE");
            check(trusted == 0, "opened project disables SQLITE_DBCONFIG_TRUSTED_SCHEMA");
            check(st->close(), "clean fixture closes");
        }
    }

    auto readAll = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };

    // Untrusted view must be refused without writing.
    const auto withView = s / "with_view.adi";
    fs::copy_file(base, withView);
    {
        SQLite::Database raw(withView.string(), SQLite::OPEN_READWRITE);
        raw.exec("CREATE VIEW v_tracks AS SELECT id FROM tracks");
    }
    const auto viewBefore = readAll(withView);
    check(Store::open(withView, err) == nullptr && err == StoreError::SchemaCorrupt &&
              readAll(withView) == viewBefore,
          "Store::open refuses a project containing a view without modifying it");

    // Untrusted trigger must be refused without writing.
    const auto withTrigger = s / "with_trigger.adi";
    fs::copy_file(base, withTrigger);
    {
        SQLite::Database raw(withTrigger.string(), SQLite::OPEN_READWRITE);
        raw.exec("CREATE TRIGGER extra_meta AFTER UPDATE ON adi_meta BEGIN SELECT 1; END");
    }
    const auto trigBefore = readAll(withTrigger);
    check(Store::open(withTrigger, err) == nullptr && err == StoreError::SchemaCorrupt &&
              readAll(withTrigger) == trigBefore,
          "Store::open refuses a project containing an unknown trigger without modifying it");

    // Tampered trigger borrowing a built-in trigger name must also be refused.
    const auto tamperedTrigger = s / "tampered_trigger.adi";
    fs::copy_file(base, tamperedTrigger);
    {
        SQLite::Database raw(tamperedTrigger.string(), SQLite::OPEN_READWRITE);
        raw.exec("DROP TRIGGER clip_volume_mark_essential;"
                 "CREATE TRIGGER clip_volume_mark_essential AFTER INSERT ON clip_volume_envelopes "
                 "BEGIN SELECT 1; END");
    }
    const auto tampBefore = readAll(tamperedTrigger);
    check(Store::open(tamperedTrigger, err) == nullptr && err == StoreError::SchemaCorrupt &&
              readAll(tamperedTrigger) == tampBefore,
          "Store::open refuses a tampered trigger borrowing a schema trigger name");

    // SC-628: a reader that knows the retired preview must not silently play 1.31.
    const auto stagedRouting = s / "track-routing.adi";
    fs::copy_file(base, stagedRouting);
    {
        // Every 1.31 song has both routing tables and the audio_io marker.
        SQLite::Database raw(stagedRouting.string(), SQLite::OPEN_READWRITE);
        check(raw.tableExists("track_inputs") && raw.tableExists("track_outputs") &&
                  raw.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.track-routing' "
                                 "AND key='audio_io' AND min_reader=1031 AND id=-1031").getInt() == 1,
              "SC-628: a new song carries both routing tables and the audio_io marker");
        raw.exec("INSERT INTO tracks(id,kind) VALUES(999,'audio');"
                 "INSERT INTO track_outputs VALUES(999,'ext_out','ext:stereo:4')");
    }
    {
        auto st = Store::open(stagedRouting, err);
        check(st && !st->readOnly() && st->essentialExtensionProblem(kPlaybackSchemaUserVersion).empty(),
              "SC-628: the new routing marker allows opening the song for editing");
        if (st) st->db().exec("UPDATE extensions SET key='audio_routes' WHERE ns='org.adidaw.track-routing'");
    }
    {
        auto st = Store::open(stagedRouting, err);
        check(st && st->readOnly() && st->lastError().find("track-routing/audio_routes") != std::string::npos,
              "SC-628: the retired routing marker opens read-only");
    }

    {
        const auto path = s / "legacy-utility.adi";
        // Stay in rollback-journal mode so going into and out of WAL cannot change the SQLite header.
        const OneDriveRoot syncRoot(path.parent_path());
        StoreError error{};
        {
            auto store = Store::create(path, error);
            if (!store) throw std::runtime_error("create legacy Utility song");
            store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio');"
                "INSERT INTO plugin_refs(id,format,uid,version) VALUES(1,'internal','org.adidaw.builtin.utility','1');"
                "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Utility');"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain) "
                "VALUES(1,'device',1,'3',1,'normalized');"
                "INSERT INTO macros(id,device_id,ord) VALUES(1,1,0);"
                "INSERT INTO macro_mappings(id,macro_id,target_device_id,target_param_ref,range_min,range_max) "
                "VALUES(1,1,1,'3',0,1)");
        }
        const auto before = readAll(path);
        for (bool readOnly : {true, false}) {
            auto song = Store::open(path, error, readOnly);
            check(song && song->readOnly() == readOnly, "v1 Utility opens without migration");
            song.reset();
            check(readAll(path) == before, "v1 Utility, Channel lane and macro remain byte-identical");
        }
    }

    const auto utility = s / "utility-marker.adi";
    fs::copy_file(base, utility);
    {
        SQLite::Database raw(utility.string(), SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO extensions(ns,key,criticality) "
                 "VALUES('org.adidaw.builtin.utility','parameter_version','essential')");
    }
    {
        auto song = Store::open(utility, err);
        check(song && !song->readOnly() && song->essentialExtensionProblem().empty(),
              "the exact Utility parameter marker is understood for writing and playback");
    }
    {
        SQLite::Database raw(utility.string(), SQLite::OPEN_READWRITE);
        raw.exec("UPDATE extensions SET key='parameter_version_3' WHERE ns='org.adidaw.builtin.utility'");
    }
    {
        auto song = Store::open(utility, err);
        check(song && song->readOnly() && song->lastError().find("parameter_version_3") != std::string::npos,
              "a future sibling of the Utility marker still opens read-only");
    }
    check(!Store::openForHeadlessApply(utility, err) && err == StoreError::SchemaTooNew,
          "headless apply refuses the unknown sibling marker");

    const auto versioned = s / "parameter-markers.adi";
    fs::copy_file(base, versioned);
    {
        SQLite::Database raw(versioned.string(), SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO extensions(ns,key,criticality) VALUES"
                 "('org.adidaw.builtin.auto-filter','parameter_version','essential'),"
                 "('org.adidaw.builtin.reverb','parameter_version','essential')");
    }
    {
        auto song = Store::open(versioned, err);
        check(song && !song->readOnly() && song->essentialExtensionProblem().empty(),
              "DF-E130: Auto Filter and Reverb parameter markers are understood");
    }
    {
        SQLite::Database raw(versioned.string(), SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO extensions(ns,key,criticality) VALUES('org.adidaw.builtin.echo','parameter_version','essential')");
    }
    check(!Store::openForHeadlessApply(versioned, err) && err == StoreError::SchemaTooNew,
          "DF-E130: an unversioned built-in's unknown marker still blocks apply");

    // Unsupported essential extension must be checked BEFORE any write (WAL or project_uuid).
    const auto extCurrent = s / "ext_current.adi";
    fs::copy_file(base, extCurrent);
    {
        SQLite::Database raw(extCurrent.string(), SQLite::OPEN_READWRITE);
        raw.exec("UPDATE adi_meta SET value='' WHERE key='project_uuid';"
                 "INSERT INTO extensions(ns,key,criticality,min_reader) "
                 "VALUES('example.addon','future','essential',1099)");
    }
    const auto extBefore = readAll(extCurrent);
    {
        auto st = Store::open(extCurrent, err);
        check(st != nullptr && err == StoreError::Ok && st->readOnly() &&
                  st->lastError().find("example.addon/future") != std::string::npos,
              "unsupported essential extension opens read-only with warning");
    }
    check(readAll(extCurrent) == extBefore,
          "unsupported essential extension writes nothing (no WAL, no project_uuid)");

    // Newer minor without edits must not write WAL header on open.
    const auto newerMinor = s / "newer_minor.adi";
    fs::copy_file(base, newerMinor);
    {
        SQLite::Database raw(newerMinor.string(), SQLite::OPEN_READWRITE);
        raw.exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
    }
    const auto newerBefore = readAll(newerMinor);
    {
        auto st = Store::open(newerMinor, err);
        check(st != nullptr && err == StoreError::Ok && !st->readOnly() && st->schemaMinor() == kSchemaMinor + 1,
              "newer minor opens without mutating on open");
    }
    check(readAll(newerMinor) == newerBefore, "newer minor file bytes stay untouched when unopened for edit");
}

}  // namespace

void testBuiltinUpgradeAfterCompaction() {
    Scratch s("builtin-range-compact");
    const auto path = s / "compacted.adi";
    StoreError err = StoreError::Ok;
    {
        auto store = Store::createNewProject(path, err);
        check(store != nullptr, "create legacy project with a compacted baseline");
        if (!store) return;
        store->db().exec("INSERT INTO plugin_refs(id,format,uid,vendor,name,version,subtype) "
                         "VALUES(10,'internal','org.adidaw.builtin.echo','ADI','Echo','1','effect')");
        for (const char* name : {"First", "Second", "Last"}) {
            OpRequest change;
            change.opType = "project.setName";
            change.payload = {{"name", name}};
            check(OpJournal(*store).commit(change).ok, "record an edit before compaction");
        }
        UndoRetentionPolicy limit;
        limit.maxTransactions = 1;
        History history(*store);
        const auto cut = history.setUndoRetentionPolicy(limit);
        check(cut.ok && cut.removedOps > 0 && cut.baseSeq > 0 && !history.readTimeline().originSeq,
              "a real compaction can leave a stored baseline without the initial point");
        check(history.undo().ok && history.canRedo(), "leave a pending Redo past the stored baseline");
    }
    auto reopened = Store::open(path, err);
    check(reopened != nullptr, "a v1 upgrade only needs the points retained by compaction");
    if (!reopened) return;
    History history(*reopened);
    const auto name = [&] { return reopened->db().execAndGet("SELECT name FROM project").getString(); };
    check(name() == "Second" && checkProject(*reopened).clean(), "the compacted live state survives migration");
    std::int64_t kept = 0;
    for (const auto& branch : history.branches())
        if (!branch.isCurrent && branch.keptRedoStateHash) kept = branch.id;
    check(kept != 0 && history.restoreKeptRedo(kept, History::StoredRestore::SessionReloadPrepared).ok &&
              name() == "Last" && reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2",
          "the pending v1 Redo survives as a restorable upgraded branch");
}

// SC-1260
void testBuiltinRangeUpgradePreservesFreezeAndHistory() {
    section("v1 built-in range upgrade preserves frozen tracks, snapshots and kept Redo");
    Scratch s("builtin-range-freeze-history");
    const auto path = s / "v1-frozen-echo.adi";
    std::int64_t preEditSnapId = 0;
    std::int64_t keptBranch = 0;
    Payload genuineV1State;
    constexpr double kV2FromQuarter = 0.25 * (48.0 / 139.0) + (76.0 / 139.0);
    constexpr double kV2FromHalf = 0.5 * (48.0 / 139.0) + (76.0 / 139.0);
    constexpr double kV2FromThreeQuarters = 0.75 * (48.0 / 139.0) + (76.0 / 139.0);
    {
        StoreError err = StoreError::Ok;
        auto store = Store::createNewProject(path, err);
        check(store != nullptr, "create project for v1 Echo range upgrade");
        if (!store) return;
        auto& db = store->db();
        db.exec("INSERT INTO plugin_refs(id,format,uid,vendor,name,version,subtype) "
                "VALUES(10,'internal','org.adidaw.builtin.echo','ADI','Echo','1','effect');"
                "INSERT INTO device_chains(id,track_id,ord,name) "
                "VALUES(10,2,0,'Devices'),(11,3,0,'Devices'),(12,4,0,'Devices');"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name,enabled) "
                "VALUES(10,10,0,10,'Echo A',1),(11,11,0,10,'Echo B',1),(12,12,0,10,'Echo C',1);"
                "INSERT INTO plugin_params(device_id,param_id,normalized_value) "
                "VALUES(10,'13',0.5),(11,'13',0.5),(12,'13',0.5);"
                "INSERT INTO media_files(id,hash_blake3,rel_path,frames,sample_rate,channels) "
                "VALUES(20,'h20','freeze/t2-pre.wav',48000,48000,2),(21,'h21','freeze/t2-post.wav',48000,48000,2),"
                "(22,'h22','freeze/t3-pre.wav',48000,48000,2),(23,'h23','freeze/t3-post.wav',48000,48000,2);");
        // Freeze tracks 2 and 3 before taking the pre-edit snapshot so both the snapshot and the live state
        // are freeze-consistent when Store::open() captures and upgrades each anchor.
        struct FrozenTrackSpec {
            std::int64_t trackId;
            std::int64_t preId;
            std::int64_t postId;
        };
        const std::array<FrozenTrackSpec, 2> specs{{{2, 20, 21}, {3, 22, 23}}};
        for (const auto& entry : specs) {
            freeze::FingerprintSpec spec;
            spec.root = entry.trackId;
            const auto fp = freeze::fingerprint(*store, spec);
            const auto idBlob = encodePayload(freeze::cacheIdentities(Payload::array(), fp));
            SQLite::Statement ins(db,
                "INSERT INTO frozen_renders(track_id,pre_media_id,post_media_id,frames,sample_rate,channels,"
                "fingerprint,identities,original_armed) VALUES(?,?,?,48000,48000,2,?,?,0)");
            ins.bind(1, entry.trackId);
            ins.bind(2, entry.preId);
            ins.bind(3, entry.postId);
            ins.bind(4, fp.hash);
            ins.bind(5, idBlob.data(), static_cast<int>(idBlob.size()));
            ins.exec();
            SQLite::Statement trk(db, "UPDATE tracks SET frozen=1,freeze_media_id=?,record_armed=0 WHERE id=?");
            trk.bind(1, entry.postId);
            trk.bind(2, entry.trackId);
            trk.exec();
        }
        const auto snap = History(*store).takeSnapshot("Before v1 Edit", 1000, 0);
        check(snap.ok, "capture manual snapshot before v1 Echo parameter edit");
        preEditSnapId = snap.id;
        OpJournal journal(*store);
        OpRequest edit;
        edit.opType = "device.setParam";
        edit.payload = {{"dev", 12}, {"param", "13"}, {"norm", 0.75}};
        edit.label = "Change Echo Input";
        edit.payload["norm"] = 0.25;
        check(journal.commit(edit).ok, "edit a second v1 branch");
        check(History(*store).takeSnapshot("Auto v1", 1500, 0, true).ok, "capture automatic v1 snapshot");
        check(History(*store).undo().ok, "undo the first v1 edit before forking");
        edit.payload["norm"] = 0.75;
        check(journal.commit(edit).ok, "commit pre-upgrade v1 Echo parameter edit on unfrozen track 4");
        for (const auto& branch : History(*store).branches())
            if (!branch.isCurrent && branch.keptRedoStateHash) keptBranch = branch.id;
        check(keptBranch != 0, "the first v1 edit has a recorded Redo line");
        // Capture a self-consistent v1 checkpoint (v1 plugin_refs, v1 params, matching v1 frozen_renders)
        // to test history.restoreState upgrading an older recorded state later.
        genuineV1State = history_detail::checkpointState(*store);
        store->close();
    }
    StoreError err = StoreError::Ok;
    // Opening the v1 frozen song read-only must keep the disk bytes untouched while
    // presenting keyed v2 TEMP shadows whose frozen fingerprints validate for Session::load().
    const auto readAll = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    const auto v1DiskBytes = readAll(path);
    {
        auto ro = Store::open(path, err, true);
        check(ro != nullptr && err == StoreError::Ok && ro->readOnly(),
              "reopen v1 frozen Echo project read-only");
        if (ro) {
            check(ro->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2" &&
                      std::fabs(ro->db().execAndGet(
                                    "SELECT normalized_value FROM plugin_params WHERE device_id=12 AND param_id='13'").getDouble() -
                                kV2FromThreeQuarters) < 1e-9,
                  "read-only open shadows v1 built-in refs and params as v2 in TEMP");
            check(ro->db().execAndGet("PRAGMA foreign_keys").getInt() == 1 &&
                      ro->db().execAndGet("SELECT count(*) FROM pragma_table_xinfo('plugin_refs') WHERE pk>0").getInt() > 0,
                  "read-only upgrade keeps keys and restores foreign key enforcement");
            bool roFreezeOk = true;
            std::vector<std::int64_t> roStale;
            try {
                roStale = freeze::staleVolumeTracks(*ro);
            } catch (const std::exception&) {
                roFreezeOk = false;
            }
            const auto roSnap = engine::SnapshotBuilder::fromStore(*ro, {}, false);
            check(roFreezeOk && roStale.empty() && roSnap != nullptr &&
                      roSnap->findTrack(2) != nullptr && roSnap->findTrack(2)->frozen,
                  "read-only v1 frozen song validates frozen_renders and builds a snapshot without throwing");
            ro->close();
        }
    }
    check(readAll(path) == v1DiskBytes, "read-only v1 frozen open leaves project bytes untouched on disk");
    auto reopened = Store::open(path, err);
    check(reopened != nullptr && err == StoreError::Ok, "reopen v1 frozen Echo project writable");
    if (!reopened) return;
    const auto backup = reopened->upgradeBackupPath();
    check(!backup.empty() && fs::is_regular_file(backup), "retiring incompatible deltas leaves a safety copy");
    if (!backup.empty() && fs::is_regular_file(backup)) {
        auto prior = Store::open(backup, err, true);
        check(prior && prior->db().execAndGet("SELECT version FROM main.plugin_refs WHERE id=10").getString() == "1" &&
                  prior->db().execAndGet("SELECT count(*) FROM ops WHERE op_type='device.setParam'").getInt() == 2,
              "the safety copy retains both original v1 edits");
    }
    check(reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2",
          "v1 Echo plugin_ref upgraded to version 2");
    const auto liveDev12 = reopened->db().execAndGet(
        "SELECT normalized_value FROM plugin_params WHERE device_id=12 AND param_id='13'").getDouble();
    check(std::fabs(liveDev12 - kV2FromThreeQuarters) < 1e-9,
          "live v1 Echo parameter value is rescaled to v2 on open");
    bool freezeValid = true;
    try {
        freeze::validate(*reopened);
    } catch (const std::exception&) {
        freezeValid = false;
    }
    check(freezeValid, "frozen_renders fingerprints stay valid after v1->v2 built-in range upgrade");
    History history(*reopened);
    const auto tlAfterOpen = history.readTimeline();
    check(tlAfterOpen.error.empty() && tlAfterOpen.steps.empty() && tlAfterOpen.snapshots.size() == 2,
          "incompatible v1 delta ops are pruned from readTimeline while manual and automatic snapshots survive as v2 roots");
    const std::array<std::int64_t, 1> track2{2};
    check(freeze::unfreeze(*reopened, track2).ok,
          "unfreezing one of two upgraded frozen tracks succeeds without cross-track deadlock");
    check(checkProject(*reopened).clean(), "rebased history after v1->v2 built-in upgrade passes checkProject()");
    check(history.canUndo() && history.undo().ok && !history.canUndo(),
          "unfreeze undoes cleanly back to the v2 baseline without replaying incompatible v1 ops");
    // Reverting to the pre-upgrade manual snapshot lands on an upgraded v2 root where new edits undo/redo cleanly.
    const auto reverted = history.revertToSnapshot(preEditSnapId, 2000, History::StoredRestore::SessionReloadPrepared);
    const auto snapDev12 = reopened->db().execAndGet(
        "SELECT normalized_value FROM plugin_params WHERE device_id=12 AND param_id='13'").getDouble();
    check(reverted.ok && reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2" &&
              std::fabs(snapDev12 - kV2FromHalf) < 1e-9,
          "reverting to pre-upgrade manual snapshot lands in v2 with upgraded pre-edit values and valid freeze state");
    OpRequest afterRevert;
    afterRevert.opType = "track.rename";
    afterRevert.payload = {{"id", 2}, {"name", "Post-Snapshot v2"}};
    afterRevert.label = "Rename After Snapshot";
    check(OpJournal(*reopened).commit(afterRevert).ok && history.undo().ok && history.redo().ok,
          "post-snapshot v2 edits commit, undo, and redo cleanly");
    // Restoring or undoing/redoing across a history.restoreState op whose checkpoint holds genuine v1 Echo upgrades cleanly.
    const auto v1Hash = history_detail::storeCheckpointContent(reopened->db(), genuineV1State);
    OpRequest restoreV1;
    restoreV1.opType = std::string(history_detail::kRestoreRedoOp);
    restoreV1.payload = {{"state_hash", v1Hash}};
    restoreV1.label = "Restore v1 State";
    CommitOptions restoreOpts;
    restoreOpts.storedHistoryReloadPrepared = true;
    check(OpJournal(*reopened).commit({&restoreV1, 1}, restoreOpts).ok &&
              reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2" &&
              std::fabs(reopened->db().execAndGet(
                            "SELECT normalized_value FROM plugin_params WHERE device_id=12 AND param_id='13'").getDouble() -
                        kV2FromThreeQuarters) < 1e-9,
          "history.restoreState upgrades genuine v1 built-in rows and frozen fingerprints immediately on install");
    check(history.undo(History::StoredRestore::SessionReloadPrepared).ok &&
              history.redo(History::StoredRestore::SessionReloadPrepared).ok &&
              reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2",
          "undo and redo across a v1 history.restoreState op leave plugin_refs in v2 with valid freeze state");
    const auto hasQuarter = [&] {
        return reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2" &&
               std::fabs(reopened->db().execAndGet(
                   "SELECT normalized_value FROM plugin_params WHERE device_id=12 AND param_id='13'").getDouble() -
                   kV2FromQuarter) < 1e-9;
    };
    check(history.restoreKeptRedo(keptBranch, History::StoredRestore::SessionReloadPrepared).ok && hasQuarter(),
          "the kept v1 Redo state restores the upgraded quarter value");
    check(history.undo(History::StoredRestore::SessionReloadPrepared).ok &&
              history.switchToBranch(keptBranch, History::StoredRestore::SessionReloadPrepared).ok && hasQuarter(),
          "the non-current branch retains its independent upgraded root");
    check(checkProject(*reopened).clean(), "the upgraded branch and kept Redo pass the project check");
    const auto migratedHead = history.head();
    reopened->close();
    auto again = Store::open(path, err);
    check(again && again->upgradeBackupPath().empty() && History(*again).head() == migratedHead &&
              std::fabs(again->db().execAndGet(
                  "SELECT normalized_value FROM plugin_params WHERE device_id=12 AND param_id='13'").getDouble() -
                  kV2FromQuarter) < 1e-9,
          "reopening leaves the upgraded value and history untouched");
}

void testBuiltinRangeUpgradeWhenLegacyRefOnlyInHistory() {
    section("v1 built-in range upgrade catches undone legacy refs in history and snapshots");
    Scratch s("builtin-range-undone-history");
    const auto path = s / "v1-undone-echo.adi";
    std::int64_t withEchoSnapId = 0;
    constexpr double kV2FromHalf = 0.5 * (48.0 / 139.0) + (76.0 / 139.0);
    {
        StoreError err = StoreError::Ok;
        auto store = Store::createNewProject(path, err);
        check(store != nullptr, "create project with an undone v1 Echo");
        if (!store) return;
        OpJournal journal(*store);
        OpRequest reg;
        reg.opType = "pluginRef.register";
        reg.payload = {{"id", 10}, {"row", {{"id", 10}, {"format", "internal"}, {"uid", "org.adidaw.builtin.echo"},
                                            {"vendor", "ADI"}, {"name", "Echo"}, {"version", "1"},
                                            {"subtype", "effect"}, {"path_hint", ""}, {"is_shell", 0},
                                            {"shell_id", nullptr}}}};
        OpRequest chain;
        chain.opType = "chain.create";
        chain.payload = {{"id", 10}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
        OpRequest dev;
        dev.opType = "device.insert";
        dev.payload = {{"id", 10}, {"chain", 10}, {"ord", 0}, {"ref", 10}, {"name", "Echo"}, {"enabled", true}};
        OpRequest param;
        param.opType = "device.setParam";
        param.payload = {{"dev", 10}, {"param", "13"}, {"norm", 0.5}};
        const std::array<OpRequest, 4> insertEcho{reg, chain, dev, param};
        check(journal.commit({insertEcho.data(), insertEcho.size()}).ok, "commit v1 Echo insertion and parameter edit");
        const auto snap = History(*store).takeSnapshot("With v1 Echo", 1000, 0);
        check(snap.ok, "snapshot the state containing v1 Echo");
        withEchoSnapId = snap.id;
        check(History(*store).undo().ok, "undo v1 Echo so live plugin_refs has no Echo row");
        // Simulate an older v1 project saved while undone before pending_redo existed.
        store->db().exec("DELETE FROM adi_meta WHERE key GLOB 'history.pending_redo.*'");
        check(store->db().execAndGet("SELECT count(*) FROM plugin_refs WHERE id=10").getInt() == 0,
              "live plugin_refs is empty before reopening");
        store->close();
    }
    StoreError err = StoreError::Ok;
    auto reopened = Store::open(path, err);
    check(reopened != nullptr && err == StoreError::Ok, "reopen project with v1 Echo only in history");
    if (!reopened) return;
    check(!reopened->upgradeBackupPath().empty() && fs::is_regular_file(reopened->upgradeBackupPath()),
          "rebasing history-only v1 Echo writes a safety copy");
    check(reopened->db().execAndGet("SELECT count(*) FROM plugin_refs WHERE id=10").getInt() == 0,
          "live state stays without Echo after open");
    History history(*reopened);
    check(!history.canRedo(), "incompatible v1 Redo delta is retired instead of replaying raw v1 values");
    std::int64_t preservedRedoBranch = 0;
    for (const auto& branch : history.branches())
        if (!branch.isCurrent && branch.keptRedoStateHash) preservedRedoBranch = branch.id;
    check(preservedRedoBranch != 0, "unnamed undone v1 Redo line is preserved as a kept branch");
    const auto reverted = history.revertToSnapshot(withEchoSnapId, 2000, History::StoredRestore::SessionReloadPrepared);
    check(reverted.ok &&
              reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2" &&
              std::fabs(reopened->db().execAndGet(
                            "SELECT normalized_value FROM plugin_params WHERE device_id=10 AND param_id='13'").getDouble() -
                        kV2FromHalf) < 1e-9,
          "reverting to snapshot with v1 Echo succeeds and lands on upgraded v2 values");
    if (preservedRedoBranch != 0) {
        check(history.restoreKeptRedo(preservedRedoBranch, History::StoredRestore::SessionReloadPrepared).ok &&
                  reopened->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2" &&
                  std::fabs(reopened->db().execAndGet(
                                "SELECT normalized_value FROM plugin_params WHERE device_id=10 AND param_id='13'").getDouble() -
                            kV2FromHalf) < 1e-9,
              "restoring the preserved v1 Redo branch lands on upgraded v2 values");
    }
    check(checkProject(*reopened).clean(), "upgraded history-only v1 project passes checkProject()");
    const auto headAfter = history.head();
    reopened->close();
    auto again = Store::open(path, err);
    check(again != nullptr && again->upgradeBackupPath().empty() && History(*again).head() == headAfter,
          "reopening a second time is a no-op");

    // A same-root history jump that upgrades a legacy v1 checkpoint must enforce SessionReloadPrepared
    // and report sessionReloadRequired instead of mutating live tables under an in-place move.
    const auto sameRootPath = s / "v1-same-root-jump.adi";
    auto sameRoot = Store::createNewProject(sameRootPath, err);
    check(sameRoot != nullptr, "create compacted project for same-root v1 upgrade guard");
    if (!sameRoot) return;
    History sameHist(*sameRoot);
    OpJournal sameJournal(*sameRoot);
    OpRequest renameBase;
    renameBase.opType = "project.setName";
    renameBase.payload = {{"name", "Base"}};
    check(sameJournal.commit(renameBase).ok, "commit initial edit before compaction");
    UndoRetentionPolicy policy;
    policy.maxTransactions = 1;
    check(sameHist.setUndoRetentionPolicy(policy).ok, "compact once to establish a stored root");
    OpRequest reg;
    reg.opType = "pluginRef.register";
    reg.payload = {{"id", 10}, {"row", {{"id", 10}, {"format", "internal"}, {"uid", "org.adidaw.builtin.echo"},
                                        {"vendor", "ADI"}, {"name", "Echo"}, {"version", "1"},
                                        {"subtype", "effect"}, {"path_hint", ""}, {"is_shell", 0},
                                        {"shell_id", nullptr}}}};
    OpRequest chain;
    chain.opType = "chain.create";
    chain.payload = {{"id", 10}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
    OpRequest dev;
    dev.opType = "device.insert";
    dev.payload = {{"id", 10}, {"chain", 10}, {"ord", 0}, {"ref", 10}, {"name", "Echo"}, {"enabled", true}};
    OpRequest param;
    param.opType = "device.setParam";
    param.payload = {{"dev", 10}, {"param", "13"}, {"norm", 0.5}};
    const std::array<OpRequest, 4> insertV1{reg, chain, dev, param};
    const auto v1Commit = sameJournal.commit({insertV1.data(), insertV1.size()});
    check(v1Commit.ok && sameHist.undo().ok, "commit and undo v1 Echo on the stored root");
    const auto headBeforeJump = sameHist.head();
    const auto refusedJump = sameHist.moveTo(v1Commit.seqs.back(), 3000, History::StoredRestore::Refuse);
    check(!refusedJump.ok && refusedJump.sessionReloadRequired && sameHist.head() == headBeforeJump &&
              sameRoot->db().execAndGet("SELECT count(*) FROM plugin_refs WHERE id=10").getInt() == 0,
          "same-root moveTo upgrading a v1 built-in refuses without SessionReloadPrepared and rolls back");
    const auto preparedJump = sameHist.moveTo(v1Commit.seqs.back(), 3001, History::StoredRestore::SessionReloadPrepared);
    check(preparedJump.ok && preparedJump.sessionReloadRequired &&
              sameRoot->db().execAndGet("SELECT version FROM plugin_refs WHERE id=10").getString() == "2" &&
              std::fabs(sameRoot->db().execAndGet(
                            "SELECT normalized_value FROM plugin_params WHERE device_id=10 AND param_id='13'").getDouble() -
                        kV2FromHalf) < 1e-9,
          "same-root moveTo with SessionReloadPrepared succeeds, flags reload and lands on upgraded v2 values");
}

// SC-165: the probe of the row. A project with three of its pages zeroed (what a failing disk or a
// broken copy leaves) used to open for writing and take an edit. It is refused, named as damaged, and
// left exactly as it was.
void testDamagedProjectIsRefused() {
    section("SC-165: a damaged project is noticed when it opens");
    Scratch s("damaged");
    StoreError err = StoreError::Ok;
    const auto path = s / "damaged.adi";
    {
        auto st = Store::create(path, err);
        check(st != nullptr && st->close(), "create the fixture");
    }
    // A short copy can fail on the header read, before the page check runs.
    const auto shortCopy = s / "truncated.adi";
    fs::copy_file(path, shortCopy);
    fs::resize_file(shortCopy, 6000);
    auto truncated = Store::open(shortCopy, err);
    check(!truncated && err == StoreError::Damaged,
          "SC-165: a truncated project gets the damage warning and backup advice");
    check(fs::file_size(shortCopy) == 6000, "opening the short copy leaves its length alone");

    std::int64_t pageSize = 0, pages = 0;
    {
        SQLite::Database raw(path.string(), SQLite::OPEN_READWRITE);
        raw.exec("CREATE TABLE probe_fill(x BLOB)");
        raw.exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<2000) "
                 "INSERT INTO probe_fill SELECT zeroblob(1500) FROM n");
        pageSize = raw.execAndGet("PRAGMA page_size").getInt64();
        pages = raw.execAndGet("PRAGMA page_count").getInt64();
    }
    check(pageSize > 0 && pages > 40, "the fixture has pages of table data to damage");
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        const std::vector<char> zeros(static_cast<std::size_t>(pageSize), 0);
        for (std::int64_t page = pages - 6; page < pages - 3; ++page) {
            file.seekp(static_cast<std::streamoff>((page - 1) * pageSize));
            file.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
        }
        check(static_cast<bool>(file), "three pages of the fixture are zeroed");
    }
    const auto readAll = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    const auto before = readAll(path);
    auto st = Store::open(path, err);
    check(st == nullptr && err == StoreError::Damaged,
          "a project with zeroed pages is not opened for writing; the error names it damaged");
    st.reset();
    check(readAll(path) == before, "the refused damaged project is left byte for byte as it was");
    check(std::string(toString(StoreError::Damaged)).find("damaged") != std::string::npos &&
              std::string(toString(StoreError::Damaged)).find("backup") != std::string::npos,
          "the message says the file is damaged, that nothing was written and points to its backups");
}

int main() {
    // Unbuffered, so the last line before a crash survives. On Windows a
    // crashing test binary loses its whole block-buffered stdout, and the
    // harness then prints a blank line where a failure should be -- which is
    // how adi_device_tests' 383 KB overrun looked like a harness glitch for
    // two runs before anyone ran the binary directly.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("adi_store_tests -- SPEC 2, 3, 11 and ADR-0009\n\n");
    testCreateAndOpen();
    testNewProjectDefaults();
    testNewProjectColourReplay();
    testProjectUuid();
    testHeadlessApplyLease();
    testWalSidecarRule();
    testWalWithoutSharedIndexOnProtectedStorage();
    testWalProjectInFolderThatRefusesNewFiles();
    testSyncedProjectCopies();
    testSynchronizedProject();
    testIdentityAndVersionGates();
    testBlobRoundTrip();
    testSchemaMatchesFile();
    testCreateIsOneTransaction();
    testCloseChecksCheckpointAndJournalMode();
    testOpenSafetyHardening();
    testDamagedProjectIsRefused();
    testBuiltinRangeUpgradePreservesFreezeAndHistory();
    testBuiltinRangeUpgradeWhenLegacyRefOnlyInHistory();
    testBuiltinUpgradeAfterCompaction();
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}
