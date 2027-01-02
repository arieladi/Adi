// SPDX-License-Identifier: GPL-3.0-or-later
//
// Upgrading an older 1.x file: ADR-0144, SPEC §11.
//
// The old files are built from the schema.sql each minor actually shipped,
// frozen under docs/format/history/, not by dropping objects from a fresh file:
// dropping would only prove the migration inverts itself. A frozen 1.0 carries
// everything 1.0 really had, comments in its DDL included, and the upgraded
// file must then match a fresh one object for object.

#include "test_groups.hpp"
#include "adi/media/media_ops.hpp"
#include "older_minor_fixture.hpp"
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/warp_map.hpp"
#include "adi/check.hpp"
#include "adi/clip_commands.hpp"
#include "adi/clip_warp_settings.hpp"
#include "adi/edit_rows.hpp"
#include "adi/engine/launch_store.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/plan.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/track_audio_output.hpp"
#include "adi/track_image.hpp"
#include "adi/warp_commands.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#ifndef ADI_SCHEMA_HISTORY_DIR
#error "ADI_SCHEMA_HISTORY_DIR must name docs/format/history"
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

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// The DDL with its comments removed and whitespace collapsed. SQLite stores a
/// CREATE statement verbatim, comments included, and 1.1 added a comment inside
/// media_files's CREATE TABLE. A migration must never rewrite an existing
/// table, so comments are the one difference a correct upgrade keeps.
std::string normalise(const std::string& sql) {
    std::string out;
    bool space = false;
    for (std::size_t i = 0; i < sql.size(); ++i) {
        if (sql[i] == '-' && i + 1 < sql.size() && sql[i + 1] == '-') {
            while (i < sql.size() && sql[i] != '\n') ++i;
            space = true;
            continue;
        }
        const char c = sql[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { space = true; continue; }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

using Object = std::tuple<std::string, std::string, std::string, std::string>;

/// Every row of sqlite_master as (type, name, table, normalised sql), as a set:
/// order is not part of the schema.
std::set<Object> objectsOf(SQLite::Database& db) {
    std::set<Object> out;
    SQLite::Statement st(db, "SELECT type, name, tbl_name, IFNULL(sql, '') FROM sqlite_master");
    while (st.executeStep())
        out.emplace(st.getColumn(0).getString(), st.getColumn(1).getString(),
                    st.getColumn(2).getString(), normalise(st.getColumn(3).getString()));
    return out;
}

std::string describeDiff(const std::set<Object>& a, const std::set<Object>& b) {
    std::string s;
    for (const auto& o : a)
        if (!b.count(o)) s += " -" + std::get<0>(o) + ":" + std::get<1>(o);
    for (const auto& o : b)
        if (!a.count(o)) s += " +" + std::get<0>(o) + ":" + std::get<1>(o);
    return s.empty() ? " <none>" : s;
}

/// ADI's own reason when it opened an older song without upgrading it, to print beside a failed check.
std::string refusalOf(const std::unique_ptr<Store>& s) {
    if (!s || s->upgradedFromMinor()) return {};
    return std::string(" -- opened ") + (s->readOnly() ? "read-only" : "for writing") + ", not upgraded; cause: \"" +
           s->upgradeRefusalCause() + "\"; message: \"" + s->lastError() + "\"";
}

int userVersion(const fs::path& p) {
    SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READONLY);
    return db.execAndGet("PRAGMA user_version").getInt();
}

/// A file exactly as schema 1.`minor` created it, with a little music in it.
fs::path buildOld(const fs::path& dir, int minor, bool embeddedMedia = false) {
    const auto p = dir / ("v1_" + std::to_string(minor) + ".adi");
    const auto ddl = readFile(fs::path(ADI_SCHEMA_HISTORY_DIR) /
                              ("schema-1." + std::to_string(minor) + ".sql"));
    SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    // The fixture is the closed file. Enable constraints before BEGIN (the
    // frozen DDL's foreign_keys pragma is a no-op inside a transaction).
    db.exec("PRAGMA page_size = 4096; PRAGMA foreign_keys = ON;");
    SQLite::Transaction fixture(db);
    db.exec(ddl);
    db.exec("INSERT INTO project(id, name) VALUES (1, 'Old Song')");
    db.exec("INSERT INTO tracks(id, kind, name) VALUES (1, 'midi', 'Keys')");
    db.exec("INSERT INTO mixer_strip(track_id) VALUES (1)");
    db.exec("INSERT INTO clips(id, track_id, kind, name, time_base, pos_ticks, length_ticks) "
            "VALUES (5, 1, 'midi', 'Riff', 0, 0, 23063040)");
    if (embeddedMedia) {
        db.exec("INSERT INTO media_files(id, hash_blake3, embedded) VALUES (9, 'abc', 1)");
        db.exec("INSERT INTO media_blobs(media_id, chunk_index, data) VALUES (9, 0, X'0102')");
    }
    fixture.commit();
    return p;
}

std::set<Object> freshObjects(const fs::path& dir) {
    StoreError e = StoreError::Ok;
    auto s = Store::createEmpty(dir / "fresh.adi", e);
    if (!s) return {};
    return objectsOf(s->db());
}

bool addRemark(Store& s) {
    OpJournal j(s);
    OpRequest r;
    r.opType = "remark.add";
    r.payload = {{"id", 1}, {"kind", "track"}, {"target", 1}, {"author", "user"},
                 {"text", "an old project can take a remark"}, {"created", 1790000000000000}};
    return j.commit(r).ok;
}

// --- the upgrade itself ------------------------------------------------------------

void testUpgradeEachMinor() {
    // All old versions are compared to the same current schema.
    test::TempDirectory reference("migrate", "fresh");
    const auto fresh = freshObjects(reference.path());
    for (int minor = 0; minor < kSchemaMinor; ++minor) {
        // ADR-0318 d12: no format is 1.26 or 1.27, so no file of theirs exists.
        if (emptySchemaMinor(minor)) continue;
        const std::string v = "1." + std::to_string(minor);
        std::printf("[a %s file opened for writing is upgraded to 1.%d]\n", v.c_str(),
                    kSchemaMinor);
        adi::test::TempDirectory temp("migrate", ("up" + std::to_string(minor)).c_str());
        const auto p = buildOld(temp.path(), minor);
        fs::path backupPath;
        check(userVersion(p) == 1000 + minor, v + ": the fixture really is " + v);

        StoreError e = StoreError::Ok;
        {
            auto s = Store::open(p, e);
            check(s != nullptr && e == StoreError::Ok, v + ": opens for writing");
            if (!s) continue;
            check(s->upgradedFromMinor() == minor, v + ": reports what it upgraded from" + refusalOf(s));
            backupPath = s->upgradeBackupPath();
            std::error_code pathError;
            check(!backupPath.empty() && fs::equivalent(backupPath.parent_path(), p.parent_path(), pathError) &&
                      fs::is_regular_file(backupPath),
                  v + ": reports a safety copy beside the source");
            if (!backupPath.empty() && fs::is_regular_file(backupPath)) {
                SQLite::Database original(media::pathUtf8(backupPath), SQLite::OPEN_READONLY);
                check(original.execAndGet("PRAGMA user_version").getInt() == 1000 + minor &&
                          original.execAndGet("SELECT name FROM tracks WHERE id=1").getString() == "Keys" &&
                          original.execAndGet("PRAGMA quick_check").getString() == "ok",
                      v + ": the copy holds the original version and data");
            }
            check(s->schemaMinor() == kSchemaMinor, v + ": now reports the current minor");
            check(s->db().execAndGet("SELECT count(*) FROM clip_warp_fade_domains").getInt() == 0,
                  v + ": migration creates no retained Warp fades for existing clips");
            check(s->db().execAndGet("PRAGMA user_version").getInt() == kUserVersion,
                  v + ": user_version is current");
            check(s->db().execAndGet("SELECT value FROM adi_meta WHERE key = 'schema_minor'")
                          .getString() == std::to_string(kSchemaMinor),
                  v + ": adi_meta.schema_minor agrees");
            const auto got = objectsOf(s->db());
            check(got == fresh, v + ": sqlite_master matches a fresh file:" +
                                    describeDiff(got, fresh));
            check(s->db().execAndGet("SELECT name FROM tracks WHERE id = 1").getString() == "Keys",
                  v + ": the existing data is untouched");
            const int storedRate = minor < 9 ? 48000 : 44100;
            check(s->db().execAndGet("SELECT sample_rate FROM project").getInt() == storedRate,
                  v + ": the stored sample rate is preserved across the upgrade");

            check(addRemark(*s), v + ": remark.add works");
            History h(*s);
            const auto snap = h.takeSnapshot("", 1790000000000000, 0);
            check(snap.ok && snap.name == "Old Song 2026-09-21 14:13",
                  v + ": a history snapshot works: " + snap.name + snap.error);
            const auto rep = checkProject(*s);
            check(rep.clean() && rep.warnings == 0, v + ": check is clean");
        }
        {
            auto s = Store::open(p, e);
            check(s && !s->upgradedFromMinor().has_value() && s->upgradeBackupPath().empty() &&
                      !backupPath.empty() && fs::is_regular_file(backupPath),
                  v + ": the next open leaves the original safety copy in place");
        }
    }
}

void testEmbeddedMediaSurvives() {
    section("a 1.0 file with embedded media is upgraded, and its media left alone");
    adi::test::TempDirectory temp("migrate", "media");
    const auto p = buildOld(temp.path(), 0, /*embeddedMedia=*/true);
    StoreError e = StoreError::Ok;
    auto s = Store::open(p, e);
    check(s != nullptr && e == StoreError::Ok, "the upgrade does not refuse it");
    if (!s) return;
    check(s->db().execAndGet("SELECT embedded FROM media_files WHERE id = 9").getInt() == 1 &&
              s->db().execAndGet("SELECT COUNT(*) FROM media_blobs").getInt() == 1,
          "the embedded row and its bytes are still there -- extracting is not this job");
    const auto rep = checkProject(*s);
    check(rep.errors == 1 && rep.findings.size() == 1 && rep.findings[0].code == "media.embedded",
          "check reports exactly the embedded media, as for any 1.0 file");
    bool refused = false;
    try {
        s->db().exec("INSERT INTO media_blobs(media_id, chunk_index, data) VALUES (9, 1, X'03')");
    } catch (const std::exception&) {
        refused = true;
    }
    check(refused, "but the 1.1 triggers now refuse any NEW embedded bytes");
}

// --- what must not be written ---------------------------------------------------------

void testReadOnlyNeverWrites() {
    section("a read-only open never writes; missing tables read as empty");
    adi::test::TempDirectory temp("migrate", "ro");
    const auto p = buildOld(temp.path(), 1);
    const auto before = readFile(p);
    StoreError e = StoreError::Ok;
    {
        auto s = Store::open(p, e, /*readOnly=*/true);
        check(s != nullptr && e == StoreError::Ok, "opens read-only");
        if (!s) return;
        check(s->schemaMinor() == 1 && !s->upgradedFromMinor(), "and says it is still 1.1");
        check(s->db().execAndGet("SELECT COUNT(*) FROM remarks").getInt() == 0,
              "a table 1.1 lacks reads as empty, not as an error");
        History h(*s);
        check(h.listSnapshots().empty(), "and so does history_snapshots");
        check(!addRemark(*s), "writing is still refused");
        check(checkProject(*s).clean(), "check runs clean on it");
    }
    check(readFile(p) == before, "the file's bytes are identical afterwards");
    check(userVersion(p) == 1001, "user_version is still 1001");
    auto upgraded = Store::open(p, e);
    check(upgraded && upgraded->upgradedFromMinor() == 1 &&
              !upgraded->db().execAndGet("SELECT value FROM adi_meta WHERE key='project_uuid'").getString().empty(),
          "the first writable open both upgrades and assigns the project's id" + refusalOf(upgraded));
}

void testNewerMinorUntouched() {
    section("a newer minor is never touched (SPEC 11)");
    adi::test::TempDirectory temp("migrate", "newer");
    const auto p = temp.path() / "newer.adi";
    {
        StoreError e = StoreError::Ok;
        auto s = Store::createEmpty(p, e);
        if (!s) return;
        s->db().exec("CREATE TABLE future_things(id INTEGER PRIMARY KEY, x TEXT) STRICT");
        s->db().exec("INSERT INTO future_things VALUES (1, 'from 1." +
                     std::to_string(kSchemaMinor + 1) + "')");
        s->db().exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
    }
    StoreError e = StoreError::Ok;
    {
        auto s = Store::open(p, e);
        check(s != nullptr && e == StoreError::Ok, "opens for writing");
        if (!s) return;
        check(s->schemaMinor() == kSchemaMinor + 1 && !s->upgradedFromMinor(),
              "reports the newer minor and upgraded nothing");
        check(s->db().execAndGet("SELECT COUNT(*) FROM future_things").getInt() == 1,
              "its unknown table survives");
    }
    check(userVersion(p) == kUserVersion + 1, "user_version was not rewritten");
}

void testFailureLeavesTheOldFile() {
    section("a step that fails leaves the file exactly at its old version");
    adi::test::TempDirectory temp("migrate", "fail");
    const auto p = buildOld(temp.path(), 1);
    {
        // A third-party writer already used the name 1.3 needs. The 1.2 step
        // succeeds, the 1.3 step fails, and the 1.2 step must not survive it.
        SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
        db.exec("CREATE TABLE history_snapshots(theirs TEXT) STRICT");
        db.exec("INSERT INTO history_snapshots VALUES ('keep me')");
    }
    StoreError e = StoreError::Ok;
    auto s = Store::open(p, e);
    check(s == nullptr && e == StoreError::MigrationFailed, "the open fails, and says why");
    SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READONLY);
    check(db.execAndGet("PRAGMA user_version").getInt() == 1001, "user_version is still 1001");
    check(db.execAndGet("SELECT COUNT(*) FROM sqlite_master WHERE name = 'remarks'").getInt() == 0,
          "the 1.2 step's table was rolled back, not left half-upgraded");
    check(db.execAndGet("SELECT value FROM adi_meta WHERE key = 'schema_minor'").getString() == "1",
          "adi_meta still says 1");
    check(db.execAndGet("SELECT theirs FROM history_snapshots").getString() == "keep me",
          "and the other writer's table is untouched");
}

void testProjectDefaultMigration() {
    section("1.9 changes the default, preserving project values without executing untrusted triggers");
    adi::test::TempDirectory temp("migrate", "project-default");
    const auto p = buildOld(temp.path(), 8);
    {
        SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
        db.exec("UPDATE project SET sample_rate=96000, ppq=123456, length_ticks=700, "
                "timecode_origin_ns=800, frame_rate_num=30000,frame_rate_den=1001,"
                "render_bit_depth=16,author='Author',notes='Notes';");
    }
    StoreError error{};
    auto s = Store::open(p, error);
    check(s && error == StoreError::Ok, "the default migration opens a 1.8 project");
    if (!s) return;
    auto& db = s->db();
    check(db.execAndGet("SELECT count(*) FROM project WHERE id=1 AND name='Old Song' "
        "AND sample_rate=96000 AND ppq=123456 AND length_ticks=700 AND timecode_origin_ns=800 "
        "AND frame_rate_num=30000 AND frame_rate_den=1001 AND render_bit_depth=16 "
        "AND author='Author' AND notes='Notes'").getInt() == 1, "every stored project value is preserved");
    db.exec("DELETE FROM project; INSERT INTO project(id,name) VALUES(1,'Again');");
    check(db.execAndGet("SELECT sample_rate FROM project").getInt() == 44100,
          "an omitted rate really defaults to 44100");

    // A 1.8 project carrying an untrusted trigger on project must be refused on open.
    adi::test::TempDirectory trigTemp("migrate", "project-trigger");
    const auto withTrig = buildOld(trigTemp.path(), 8);
    {
        SQLite::Database raw(media::pathUtf8(withTrig), SQLite::OPEN_READWRITE);
        raw.exec("CREATE TABLE project_audit(n INTEGER);"
                 "CREATE TRIGGER project_insert AFTER INSERT ON project BEGIN "
                 "INSERT INTO project_audit VALUES(1); END;");
    }
    const auto before = readFile(withTrig);
    check(!Store::open(withTrig, error) && error == StoreError::SchemaCorrupt && readFile(withTrig) == before,
          "a 1.8 project with an untrusted trigger is refused untouched");
}

void testProjectMigrationRefusesDataLoss() {
    for (const bool foreignKey : {false, true}) {
        adi::test::TempDirectory temp("migrate", foreignKey ? "project-fk" : "project-column");
        const auto p = buildOld(temp.path(), 8);
        {
            SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
            if (foreignKey) db.exec("CREATE TABLE project_child(id INTEGER REFERENCES PrOjEcT(id) ON DELETE CASCADE);"
                                    "INSERT INTO project_child VALUES(1)");
            else db.exec("ALTER TABLE project ADD COLUMN custom TEXT DEFAULT 'keep me'");
        }
        const auto before = readFile(p);
        StoreError error{};
        const auto s = Store::open(p, error);
        check(!s && error == StoreError::MigrationFailed && readFile(p) == before,
              "an unsafe extension causes an unchanged-file failure instead of data loss");
    }
}

void testUpgradeCopiesCommittedWal() {
    section("the safety copy includes a change committed to the WAL");
    adi::test::TempDirectory temp("migrate", "upgrade-wal");
    const auto p = buildOld(temp.path(), 8);
    SQLite::Database prior(media::pathUtf8(p), SQLite::OPEN_READWRITE);
    check(prior.execAndGet("PRAGMA journal_mode=WAL").getString() == "wal", "the old writer enters WAL mode");
    prior.exec("PRAGMA wal_autocheckpoint=0");
    prior.exec("UPDATE tracks SET name='Uncheckpointed Keys' WHERE id=1");
    StoreError error{};
    const auto upgraded = Store::open(p, error);
    check(upgraded && error == StoreError::Ok && !upgraded->upgradeBackupPath().empty(),
          "writable open migrates after publishing the safety copy" + refusalOf(upgraded));
    if (!upgraded || upgraded->upgradeBackupPath().empty())
        return;
    SQLite::Database original(media::pathUtf8(upgraded->upgradeBackupPath()), SQLite::OPEN_READONLY);
    check(original.execAndGet("PRAGMA user_version").getInt() == 1008 &&
              original.execAndGet("SELECT name FROM tracks WHERE id=1").getString() == "Uncheckpointed Keys" &&
              original.execAndGet("PRAGMA journal_mode").getString() == "delete",
          "a standalone old-format copy keeps committed data from the WAL");
}

fs::path buildSongAt23(const fs::path& dir, const char* name);

#ifndef _WIN32
struct UpgradePathSwap {
    fs::path project, displaced, replacement;
    bool beforePublication;
    sqlite3* writer = nullptr;
    bool attempted = false;
    std::error_code error;
};

// An application lease protects against ADI's own file operations. On POSIX a
// separate sync process can still replace the pathname beneath an open file.
UpgradePathSwap* activeUpgradeSwap = nullptr;

int swapUpgradePath(unsigned, void* context, void* statement, void*) {
    auto& swap = *static_cast<UpgradePathSwap*>(context);
    auto* stmt = static_cast<sqlite3_stmt*>(statement);
    const auto* sql = sqlite3_sql(stmt);
    if (!sql || swap.attempted) return 0;
    const std::string_view text(sql);
    auto* db = sqlite3_db_handle(stmt);
    if (text.starts_with("BEGIN IMMEDIATE")) swap.writer = db;
    const bool atSwap = swap.beforePublication ? text == "PRAGMA journal_mode=DELETE" && db != swap.writer
                                              : text == "PRAGMA user_version" && db == swap.writer;
    if (!swap.writer || !atSwap) return 0;
    swap.attempted = true;
    fs::rename(swap.project, swap.displaced, swap.error);
    if (!swap.error) fs::rename(swap.replacement, swap.project, swap.error);
    return 0;
}

int traceUpgradeOpen(sqlite3* db, char**, const sqlite3_api_routines*) {
    if (!activeUpgradeSwap) return SQLITE_OK;
    return sqlite3_trace_v2(db, SQLITE_TRACE_STMT, swapUpgradePath, activeUpgradeSwap);
}

class ScopedUpgradePathSwap {
public:
    explicit ScopedUpgradePathSwap(UpgradePathSwap& swap) {
        if (sqlite3_auto_extension(extension()) != SQLITE_OK)
            throw std::runtime_error("could not install the migration test trace");
        activeUpgradeSwap = &swap;
    }
    ~ScopedUpgradePathSwap() {
        sqlite3_cancel_auto_extension(extension());
        activeUpgradeSwap = nullptr;
    }
private:
    using Extension = void (*)();
    static Extension extension() { return reinterpret_cast<Extension>(traceUpgradeOpen); }
};

void testUpgradeRefusesReplacedPath() {
    section("a replaced source pathname cannot publish a pre-upgrade copy or run DDL");
    for (bool beforePublication : {false, true}) {
        const std::string when = beforePublication ? "before publication" : "after the writer lock";
        adi::test::TempDirectory temp("migrate", "upgrade-replaced");
        const auto project = buildSongAt23(temp.path(), "incoming.adi");
        const auto replacement = temp.path() / "replacement.adi";
        const auto displaced = temp.path() / "original.adi";
        fs::copy_file(project, replacement);
        {
            SQLite::Database other(replacement.string(), SQLite::OPEN_READWRITE);
            other.exec("UPDATE tracks SET name='Replacement Keys' WHERE id=12");
        }
        const auto originalBytes = readFile(project);
        const auto replacementBytes = readFile(replacement);
        UpgradePathSwap swap{project, displaced, replacement, beforePublication, nullptr, false, {}};
        StoreError error{};
        {
            const ScopedUpgradePathSwap hook(swap);
            const auto opened = Store::open(project, error);
            check(!opened && error == StoreError::MigrationBackupFailed,
                  when + ": the identity mismatch refuses the safety copy");
        }
        check(swap.attempted && !swap.error, when + ": the test replaced the project pathname");
        if (!swap.attempted || swap.error) continue;
        check(readFile(displaced) == originalBytes && readFile(project) == replacementBytes,
              when + ": the original and replacement both keep their bytes");
        const bool noBackup = std::none_of(fs::directory_iterator(temp.path()), fs::directory_iterator{},
            [](const auto& file) { return file.path().filename().string().starts_with("Before upgrade from "); });
        check(noBackup, when + ": no pre-upgrade copy was published");
    }
}

void testUpgradeRequiresSafetyCopy() {
    if (geteuid() == 0) return; // Root can write to the fixture regardless of the mode.
    section("an unwritable directory prevents upgrading the source");
    adi::test::TempDirectory temp("migrate", "upgrade-protected");
    const auto p = buildOld(temp.path(), 8);
    const auto before = readFile(p);
    fs::permissions(temp.path(), fs::perms::owner_write, fs::perm_options::remove);
    StoreError error{};
    {
        // No safety copy can be made here, so no upgrade runs: the project
        // opens read-only (ADR-0278 d4) and Save As keeps changes.
        const auto result = Store::open(p, error);
        check(result && result->readOnly() && !result->upgradedFromMinor() && error == StoreError::Ok,
              "open shows the older project read-only instead of upgrading it");
    }
    StoreError writerError{};
    const auto writer = Store::openForHeadlessApply(p, writerError);
    fs::permissions(temp.path(), fs::perms::owner_write, fs::perm_options::add);
    check(!writer && writerError == StoreError::MigrationBackupFailed,
          "a headless writer explains why it cannot make a safety copy");
    check(readFile(p) == before, "the original project stays byte-for-byte unchanged");
}
#endif

// --- how it runs -------------------------------------------------------------------

std::vector<std::string> g_trace;
int traceStatement(unsigned, void*, void* stmt, void*) {
    char* sql = sqlite3_expanded_sql(static_cast<sqlite3_stmt*>(stmt));
    if (sql) {
        g_trace.emplace_back(sql);
        sqlite3_free(sql);
    }
    return 0;
}

void testOrder() {
    section("one step per used minor, in order, user_version last");
    const auto& steps = migrationSteps();
    bool contiguous = !steps.empty() && steps.back().toMinor == kSchemaMinor;
    int expected = 1;
    for (const auto& step : steps) {
        while (emptySchemaMinor(expected)) ++expected;
        contiguous = contiguous && step.toMinor == expected++;
    }
    check(contiguous, "the step table covers 1.1 to the current minor, once each, passing over the empty numbers");
    check(std::none_of(steps.begin(), steps.end(), [](const auto& step) { return emptySchemaMinor(step.toMinor); }),
          "no step is written for a number ADR-0318 d12 leaves empty");

    adi::test::TempDirectory temp("migrate", "order");
    const auto p = buildOld(temp.path(), 0);
    SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
    g_trace.clear();
    sqlite3_trace_v2(db.getHandle(), SQLITE_TRACE_STMT, traceStatement, nullptr);
    std::string err;
    check(migrateToCurrent(db, 0, err), "migrateToCurrent runs: " + err);
    sqlite3_trace_v2(db.getHandle(), 0, nullptr, nullptr);

    const auto at = [&](const std::string& needle) {
        for (std::size_t i = 0; i < g_trace.size(); ++i)
            if (g_trace[i].find(needle) != std::string::npos) return static_cast<long>(i);
        return -1L;
    };
    long lastCreate = -1;
    for (std::size_t i = 0; i < g_trace.size(); ++i)
        if (g_trace[i].rfind("CREATE", 0) == 0) lastCreate = static_cast<long>(i);
    const long version = at("PRAGMA user_version =");
    const long meta = at("UPDATE adi_meta");
    check(version > lastCreate && version > meta && lastCreate >= 0,
          "user_version is set after every CREATE and the adi_meta update (at " +
              std::to_string(version) + ", last CREATE " + std::to_string(lastCreate) + ")");
    check(at("media_never_embedded_insert") < at("TABLE remarks") &&
              at("TABLE remarks") < at("TABLE history_snapshots"),
          "the minors' objects are created in minor order");
    check(!migrateToCurrent(db, kSchemaMinor, err), "there is nothing to upgrade at the current minor");
}

/// The numbers in `text` after the first `marker`, up to the closing brace.
std::set<int> numbersAfter(const std::string& text, const std::string& marker) {
    std::set<int> out;
    const auto at = text.find(marker);
    if (at == std::string::npos) return out;
    const auto open = text.find('{', at);
    const auto close = text.find('}', open);
    if (open == std::string::npos || close == std::string::npos) return out;
    std::istringstream list(text.substr(open + 1, close - open - 1));
    for (std::string item; std::getline(list, item, ',');)
        if (item.find_first_of("0123456789") != std::string::npos) out.insert(std::stoi(item));
    return out;
}

/// ADR-0318 d12: the empty numbers. The migration, check 9 of
/// tools/validate_schema.py and the table of collab/RESERVATIONS.md must name
/// the same six; a difference would leave a step that no file can reach or a
/// file that no step upgrades.
void testEmptyMinors() {
    section("the empty numbers of ADR-0318 d12 are one list, passed over by the migration");
    const std::set<int> cpp(kEmptySchemaMinors.begin(), kEmptySchemaMinors.end());
    const auto root = fs::path(ADI_SCHEMA_HISTORY_DIR).parent_path().parent_path().parent_path();
    const auto python = numbersAfter(readFile(root / "tools" / "validate_schema.py"), "\nEMPTY_MINORS =");
    check(cpp == std::set<int>{26, 27, 29, 32, 40, 49} && python == cpp,
          "kEmptySchemaMinors is EMPTY_MINORS of tools/validate_schema.py");
    std::set<int> reserved;
    {
        std::istringstream table(readFile(root / "collab" / "RESERVATIONS.md"));
        for (std::string line; std::getline(table, line);)
            if (line.rfind("| 1.", 0) == 0 && line.find("stays empty (ADR-0318 d12)") != std::string::npos)
                reserved.insert(std::stoi(line.substr(4)));
    }
    check(reserved == cpp, "and the rows of collab/RESERVATIONS.md that stay empty");
    for (const int minor : kEmptySchemaMinors)
        check(!fs::exists(fs::path(ADI_SCHEMA_HISTORY_DIR) / ("schema-1." + std::to_string(minor) + ".sql")),
              "no frozen file exists for the empty 1." + std::to_string(minor));

    // A file that claims an empty number was not written by ADI: refuse it,
    // rather than guess which objects it has.
    adi::test::TempDirectory temp("migrate", "empty-minor");
    const auto p = buildOld(temp.path(), 25);
    {
        SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
        db.exec("PRAGMA user_version = 1026");
    }
    StoreError error{};
    auto s = Store::open(p, error);
    check(!s && error == StoreError::MigrationFailed, "a file that claims 1.26 is not upgraded");
    s.reset();
    bool copied = false;
    for (const auto& entry : fs::directory_iterator(temp.path()))
        copied = copied || entry.path().filename().string().rfind("Before upgrade", 0) == 0;
    check(userVersion(p) == 1026 && !copied, "it keeps its number, and no safety copy is made for it");
    SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
    std::string err;
    check(!migrateToCurrent(db, 27, err) && err.find("1.27") != std::string::npos,
          "the migration names the empty number it refuses: " + err);
}

/// A 1.24 song as that format made it, from the frozen schema: tracks, an
/// Arrangement with audio and MIDI clips, fades, a clip volume curve, a fade
/// shape, Auto Fades, automation, a marker and a foreign extension row. No
/// Session table exists in it.
fs::path buildSongAt24(const fs::path& dir, const char* name) {
    const auto file = dir / name;
    SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    old.exec("PRAGMA page_size = 4096");
    old.exec(readFile(fs::path(ADI_SCHEMA_HISTORY_DIR) / "schema-1.24.sql"));
    old.exec("INSERT INTO project(id,name) VALUES(1,'Song before Session View');"
             "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120.0),(23063040,96.5);"
             "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4),(23063040,7,8);"
             "INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Voice'),(12,'midi','Keys'),(13,'group','Bus');"
             "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(11,-6.0,0.25),(12,0,0),(13,0,0);"
             "INSERT INTO lanes(id,track_id,ord,name) VALUES(31,11,0,'Take 1');"
             "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
             "VALUES(70,'session-migration-source','voice.wav',48000,1,96000);"
             "INSERT INTO clips(id,track_id,lane_id,kind,name,pos_ticks,length_ticks,fade_in_ticks,fade_out_ticks,gain_db) "
             "VALUES(21,11,NULL,'audio','Verse',0,5765760,720720,1441440,-3.5),"
             "(22,11,31,'audio','Take',5765760,5765760,0,0,0),"
             "(23,12,NULL,'midi','Riff',0,23063040,0,0,0),"
             "(24,12,NULL,'midi','Fill',23063040,5765760,0,0,0);"
             "INSERT INTO clips(id,track_id,kind,name,time_base,pos_ns,length_ns) "
             "VALUES(25,11,'audio','Linear',1,0,2000000000);"
             "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
             "VALUES(21,70,0,48000),(22,70,48000,48000),(25,70,0,96000);"
             "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(101,23,'notes',X'00FF00FF');"
             "INSERT INTO clip_volume_envelopes(clip_id,data) VALUES(21,X'0102');"
             "INSERT INTO clip_fade_shapes(clip_id,in_shape,out_shape) VALUES(21,X'03',NULL);"
             "INSERT INTO auto_fade_settings VALUES(0,NULL,1,1,0,4.0,6.0,'equalPower');"
             "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,param_name,value_domain) "
             "VALUES(81,'track',11,'volume','Volume','real');"
             "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(91,81,NULL,X'00010203');"
             "INSERT INTO markers(id,pos_ticks,name) VALUES(61,5765760,'Chorus');"
             "INSERT INTO extensions(ns,key,criticality,data) VALUES('example.addon','notes','advisory',X'0102');");
    return file;
}

/// Every row of every table, as text, keyed by table. BLOBs are hex.
std::map<std::string, std::vector<std::string>> allRows(SQLite::Database& db) {
    std::map<std::string, std::vector<std::string>> out;
    std::vector<std::string> tables;
    {
        SQLite::Statement names(db, "SELECT name FROM main.sqlite_master WHERE type='table' "
                                    "AND name NOT LIKE 'sqlite_%' ORDER BY name");
        while (names.executeStep())
            tables.push_back(names.getColumn(0).getString());
    }
    for (const auto& table : tables) {
        auto& rows = out[table];
        SQLite::Statement query(db, "SELECT * FROM main.\"" + table + "\"");
        while (query.executeStep()) {
            std::string row;
            for (int column = 0; column < query.getColumnCount(); ++column) {
                const auto value = query.getColumn(column);
                if (value.isNull()) {
                    row += "NULL|";
                } else if (value.isBlob()) {
                    static constexpr char digits[] = "0123456789ABCDEF";
                    const auto* bytes = static_cast<const unsigned char*>(value.getBlob());
                    row += "x'";
                    for (int i = 0; i < value.getBytes(); ++i) {
                        row += digits[bytes[i] >> 4];
                        row += digits[bytes[i] & 15];
                    }
                    row += "'|";
                } else {
                    row += value.getString() + "|";
                }
            }
            rows.push_back(std::move(row));
        }
        std::sort(rows.begin(), rows.end());
    }
    return out;
}

const std::vector<std::string> kSessionTables{"scenes", "clip_slots", "clip_launch"};

/// The marker every 1.30 song carries, as allRows() prints its row, under
/// its id 0, which no allocator hands out.
const std::string kWarpMarkerRow =
    "0|org.adidaw.clip-warp|settings|project|NULL|essential|1030|application/octet-stream|NULL|";
/// What a reader below 1.30 is told about that marker alone.
const std::string kWarpRefusal =
    "Unsupported essential project extension org.adidaw.clip-warp/settings (minimum reader 1.30)";

/// The marker every 1.31 song carries, as allRows() prints its row, under
/// its id -1031.
const std::string kRoutingMarkerRow =
    "-1031|org.adidaw.track-routing|audio_io|project|NULL|essential|1031|application/octet-stream|NULL|";
/// What a reader below 1.31 is told about that marker alone.
const std::string kRoutingRefusal =
    "Unsupported essential project extension org.adidaw.track-routing/audio_io (minimum reader 1.31)";
/// What a reader below 1.30 is told about both markers.
const std::string kWarpAndRoutingRefusal = kWarpRefusal + ", org.adidaw.track-routing/audio_io (minimum reader 1.31)";

/// True when a reader's gate names nothing but the schema markers that every
/// song of 1.30 or later carries: the Warp marker of 1.30 and the routing
/// marker of 1.31 (or nothing at all).
bool onlyWarpMarker(const std::string& problem) {
    return problem.empty() || problem == kWarpRefusal || problem == kRoutingRefusal ||
           problem == kWarpAndRoutingRefusal;
}

/// The rows an upgrade from 1.`fromMinor` may add, taken out of `after`:
/// each later minor's tables, which must be there and empty, the version
/// stamp and project identity in adi_meta, and the marker rows the 1.30 and
/// 1.31 steps write. Returns what is wrong, or an empty string.
std::string takeUpgradeRows(std::map<std::string, std::vector<std::string>>& before,
                            std::map<std::string, std::vector<std::string>>& after, int fromMinor) {
    std::string wrong;
    for (const auto& table : tablesAddedAfter(fromMinor)) {
        if (!after.count(table) || !after.at(table).empty()) wrong += " " + table + " is missing or not empty;";
        after.erase(table);
    }
    const auto meta = [](std::vector<std::string>& rows) {
        rows.erase(std::remove_if(rows.begin(), rows.end(), [](const std::string& row) {
            return row.rfind("schema_minor|", 0) == 0 || row.rfind("project_uuid|", 0) == 0;
        }), rows.end());
    };
    meta(before["adi_meta"]);
    meta(after["adi_meta"]);
    if (fromMinor < kClipBeatOriginSchemaUserVersion % 1000) {
        auto& rows = after["extensions"];
        const auto marker = std::find(rows.begin(), rows.end(), kWarpMarkerRow);
        if (marker == rows.end()) wrong += " the 1.30 step wrote no clip-warp marker;";
        else rows.erase(marker);
    }
    if (fromMinor < kTrackRoutingSchemaUserVersion % 1000) {
        auto& rows = after["extensions"];
        const auto marker = std::find(rows.begin(), rows.end(), kRoutingMarkerRow);
        if (marker == rows.end()) wrong += " the 1.31 step wrote no track-routing marker;";
        else rows.erase(marker);
    }
    for (const auto& [table, rows] : before)
        if (!after.count(table) || after.at(table) != rows) wrong += " " + table;
    for (const auto& [table, rows] : after)
        if (!before.count(table)) wrong += " +" + table;
    return wrong;
}

/// The names of the objects every step after 1.`fromMinor` adds.
std::set<std::string> objectsAddedAfter(int fromMinor) {
    std::set<std::string> out;
    for (const auto& step : migrationSteps())
        if (step.toMinor > fromMinor) out.insert(step.objects.begin(), step.objects.end());
    return out;
}

/// The names of the objects in `after` that `before` lacks, or whose
/// definition changed.
std::set<std::string> namesAdded(const std::set<Object>& before, const std::set<Object>& after) {
    std::set<std::string> out;
    for (const auto& object : after)
        if (!before.count(object)) out.insert(std::get<1>(object));
    return out;
}

void testSessionMigration() {
    section("schema 1.25: a 1.24 song opens and nothing in it changes (step test a)");
    const auto& steps = migrationSteps();
    const auto sessionStep = std::find_if(steps.begin(), steps.end(), [](const auto& step) {
        return step.toMinor == kSessionSchemaUserVersion % 1000;
    });
    check(kSessionSchemaUserVersion == 1025 && kUserVersion >= kSessionSchemaUserVersion &&
              sessionStep != steps.end() && sessionStep->objects.size() == 9,
          "the Session step is the released 1.25 step: three tables, an index and five triggers");

    adi::test::TempDirectory temp("migrate", "session");
    const auto file = buildSongAt24(temp.path(), "before-session.adi");
    {
        // A song saved by an older ADI was last written by an older SQLite.
        // Its number sits in header bytes 96-99; SQLite only reads it there.
        std::fstream header(file, std::ios::in | std::ios::out | std::ios::binary);
        header.seekp(96);
        const char olderSqlite[4]{0x00, 0x2E, 0x3F, static_cast<char>(0xD9)}; // 3031001
        header.write(olderSqlite, sizeof olderSqlite);
    }
    std::set<Object> objectsBefore;
    std::map<std::string, std::vector<std::string>> rowsBefore;
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READONLY);
        objectsBefore = objectsOf(old);
        rowsBefore = allRows(old);
        check(old.execAndGet("PRAGMA user_version").getInt() == 1024 && !old.tableExists("scenes") &&
                  !old.tableExists("clip_slots") && !old.tableExists("clip_launch") &&
                  old.execAndGet("SELECT count(*) FROM clips").getInt() == 5 &&
                  old.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 2,
              "the fixture is a real, non-empty 1.24 file without a Session table");
    }
    const auto bytesBefore = readFile(file);

    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly(), "the 1.24 song opens for writing");
    if (!project) return;
    auto& db = project->db();
    check(project->schemaMinor() == kSchemaMinor &&
              db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "both version fields advance to the current minor");
    const auto objectsAfter = objectsOf(db);
    check(std::includes(objectsAfter.begin(), objectsAfter.end(), objectsBefore.begin(), objectsBefore.end()),
          "the Session step rewrites no existing definition:" + describeDiff(objectsBefore, objectsAfter));
    auto rowsAfter = allRows(db);
    for (const auto& table : kSessionTables)
        check(rowsAfter.count(table) == 1 && rowsAfter.at(table).empty(),
              "the new table " + table + " is there and empty");
    // The later steps' tables are empty too; adi_meta holds the version stamp,
    // and 1.30 writes its one marker. The rest must stay.
    auto expected = rowsBefore;
    const auto changed = takeUpgradeRows(expected, rowsAfter, 24);
    check(changed.empty(), "every row of every table is unchanged, the version stamp aside:" +
                               (changed.empty() ? std::string(" <none>") : changed));
    check(project->essentialExtensionProblem().empty(),
          "the upgraded song has nothing a reader must be warned of");

    section("schema 1.25: a safety copy of the 1.24 file lies beside it (step test b)");
    const auto backup = project->upgradeBackupPath();
    std::error_code ec;
    check(project->upgradedFromMinor() == 24 && !backup.empty() && fs::is_regular_file(backup) &&
              fs::canonical(backup.parent_path(), ec) == fs::canonical(file.parent_path(), ec) &&
              backup.filename().string().rfind("Before upgrade from 1.24-", 0) == 0,
          "the upgrade is reported and its copy sits in the song's own folder" + refusalOf(project));
    if (!backup.empty() && fs::is_regular_file(backup)) {
        // SQLite's backup writes four fields of the file header anew: the
        // change counter (bytes 24-27), the schema cookie (40-43), the
        // version-valid-for number (92-95) and the number of the SQLite that
        // wrote the file (96-99), which differs when an older ADI saved the
        // song. Every other byte is the 1.24 file.
        auto copyBytes = readFile(backup);
        auto originalBytes = bytesBefore;
        const bool sized = copyBytes.size() == originalBytes.size() && copyBytes.size() > 100;
        if (sized) {
            for (const std::ptrdiff_t at :
                 {std::ptrdiff_t{24}, std::ptrdiff_t{40}, std::ptrdiff_t{92}, std::ptrdiff_t{96}}) {
                std::fill_n(copyBytes.begin() + at, 4, '\0');
                std::fill_n(originalBytes.begin() + at, 4, '\0');
            }
        }
        check(sized && copyBytes == originalBytes,
              "the safety copy is byte for byte the 1.24 file, SQLite's header bookkeeping aside");
        SQLite::Database original(media::pathUtf8(backup), SQLite::OPEN_READONLY);
        check(original.execAndGet("PRAGMA user_version").getInt() == 1024 && !original.tableExists("scenes") &&
                  allRows(original) == rowsBefore,
              "the copy is still a 1.24 song with every row it had");
    }
    check(project->close(), "the upgraded song closes");
    project.reset();

    auto again = Store::open(file, error);
    check(again && error == StoreError::Ok && !again->upgradedFromMinor().has_value() &&
              again->upgradeBackupPath().empty(),
          "the next open finds a current file and makes no second copy");
}

/// A 1.24 song may hold a track with a legacy id at or below zero. Before
/// 1.25 the player read no Session data; since 1.25 the tables always exist.
/// The song must still open and play, and its clips stay in the Arrangement.
void testNegativeTrackIdAfterSessionStep() {
    section("schema 1.25: a 1.24 song with a negative legacy track id opens and plays");
    adi::test::TempDirectory temp("migrate", "negative-track");
    const auto file = temp.path() / "negative-track.adi";
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        old.exec("PRAGMA page_size = 4096");
        old.exec(readFile(fs::path(ADI_SCHEMA_HISTORY_DIR) / "schema-1.24.sql"));
        old.exec("INSERT INTO project(id,name) VALUES(1,'Negative legacy track');"
                 "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120.0);"
                 "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4);"
                 "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Keys',0),"
                 "(-1,'midi','Negative legacy ID',1),(2,'master','Main',2);"
                 "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(1,0,0),(-1,0,0),(2,0,0);"
                 "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) "
                 "VALUES(21,-1,'midi','Old riff',0,960);");
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && project->upgradedFromMinor() == 24 && !project->readOnly(),
          "the 1.24 song with track id -1 is upgraded and opens for writing");
    if (!project) return;
    check(project->db().execAndGet("SELECT count(*) FROM tracks WHERE id=-1").getInt() == 1 &&
              project->db().execAndGet("SELECT track_id FROM clips WHERE id=21").getInt() == -1,
          "the negative track and its clip are kept as they were");
    std::string launchError;
    try {
        const auto data = engine::launch::readLaunchData(*project, rows::readModel(*project));
        check(data.slots().empty() && !data.findSlotForClip(21) && !data.hasTrack(-1),
              "the Session data is empty and the old clip stays in the Arrangement");
    } catch (const std::exception& exception) {
        launchError = exception.what();
    }
    check(launchError.empty(), "the Session data of the upgraded song is read: " + launchError);
    engine::Session session;
    engine::SessionSpec spec;
    spec.maxFrames = 64;
    const bool loaded = session.load(*project, {}, spec);
    check(loaded, "the player loads the upgraded song: " + session.error());
    if (loaded) {
        session.transport().play();
        std::array<float, 64> left{}, right{};
        float* out[]{left.data(), right.data()};
        engine::AudioIo io;
        io.out = out;
        io.numOut = 2;
        io.frames = 64;
        session.process(io);
        check(session.transport().playing(), "the upgraded song plays");
    }
}

OpRequest sessionOp(const char* type, Payload payload) {
    OpRequest request;
    request.opType = type;
    request.payload = std::move(payload);
    return request;
}

/// The song's Session data as text, for comparing before and after.
std::string sessionRows(SQLite::Database& db) {
    std::string out;
    const auto rows = allRows(db);
    for (const auto* table : {"scenes", "clip_slots", "clip_launch"}) {
        out += std::string(table) + ":";
        for (const auto& row : rows.at(table)) out += " " + row;
        out += "\n";
    }
    SQLite::Statement marker(db, "SELECT criticality, min_reader FROM extensions "
                                 "WHERE ns='org.adidaw.session' AND key='clip_slots'");
    out += "marker:";
    while (marker.executeStep())
        out += " " + marker.getColumn(0).getString() + "/" + marker.getColumn(1).getString();
    SQLite::Statement clips(db, "SELECT id, track_id, IFNULL(lane_id,'-'), IFNULL(pos_ticks,'-') FROM clips ORDER BY id");
    out += "\nclips:";
    while (clips.executeStep())
        out += " " + clips.getColumn(0).getString() + "@" + clips.getColumn(1).getString() + "/" +
               clips.getColumn(2).getString() + "/" + clips.getColumn(3).getString();
    return out;
}

void testSessionSongSavesAndReopens() {
    section("schema 1.25: a new song with Session data saves, closes and opens again with Undo (step test c)");
    adi::test::TempDirectory temp("migrate", "session-new");
    const auto file = temp.path() / "session-song.adi";
    StoreError error{};
    auto project = Store::create(file, error);
    check(project && error == StoreError::Ok && project->schemaMinor() == kSchemaMinor,
          "a new song is created at the current minor with the Session tables");
    if (!project) return;
    project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Drums'),(22,'midi','Bass');"
                       "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
                       "(41,21,'audio','Loop',5765760,5765760),(51,22,'midi','Line',0,23063040);");
    const auto empty = sessionRows(project->db());
    const std::vector<OpRequest> requests{
        sessionOp("scene.create", {{"id", 11}, {"ord", 0}, {"name", "Verse"}, {"color", 17}}),
        sessionOp("scene.create", {{"id", 12}, {"ord", 1}, {"name", "Chorus"}}),
        sessionOp("scene.setTempo", {{"id", 12}, {"bpm", 132.5}}),
        sessionOp("scene.setEnabled", {{"id", 12}, {"tempo", true}}),
        sessionOp("session.setSlotClip", {{"track", 21}, {"scene", 11}, {"clip", 41}}),
        sessionOp("session.setSlotClip", {{"track", 22}, {"scene", 12}, {"clip", 51}}),
        sessionOp("session.setLaunchMode", {{"clip", 41}, {"mode", 2}}),
        sessionOp("session.setLaunchQuant", {{"clip", 41}, {"quant", 14}}),
        sessionOp("session.setStopButton", {{"track", 22}, {"scene", 11}, {"on", false}}),
    };
    std::vector<std::string> states{empty};
    for (const auto& request : requests) {
        const auto result = OpJournal(*project).commit(request);
        check(result.ok, request.opType + " commits: " + result.error);
        if (!result.ok) return;
        states.push_back(sessionRows(project->db()));
    }
    const auto authored = states.back();
    check(project->db().execAndGet("SELECT count(*) FROM clips WHERE id=41 AND pos_ticks=0 AND lane_id IS NULL").getInt() == 1 &&
              project->db().execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.session' AND "
                                       "key='clip_slots' AND criticality='essential' AND min_reader=1025").getInt() == 1,
          "the slotted clip moved to zero and the first occupied slot wrote the 1.25 marker");
    check(project->close(), "the Session song closes");
    project.reset();

    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor(),
          "the Session song opens again for writing, with no upgrade");
    if (!project) return;
    check(sessionRows(project->db()) == authored, "scenes, slots, launch settings and the marker are intact");
    check(project->essentialExtensionProblem().empty(), "this build reads the Session marker");
    const auto model = rows::readModel(*project);
    check(model.slotClips.size() == 2 && model.clips.empty(),
          "the slotted clips stay out of the Arrangement's model");

    // History rules: the journal is in the file, so Undo reaches past the reopen.
    History history(*project);
    bool undone = true;
    for (auto state = states.size() - 1; state > 0; --state) {
        const auto result = history.undo();
        undone = undone && result.ok && sessionRows(project->db()) == states[state - 1];
        if (!undone) {
            check(false, "Undo after reopen restores step " + std::to_string(state - 1) + ": " + result.error);
            break;
        }
    }
    check(undone && sessionRows(project->db()) == empty && !history.canUndo(),
          "after reopening, Undo takes every Session edit back, one by one, to the song without them");
    bool redone = true;
    for (std::size_t state = 1; state < states.size() && redone; ++state)
        redone = history.redo().ok && sessionRows(project->db()) == states[state];
    check(redone && sessionRows(project->db()) == authored, "Redo brings every edit back");
    check(project->close(), "the song closes after Undo and Redo");
}

void testOlderReaderRefusesSessionSong() {
    section("schema 1.25: an older reader refuses a Session song in one sentence (step test d)");
    adi::test::TempDirectory temp("migrate", "session-older");
    const auto file = temp.path() / "session-song.adi";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create a Session song");
        if (!project) return;
        project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Drums');"
                           "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
                           "(41,21,'audio','Loop',0,5765760);");
        for (const auto& request : {sessionOp("scene.create", {{"id", 11}, {"ord", 0}}),
                                    sessionOp("session.setSlotClip", {{"track", 21}, {"scene", 11}, {"clip", 41}})}) {
            const auto result = OpJournal(*project).commit(request);
            check(result.ok, request.opType + " commits: " + result.error);
        }
        check(project->close(), "the Session song closes");
    }
    const auto bytes = readFile(file);
    StoreError error{};
    auto project = Store::open(file, error, true);
    check(project && error == StoreError::Ok, "the song opens read-only to be read by an older reader's gate");
    if (!project) return;
    // The reader's version gate: the same inspection Store::open runs, at 1.24.
    const auto older = project->essentialExtensionProblem(kSessionSchemaUserVersion - 1);
    // This is a reader without Session code. Main's own 1.24 build is not one:
    // it already knew the marker and opens a 1.25 song under SPEC 11 with the
    // sentence for a newer format.
    // Since 1.30 every song also carries the Warp settings marker, which the
    // same sentence names first, and since 1.31 the routing marker, last.
    check(older == "Unsupported essential project extension org.adidaw.clip-warp/settings (minimum reader 1.30), "
                   "org.adidaw.session/clip_slots (minimum reader 1.25), "
                   "org.adidaw.track-routing/audio_io (minimum reader 1.31)",
          "a reader without Session code is told in one sentence what it cannot read: " + older);
    check(onlyWarpMarker(project->essentialExtensionProblem(kSessionSchemaUserVersion)),
          "a 1.25 reader has no Session marker to refuse");
    project.reset();
    check(readFile(file) == bytes, "the refused song is byte for byte unchanged");
}

/// The Session tables' ownership rules and extension gate, in a 1.24 song
/// upgraded to 1.25: what testReservedSessionSchema proved on the staged
/// tables before 1.25 was switched on.
void testSessionOwnership() {
    section("schema 1.25: an upgraded song keeps Session View's ownership rules");
    adi::test::TempDirectory temp("migrate", "session-rules");
    const auto file = buildSongAt24(temp.path(), "rules.adi");
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && project->upgradedFromMinor() == 24,
          "the 1.24 song is upgraded to the current minor" + refusalOf(project));
    if (!project) return;
    auto& db = project->db();
    db.exec("INSERT INTO tracks(id,kind) VALUES(10,'midi'),(20,'audio');"
            "INSERT INTO lanes(id,track_id) VALUES(1,10);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) "
            "VALUES(1,10,'midi',0,500),(2,10,'midi',20,500),(3,10,'midi',0,500);"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(10,20,'audio',1,0,2000);"
            "INSERT INTO scenes(id,ord,name,tempo_bpm,signature_numerator,signature_denominator) "
            "VALUES(1,0,'first',128.25,7,8),(2,1,'second',140,4,4),(3,2,'third',120,4,4);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(10,1,1),(20,2,10);"
            "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(10,2,0),(10,3,1);"
            "INSERT INTO clip_launch(clip_id,launch_mode,launch_quant,follow_a,follow_a_scene_id) "
            "VALUES(1,3,14,9,3);");
    check(db.execAndGet("SELECT tempo_bpm FROM scenes WHERE id=1 AND tempo_enabled=0 "
                        "AND signature_enabled=0 AND signature_numerator=7 AND signature_denominator=8")
                   .getDouble() == 128.25,
          "stored dormant tempo and signature keep their authored values");
    check(db.execAndGet("SELECT sum(has_stop) FROM clip_slots").getInt() == 3 &&
              db.execAndGet("SELECT count(*) FROM clip_slots WHERE clip_id IS NULL").getInt() == 2,
          "sparse empty cells and their Stop overrides coexist");

    const auto denied = [&](const char* sql) {
        try {
            SQLite::Transaction transaction(db);
            db.exec(sql);
            transaction.commit();
        } catch (const SQLite::Exception&) {
            return true;
        }
        return false;
    };
    check(denied("UPDATE clip_slots SET clip_id=1 WHERE scene_id=2 AND track_id=10"),
          "one clip cannot occupy two cells");
    check(denied("UPDATE clip_slots SET clip_id=2 WHERE scene_id=2 AND track_id=10"),
          "a nonzero Arrangement clip cannot appear in a slot");
    check(denied("INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(20,3,3)"),
          "a slot refuses another track's clip");
    check(denied("UPDATE clips SET pos_ticks=1 WHERE id=1") && denied("UPDATE clips SET track_id=20 WHERE id=1") &&
              denied("UPDATE clips SET lane_id=1 WHERE id=1") && denied("UPDATE clips SET pos_ticks=1 WHERE id=10") &&
              denied("UPDATE clips SET pos_ns=1 WHERE id=10"),
          "an owned clip cannot change its track, its lane or its zero origin");
    check(denied("INSERT INTO clip_launch(clip_id) VALUES(3)") &&
              denied("UPDATE clip_launch SET launch_quant=15 WHERE clip_id=1"),
          "a launch row needs slot ownership and a valid quantization");
    check(denied("DELETE FROM scenes WHERE id=3") && denied("UPDATE scenes SET follow_a=9 WHERE id=2"),
          "a Jump keeps its stable target until it is changed");
    {
        SQLite::Transaction transaction(db);
        db.exec("INSERT INTO clip_launch(clip_id) VALUES(90);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(20,4,90);"
                "INSERT INTO clips(id,track_id,kind,pos_ticks) VALUES(90,20,'midi',0);"
                "INSERT INTO scenes(id,ord) VALUES(4,3);");
        transaction.commit();
    }
    check(db.execAndGet("SELECT count(*) FROM clip_launch WHERE clip_id=90").getInt() == 1,
          "alphabetical history ingest can restore launch settings before slots, clips and scenes");
    check(denied("INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(20,3,91);"
                 "INSERT INTO clips(id,track_id,kind,pos_ticks) VALUES(91,20,'midi',5);"),
          "reverse-order history ingest still checks a slotted clip's origin");
    check(SQLite::Statement(db, "PRAGMA foreign_key_check").executeStep() == false,
          "Session foreign keys are clean");

    adi::test::seedSessionMarker(db);
    const auto outdated = project->essentialExtensionProblem(kSessionSchemaUserVersion - 1);
    check(outdated.find("org.adidaw.session/clip_slots") != std::string::npos &&
              outdated.find("minimum reader 1.25") != std::string::npos,
          "a reader without Session code names the Session marker and the minor it needs");
    check(onlyWarpMarker(project->essentialExtensionProblem(kSessionSchemaUserVersion)),
          "a 1.25 reader recognizes the Session marker");
    db.exec("INSERT INTO extensions(ns,key,criticality) VALUES('example.addon','metadata','advisory')");
    check(onlyWarpMarker(project->essentialExtensionProblem(kSessionSchemaUserVersion)),
          "advisory rows do not block playback");
    db.exec("INSERT INTO extensions(ns,key,criticality,min_reader) "
            "VALUES('example.addon','performance','essential',1020)");
    check(project->essentialExtensionProblem(kSessionSchemaUserVersion).find("example.addon/performance") !=
              std::string::npos,
          "unknown essential data stays unknown even when its minimum version is older");
    const auto extensions = db.execAndGet("SELECT count(*) FROM extensions").getInt();
    check(project->close(), "the Session song closes");
    project = Store::open(file, error, true);
    check(project && error == StoreError::Ok &&
              project->lastError().find("example.addon/performance") != std::string::npos,
          "open leaves the song readable and records the warning");
    if (!project) return;
    check(project->db().execAndGet("SELECT count(*) FROM extensions").getInt() == extensions,
          "open keeps the essential and advisory rows");
    check(project->db().execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              project->db().execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "and says it is the current schema");
}

// --- schema 1.28: the MPE zone sent to a hardware MIDI output ----------------

/// A hardware MIDI output's channel_map as ADI writes it: CBOR with the port
/// and channel, and since 1.28 an optional zone and member count.
std::vector<std::byte> midiMap(const std::string& port, int channel, const char* zone = nullptr, int members = 0) {
    Payload map{{"midiPort", port}, {"midiChannel", channel}};
    if (zone) {
        map["mpeZone"] = zone;
        map["mpeMembers"] = members;
    }
    return encodePayload(map);
}

void insertMidiOutput(SQLite::Database& db, std::int64_t id, std::int64_t track, const std::vector<std::byte>& map) {
    SQLite::Statement insert(db, "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,channel_map) "
                                 "VALUES(?, 'track', ?, 'hw_out', 0, 'main', ?)");
    insert.bind(1, id);
    insert.bind(2, track);
    insert.bind(3, map.data(), static_cast<int>(map.size()));
    insert.exec();
}

/// A 1.25 song as that format made it, from the frozen schema: two MIDI
/// tracks playing hardware synths, an audio route, Arrangement clips with
/// fades and a clip volume curve, Session scenes with a slotted clip, its
/// launch settings and the Session marker, automation and a foreign
/// extension row.
fs::path buildSongAt25(const fs::path& dir, const char* name) {
    const auto file = dir / name;
    SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    old.exec("PRAGMA page_size = 4096");
    old.exec(readFile(fs::path(ADI_SCHEMA_HISTORY_DIR) / "schema-1.25.sql"));
    old.exec("INSERT INTO project(id,name) VALUES(1,'Song before MPE outputs');"
             "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120.0),(23063040,96.5);"
             "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4);"
             "INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Voice'),(12,'midi','Keys'),"
             "(13,'group','Bus'),(14,'midi','Lead');"
             "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(11,-6.0,0.25),(12,0,0),(13,0,0),(14,-1.5,0);"
             "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
             "VALUES(70,'mpe-migration-source','voice.wav',48000,1,96000);"
             "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks,fade_in_ticks,fade_out_ticks,gain_db) "
             "VALUES(21,11,'audio','Verse',0,5765760,720720,1441440,-3.5),"
             "(23,12,'midi','Riff',0,23063040,0,0,0),(24,14,'midi','Line',5765760,5765760,0,0,0),"
             "(26,12,'midi','Slot',0,5765760,0,0,0);"
             "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(21,70,0,48000);"
             "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(101,23,'notes',X'00FF00FF'),"
             "(102,26,'notes',X'01020304');"
             "INSERT INTO auto_fade_settings VALUES(0,NULL,1,1,0,4.0,6.0,'equalPower');"
             "INSERT INTO scenes(id,ord,name,tempo_bpm,tempo_enabled) VALUES(1,0,'Intro',120.0,0),(2,1,'Drop',132.5,1);"
             "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(12,1,26);"
             "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(14,2,0);"
             "INSERT INTO clip_launch(clip_id,launch_mode,launch_quant) VALUES(26,2,14);"
             "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(203,'track',11,'track',13,'main');"
             "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,param_name,value_domain) "
             "VALUES(81,'track',11,'volume','Volume','real');"
             "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(91,81,NULL,X'00010203');"
             "INSERT INTO markers(id,pos_ticks,name) VALUES(61,5765760,'Chorus');"
             "INSERT INTO extensions(ns,key,criticality,data) VALUES('example.addon','notes','advisory',X'0102');");
    // The clip volume curve and the fade-in shape as 1.24 and 1.25 write them.
    const auto curve = encodePayload({{"version", 1}, {"points", Payload::array({
        {{"frame", 0.0}, {"db", -6.0}, {"tension", 0.0}}, {{"frame", 24000.0}, {"db", 0.0}, {"tension", 0.5}}})}});
    const auto shape = encodePayload({{"version", 1}, {"points", Payload::array({
        {{"position", 0.0}, {"gain", 0.0}, {"tension", 0.25}}, {{"position", 1.0}, {"gain", 1.0}, {"tension", 0.0}}})}});
    SQLite::Statement fades(old, "INSERT INTO clip_volume_envelopes(clip_id,data) VALUES(21,?)");
    fades.bind(1, curve.data(), static_cast<int>(curve.size()));
    fades.exec();
    SQLite::Statement shapes(old, "INSERT INTO clip_fade_shapes(clip_id,in_shape,out_shape) VALUES(21,?,NULL)");
    shapes.bind(1, shape.data(), static_cast<int>(shape.size()));
    shapes.exec();
    insertMidiOutput(old, 201, 12, midiMap("out:synth-a", 3));
    insertMidiOutput(old, 202, 14, midiMap("out:synth-b", 10));
    adi::test::seedSessionMarker(old);
    return file;
}

/// The hardware MIDI outputs a reader sees, as text: route, port, channel and zone.
std::string midiOutputs(const Store& store) {
    std::string out;
    const auto model = rows::readModel(store);
    for (const auto& route : model.routing) {
        if (!route.midiOutput) continue;
        const auto& output = *route.midiOutput;
        out += std::to_string(route.id) + ":" + std::to_string(route.srcId) + ">" + output.port + "/" +
               std::to_string(output.channel);
        if (output.mpeZone)
            out += std::string(output.mpeZone->upper ? "/upper" : "/lower") + std::to_string(output.mpeZone->memberCount);
        out += " ";
    }
    return out;
}

void testMpeMigration() {
    section("schema 1.28: a 1.25 song opens and nothing in it changes (step test a)");
    const auto& steps = migrationSteps();
    const auto mpeStep = std::find_if(steps.begin(), steps.end(), [](const auto& step) {
        return step.toMinor == kMidiMpeSchemaUserVersion % 1000;
    });
    check(kMidiMpeSchemaUserVersion == 1028 && kUserVersion >= kMidiMpeSchemaUserVersion && mpeStep != steps.end() &&
              mpeStep->objects.empty() && std::prev(mpeStep)->toMinor == 25,
          "the MPE step is the released 1.28 step, right after 1.25, and adds no object");

    adi::test::TempDirectory temp("migrate", "mpe");
    const auto file = buildSongAt25(temp.path(), "before-mpe.adi");
    {
        // A song saved by an older ADI was last written by an older SQLite.
        std::fstream header(file, std::ios::in | std::ios::out | std::ios::binary);
        header.seekp(96);
        const char olderSqlite[4]{0x00, 0x2E, 0x3F, static_cast<char>(0xD9)}; // 3031001
        header.write(olderSqlite, sizeof olderSqlite);
    }
    std::set<Object> objectsBefore;
    std::map<std::string, std::vector<std::string>> rowsBefore;
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READONLY);
        objectsBefore = objectsOf(old);
        rowsBefore = allRows(old);
        check(old.execAndGet("PRAGMA user_version").getInt() == 1025 &&
                  old.execAndGet("SELECT count(*) FROM routing WHERE dst_kind='hw_out' AND channel_map IS NOT NULL").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM clip_slots WHERE clip_id IS NOT NULL").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM clip_volume_envelopes").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 3,
              "the fixture is a real 1.25 song with hardware MIDI outputs, Session data and fades");
    }
    const auto bytesBefore = readFile(file);

    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly(), "the 1.25 song opens for writing");
    if (!project) return;
    auto& db = project->db();
    check(project->schemaMinor() == kSchemaMinor && db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "both version fields advance to the current minor");
    // 1.28 itself adds no object; the later steps add only their own.
    const auto objectsAfter = objectsOf(db);
    check(std::includes(objectsAfter.begin(), objectsAfter.end(), objectsBefore.begin(), objectsBefore.end()) &&
              namesAdded(objectsBefore, objectsAfter) == objectsAddedAfter(28),
          "the 1.28 step adds no object and rewrites no definition:" + describeDiff(objectsBefore, objectsAfter));
    auto rowsAfter = allRows(db);
    auto expected = rowsBefore;
    const auto changed = takeUpgradeRows(expected, rowsAfter, 25);
    check(changed.empty(), "every row of every table is unchanged, the version stamp aside, CBOR byte for byte:" +
                               (changed.empty() ? std::string(" <none>") : changed));
    check(midiOutputs(*project) == "201:12>out:synth-a/3 202:14>out:synth-b/10 ",
          "both hardware outputs still play on their channel, with no zone: " + midiOutputs(*project));
    const auto model = rows::readModel(*project);
    check(model.slotClips.size() == 1 && project->essentialExtensionProblem().empty(),
          "the Session clip stays in its slot and the song has nothing a reader must be warned of");

    section("schema 1.28: a safety copy of the 1.25 file lies beside it (step test b)");
    const auto backup = project->upgradeBackupPath();
    std::error_code ec;
    check(project->upgradedFromMinor() == 25 && !backup.empty() && fs::is_regular_file(backup) &&
              fs::canonical(backup.parent_path(), ec) == fs::canonical(file.parent_path(), ec) &&
              backup.filename().string().rfind("Before upgrade from 1.25-", 0) == 0,
          "the upgrade is reported and its copy sits in the song's own folder" + refusalOf(project));
    if (!backup.empty() && fs::is_regular_file(backup)) {
        // SQLite's backup writes the change counter (24-27), the schema cookie
        // (40-43), the version-valid-for number (92-95) and the writer's
        // SQLite number (96-99) anew. Every other byte is the 1.25 file.
        auto copyBytes = readFile(backup);
        auto originalBytes = bytesBefore;
        const bool sized = copyBytes.size() == originalBytes.size() && copyBytes.size() > 100;
        if (sized) {
            for (const std::ptrdiff_t at :
                 {std::ptrdiff_t{24}, std::ptrdiff_t{40}, std::ptrdiff_t{92}, std::ptrdiff_t{96}}) {
                std::fill_n(copyBytes.begin() + at, 4, '\0');
                std::fill_n(originalBytes.begin() + at, 4, '\0');
            }
        }
        check(sized && copyBytes == originalBytes,
              "the safety copy is byte for byte the 1.25 file, SQLite's header bookkeeping aside");
        SQLite::Database original(media::pathUtf8(backup), SQLite::OPEN_READONLY);
        check(original.execAndGet("PRAGMA user_version").getInt() == 1025 && allRows(original) == rowsBefore,
              "the copy is still a 1.25 song with every row it had");
    }
    check(project->close(), "the upgraded song closes");
    project.reset();
    auto again = Store::open(file, error);
    check(again && error == StoreError::Ok && !again->upgradedFromMinor().has_value() &&
              again->upgradeBackupPath().empty() && midiOutputs(*again) == "201:12>out:synth-a/3 202:14>out:synth-b/10 ",
          "the next open finds a current file, makes no second copy and reads the same outputs");
}

OpRequest hardwareOutput(std::int64_t id, std::int64_t track, const std::string& port, int channel,
                         const char* zone = nullptr, int members = 0) {
    Payload payload{{"id", id}, {"srcKind", "track"}, {"src", track}, {"dstKind", "hw_out"}, {"dst", 0},
                    {"kind", "main"}, {"midiPort", port}, {"midiChannel", channel}};
    if (zone) {
        payload["mpeZone"] = zone;
        payload["mpeMembers"] = members;
    }
    return sessionOp("routing.connect", std::move(payload));
}

void testMpeSongSavesAndReopens() {
    section("schema 1.28: a new song with MPE outputs saves, closes and opens again with Undo (step test c)");
    adi::test::TempDirectory temp("migrate", "mpe-new");
    const auto file = temp.path() / "mpe-song.adi";
    StoreError error{};
    auto project = Store::create(file, error);
    check(project && error == StoreError::Ok && project->schemaMinor() == kSchemaMinor &&
              rows::midiMpeRoutingAvailable(*project),
          "a new song is created at the current minor and takes an MPE zone");
    if (!project) return;
    project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'midi','Keys'),(22,'midi','Lead');"
                       "INSERT INTO mixer_strip(track_id) VALUES(21),(22);");
    // The edits as the MIDI To chooser makes them: a change of output is the
    // old route's disconnect and the new route's connect, in one step.
    const std::vector<std::vector<OpRequest>> edits{
        {hardwareOutput(81, 21, "out:synth", 1, "lower", 15)},
        {sessionOp("routing.disconnect", {{"id", 81}}), hardwareOutput(82, 21, "out:synth", 1, "upper", 3)},
        {hardwareOutput(83, 22, "out:keys", 5, "upper", 1)},
        {sessionOp("routing.disconnect", {{"id", 83}}), hardwareOutput(84, 22, "out:keys", 5, "lower", 1)},
    };
    const auto state = [&] {
        const auto rows = allRows(project->db());
        std::string routes;
        for (const auto& row : rows.at("routing")) routes += row + "\n";
        return midiOutputs(*project) + "\n" + routes;
    };
    std::vector<std::string> states{state()};
    for (const auto& edit : edits) {
        const auto result = OpJournal(*project).commit(edit);
        check(result.ok, edit.back().opType + " commits: " + result.error);
        if (!result.ok) return;
        states.push_back(state());
    }
    const auto authored = states.back();
    check(midiOutputs(*project) == "82:21>out:synth/1/upper3 84:22>out:keys/5/lower1 ",
          "the zones are written: " + midiOutputs(*project));
    check(onlyWarpMarker(project->essentialExtensionProblem(kSessionSchemaUserVersion)),
          "an MPE output writes no marker; a 1.25 reader meets only the marker of every 1.30 song");
    check(project->close(), "the MPE song closes");
    project.reset();

    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor(),
          "the MPE song opens again for writing, with no upgrade");
    if (!project) return;
    check(state() == authored, "both outputs and their zones are intact after reopening");

    History history(*project);
    bool undone = true;
    for (auto step = states.size() - 1; step > 0 && undone; --step) {
        const auto result = history.undo();
        undone = result.ok && state() == states[step - 1];
        check(undone, "Undo after reopen restores step " + std::to_string(step - 1) + ": " + result.error);
    }
    check(undone && midiOutputs(*project).empty() && !history.canUndo(),
          "after reopening, Undo takes every output edit back, one by one, to the song without them");
    bool redone = true;
    for (std::size_t step = 1; step < states.size() && redone; ++step)
        redone = history.redo().ok && state() == states[step];
    check(redone && state() == authored, "Redo brings every zone back");

    const auto refused = OpJournal(*project).commit(hardwareOutput(85, 21, "out:synth", 1, "upper", 16));
    const auto halfPair = [&] {
        auto request = hardwareOutput(86, 21, "out:synth", 1, "upper", 2);
        request.payload.erase("mpeMembers");
        return OpJournal(*project).commit(request);
    }();
    check(!refused.ok && !halfPair.ok && state() == authored,
          "sixteen members or half a pair are refused and change nothing");
    check(project->close(), "the song closes after Undo and Redo");
}

/// Step test d. An older ADI does not refuse a 1.28 song. A newer minor opens
/// read-write (SPEC 11), 1.28 writes no marker, and the MPE reader on main
/// since #872 asks the song's own version, not the build's. This build
/// stands in for a 1.25 build by opening a song one minor newer than itself.
void testOlderReaderKeepsMpe() {
    section("schema 1.28: an older ADI opens an MPE song read-write and keeps the zone (step test d)");
    adi::test::TempDirectory temp("migrate", "mpe-older");
    const auto file = temp.path() / "mpe-song.adi";
    std::vector<std::byte> zoned;
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create an MPE song");
        if (!project) return;
        project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'midi','Keys');"
                           "INSERT INTO mixer_strip(track_id) VALUES(21);");
        const auto result = OpJournal(*project).commit(hardwareOutput(81, 21, "out:synth", 4, "upper", 7));
        check(result.ok, "store an upper zone of seven members: " + result.error);
        check(onlyWarpMarker(project->essentialExtensionProblem(kSessionSchemaUserVersion)),
              "a 1.25 reader's extension gate finds no MPE marker to refuse");
        zoned = midiMap("out:synth", 4, "upper", 7);
        // As a 1.25 build sees a 1.28 song: one minor newer than itself.
        // One minor newer than this build (it may be an empty number; SPEC 11 treats every newer minor alike).
        project->db().exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
        check(project->close(), "the MPE song closes");
    }
    const auto blob = [](Store& store) {
        SQLite::Statement row(store.db(), "SELECT channel_map FROM routing WHERE id=81");
        if (!row.executeStep() || row.getColumn(0).isNull()) return std::vector<std::byte>{};
        const auto* bytes = static_cast<const std::byte*>(row.getColumn(0).getBlob());
        return std::vector<std::byte>(bytes, bytes + row.getColumn(0).getBytes());
    };
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor() &&
              project->schemaMinor() == kSchemaMinor + 1,
          "the older build opens the newer song for writing and upgrades nothing");
    if (!project) return;
    check(rows::midiMpeRoutingAvailable(*project) && midiOutputs(*project) == "81:21>out:synth/4/upper7 ",
          "it reads the zone, because the reader asks the song's version");
    const auto rename = OpJournal(*project).commit(sessionOp("track.rename", {{"id", 21}, {"name", "Keys 2"}}));
    const auto removed = OpJournal(*project).commit(sessionOp("routing.disconnect", {{"id", 81}}));
    History history(*project);
    const auto restored = history.undo();
    check(rename.ok && removed.ok && restored.ok && blob(*project) == zoned,
          "an edit, a disconnect and its Undo keep the CBOR byte for byte");
    check(project->close(), "the older build closes the song");
    project.reset();
    check(userVersion(file) == kUserVersion + 1, "and leaves the newer version stamp as it was");
    project = Store::open(file, error);
    check(project && blob(*project) == zoned && midiOutputs(*project) == "81:21>out:synth/4/upper7 ",
          "the zone is still there when the song opens again");
}

// --- schema 1.30: a clip's beat origin and its own Warp settings --------------

constexpr std::int64_t kQuarter = 5765760;

std::vector<std::byte> warpMap(const std::vector<WarpMarker>& markers, std::uint64_t frames) {
    const auto written = audio::writeWarpMap(markers, frames);
    if (written.bytes.empty()) throw std::runtime_error("could not write a Warp map fixture");
    return written.bytes;
}

void setWarpMarkers(SQLite::Database& db, std::int64_t clip, const std::vector<std::byte>& map) {
    SQLite::Statement update(db, "UPDATE audio_clips SET warp_markers=? WHERE clip_id=?");
    update.bind(1, map.data(), static_cast<int>(map.size()));
    update.bind(2, clip);
    update.exec();
}

/// A 1.28 song as that format made it, from the frozen schema: warped audio
/// clips with Warp markers, one of them a loop that starts with a pickup
/// before its first bar, an unwarped clip, a MIDI track playing a hardware
/// synth with an MPE zone, Session scenes with a slotted clip and the Session
/// marker, fades, a clip volume curve, a fade shape, automation and a foreign
/// extension row. No 1.30 table exists in it.
void fillWarpEraSong(SQLite::Database& old, const char* frozen, const char* projectName);
fs::path buildSongAt28(const fs::path& dir, const char* name) {
    const auto file = dir / name;
    SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    fillWarpEraSong(old, "schema-1.28.sql", "Song before clip Warp settings");
    return file;
}

/// The song of buildSongAt28(), written into `old` from the frozen schema
/// `frozen` (1.28 or later).
void fillWarpEraSong(SQLite::Database& old, const char* frozen, const char* projectName) {
    old.exec("PRAGMA page_size = 4096");
    old.exec(readFile(fs::path(ADI_SCHEMA_HISTORY_DIR) / frozen));
    SQLite::Statement project(old, "INSERT INTO project(id,name) VALUES(1,?)");
    project.bind(1, projectName);
    project.exec();
    old.exec(
             "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120.0),(23063040,96.5);"
             "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4);"
             "INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Loops'),(12,'midi','Keys'),(13,'group','Bus');"
             "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(11,-6.0,0.25),(12,0,0),(13,0,0);"
             "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
             "VALUES(70,'warp-migration-source','loop.wav',48000,2,96000);"
             "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks,fade_in_ticks,fade_out_ticks,gain_db) "
             "VALUES(21,11,'audio','Beat',0,23063040,720720,1441440,-3.5),"
             "(23,11,'audio','Dry',46126080,5765760,0,0,0),(24,12,'midi','Riff',0,23063040,0,0,0),"
             "(26,12,'midi','Slot',0,5765760,0,0,0);"
             "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks,loop_enabled,loop_start_ticks,"
             "loop_len_ticks,content_offset_ticks) VALUES(22,11,'audio','Pickup',23063040,23063040,1,5765760,"
             "23063040,0);"
             "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode,"
             "transpose_semis) VALUES(21,70,0,96000,1,'beats',0),(22,70,0,96000,1,'complexPro',3.0),"
             "(23,70,0,48000,0,'none',0);"
             "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(101,24,'notes',X'00FF00FF'),"
             "(102,26,'notes',X'01020304');"
             "INSERT INTO auto_fade_settings VALUES(0,NULL,1,1,0,4.0,6.0,'equalPower');"
             "INSERT INTO scenes(id,ord,name,tempo_bpm,tempo_enabled) VALUES(1,0,'Intro',120.0,0);"
             "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(12,1,26);"
             "INSERT INTO clip_launch(clip_id,launch_mode,launch_quant) VALUES(26,2,14);"
             "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(203,'track',11,'track',13,'main');"
             "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,param_name,value_domain) "
             "VALUES(81,'track',11,'volume','Volume','real');"
             "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(91,81,NULL,X'00010203');"
             "INSERT INTO markers(id,pos_ticks,name) VALUES(61,5765760,'Chorus');"
             "INSERT INTO extensions(ns,key,criticality,data) VALUES('example.addon','notes','advisory',X'0102');");
    // The first clip has a marker on every beat; the second a pickup of one
    // beat before the bar that its markers place at tick 5765760.
    setWarpMarkers(old, 21, warpMap({{0, 0}, {24000, kQuarter}, {48000, 2 * kQuarter}, {96000, 4 * kQuarter}}, 96000));
    setWarpMarkers(old, 22, warpMap({{0, 0}, {12000, kQuarter}, {60000, 3 * kQuarter}, {96000, 4 * kQuarter}}, 96000));
    const auto curve = encodePayload({{"version", 1}, {"points", Payload::array({
        {{"frame", 0.0}, {"db", -6.0}, {"tension", 0.0}}, {{"frame", 24000.0}, {"db", 0.0}, {"tension", 0.5}}})}});
    const auto shape = encodePayload({{"version", 1}, {"points", Payload::array({
        {{"position", 0.0}, {"gain", 0.0}, {"tension", 0.25}}, {{"position", 1.0}, {"gain", 1.0}, {"tension", 0.0}}})}});
    SQLite::Statement fades(old, "INSERT INTO clip_volume_envelopes(clip_id,data) VALUES(21,?)");
    fades.bind(1, curve.data(), static_cast<int>(curve.size()));
    fades.exec();
    SQLite::Statement shapes(old, "INSERT INTO clip_fade_shapes(clip_id,in_shape,out_shape) VALUES(21,?,NULL)");
    shapes.bind(1, shape.data(), static_cast<int>(shape.size()));
    shapes.exec();
    insertMidiOutput(old, 201, 12, midiMap("out:synth-a", 1, "lower", 7));
    adi::test::seedSessionMarker(old);
}

/// What the player reads of every audio clip: its source window, Warp mode,
/// markers and the clip's own Warp settings.
std::vector<rows::AudioClip> playedClips(const Store& store) { return rows::readModel(store).audioClips; }

void testWarpMigration() {
    section("schema 1.30: a 1.28 song opens and nothing in it changes (step test a)");
    const auto& steps = migrationSteps();
    const auto warpStep = std::find_if(steps.begin(), steps.end(), [](const auto& step) {
        return step.toMinor == kClipBeatOriginSchemaUserVersion % 1000;
    });
    check(kClipBeatOriginSchemaUserVersion == 1030 && kUserVersion >= kClipBeatOriginSchemaUserVersion &&
              warpStep != steps.end() && std::prev(warpStep)->toMinor == 28 &&
              warpStep->objects == std::vector<std::string>{"clip_beat_origins", "clip_warp_settings"},
          "the 1.30 step is released right after 1.28, passing over 1.29, and adds its two tables");

    adi::test::TempDirectory temp("migrate", "warp");
    const auto file = buildSongAt28(temp.path(), "before-warp.adi");
    {
        // A song saved by an older ADI was last written by an older SQLite.
        std::fstream header(file, std::ios::in | std::ios::out | std::ios::binary);
        header.seekp(96);
        const char olderSqlite[4]{0x00, 0x2E, 0x3F, static_cast<char>(0xD9)}; // 3031001
        header.write(olderSqlite, sizeof olderSqlite);
    }
    std::set<Object> objectsBefore;
    std::map<std::string, std::vector<std::string>> rowsBefore;
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READONLY);
        objectsBefore = objectsOf(old);
        rowsBefore = allRows(old);
        check(old.execAndGet("PRAGMA user_version").getInt() == 1028 && !old.tableExists("clip_warp_settings") &&
                  !old.tableExists("clip_beat_origins") &&
                  old.execAndGet("SELECT count(*) FROM audio_clips WHERE warp_enabled=1 AND warp_markers IS NOT NULL").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM clip_slots WHERE clip_id IS NOT NULL").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM clip_volume_envelopes").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM routing WHERE dst_kind='hw_out'").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 3,
              "the fixture is a real 1.28 song with warped clips, an MPE output, Session data and fades");
    }
    const auto bytesBefore = readFile(file);

    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly(), "the 1.28 song opens for writing");
    if (!project) return;
    auto& db = project->db();
    check(project->schemaMinor() == kSchemaMinor && db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "both version fields advance to the current minor");
    const auto objectsAfter = objectsOf(db);
    check(std::includes(objectsAfter.begin(), objectsAfter.end(), objectsBefore.begin(), objectsBefore.end()) &&
              namesAdded(objectsBefore, objectsAfter) == objectsAddedAfter(28) &&
              objectsAddedAfter(28).count("clip_beat_origins") && objectsAddedAfter(28).count("clip_warp_settings"),
          "the step adds its two tables and rewrites no definition:" + describeDiff(objectsBefore, objectsAfter));
    auto rowsAfter = allRows(db);
    check(rowsAfter.count("clip_beat_origins") && rowsAfter.at("clip_beat_origins").empty() &&
              rowsAfter.count("clip_warp_settings") && rowsAfter.at("clip_warp_settings").empty(),
          "both new tables are there and empty: no clip gains an origin or a setting");
    check(db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.clip-warp' AND key='settings' "
                        "AND criticality='essential' AND min_reader=1030 AND scope_kind='project' "
                        "AND scope_id IS NULL AND data IS NULL AND id=0").getInt() == 1,
          "the step writes the essential marker clip-warp/settings at 1030, as staged, under id 0");
    auto expected = rowsBefore;
    const auto changed = takeUpgradeRows(expected, rowsAfter, 28);
    check(changed.empty(), "every other row of every table is unchanged, the version stamp aside, "
                           "Warp maps and CBOR byte for byte:" + (changed.empty() ? std::string(" <none>") : changed));
    const auto played = playedClips(*project);
    check(played.size() == 3 && std::all_of(played.begin(), played.end(), [](const rows::AudioClip& clip) {
              return clip.warpSettings == ClipWarpSettings{};
          }), "every clip plays with each mode's measured defaults, as it did in 1.28");
    check(project->essentialExtensionProblem().empty() &&
              midiOutputs(*project) == "201:12>out:synth-a/1/lower7 ",
          "the song has nothing this build must be warned of, and the MPE output keeps its zone");

    section("schema 1.30: a safety copy of the 1.28 file lies beside it (step test b)");
    const auto backup = project->upgradeBackupPath();
    std::error_code ec;
    check(project->upgradedFromMinor() == 28 && !backup.empty() && fs::is_regular_file(backup) &&
              fs::canonical(backup.parent_path(), ec) == fs::canonical(file.parent_path(), ec) &&
              backup.filename().string().rfind("Before upgrade from 1.28-", 0) == 0,
          "the upgrade is reported and its copy sits in the song's own folder");
    if (!backup.empty() && fs::is_regular_file(backup)) {
        // SQLite's backup writes the change counter (24-27), the schema cookie
        // (40-43), the version-valid-for number (92-95) and the writer's
        // SQLite number (96-99) anew. Every other byte is the 1.28 file.
        auto copyBytes = readFile(backup);
        auto originalBytes = bytesBefore;
        const bool sized = copyBytes.size() == originalBytes.size() && copyBytes.size() > 100;
        if (sized) {
            for (const std::ptrdiff_t at :
                 {std::ptrdiff_t{24}, std::ptrdiff_t{40}, std::ptrdiff_t{92}, std::ptrdiff_t{96}}) {
                std::fill_n(copyBytes.begin() + at, 4, '\0');
                std::fill_n(originalBytes.begin() + at, 4, '\0');
            }
        }
        check(sized && copyBytes == originalBytes,
              "the safety copy is byte for byte the 1.28 file, SQLite's header bookkeeping aside");
        SQLite::Database original(media::pathUtf8(backup), SQLite::OPEN_READONLY);
        check(original.execAndGet("PRAGMA user_version").getInt() == 1028 && !original.tableExists("clip_warp_settings") &&
                  allRows(original) == rowsBefore,
              "the copy is still a 1.28 song with every row it had");
    }
    check(project->close(), "the upgraded song closes");
    project.reset();
    auto again = Store::open(file, error);
    check(again && error == StoreError::Ok && !again->upgradedFromMinor().has_value() &&
              again->upgradeBackupPath().empty() && playedClips(*again) == played,
          "the next open finds a current file, makes no second copy and plays the same clips");
}

/// A new song's warped audio clips, set up as an import leaves them: a Beats
/// clip and a loop with a pickup of one beat before its first bar.
void addWarpedClips(SQLite::Database& db) {
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Loops');"
            "INSERT INTO mixer_strip(track_id) VALUES(11);"
            "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
            "VALUES(70,'warp-song-source','loop.wav',48000,2,96000);"
            "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
            "(21,11,'audio','Beat',0,23063040),(22,11,'audio','Pickup',23063040,23063040);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode) "
            "VALUES(21,70,0,96000,1,'beats'),(22,70,0,96000,1,'complexPro');");
    setWarpMarkers(db, 21, warpMap({{0, 0}, {24000, kQuarter}, {96000, 4 * kQuarter}}, 96000));
    setWarpMarkers(db, 22, warpMap({{0, 0}, {12000, kQuarter}, {60000, 3 * kQuarter}, {96000, 4 * kQuarter}}, 96000));
}

OpRequest warpSettings(std::int64_t clip, Payload settings) {
    return sessionOp("audioClip.setWarpSettings", {{"id", clip}, {"settings", std::move(settings)}});
}

/// The song's clip Warp state as text: both 1.30 tables and every audio row.
std::string warpRows(SQLite::Database& db) {
    std::string out;
    const auto rows = allRows(db);
    for (const auto* table : {"clip_warp_settings", "clip_beat_origins", "audio_clips"}) {
        out += std::string(table) + ":";
        for (const auto& row : rows.at(table)) out += " " + row;
        out += "\n";
    }
    return out;
}

void testWarpSongSavesAndReopens() {
    section("schema 1.30: a new song with clip Warp settings and Set 1.1.1 Here saves, closes and opens "
            "again with Undo (step test c)");
    adi::test::TempDirectory temp("migrate", "warp-new");
    const auto file = temp.path() / "warp-song.adi";
    StoreError error{};
    auto project = Store::create(file, error);
    check(project && error == StoreError::Ok && project->schemaMinor() == kSchemaMinor &&
              project->db().tableExists("clip_warp_settings") && project->db().tableExists("clip_beat_origins"),
          "a new song is created at the current minor with both 1.30 tables");
    if (!project) return;
    addWarpedClips(project->db());
    const auto empty = warpRows(project->db());
    std::vector<std::string> states{empty};
    // The edits as the Clip View makes them: one audioClip.setWarpSettings per
    // control, and Set 1.1.1 Here as the waveform menu's producer prepares it.
    const std::vector<OpRequest> edits{
        warpSettings(21, {{"preserve", 8}}),                        // Beats: Preserve 1/8
        warpSettings(21, {{"loop_mode", 1}}),                       // Beats: loop Forward
        warpSettings(21, {{"transient_envelope", 40}}),             // Beats: Envelope 40
        warpSettings(21, {{"tones_grain", 80}}),                    // Tones: Grain Size 80 ms
        warpSettings(21, {{"texture_grain", 32.5}, {"fluctuation", 70}, {"seed", 9}}), // Texture: Grain Size, Flux
        warpSettings(22, {{"formants", 40}}),                       // Complex Pro: Formants 40%
        warpSettings(22, {{"envelope", 200}}),                      // Complex Pro: Envelope 200
    };
    for (const auto& edit : edits) {
        const auto result = OpJournal(*project).commit(edit);
        check(result.ok, "audioClip.setWarpSettings commits: " + result.error);
        if (!result.ok) return;
        states.push_back(warpRows(project->db()));
    }
    const auto origin = clip_edit::prepareBeatOrigin(*project, 22, kQuarter, 48000);
    const auto placed = origin.ok ? clip_edit::commitPrepared(*project, origin) : CommitResult{};
    check(origin.ok && placed.ok, "Set 1.1.1 Here on the loop's second marker commits: " + origin.error + placed.error);
    if (!placed.ok) return;
    states.push_back(warpRows(project->db()));
    const auto authored = states.back();
    const auto heard = playedClips(*project);
    const auto settings = readClipWarpSettings(project->db());
    check(settings.size() == 2 && settings.at(21).preserve == 8 && settings.at(21).loopMode == 1 &&
              settings.at(21).transientEnvelope == 40 && settings.at(21).tonesGrain == 80 &&
              std::abs(settings.at(21).textureGrain - 32.5) < 1e-9 && std::abs(settings.at(21).fluctuation - 70) < 1e-9 &&
              settings.at(21).seed == 9 && std::abs(settings.at(22).formants - 40) < 1e-9 &&
              settings.at(22).envelope == 200 &&
              project->db().execAndGet("SELECT origin_ticks FROM clip_beat_origins WHERE clip_id=22").getInt64() == kQuarter,
          "each mode's settings and the beat origin read back as written");
    check(heard.size() == 2 && heard[0].warpSettings == settings.at(21) && heard[1].warpSettings == settings.at(22),
          "the player reads the settings of each clip");
    check(project->close(), "the song closes");
    project.reset();

    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor(),
          "the song opens again for writing, with no upgrade");
    if (!project) return;
    check(warpRows(project->db()) == authored, "the Warp settings, the beat origin and the Warp maps are intact");
    check(playedClips(*project) == heard, "the player reads the same clips: it plays the same");
    check(project->essentialExtensionProblem().empty(), "this build reads the Warp settings marker");

    History history(*project);
    bool undone = true;
    for (auto step = states.size() - 1; step > 0 && undone; --step) {
        const auto result = history.undo();
        undone = result.ok && warpRows(project->db()) == states[step - 1];
        check(undone, "Undo after reopen restores step " + std::to_string(step - 1) + ": " + result.error);
    }
    check(undone && warpRows(project->db()) == empty && readClipWarpSettings(project->db()).empty() &&
              !history.canUndo(),
          "after reopening, Undo takes every edit back, one by one, to the song without settings or origin");
    bool redone = true;
    for (std::size_t step = 1; step < states.size() && redone; ++step)
        redone = history.redo().ok && warpRows(project->db()) == states[step];
    check(redone && warpRows(project->db()) == authored && playedClips(*project) == heard,
          "Redo brings every setting and the origin back");
    check(!OpJournal(*project).commit(warpSettings(21, {{"preserve", 3}})).ok &&
              !OpJournal(*project).commit(warpSettings(21, {{"envelope", 7}})).ok &&
              warpRows(project->db()) == authored,
          "a value outside a control's range is refused and changes nothing");
    check(project->close(), "the song closes after Undo and Redo");
}

/// Step test d. The essential marker org.adidaw.clip-warp/settings names
/// minimum reader 1030. A reader below 1.30 without the Warp settings code is
/// refused by the same gate Store::open runs. Main's 1.28 build is not such a
/// reader: its playback gate is at 1036, it already reads both tables when a
/// song has them, so under SPEC 11 it opens a 1.30 song for writing, with the
/// sentence for a newer format. This build stands in for it by opening a song
/// one minor newer than itself.
void testOlderReaderAndWarpSong() {
    section("schema 1.30: an older reader and a song with clip Warp settings (step test d)");
    adi::test::TempDirectory temp("migrate", "warp-older");
    const auto file = temp.path() / "warp-song.adi";
    const auto plain = temp.path() / "plain-song.adi";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create a song with clip Warp settings");
        if (!project) return;
        addWarpedClips(project->db());
        check(OpJournal(*project).commit(warpSettings(21, {{"preserve", 16}, {"transient_envelope", 25}})).ok,
              "store Beats settings");
        const auto origin = clip_edit::prepareBeatOrigin(*project, 22, kQuarter, 48000);
        check(origin.ok && clip_edit::commitPrepared(*project, origin).ok, "store a beat origin");
        check(project->close(), "the song closes");
        auto empty = Store::create(plain, error);
        check(empty != nullptr && empty->close(), "create a 1.30 song with no Warp settings");
    }
    const auto bytes = readFile(file);
    StoreError error{};
    auto project = Store::open(file, error, true);
    check(project && error == StoreError::Ok, "the song opens read-only to be read by an older reader's gate");
    if (!project) return;
    // The reader's version gate: the same inspection Store::open runs, at 1.28.
    // Since 1.31 the song also carries the routing marker, named last.
    const auto older = project->essentialExtensionProblem(kMidiMpeSchemaUserVersion);
    check(older == kWarpAndRoutingRefusal, "a reader without the Warp settings code is told in one sentence: " + older);
    check(project->essentialExtensionProblem(kClipBeatOriginSchemaUserVersion) == kRoutingRefusal &&
              project->essentialExtensionProblem(kTrackRoutingSchemaUserVersion).empty(),
          "a 1.30 reader has no Warp marker to refuse, only the 1.31 routing marker");
    const auto warp = warpRows(project->db());
    project.reset();
    check(readFile(file) == bytes, "the refused song is byte for byte unchanged");

    // A song with no setting carries the same marker: every 1.30 song does.
    project = Store::open(plain, error, true);
    check(project && project->db().execAndGet("SELECT count(*) FROM clip_warp_settings").getInt() == 0 &&
              project->essentialExtensionProblem(kMidiMpeSchemaUserVersion) == kWarpAndRoutingRefusal &&
              project->essentialExtensionProblem().empty(),
          "a 1.30 song with no Warp settings still names the marker to a 1.28 reader's gate");
    project.reset();

    // As main's 1.28 build sees a 1.30 song: one minor newer than itself.
    {
        SQLite::Database newer(media::pathUtf8(file), SQLite::OPEN_READWRITE);
        newer.exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
    }
    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor() &&
              project->schemaMinor() == kSchemaMinor + 1,
          "a build that knows the tables opens the newer song for writing and upgrades nothing");
    if (!project) return;
    check(warpRows(project->db()) == warp && readClipWarpSettings(project->db()).at(21).preserve == 16,
          "it reads the settings and the origin");
    const auto rename = OpJournal(*project).commit(sessionOp("clip.setName", {{"id", 21}, {"name", "Beat 2"}}));
    const auto cleared = OpJournal(*project).commit(warpSettings(21, Payload::object()));
    History history(*project);
    const auto restored = history.undo();
    check(rename.ok && cleared.ok && restored.ok && warpRows(project->db()) == warp,
          "an edit, clearing the settings and its Undo keep every Warp row byte for byte: " + rename.error +
              cleared.error + restored.error);
    check(project->close(), "the newer song closes");
    project.reset();
    check(userVersion(file) == kUserVersion + 1, "and keeps its newer version stamp");
}

/// The upgrade writes the clip-warp marker outside the op log. In 1.28 an id a
/// delete frees is free again, so the marker must not take one: the saved
/// inverse of an earlier delete puts its row back under that very id.
void testWarpMarkerKeepsOlderUndo() {
    section("schema 1.30: Undo of an edit made before the upgrade that freed an extension id");
    adi::test::TempDirectory temp("migrate", "warp-marker-id");
    const auto file = temp.path() / "freed-extension-id.adi";
    const char* memory = "SELECT count(*) FROM extensions WHERE ns='org.adidaw.clip-scale' "
                         "AND key='last-local-scale' AND scope_kind='clip' AND scope_id=21";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create the song that becomes a 1.28 song");
        if (!project) return;
        auto& db = project->db();
        adi::test::dropObjectsAddedAfter(db, 28);
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'midi','Keys');"
                "INSERT INTO mixer_strip(track_id) VALUES(11);"
                "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(21,11,'midi','Riff',0,960);"
                "INSERT INTO extensions(id,ns,key,scope_kind,scope_id,mime,data) VALUES(1,'org.adidaw.clip-scale',"
                "'last-local-scale','clip',21,'application/json',CAST('{\"mask\":2741,\"root\":2,\"scale\":\"Major\"}' AS BLOB))");
        db.exec("PRAGMA user_version=1028; UPDATE adi_meta SET value='28' WHERE key='schema_minor'");
        check(db.execAndGet("SELECT max(id) FROM extensions").getInt() == 1,
              "the clip's remembered scale holds the highest extension id");
        const auto deleted = OpJournal(*project).commit(sessionOp("clip.delete", {{"id", 21}}));
        check(deleted.ok && db.execAndGet("SELECT count(*) FROM extensions").getInt() == 0,
              "a 1.28 edit deletes the clip and its remembered scale, freeing id 1: " + deleted.error);
        check(project->close(), "the 1.28 song closes");
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && project->upgradedFromMinor() == 28 && !project->readOnly(),
          "the 1.28 song with the delete in its history is upgraded");
    if (!project) return;
    auto& db = project->db();
    check(db.execAndGet("SELECT id FROM extensions WHERE ns='org.adidaw.clip-warp' AND key='settings'").getInt64() ==
              kClipWarpMarkerId,
          "the marker sits at id 0, which no allocator hands out");
    History history(*project);
    const auto undone = history.undo();
    check(undone.ok && db.execAndGet("SELECT count(*) FROM clips WHERE id=21").getInt() == 1 &&
              db.execAndGet(memory).getInt() == 1 && db.execAndGet("SELECT id FROM extensions WHERE scope_id=21").getInt() == 1,
          "Undo after the upgrade brings the clip and its remembered scale back under id 1: " + undone.error);
    const auto redone = history.redo();
    check(redone.ok && db.execAndGet("SELECT count(*) FROM clips WHERE id=21").getInt() == 0 &&
              db.execAndGet(memory).getInt() == 0,
          "Redo deletes them again: " + redone.error);
    check(db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.clip-warp' AND key='settings' "
                        "AND id=" + std::to_string(kClipWarpMarkerId) + " AND criticality='essential' AND min_reader=1030")
                  .getInt() == 1 &&
              checkProject(*project).clean(),
          "the marker is untouched throughout and the song checks clean");
    check(project->close(), "the upgraded song closes");
}

/// The extension ids a 1.28 song's edits give out, as text: "id:ns" per row.
std::string extensionIds(SQLite::Database& db) {
    std::string out;
    SQLite::Statement query(db, "SELECT id,ns FROM extensions ORDER BY id");
    while (query.executeStep())
        out += std::to_string(query.getColumn(0).getInt64()) + ":" + query.getColumn(1).getString() + " ";
    return out;
}

/// Some edits let SQLite choose an extension id: max(id)+1. A 1.28 song with
/// no extension row gives its first one id 1, and the edits recorded after it
/// name that id. The marker the upgrade adds must not change the id that Redo
/// gives the row back, or the Redo of the later edit is refused.
void testWarpMarkerKeepsOlderRedo() {
    section("schema 1.30: Undo and Redo across the upgrade of edits that let SQLite choose an extension id");
    adi::test::TempDirectory temp("migrate", "warp-marker-redo");
    const auto file = temp.path() / "loop-then-silence.adi";
    std::string loopAt28;
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create the song that becomes a 1.28 song");
        if (!project) return;
        auto& db = project->db();
        adi::test::dropObjectsAddedAfter(db, 28);
        db.exec("PRAGMA user_version=1028; UPDATE adi_meta SET value='28' WHERE key='schema_minor'");
        check(db.execAndGet("SELECT count(*) FROM extensions").getInt() == 0,
              "the 1.28 song has no extension row, as many 1.28 songs have none");
        const auto loop = OpJournal(*project).commit(sessionOp("arranger.setLoopRange", {{"start", 0}, {"end", 7680}}));
        check(loop.ok, "a 1.28 edit sets the Arrangement loop: " + loop.error);
        loopAt28 = extensionIds(db);
        check(loopAt28 == "1:org.adidaw.arranger ", "1.28 gives the loop row id 1: " + loopAt28);
        const auto silence = clip_edit::prepareInsertSilence(*project, 0, 1920, 48000);
        const auto inserted = clip_edit::commitPrepared(*project, silence);
        check(silence.ok && inserted.ok, "a 1.28 Insert Silence moves the loop, naming its row by id: " + inserted.error);
        check(project->close(), "the 1.28 song closes");
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && project->upgradedFromMinor() == 28 && !project->readOnly(),
          "the 1.28 song with both edits in its history is upgraded");
    if (!project) return;
    auto& db = project->db();
    History history(*project);
    const auto first = history.undo();
    const auto second = history.undo();
    check(first.ok && second.ok && !arranger_loop::loopRow(db),
          "Undo twice after the upgrade takes back the Insert Silence and the loop: " + first.error + second.error);
    const auto loopAgain = history.redo();
    check(loopAgain.ok && arranger_loop::loopRow(db) &&
              arranger_loop::loopRow(db)->at("id") == 1,
          "Redo sets the loop again under id 1, as in 1.28: " + loopAgain.error + " ids " + extensionIds(db));
    const auto silenceAgain = history.redo();
    check(silenceAgain.ok, "Redo of the Insert Silence finds the loop row it names: " + silenceAgain.error);
    const auto moved = arranger_loop::loopRow(db);
    const auto region = moved ? arranger_loop::parseLoopData(*moved) : std::nullopt;
    check(region && region->at("start") == 1920 && region->at("end") == 7680 + 1920 &&
              db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.clip-warp' AND key='settings' "
                            "AND id=" + std::to_string(kClipWarpMarkerId) + " AND min_reader=1030").getInt() == 1 &&
              checkProject(*project).clean(),
          "the loop moved by the silence, the marker stays, and the song checks clean");
    check(project->close(), "the upgraded song closes");
}

/// No ADI writes an extension row under id 0, but another tool may have. The
/// upgrade keeps that row as it is and puts the marker one below the lowest
/// id. The row at 0 keeps max(id) where it was, so the next id is still 1.
void testWarpMarkerBesideRowAtZero() {
    section("schema 1.30: an older song that already holds an extension row under id 0");
    adi::test::TempDirectory temp("migrate", "warp-marker-zero");
    const auto file = temp.path() / "row-at-zero.adi";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create the song that becomes a 1.28 song");
        if (!project) return;
        auto& db = project->db();
        adi::test::dropObjectsAddedAfter(db, 28);
        db.exec("INSERT INTO extensions(id,ns,key,data) VALUES(0,'org.test','kept',x'01')");
        db.exec("PRAGMA user_version=1028; UPDATE adi_meta SET value='28' WHERE key='schema_minor'");
        check(project->close(), "the 1.28 song closes");
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && project->upgradedFromMinor() == 28 && !project->readOnly(),
          "the song is upgraded, not refused");
    if (!project) return;
    auto& db = project->db();
    check(extensionIds(db) == "-1031:org.adidaw.track-routing -1:org.adidaw.clip-warp 0:org.test ",
          "the row at 0 stays, and the marker goes one below it: " + extensionIds(db));
    const auto loop = OpJournal(*project).commit(sessionOp("arranger.setLoopRange", {{"start", 0}, {"end", 7680}}));
    check(loop.ok && arranger_loop::loopRow(db) && arranger_loop::loopRow(db)->at("id") == 1,
          "the next row with no id still gets 1: " + loop.error + " ids " + extensionIds(db));
    check(project->essentialExtensionProblem(kUserVersion).empty() && !project->essentialExtensionProblem(1028).empty() &&
              checkProject(*project).clean(),
          "the song carries its marker, a 1.28 reader is still refused, and the song checks clean");
    check(project->close(), "the upgraded song closes");
}

/// A 1.30 song as that format made it, from the frozen schema: the song of
/// buildSongAt28() (warped clips, an MPE output, Session data, fades,
/// automation, a foreign extension row) and what 1.30 added to it, the Warp
/// settings of two clips and the beat origin of the pickup loop, beside a
/// group with an audio track in it, a return fed by two sends, and an
/// instrument with a plug-in on it. No 1.31 table exists in it.
fs::path buildSongAt30(const fs::path& dir, const char* name) {
    const auto file = dir / name;
    SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    fillWarpEraSong(old, "schema-1.30.sql", "Song before track routing");
    old.exec("INSERT INTO tracks(id,kind,name,parent_id,index_in_parent) VALUES(14,'audio','Vox',13,0),"
             "(15,'return','Echo',NULL,0),(16,'instrument','Sampler',NULL,0);"
             "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(14,-3.0,-0.5),(15,0,0),(16,0,0);"
             "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db,pre_fader) VALUES"
             "(204,'track',11,'track',15,'send',-6.0,0),(205,'track',14,'track',15,'send',-12.0,1);"
             "INSERT INTO plugin_refs(id,format,uid,name) VALUES(61,'vst3','stand-in-sampler','Sampler');"
             "INSERT INTO device_chains(id,track_id) VALUES(62,16);"
             "INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(63,62,61,'Sampler');"
             "INSERT INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope) VALUES(21,8,1,40);"
             "INSERT INTO clip_warp_settings(clip_id,formants,envelope) VALUES(22,75.0,200);");
    SQLite::Statement origin(old, "INSERT INTO clip_beat_origins(clip_id,origin_ticks) VALUES(22,?)");
    origin.bind(1, kQuarter);
    origin.exec();
    return file;
}

/// What the player reads of every track's routing: its Audio From, its
/// Audio To mode and channel, its parent and its direct destination.
std::string playedRouting(const Store& store) {
    std::string out;
    const auto model = rows::readModel(store);
    for (const auto& track : model.tracks) {
        out += std::to_string(track.id) + ":" + std::to_string(static_cast<int>(track.audioOutputMode)) + ":" +
               track.outputRef + ":" + (track.parentId ? std::to_string(*track.parentId) : "-") + ":";
        if (track.audioInput)
            out += std::to_string(track.audioInput->sourceTrack) + "/" +
                   std::to_string(static_cast<int>(track.audioInput->tap)) + "/" +
                   std::to_string(track.audioInput->sourceDevice) + "/" +
                   std::to_string(track.audioInput->outputIndex);
        out += " ";
    }
    const auto plan = engine::planGraph(model);
    out += plan.cycle ? "cycle" : "acyclic";
    for (const auto& problem : plan.problems) out += " [" + problem + "]";
    return out;
}

void testRoutingMigration() {
    section("schema 1.31: a 1.30 song opens and nothing in it changes (step test a)");
    const auto& steps = migrationSteps();
    const auto routingStep = std::find_if(steps.begin(), steps.end(), [](const auto& step) {
        return step.toMinor == kTrackRoutingSchemaUserVersion % 1000;
    });
    check(kTrackRoutingSchemaUserVersion == 1031 && kUserVersion >= kTrackRoutingSchemaUserVersion &&
              routingStep != steps.end() && std::prev(routingStep)->toMinor == 30 &&
              routingStep->objects == std::vector<std::string>{"track_inputs", "track_inputs_source", "track_outputs"},
          "the 1.31 step is released right after 1.30 and adds its two tables and the source index");

    adi::test::TempDirectory temp("migrate", "routing");
    const auto file = buildSongAt30(temp.path(), "before-routing.adi");
    {
        // A song saved by an older ADI was last written by an older SQLite.
        std::fstream header(file, std::ios::in | std::ios::out | std::ios::binary);
        header.seekp(96);
        const char olderSqlite[4]{0x00, 0x2E, 0x3F, static_cast<char>(0xD9)}; // 3031001
        header.write(olderSqlite, sizeof olderSqlite);
    }
    std::set<Object> objectsBefore;
    std::map<std::string, std::vector<std::string>> rowsBefore;
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READONLY);
        objectsBefore = objectsOf(old);
        rowsBefore = allRows(old);
        check(old.execAndGet("PRAGMA user_version").getInt() == 1030 && !old.tableExists("track_inputs") &&
                  !old.tableExists("track_outputs") &&
                  old.execAndGet("SELECT count(*) FROM clip_warp_settings").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM clip_beat_origins").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM audio_clips WHERE warp_enabled=1 AND warp_markers IS NOT NULL").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM clip_slots WHERE clip_id IS NOT NULL").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM clip_volume_envelopes").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM clip_fade_shapes").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM routing WHERE dst_kind='hw_out'").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM routing WHERE kind='send'").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM tracks WHERE kind IN ('group','return')").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM tracks WHERE parent_id=13").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 4 &&
                  old.execAndGet("SELECT id FROM extensions WHERE ns='org.adidaw.clip-warp'").getInt() == 0,
              "the fixture is a real 1.30 song with groups, returns, sends, an MPE output, warped clips with "
              "their settings and an origin, Session data and fades");
    }
    std::string routingBefore;
    std::vector<rows::AudioClip> clipsBefore;
    {
        StoreError error{};
        auto reader = Store::open(file, error, true);
        check(reader && reader->readOnly() && error == StoreError::Ok, "the 1.30 song opens read-only as it is");
        if (reader) {
            routingBefore = playedRouting(*reader);
            clipsBefore = playedClips(*reader);
        }
    }
    const auto bytesBefore = readFile(file);
    check(readFile(file) == bytesBefore && userVersion(file) == 1030, "the read-only open wrote nothing");

    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly(), "the 1.30 song opens for writing");
    if (!project) return;
    auto& db = project->db();
    check(project->schemaMinor() == kSchemaMinor && db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "both version fields advance to the current minor");
    const auto objectsAfter = objectsOf(db);
    check(std::includes(objectsAfter.begin(), objectsAfter.end(), objectsBefore.begin(), objectsBefore.end()) &&
              namesAdded(objectsBefore, objectsAfter) == objectsAddedAfter(30) &&
              objectsAddedAfter(30).count("track_inputs") && objectsAddedAfter(30).count("track_inputs_source") &&
              objectsAddedAfter(30).count("track_outputs"),
          "the step adds its two tables and the index and rewrites no definition:" +
              describeDiff(objectsBefore, objectsAfter));
    auto rowsAfter = allRows(db);
    check(rowsAfter.count("track_inputs") && rowsAfter.at("track_inputs").empty() &&
              rowsAfter.count("track_outputs") && rowsAfter.at("track_outputs").empty(),
          "both new tables are there and empty: no track gains an Audio From or an Audio To mode");
    // The staged design, kept: the step writes the project-wide marker into
    // every upgraded song, routes or none.
    check(db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.track-routing' AND key='audio_io' "
                        "AND criticality='essential' AND min_reader=1031 AND scope_kind='project' "
                        "AND scope_id IS NULL AND data IS NULL AND id=" + std::to_string(kTrackRoutingMarkerId)).getInt() == 1 &&
              db.execAndGet("SELECT id FROM extensions WHERE ns='org.adidaw.clip-warp'").getInt() == 0 &&
              db.execAndGet("SELECT max(id) FROM extensions").getInt() ==
                  db.execAndGet("SELECT max(id) FROM extensions WHERE ns<>'org.adidaw.track-routing'").getInt(),
          "the step writes the essential marker track-routing/audio_io at 1031 under id -1031, leaves the 1.30 "
          "marker at 0 and max(id) as it was");
    auto expected = rowsBefore;
    const auto changed = takeUpgradeRows(expected, rowsAfter, 30);
    check(changed.empty(), "every other row of every table is unchanged, the version stamp aside, "
                           "Warp maps, channel maps and CBOR byte for byte:" +
                               (changed.empty() ? std::string(" <none>") : changed));
    check(playedRouting(*project) == routingBefore && playedClips(*project) == clipsBefore,
          "the player reads every track's routing and every clip as the 1.30 song had them: " +
              playedRouting(*project));
    check(project->essentialExtensionProblem().empty() &&
              midiOutputs(*project) == "201:12>out:synth-a/1/lower7 " &&
              readClipWarpSettings(db).at(21).preserve == 8,
          "the song has nothing this build must be warned of; the MPE output and the Warp settings stay");

    section("schema 1.31: a safety copy of the 1.30 file lies beside it (step test b)");
    const auto backup = project->upgradeBackupPath();
    std::error_code ec;
    check(project->upgradedFromMinor() == 30 && !backup.empty() && fs::is_regular_file(backup) &&
              fs::canonical(backup.parent_path(), ec) == fs::canonical(file.parent_path(), ec) &&
              backup.filename().string().rfind("Before upgrade from 1.30-", 0) == 0,
          "the upgrade is reported and its copy sits in the song's own folder" + refusalOf(project));
    if (!backup.empty() && fs::is_regular_file(backup)) {
        // SQLite's backup writes the change counter (24-27), the schema cookie
        // (40-43), the version-valid-for number (92-95) and the writer's
        // SQLite number (96-99) anew. Every other byte is the 1.30 file.
        auto copyBytes = readFile(backup);
        auto originalBytes = bytesBefore;
        const bool sized = copyBytes.size() == originalBytes.size() && copyBytes.size() > 100;
        if (sized) {
            for (const std::ptrdiff_t at :
                 {std::ptrdiff_t{24}, std::ptrdiff_t{40}, std::ptrdiff_t{92}, std::ptrdiff_t{96}}) {
                std::fill_n(copyBytes.begin() + at, 4, '\0');
                std::fill_n(originalBytes.begin() + at, 4, '\0');
            }
        }
        check(sized && copyBytes == originalBytes,
              "the safety copy is byte for byte the 1.30 file, SQLite's header bookkeeping aside");
        SQLite::Database original(media::pathUtf8(backup), SQLite::OPEN_READONLY);
        check(original.execAndGet("PRAGMA user_version").getInt() == 1030 && !original.tableExists("track_inputs") &&
                  allRows(original) == rowsBefore,
              "the copy is still a 1.30 song with every row it had");
    }
    check(project->close(), "the upgraded song closes");
    project.reset();
    auto again = Store::open(file, error);
    check(again && error == StoreError::Ok && !again->upgradedFromMinor().has_value() &&
              again->upgradeBackupPath().empty() && playedRouting(*again) == routingBefore,
          "the next open finds a current file, makes no second copy and reads the same routing");
}

/// A new song's tracks, as the window leaves them: a drum track with a send
/// to a return, a track to resample it, an instrument hosting a plug-in with
/// separate outputs (a stand-in row: no plug-in is loaded here) and a track
/// for one of those outputs.
void addRoutingTracks(SQLite::Database& db) {
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(41,'audio','Drums'),(42,'audio','Resample'),"
            "(43,'instrument','Sampler'),(44,'audio','Kick'),(45,'return','Echo');"
            "INSERT INTO mixer_strip(track_id) VALUES(41),(42),(43),(44),(45);"
            "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) VALUES"
            "(71,'track',41,'track',45,'send',-6.0);"
            "INSERT INTO plugin_refs(id,format,uid,name) VALUES(61,'vst3','stand-in-sampler','Sampler');"
            "INSERT INTO device_chains(id,track_id) VALUES(62,43);"
            "INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(63,62,61,'Sampler')");
}

/// The song's routing as text: both 1.31 tables and the routing rows.
std::string routingRows(SQLite::Database& db) {
    std::string out;
    const auto rows = allRows(db);
    for (const auto* table : {"track_inputs", "track_outputs", "routing", "devices"}) {
        out += std::string(table) + ":";
        for (const auto& row : rows.at(table)) out += " " + row;
        out += "\n";
    }
    return out;
}

/// Commits an Audio To mode as the window does: prepared over the tracks,
/// checked against the routing graph, then committed in one step.
bool chooseAudioTo(Store& store, std::int64_t track, rows::TrackAudioOutputMode mode, std::string_view ref = {}) {
    const std::array<std::int64_t, 1> sources{track};
    const auto edit = prepareTrackAudioOutputMode(store, sources, mode, ref);
    return edit.ok && !edit.requests.empty() && OpJournal(store).commit(edit.requests).ok;
}

void testRoutingSongSavesAndReopens() {
    section("schema 1.31: a new song with Audio From and Audio To saves, closes and opens again with Undo "
            "(step test c)");
    using rows::TrackAudioInput;
    using rows::TrackAudioOutputMode;
    adi::test::TempDirectory temp("migrate", "routing-new");
    const auto file = temp.path() / "routing-song.adi";
    StoreError error{};
    auto project = Store::create(file, error);
    check(project && error == StoreError::Ok && project->schemaMinor() == kSchemaMinor &&
              hasTrackAudioInputStorage(*project) && hasTrackAudioOutputStorage(*project),
          "a new song is created at the current minor with both 1.31 tables");
    if (!project) return;
    addRoutingTracks(project->db());
    const auto empty = routingRows(project->db());
    std::vector<std::string> states{empty};
    const auto record = [&](bool ok, const std::string& what) {
        check(ok, what);
        if (ok) states.push_back(routingRows(project->db()));
        return ok;
    };
    const auto audioFrom = [&](std::int64_t receiver, std::optional<TrackAudioInput> route) {
        return OpJournal(*project).commit(setTrackAudioInput(receiver, route)).ok;
    };
    // The edits as the mixer's choosers make them.
    bool made = record(audioFrom(42, TrackAudioInput{41, engine::Tap::PreFx}), "Audio From Drums, Pre FX") &&
                record(audioFrom(42, TrackAudioInput{41, engine::Tap::PostFx}), "Audio From Drums, Post FX") &&
                record(audioFrom(42, TrackAudioInput{41, engine::Tap::PostMixer}), "Audio From Drums, Post Mixer") &&
                record(audioFrom(44, TrackAudioInput{43, engine::Tap::PluginOutput, 63, 2}),
                       "Audio From the Sampler's second output bus") &&
                record(chooseAudioTo(*project, 41, TrackAudioOutputMode::SendsOnly), "Audio To Sends Only") &&
                record(chooseAudioTo(*project, 41, TrackAudioOutputMode::ExtOut, "ext:stereo:3"),
                       "Audio To Ext. Out on 3/4") &&
                record(chooseAudioTo(*project, 43, TrackAudioOutputMode::ExtOut, "ext:mono:5"),
                       "Audio To Ext. Out on mono 5 (SC-615 is on main)");
    if (!made) return;
    const auto authored = states.back();
    const auto heard = playedRouting(*project);
    // What the ops refuse, changing nothing.
    const auto raw = [&](const char* type, Payload payload) {
        return OpJournal(*project).commit(sessionOp(type, std::move(payload))).ok;
    };
    check(!raw("routing.setTrackAudioOutputMode", {{"id", 41}, {"mode", "ext_out"}, {"ref", "ext:mono:0"}}) &&
              !raw("routing.setTrackAudioOutputMode", {{"id", 41}, {"mode", "ext_out"}, {"ref", "ext:stereo:03"}}) &&
              !raw("routing.setTrackAudioOutputMode", {{"id", 41}, {"mode", "sends_only"}, {"ref", "ext:stereo:3"}}) &&
              !raw("routing.setTrackAudioOutputMode", {{"id", 41}, {"mode", "no_output"}}) &&
              !raw("routing.setTrackAudioInput", {{"id", 42}, {"source", 42}, {"tap", "pre_fx"}}) &&
              !raw("routing.setTrackAudioInput", {{"id", 42}, {"source", 41}, {"tap", "side"}}) &&
              !raw("routing.setTrackAudioInput",
                   {{"id", 42}, {"source", 41}, {"tap", "plugin_output"}, {"device", 63}, {"output", 1}}) &&
              !raw("routing.setTrackAudioInput",
                   {{"id", 44}, {"source", 43}, {"tap", "plugin_output"}, {"device", 63}, {"output", 0}}) &&
              routingRows(project->db()) == authored,
          "a bad channel, a channel on Sends Only, No Output, a track on itself, an unknown tap, a device on "
          "another track and VST3 bus 0 are refused and change nothing");
    check(project->close(), "the song closes");
    project.reset();

    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor(),
          "the song opens again for writing, with no upgrade");
    if (!project) return;
    check(routingRows(project->db()) == authored, "every Audio From, Audio To mode, channel and send is intact");
    check(playedRouting(*project) == heard, "the player reads the same routing: it plays the same");
    check(project->essentialExtensionProblem().empty(), "this build reads the routing marker");

    History history(*project);
    bool undone = true;
    for (auto step = states.size() - 1; step > 0 && undone; --step) {
        const auto result = history.undo();
        undone = result.ok && routingRows(project->db()) == states[step - 1];
        check(undone, "Undo after reopen restores step " + std::to_string(step - 1) + ": " + result.error);
    }
    check(undone && routingRows(project->db()) == empty && !history.canUndo(),
          "after reopening, Undo takes every routing edit back, one by one, to the song without routes");
    bool redone = true;
    for (std::size_t step = 1; step < states.size() && redone; ++step)
        redone = history.redo().ok && routingRows(project->db()) == states[step];
    check(redone && routingRows(project->db()) == authored && playedRouting(*project) == heard,
          "Redo brings every route back");

    const auto inputs = [&] {
        return project->db().execAndGet("SELECT group_concat(track_id||'<'||source_track_id||':'||tap, ' ') "
                                        "FROM (SELECT * FROM track_inputs ORDER BY track_id)").getString();
    };
    check(inputs() == "42<41:post_mixer 44<43:plugin_output", "two Audio From routes before the deletes");
    check(raw("track.delete", {{"id", 41}}) && inputs() == "44<43:plugin_output" &&
              project->db().execAndGet("SELECT count(*) FROM routing WHERE id=71").getInt() == 0,
          "deleting the source track clears its listener's route and its send");
    check(history.undo().ok && routingRows(project->db()) == authored,
          "Undo brings the source track, its listener's route, its Audio To mode and its send back");
    check(raw("device.remove", {{"id", 63}}) && inputs() == "42<41:post_mixer",
          "removing the source device clears its output's route");
    check(history.undo().ok && routingRows(project->db()) == authored && playedRouting(*project) == heard,
          "Undo brings the device and the route to its output back");
    check(project->close(), "the song closes after Undo and Redo");
    project.reset();
    project = Store::open(file, error);
    check(project && routingRows(project->db()) == authored && project->close(),
          "and opens once more with every route");
}

/// Step test d. Every 1.31 song carries the essential marker
/// org.adidaw.track-routing/audio_io at minimum reader 1031, routes or none:
/// the marker is project-wide and every new song and every upgrade writes it.
/// The gate Store::open and playback run refuses it at reader 1030. Main's
/// builds (1.30 since landing 36) are not such readers: their playback
/// gate is at 1036, they already read both tables, so under SPEC 11 they open
/// a 1.31 song for writing and play it. This build stands in for them by
/// opening a song one minor newer than itself. A reader that does not know
/// the marker at all stands in as a marker whose minimum reader is above this
/// build's playback gate: it opens read-only and refuses to play.
void testOlderReaderAndRoutingSong() {
    section("schema 1.31: an older reader and a song with track routing (step test d)");
    using rows::TrackAudioInput;
    adi::test::TempDirectory temp("migrate", "routing-older");
    const auto file = temp.path() / "routing-song.adi";
    const auto plain = temp.path() / "plain-song.adi";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create a song with track routing");
        if (!project) return;
        addRoutingTracks(project->db());
        check(OpJournal(*project).commit(setTrackAudioInput(42, TrackAudioInput{41, engine::Tap::PostFx})).ok &&
                  chooseAudioTo(*project, 41, rows::TrackAudioOutputMode::ExtOut, "ext:stereo:3"),
              "store an Audio From and an Ext. Out");
        check(project->close(), "the song closes");
        auto empty = Store::create(plain, error);
        check(empty != nullptr && empty->close(), "create a 1.31 song with no route");
    }
    const auto bytes = readFile(file);
    StoreError error{};
    auto project = Store::open(file, error, true);
    check(project && error == StoreError::Ok, "the song opens read-only to be read by an older reader's gate");
    if (!project) return;
    // The reader's version gate: the same inspection Store::open runs, at 1.30.
    const auto older = project->essentialExtensionProblem(kClipBeatOriginSchemaUserVersion);
    check(older == kRoutingRefusal, "a 1.30 reader without the routing code is told in one sentence: " + older);
    check(project->essentialExtensionProblem(kTrackRoutingSchemaUserVersion).empty() &&
              project->essentialExtensionProblem().empty(),
          "a 1.31 reader has nothing to refuse");
    const auto routes = routingRows(project->db());
    project.reset();
    check(readFile(file) == bytes, "the refused song is byte for byte unchanged");

    // A song with no route carries the same marker: every 1.31 song does.
    project = Store::open(plain, error, true);
    check(project && project->db().execAndGet("SELECT count(*) FROM track_inputs").getInt() == 0 &&
              project->db().execAndGet("SELECT count(*) FROM track_outputs").getInt() == 0 &&
              project->essentialExtensionProblem(kClipBeatOriginSchemaUserVersion) == kRoutingRefusal &&
              project->essentialExtensionProblem().empty(),
          "a 1.31 song with no route still names the marker to a 1.30 reader's gate");
    project.reset();

    // A reader that does not know the marker: Store::open's own gate.
    const auto unknown = temp.path() / "unknown-marker.adi";
    fs::copy_file(file, unknown);
    {
        SQLite::Database raw(media::pathUtf8(unknown), SQLite::OPEN_READWRITE);
        raw.exec("UPDATE extensions SET min_reader=" + std::to_string(kPlaybackSchemaUserVersion + 1) +
                 " WHERE ns='org.adidaw.track-routing'");
    }
    const auto unknownBytes = readFile(unknown);
    project = Store::open(unknown, error);
    check(project && project->readOnly() &&
              project->lastError().find("org.adidaw.track-routing/audio_io") != std::string::npos,
          "a reader that cannot read the routing marker opens the song read-only and names it: " +
              (project ? project->lastError() : std::string{}));
    if (project) {
        engine::Session session;
        const auto loaded = session.load(*project, [](const engine::DeviceRequest&, std::string&) {
            return std::unique_ptr<device::DeviceInstance>{};
        }, engine::SessionSpec{2, 48000, 128});
        check(!loaded && session.error().find("org.adidaw.track-routing/audio_io") != std::string::npos,
              "and refuses to play it, with the same sentence: " + session.error());
    }
    project.reset();
    check(readFile(unknown) == unknownBytes, "the refused song is byte for byte unchanged");

    // As main's builds see a 1.31 song: one minor newer than themselves.
    {
        SQLite::Database newer(media::pathUtf8(file), SQLite::OPEN_READWRITE);
        newer.exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
    }
    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor() &&
              project->schemaMinor() == kSchemaMinor + 1,
          "a build that knows the tables opens the newer song for writing and upgrades nothing");
    if (!project) return;
    check(routingRows(project->db()) == routes, "it reads every route");
    const auto rename = OpJournal(*project).commit(sessionOp("track.rename", {{"id", 42}, {"name", "Resample 2"}}));
    const auto cleared = OpJournal(*project).commit(setTrackAudioInput(42, std::nullopt));
    History history(*project);
    const auto restored = history.undo();
    check(rename.ok && cleared.ok && restored.ok && routingRows(project->db()) == routes,
          "an edit, clearing a route and its Undo keep every routing row byte for byte: " + rename.error +
              cleared.error + restored.error);
    check(project->close(), "the newer song closes");
    project.reset();
    check(userVersion(file) == kUserVersion + 1, "and keeps its newer version stamp");
}

/// The upgrade writes the routing marker outside the op log, under -1031. A
/// 1.30 edit that freed an extension id must Undo under that id after the
/// upgrade, and an edit that let SQLite choose an id must Redo under it.
void testRoutingMarkerKeepsOlderUndo() {
    section("schema 1.31: Undo of an edit made before the upgrade that freed an extension id");
    adi::test::TempDirectory temp("migrate", "routing-marker-id");
    const auto file = temp.path() / "freed-extension-id.adi";
    const char* memory = "SELECT count(*) FROM extensions WHERE ns='org.adidaw.clip-scale' "
                         "AND key='last-local-scale' AND scope_kind='clip' AND scope_id=21";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create the song that becomes a 1.30 song");
        if (!project) return;
        auto& db = project->db();
        adi::test::dropObjectsAddedAfter(db, 30);
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'midi','Keys');"
                "INSERT INTO mixer_strip(track_id) VALUES(11);"
                "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(21,11,'midi','Riff',0,960);"
                "INSERT INTO extensions(id,ns,key,scope_kind,scope_id,mime,data) VALUES(1,'org.adidaw.clip-scale',"
                "'last-local-scale','clip',21,'application/json',CAST('{\"mask\":2741,\"root\":2,\"scale\":\"Major\"}' AS BLOB))");
        db.exec("PRAGMA user_version=1030; UPDATE adi_meta SET value='30' WHERE key='schema_minor'");
        check(extensionIds(db) == "0:org.adidaw.clip-warp 1:org.adidaw.clip-scale ",
              "the 1.30 song holds its marker at 0 and the clip's remembered scale at 1: " + extensionIds(db));
        const auto deleted = OpJournal(*project).commit(sessionOp("clip.delete", {{"id", 21}}));
        check(deleted.ok && extensionIds(db) == "0:org.adidaw.clip-warp ",
              "a 1.30 edit deletes the clip and its remembered scale, freeing id 1: " + deleted.error);
        check(project->close(), "the 1.30 song closes");
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && project->upgradedFromMinor() == 30 && !project->readOnly(),
          "the 1.30 song with the delete in its history is upgraded" + refusalOf(project));
    if (!project) return;
    auto& db = project->db();
    check(extensionIds(db) == "-1031:org.adidaw.track-routing 0:org.adidaw.clip-warp ",
          "the routing marker sits at -1031, below the Warp marker at 0: " + extensionIds(db));
    History history(*project);
    const auto undone = history.undo();
    check(undone.ok && db.execAndGet("SELECT count(*) FROM clips WHERE id=21").getInt() == 1 &&
              db.execAndGet(memory).getInt() == 1 && db.execAndGet("SELECT id FROM extensions WHERE scope_id=21").getInt() == 1,
          "Undo after the upgrade brings the clip and its remembered scale back under id 1: " + undone.error);
    const auto redone = history.redo();
    check(redone.ok && db.execAndGet("SELECT count(*) FROM clips WHERE id=21").getInt() == 0 &&
              db.execAndGet(memory).getInt() == 0,
          "Redo deletes them again: " + redone.error);
    check(extensionIds(db) == "-1031:org.adidaw.track-routing 0:org.adidaw.clip-warp " && checkProject(*project).clean(),
          "both markers are untouched throughout and the song checks clean");
    check(project->close(), "the upgraded song closes");
}

void testRoutingMarkerKeepsOlderRedo() {
    section("schema 1.31: Undo and Redo across the upgrade of edits that let SQLite choose an extension id");
    adi::test::TempDirectory temp("migrate", "routing-marker-redo");
    const auto file = temp.path() / "loop-then-silence.adi";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create the song that becomes a 1.30 song");
        if (!project) return;
        auto& db = project->db();
        adi::test::dropObjectsAddedAfter(db, 30);
        db.exec("PRAGMA user_version=1030; UPDATE adi_meta SET value='30' WHERE key='schema_minor'");
        check(extensionIds(db) == "0:org.adidaw.clip-warp ", "the 1.30 song holds only its marker, at 0");
        const auto loop = OpJournal(*project).commit(sessionOp("arranger.setLoopRange", {{"start", 0}, {"end", 7680}}));
        check(loop.ok && extensionIds(db) == "0:org.adidaw.clip-warp 1:org.adidaw.arranger ",
              "1.30 gives the loop row id 1: " + loop.error + " " + extensionIds(db));
        const auto silence = clip_edit::prepareInsertSilence(*project, 0, 1920, 48000);
        const auto inserted = clip_edit::commitPrepared(*project, silence);
        check(silence.ok && inserted.ok, "a 1.30 Insert Silence moves the loop, naming its row by id: " + inserted.error);
        check(project->close(), "the 1.30 song closes");
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && project->upgradedFromMinor() == 30 && !project->readOnly(),
          "the 1.30 song with both edits in its history is upgraded" + refusalOf(project));
    if (!project) return;
    auto& db = project->db();
    History history(*project);
    const auto first = history.undo();
    const auto second = history.undo();
    check(first.ok && second.ok && !arranger_loop::loopRow(db) &&
              extensionIds(db) == "-1031:org.adidaw.track-routing 0:org.adidaw.clip-warp ",
          "Undo twice after the upgrade takes back the Insert Silence and the loop: " + first.error + second.error);
    const auto loopAgain = history.redo();
    check(loopAgain.ok && arranger_loop::loopRow(db) && arranger_loop::loopRow(db)->at("id") == 1,
          "Redo sets the loop again under id 1, as in 1.30: " + loopAgain.error + " ids " + extensionIds(db));
    const auto silenceAgain = history.redo();
    check(silenceAgain.ok, "Redo of the Insert Silence finds the loop row it names: " + silenceAgain.error);
    const auto moved = arranger_loop::loopRow(db);
    const auto region = moved ? arranger_loop::parseLoopData(*moved) : std::nullopt;
    check(region && region->at("start") == 1920 && region->at("end") == 7680 + 1920 &&
              extensionIds(db) == "-1031:org.adidaw.track-routing 0:org.adidaw.clip-warp 1:org.adidaw.arranger " &&
              checkProject(*project).clean(),
          "the loop moved by the silence, both markers stay, and the song checks clean");
    check(project->close(), "the upgraded song closes");
}

/// The Warp marker of a 1.30 song may sit one below a row of another tool at
/// id 0, or another tool may hold -1031. The upgrade keeps such rows, and
/// max(id) stays where the row at 0 keeps it.
void testRoutingMarkerBesideForeignRows() {
    section("schema 1.31: a 1.30 song whose Warp marker went below a row at 0, and a row at -1031");
    adi::test::TempDirectory temp("migrate", "routing-marker-foreign");
    for (const bool takenId : {false, true}) {
        const auto file = temp.path() / (takenId ? "row-at-1031.adi" : "row-at-zero.adi");
        {
            StoreError error{};
            auto project = Store::create(file, error);
            check(project != nullptr, "create the song that becomes a 1.30 song");
            if (!project) return;
            auto& db = project->db();
            adi::test::dropObjectsAddedAfter(db, 30);
            // As the 1.30 step leaves a song that held a row at 0 before it.
            db.exec("UPDATE extensions SET id=-1 WHERE ns='org.adidaw.clip-warp'");
            db.exec("INSERT INTO extensions(id,ns,key,data) VALUES(0,'org.test','kept',x'01')");
            if (takenId) db.exec("INSERT INTO extensions(id,ns,key,data) VALUES(-1031,'org.test','low',x'02')");
            db.exec("PRAGMA user_version=1030; UPDATE adi_meta SET value='30' WHERE key='schema_minor'");
            check(project->close(), "the 1.30 song closes");
        }
        StoreError error{};
        auto project = Store::open(file, error);
        check(project && error == StoreError::Ok && project->upgradedFromMinor() == 30 && !project->readOnly(),
              "the song is upgraded, not refused" + refusalOf(project));
        if (!project) return;
        auto& db = project->db();
        const auto wanted = takenId
            ? "-1032:org.adidaw.track-routing -1031:org.test -1:org.adidaw.clip-warp 0:org.test "
            : "-1031:org.adidaw.track-routing -1:org.adidaw.clip-warp 0:org.test ";
        check(extensionIds(db) == wanted,
              std::string(takenId ? "the row at -1031 stays and the marker goes one below the lowest id: "
                                  : "the marker takes -1031 beside the Warp marker at -1: ") + extensionIds(db));
        const auto loop = OpJournal(*project).commit(sessionOp("arranger.setLoopRange", {{"start", 0}, {"end", 7680}}));
        check(loop.ok && arranger_loop::loopRow(db) && arranger_loop::loopRow(db)->at("id") == 1,
              "the next row with no id still gets 1: " + loop.error + " ids " + extensionIds(db));
        check(project->essentialExtensionProblem(kUserVersion).empty() &&
                  project->essentialExtensionProblem(1030) == kRoutingRefusal && checkProject(*project).clean(),
              "the song carries its marker, a 1.30 reader is refused, and the song checks clean");
        check(project->close(), "the upgraded song closes");
    }
}

/// A 1.23 song as that format made it, with an audio clip, a faded clip and the
/// rows an upgrade must keep. No fade table exists in it.
fs::path buildSongAt23(const fs::path& dir, const char* name) {
    const auto file = dir / name;
    SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    old.exec("PRAGMA page_size = 4096");
    old.exec(readFile(fs::path(ADI_SCHEMA_HISTORY_DIR) / "schema-1.23.sql"));
    old.exec("INSERT INTO project(id,name) VALUES(1,'Song before the fades');"
             "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120.0);"
             "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4);"
             "INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Voice'),(12,'midi','Keys');"
             "INSERT INTO mixer_strip(track_id) VALUES(11),(12);"
             "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
             "VALUES(70,'fade-migration-source','voice.wav',48000,1,96000);"
             "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks,fade_in_ticks,fade_out_ticks,gain_db) "
             "VALUES(21,11,'audio','Verse',0,5765760,720720,1441440,-3.5),"
             "(22,11,'audio','Chorus',5765760,5765760,0,0,0),(23,12,'midi','Riff',0,23063040,0,0,0);"
             "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
             "VALUES(21,70,0,48000),(22,70,48000,48000);"
             "INSERT INTO extensions(ns,key,criticality,data) VALUES('example.addon','notes','advisory',X'0102');");
    return file;
}

/// The rows of buildSongAt31() written into `old` from the frozen schema
/// `frozen` (1.31 or later).
void fillRoutingEraSong(SQLite::Database& old, const char* frozen, const char* projectName) {
    fillWarpEraSong(old, frozen, projectName);
    old.exec("INSERT INTO tracks(id,kind,name,parent_id,index_in_parent) VALUES(14,'audio','Vox',13,0),"
             "(15,'return','Echo',NULL,0),(16,'instrument','Sampler',NULL,0),(17,'audio','Kick',NULL,0);"
             "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(14,-3.0,-0.5),(15,0,0),(16,0,0),(17,0,0);"
             "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db,pre_fader) VALUES"
             "(204,'track',11,'track',15,'send',-6.0,0),(205,'track',14,'track',15,'send',-12.0,1);"
             "INSERT INTO plugin_refs(id,format,uid,name) VALUES(61,'vst3','stand-in-sampler','Sampler');"
             "INSERT INTO device_chains(id,track_id) VALUES(62,16);"
             "INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(63,62,61,'Sampler');"
             "INSERT INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope) VALUES(21,8,1,40);"
             "INSERT INTO track_inputs(track_id,source_track_id,tap) VALUES(14,11,'post_fx');"
             "INSERT INTO track_inputs(track_id,source_track_id,tap,source_device_id,output_index) "
             "VALUES(17,16,'plugin_output',63,2);"
             "INSERT INTO track_outputs(track_id,mode,output_ref) VALUES(11,'ext_out','ext:stereo:3');");
    SQLite::Statement origin(old, "INSERT INTO clip_beat_origins(clip_id,origin_ticks) VALUES(22,?)");
    origin.bind(1, kQuarter);
    origin.exec();
}
/// A 1.31 song as that format made it, from the frozen schema: the song of
/// buildSongAt30() with its Warp settings and beat origin, plus an Audio From
/// on another track, a plug-in output route and an Ext. Out. It has two MIDI
/// clips, one of them in a Session slot, and no 1.33 table.
fs::path buildSongAt31(const fs::path& dir, const char* name) {
    const auto file = dir / name;
    SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    fillRoutingEraSong(old, "schema-1.31.sql", "Song before clip programs");
    return file;
}

/// What the player reads of every MIDI clip's Bank, Sub-Bank and Program, in
/// the Arrangement and in Session slots.
std::string playedPrograms(const Store& store) {
    std::string out;
    const auto model = rows::readModel(store);
    for (const auto* clips : {&model.clips, &model.slotClips})
        for (const auto& clip : *clips)
            if (clip.kind == "midi")
                out += std::to_string(clip.id) + ":" + std::to_string(clip.midiProgram.bank) + "/" +
                       std::to_string(clip.midiProgram.subBank) + "/" + std::to_string(clip.midiProgram.program) + " ";
    return out;
}

/// The song's program rows as text, ordered by clip.
std::string programRows(SQLite::Database& db) {
    std::string out;
    const auto rows = allRows(db);
    for (const auto& row : rows.at("midi_clip_programs")) out += row + " ";
    return out;
}

void testProgramMigration() {
    section("schema 1.33: a 1.31 song opens and nothing in it changes (step test a)");
    const auto& steps = migrationSteps();
    const auto programStep = std::find_if(steps.begin(), steps.end(), [](const auto& step) {
        return step.toMinor == kClipProgramSchemaUserVersion % 1000;
    });
    check(kClipProgramSchemaUserVersion == 1033 && kUserVersion >= kClipProgramSchemaUserVersion &&
              programStep != steps.end() && std::prev(programStep)->toMinor == 31 &&
              programStep->objects == std::vector<std::string>{"midi_clip_programs"} &&
              std::none_of(steps.begin(), steps.end(), [](const auto& step) { return step.toMinor == 32; }) &&
              !kRecordQuantizeTripletsReleased,
          "the 1.33 step follows 1.31, passes over the empty 1.32 and adds only midi_clip_programs; the "
          "triplet table staged under 1.32 stays unreleased");

    adi::test::TempDirectory temp("migrate", "program");
    const auto file = buildSongAt31(temp.path(), "before-programs.adi");
    std::set<Object> objectsBefore;
    std::map<std::string, std::vector<std::string>> rowsBefore;
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READONLY);
        objectsBefore = objectsOf(old);
        rowsBefore = allRows(old);
        check(old.execAndGet("PRAGMA user_version").getInt() == 1031 && !old.tableExists("midi_clip_programs") &&
                  old.execAndGet("SELECT count(*) FROM clips WHERE kind='midi'").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM clip_slots WHERE clip_id IS NOT NULL").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM track_inputs").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM track_outputs").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM clip_warp_settings").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM clip_beat_origins").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM routing WHERE dst_kind='hw_out'").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 5,
              "the fixture is a real 1.31 song: MIDI clips in the Arrangement and a slot, an MPE output, "
              "Audio From and Ext. Out, Warp settings, Session data, fades and both markers");
    }
    std::string programsBefore, routingBefore;
    {
        StoreError error{};
        auto reader = Store::open(file, error, true);
        check(reader && reader->readOnly() && error == StoreError::Ok, "the 1.31 song opens read-only as it is");
        if (reader) {
            programsBefore = playedPrograms(*reader);
            routingBefore = playedRouting(*reader);
        }
    }
    const auto bytesBefore = readFile(file);
    check(programsBefore == "24:0/0/0 26:0/0/0 " && userVersion(file) == 1031,
          "read-only, the MIDI clips have no selectors and nothing was written: " + programsBefore);

    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly(), "the 1.31 song opens for writing");
    if (!project) return;
    auto& db = project->db();
    check(project->schemaMinor() == kSchemaMinor && db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "both version fields advance to the current minor");
    const auto objectsAfter = objectsOf(db);
    check(std::includes(objectsAfter.begin(), objectsAfter.end(), objectsBefore.begin(), objectsBefore.end()) &&
              namesAdded(objectsBefore, objectsAfter) == objectsAddedAfter(31) &&
              objectsAddedAfter(31).count("midi_clip_programs") == 1,
          "the step adds its table and rewrites no definition:" + describeDiff(objectsBefore, objectsAfter));
    auto rowsAfter = allRows(db);
    check(rowsAfter.count("midi_clip_programs") && rowsAfter.at("midi_clip_programs").empty() &&
              rowsAfter.at("extensions") == rowsBefore.at("extensions"),
          "the new table is empty and the step writes no marker: no clip gains a Bank, Sub-Bank or Program");
    auto expected = rowsBefore;
    const auto changed = takeUpgradeRows(expected, rowsAfter, 31);
    check(changed.empty(), "every other row of every table is unchanged, the version stamp aside:" +
                               (changed.empty() ? std::string(" <none>") : changed));
    check(playedPrograms(*project) == programsBefore && playedRouting(*project) == routingBefore,
          "the player reads every MIDI clip and every route as the 1.31 song had them");
    check(project->essentialExtensionProblem().empty(), "the song has nothing this build must be warned of");

    section("schema 1.33: a safety copy of the 1.31 file lies beside it (step test b)");
    const auto backup = project->upgradeBackupPath();
    std::error_code ec;
    check(project->upgradedFromMinor() == 31 && !backup.empty() && fs::is_regular_file(backup) &&
              fs::canonical(backup.parent_path(), ec) == fs::canonical(file.parent_path(), ec) &&
              backup.filename().string().rfind("Before upgrade from 1.31-", 0) == 0,
          "the upgrade is reported and its copy sits in the song's own folder" + refusalOf(project));
    if (!backup.empty() && fs::is_regular_file(backup)) {
        // SQLite's backup writes its header counters anew (as in step 1.31's test).
        auto copyBytes = readFile(backup);
        auto originalBytes = bytesBefore;
        const bool sized = copyBytes.size() == originalBytes.size() && copyBytes.size() > 100;
        if (sized) {
            for (const std::ptrdiff_t at :
                 {std::ptrdiff_t{24}, std::ptrdiff_t{40}, std::ptrdiff_t{92}, std::ptrdiff_t{96}}) {
                std::fill_n(copyBytes.begin() + at, 4, '\0');
                std::fill_n(originalBytes.begin() + at, 4, '\0');
            }
        }
        check(sized && copyBytes == originalBytes,
              "the safety copy is byte for byte the 1.31 file, SQLite's header bookkeeping aside");
        SQLite::Database original(media::pathUtf8(backup), SQLite::OPEN_READONLY);
        check(original.execAndGet("PRAGMA user_version").getInt() == 1031 &&
                  !original.tableExists("midi_clip_programs") && allRows(original) == rowsBefore,
              "the copy is still a 1.31 song with every row it had");
    }
    check(project->close(), "the upgraded song closes");
    project.reset();
    auto again = Store::open(file, error);
    check(again && error == StoreError::Ok && !again->upgradedFromMinor().has_value() &&
              again->upgradeBackupPath().empty() && playedPrograms(*again) == programsBefore,
          "the next open finds a current file, makes no second copy and reads the same clips");
}

void testProgramSongSavesAndReopens() {
    section("schema 1.33: a new song with clip programs saves, closes and opens again with Undo (step test c)");
    adi::test::TempDirectory temp("migrate", "program-new");
    const auto file = temp.path() / "program-song.adi";
    StoreError error{};
    auto project = Store::create(file, error);
    check(project && error == StoreError::Ok && project->schemaMinor() == kSchemaMinor &&
              project->db().tableExists("midi_clip_programs"),
          "a new song is created at the current minor with midi_clip_programs");
    if (!project) return;
    project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(12,'midi','Keys'),(11,'audio','Voice');"
                       "INSERT INTO mixer_strip(track_id) VALUES(12),(11);"
                       "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
                       "(31,12,'midi','Verse',0,23063040),(32,12,'midi','Chorus',23063040,23063040),"
                       "(33,11,'audio','Take',0,5765760)");
    std::vector<std::string> states{programRows(project->db())};
    const auto record = [&](bool ok, const std::string& what) {
        check(ok, what);
        if (ok) states.push_back(programRows(project->db()));
        return ok;
    };
    const auto program = [&](Payload payload) {
        return OpJournal(*project).commit(sessionOp("clip.setProgram", std::move(payload))).ok;
    };
    // The edits as the Clip View's choosers send them: each names the selectors that stay set.
    bool made = record(program({{"id", 31}, {"bank", 1}}), "Bank 1 on the Verse") &&
                record(program({{"id", 31}, {"bank", 1}, {"subBank", 17}}), "Sub-Bank 17") &&
                record(program({{"id", 31}, {"bank", 1}, {"subBank", 17}, {"program", 128}}), "Program 128") &&
                record(program({{"id", 32}, {"program", 5}}), "Program 5 alone on the Chorus");
    if (!made) return;
    const auto duplicate = clip_edit::prepareDuplicate(*project, 31, 34, 12, {0, 46126080}, 48000);
    made = record(duplicate.ok && clip_edit::commitPrepared(*project, duplicate).ok &&
                      project->db().execAndGet("SELECT count(*) FROM midi_clip_programs WHERE clip_id=34 AND bank=1 "
                                               "AND sub_bank=17 AND program=128").getInt() == 1,
                  "Duplicate gives the copy the same three selectors: " + duplicate.error);
    if (!made) return;
    const auto split = clip_edit::prepareSplit(*project, 34, 35, {0, 46126080 + 5765760}, 48000);
    made = record(split.ok && clip_edit::commitPrepared(*project, split).ok &&
                      project->db().execAndGet("SELECT count(*) FROM midi_clip_programs WHERE clip_id=35 AND bank=1 "
                                               "AND sub_bank=17 AND program=128").getInt() == 1,
                  "Split gives the right-hand piece the same three selectors: " + split.error);
    if (!made) return;
    // Duplicate Track, as the window's track copy makes it: its clips keep their selectors.
    const auto trackCopy = detail::copyTrackContents(project->db(), detail::captureTrackForCopy(project->db(), 12), 0, 2);
    const auto copiedTrack = trackCopy.at("root").get<std::int64_t>();
    made = record(OpJournal(*project).commit(sessionOp("track.create", {{"id", copiedTrack}, {"kind", "midi"},
                                                                        {"contents", trackCopy}})).ok &&
                      project->db().execAndGet("SELECT group_concat(IFNULL(m.bank,0)||'/'||IFNULL(m.sub_bank,0)||'/'||"
                                               "IFNULL(m.program,0), ' ') FROM (SELECT p.* FROM midi_clip_programs p "
                                               "JOIN clips c ON c.id=p.clip_id WHERE c.track_id=" +
                                               std::to_string(copiedTrack) + " ORDER BY c.pos_ticks) m").getString() ==
                          "1/17/128 0/0/5 1/17/128 1/17/128",
                  "Duplicate Track gives the copied clips their selectors");
    if (!made) return;
    made = record(OpJournal(*project).commit(sessionOp("track.delete", {{"id", copiedTrack}})).ok &&
                      programRows(project->db()).find("|5|") != std::string::npos &&
                      project->db().execAndGet("SELECT count(*) FROM midi_clip_programs").getInt() == 4,
                  "deleting the copied track takes its clips' rows with it") &&
           record(program({{"id", 32}}), "unsetting every selector of the Chorus removes its row") &&
           record(OpJournal(*project).commit(sessionOp("clip.delete", {{"id", 31}})).ok,
                  "deleting the Verse takes its row");
    if (!made) return;
    const auto authored = states.back();
    check(authored == "34|1|17|128| 35|1|17|128| ", "two rows are left, the copy's pieces: " + authored);
    check(!program({{"id", 34}, {"bank", 0}}) && !program({{"id", 34}, {"subBank", 129}}) &&
              !program({{"id", 34}, {"program", -1}}) && !program({{"id", 33}, {"program", 1}}) &&
              !program({{"id", 99}, {"program", 1}}) && programRows(project->db()) == authored,
          "Bank 0, Sub-Bank 129, Program -1, an audio clip and a missing clip are refused and change nothing");
    const auto heard = playedPrograms(*project);
    check(project->close(), "the song closes");
    project.reset();

    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor(),
          "the song opens again for writing, with no upgrade");
    if (!project) return;
    check(programRows(project->db()) == authored && playedPrograms(*project) == heard &&
              heard == "32:0/0/0 34:1/17/128 35:1/17/128 ",
          "the copy's Bank, Sub-Bank and Program are intact, and the player reads them: " + heard);
    History history(*project);
    bool undone = true;
    for (auto step = states.size() - 1; step > 0 && undone; --step) {
        const auto result = history.undo();
        undone = result.ok && programRows(project->db()) == states[step - 1];
        check(undone, "Undo after reopen restores step " + std::to_string(step - 1) + ": " + result.error);
    }
    check(undone && programRows(project->db()).empty() && !history.canUndo(),
          "after reopening, Undo takes every edit back, one by one, to the song without selectors");
    bool redone = true;
    for (std::size_t step = 1; step < states.size() && redone; ++step)
        redone = history.redo().ok && programRows(project->db()) == states[step];
    check(redone && programRows(project->db()) == authored && playedPrograms(*project) == heard,
          "Redo brings every selector back");
    check(project->close(), "the song closes after Undo and Redo");
    project.reset();
    project = Store::open(file, error);
    check(project && programRows(project->db()) == authored && project->close(), "and opens once more with them");
}

/// Step test d. 1.33 carries no marker, as staged: a clip without a row
/// sends no selector, as every clip of an older song did. So the gate a 1.31
/// reader runs has nothing to name, and SPEC 11 decides: a build one minor
/// older opens the song for writing with the sentence for a newer format
/// (test_ui_document's clipProgramsSaveAndReopen) and keeps every row. This
/// build stands in for it by opening a song one minor newer than itself.
void testOlderReaderAndProgramSong() {
    section("schema 1.33: an older reader and a song with clip programs (step test d)");
    adi::test::TempDirectory temp("migrate", "program-older");
    const auto file = temp.path() / "program-song.adi";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create a song with clip programs");
        if (!project) return;
        project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(12,'midi','Keys');"
                           "INSERT INTO mixer_strip(track_id) VALUES(12);"
                           "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
                           "(31,12,'midi','Verse',0,23063040)");
        check(OpJournal(*project).commit(sessionOp("clip.setProgram",
                                                   {{"id", 31}, {"bank", 3}, {"subBank", 2}, {"program", 64}})).ok,
              "store Bank 3, Sub-Bank 2 and Program 64");
        check(project->db().execAndGet("SELECT count(*) FROM extensions WHERE min_reader > 1031").getInt() == 0 &&
                  project->essentialExtensionProblem(kTrackRoutingSchemaUserVersion).empty(),
              "the song carries no marker above 1.31, so a 1.31 reader's gate names nothing");
        check(project->close(), "the song closes");
    }
    const auto rows = [&] {
        SQLite::Database db(media::pathUtf8(file), SQLite::OPEN_READONLY);
        return programRows(db);
    };
    check(rows() == "31|3|2|64| ", "the row is saved");
    {
        SQLite::Database newer(media::pathUtf8(file), SQLite::OPEN_READWRITE);
        newer.exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor() &&
              project->schemaMinor() == kSchemaMinor + 1,
          "a build that knows the table opens the newer song for writing and upgrades nothing");
    if (!project) return;
    check(playedPrograms(*project) == "31:3/2/64 ", "it plays the clip's selectors: " + playedPrograms(*project));
    const auto rename = OpJournal(*project).commit(sessionOp("clip.setName", {{"id", 31}, {"name", "Verse 2"}}));
    const auto cleared = OpJournal(*project).commit(sessionOp("clip.setProgram", {{"id", 31}}));
    History history(*project);
    const auto restored = history.undo();
    check(rename.ok && cleared.ok && restored.ok && programRows(project->db()) == "31|3|2|64| ",
          "an edit, clearing the selectors and its Undo keep the row byte for byte: " + rename.error +
              cleared.error + restored.error);
    check(project->close(), "the newer song closes");
    project.reset();
    check(userVersion(file) == kUserVersion + 1 && rows() == "31|3|2|64| ",
          "and keeps its newer version stamp and its row");
}

/// A 1.33 song as that format made it, from the frozen schema: the song of
/// buildSongAt31() with a MIDI clip's Bank, Sub-Bank and Program, plus three
/// Session clips on a second scene: an audio clip that plays from RAM, an
/// audio clip that streams and a MIDI clip whose launch row has RAM mode on
/// (the launch settings do not refuse it). It has no 1.34 table.
fs::path buildSongAt33(const fs::path& dir, const char* name) {
    const auto file = dir / name;
    SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    fillRoutingEraSong(old, "schema-1.33.sql", "Song before clip RAM");
    old.exec("INSERT INTO midi_clip_programs(clip_id,bank,sub_bank,program) VALUES(24,2,NULL,17);"
             "INSERT INTO scenes(id,ord,name) VALUES(2,1,'Drop');"
             "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
             "(27,11,'audio','Resident',0,5765760),(28,17,'audio','Streamed',0,5765760),"
             "(29,12,'midi','Pad',0,5765760);"
             "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES"
             "(27,70,0,48000),(28,70,48000,48000);"
             "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(11,2,27),(17,2,28),(12,2,29);"
             "INSERT INTO clip_launch(clip_id,ram_mode) VALUES(27,1),(28,0),(29,1);");
    return file;
}

/// Which audio clips the player reads as resident, by their own flag, and
/// which Session clips launch from RAM.
std::string playedRam(const Store& store) {
    std::string out = "own:";
    for (const auto& clip : rows::readModel(store).audioClips)
        if (clip.ramMode) out += " " + std::to_string(clip.clipId);
    out += " launch:";
    SQLite::Statement launch(store.db(), "SELECT clip_id FROM clip_launch WHERE ram_mode=1 ORDER BY clip_id");
    while (launch.executeStep()) out += " " + launch.getColumn(0).getString();
    return out;
}

/// The song's clip_ram rows and the Session launch rows in RAM mode, as text.
std::string ramRows(SQLite::Database& db) {
    std::string out = "ram:";
    SQLite::Statement ram(db, "SELECT clip_id FROM clip_ram ORDER BY clip_id");
    while (ram.executeStep()) out += " " + ram.getColumn(0).getString();
    out += " launch:";
    SQLite::Statement launch(db, "SELECT clip_id FROM clip_launch WHERE ram_mode=1 ORDER BY clip_id");
    while (launch.executeStep()) out += " " + launch.getColumn(0).getString();
    return out;
}

void testRamMigration() {
    section("schema 1.34: a 1.33 song opens and nothing in it changes (step test a)");
    const auto& steps = migrationSteps();
    const auto ramStep = std::find_if(steps.begin(), steps.end(), [](const auto& step) {
        return step.toMinor == kClipRamSchemaUserVersion % 1000;
    });
    check(kClipRamSchemaUserVersion == 1034 && kUserVersion >= kClipRamSchemaUserVersion &&
              ramStep != steps.end() && ramStep != steps.begin() &&
              std::prev(ramStep)->toMinor == kClipProgramSchemaUserVersion % 1000 &&
              ramStep->objects == std::vector<std::string>{"clip_ram"},
          "the 1.34 step follows 1.33 and adds only clip_ram");

    adi::test::TempDirectory temp("migrate", "ram");
    const auto file = buildSongAt33(temp.path(), "before-ram.adi");
    std::set<Object> objectsBefore;
    std::map<std::string, std::vector<std::string>> rowsBefore;
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READONLY);
        objectsBefore = objectsOf(old);
        rowsBefore = allRows(old);
        check(old.execAndGet("PRAGMA user_version").getInt() == 1033 && !old.tableExists("clip_ram") &&
                  old.execAndGet("SELECT count(*) FROM midi_clip_programs").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM audio_clips").getInt() == 5 &&
                  old.execAndGet("SELECT count(*) FROM clip_slots WHERE clip_id IS NOT NULL").getInt() == 4 &&
                  old.execAndGet("SELECT count(*) FROM track_inputs").getInt() == 2 &&
                  old.execAndGet("SELECT count(*) FROM clip_warp_settings").getInt() == 1 &&
                  old.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 5,
              "the fixture is a real 1.33 song: a clip program, Session audio clips in and out of RAM, "
              "a MIDI slot with RAM mode, Audio From, Warp settings, fades and both markers");
    }
    std::string ramBefore, programsBefore, routingBefore;
    {
        StoreError error{};
        auto reader = Store::open(file, error, true);
        check(reader && reader->readOnly() && error == StoreError::Ok, "the 1.33 song opens read-only as it is");
        if (reader) {
            ramBefore = playedRam(*reader);
            programsBefore = playedPrograms(*reader);
            routingBefore = playedRouting(*reader);
        }
    }
    const auto bytesBefore = readFile(file);
    check(ramBefore == "own: launch: 27 29" && userVersion(file) == 1033,
          "read-only, no clip has a RAM flag of its own, the Session launch rows keep theirs, and nothing "
          "was written: " + ramBefore);

    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly(), "the 1.33 song opens for writing");
    if (!project) return;
    auto& db = project->db();
    check(project->schemaMinor() == kSchemaMinor && db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "both version fields advance to the current minor");
    const auto objectsAfter = objectsOf(db);
    check(std::includes(objectsAfter.begin(), objectsAfter.end(), objectsBefore.begin(), objectsBefore.end()) &&
              namesAdded(objectsBefore, objectsAfter) == objectsAddedAfter(33) &&
              objectsAddedAfter(33).count("clip_ram") == 1,
          "the step adds its table and rewrites no definition:" + describeDiff(objectsBefore, objectsAfter));
    auto rowsAfter = allRows(db);
    check(rowsAfter.count("clip_ram") && rowsAfter.at("clip_ram") == std::vector<std::string>{"27|"} &&
              rowsAfter.at("extensions") == rowsBefore.at("extensions"),
          "the step copies RAM mode of the Session audio clip into clip_ram, passes over the streamed clip and "
          "the MIDI slot, and writes no marker");
    rowsAfter["clip_ram"].clear();
    auto expected = rowsBefore;
    const auto changed = takeUpgradeRows(expected, rowsAfter, 33);
    check(changed.empty(), "every other row of every table is unchanged, the version stamp aside:" +
                               (changed.empty() ? std::string(" <none>") : changed));
    check(playedRam(*project) == "own: 27 launch: 27 29" && playedPrograms(*project) == programsBefore &&
              playedRouting(*project) == routingBefore,
          "the Session clips launch as before, every Arrangement clip still streams, and programs and routes "
          "read as the 1.33 song had them: " + playedRam(*project));
    check(project->essentialExtensionProblem().empty(), "the song has nothing this build must be warned of");

    section("schema 1.34: a safety copy of the 1.33 file lies beside it (step test b)");
    const auto backup = project->upgradeBackupPath();
    std::error_code ec;
    check(project->upgradedFromMinor() == 33 && !backup.empty() && fs::is_regular_file(backup) &&
              fs::canonical(backup.parent_path(), ec) == fs::canonical(file.parent_path(), ec) &&
              backup.filename().string().rfind("Before upgrade from 1.33-", 0) == 0,
          "the upgrade is reported and its copy sits in the song's own folder" + refusalOf(project));
    if (!backup.empty() && fs::is_regular_file(backup)) {
        // SQLite's backup writes its header counters anew (as in step 1.31's test).
        auto copyBytes = readFile(backup);
        auto originalBytes = bytesBefore;
        const bool sized = copyBytes.size() == originalBytes.size() && copyBytes.size() > 100;
        if (sized) {
            for (const std::ptrdiff_t at :
                 {std::ptrdiff_t{24}, std::ptrdiff_t{40}, std::ptrdiff_t{92}, std::ptrdiff_t{96}}) {
                std::fill_n(copyBytes.begin() + at, 4, '\0');
                std::fill_n(originalBytes.begin() + at, 4, '\0');
            }
        }
        check(sized && copyBytes == originalBytes,
              "the safety copy is byte for byte the 1.33 file, SQLite's header bookkeeping aside");
        SQLite::Database original(media::pathUtf8(backup), SQLite::OPEN_READONLY);
        check(original.execAndGet("PRAGMA user_version").getInt() == 1033 && !original.tableExists("clip_ram") &&
                  allRows(original) == rowsBefore,
              "the copy is still a 1.33 song with every row it had");
    }
    check(project->close(), "the upgraded song closes");
    project.reset();
    auto again = Store::open(file, error);
    check(again && error == StoreError::Ok && !again->upgradedFromMinor().has_value() &&
              again->upgradeBackupPath().empty() && playedRam(*again) == "own: 27 launch: 27 29",
          "the next open finds a current file, makes no second copy and reads the same flags");
}

void testRamSongSavesAndReopens() {
    section("schema 1.34: a new song with clips in RAM saves, closes and opens again with Undo (step test c)");
    adi::test::TempDirectory temp("migrate", "ram-new");
    const auto file = temp.path() / "ram-song.adi";
    StoreError error{};
    auto project = Store::create(file, error);
    check(project && error == StoreError::Ok && project->schemaMinor() == kSchemaMinor &&
              project->db().tableExists("clip_ram") &&
              project->db().execAndGet("SELECT count(*) FROM clip_ram").getInt() == 0,
          "a new song is created at the current minor with an empty clip_ram");
    if (!project) return;
    project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Loops'),(12,'midi','Keys');"
                       "INSERT INTO mixer_strip(track_id) VALUES(11),(12);"
                       "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
                       "VALUES(70,'ram-song-source','loop.wav',48000,2,96000);"
                       "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
                       "(31,11,'audio','Verse',0,23063040),(32,11,'audio','Chorus',23063040,23063040),"
                       "(33,12,'midi','Riff',0,5765760);"
                       "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES"
                       "(31,70,0,96000),(32,70,0,96000);");
    std::vector<std::string> states{ramRows(project->db())};
    const auto record = [&](bool ok, const std::string& what) {
        check(ok, what);
        if (ok) states.push_back(ramRows(project->db()));
        return ok;
    };
    const auto commit = [&](const char* type, Payload payload) {
        const auto result = OpJournal(*project).commit(sessionOp(type, std::move(payload)));
        return result.ok;
    };
    // The edit the Clip View's RAM switch sends, one clip at a time.
    bool made = record(commit("audioClip.setRam", {{"id", 31}, {"ram", true}}), "RAM on for the Verse") &&
                record(commit("audioClip.setRam", {{"id", 32}, {"ram", true}}), "RAM on for the Chorus") &&
                record(commit("audioClip.setRam", {{"id", 32}, {"ram", false}}), "RAM off again for the Chorus");
    if (!made) return;
    const auto duplicate = clip_edit::prepareDuplicate(*project, 31, 34, 11, {0, 46126080}, 48000);
    made = record(duplicate.ok && clip_edit::commitPrepared(*project, duplicate).ok &&
                      ramRows(project->db()) == "ram: 31 34 launch:",
                  "Duplicate gives the copy the RAM flag: " + duplicate.error + " " + ramRows(project->db()));
    if (!made) return;
    const auto split = clip_edit::prepareSplit(*project, 34, 35, {0, 46126080 + 5765760}, 48000);
    made = record(split.ok && clip_edit::commitPrepared(*project, split).ok &&
                      ramRows(project->db()) == "ram: 31 34 35 launch:",
                  "Split gives the right-hand piece the RAM flag: " + split.error);
    if (!made) return;
    // Duplicate Track, as the window's track copy makes it: its clips keep their flags.
    const auto trackCopy = detail::copyTrackContents(project->db(), detail::captureTrackForCopy(project->db(), 11), 0, 2);
    const auto copiedTrack = trackCopy.at("root").get<std::int64_t>();
    made = record(commit("track.create", {{"id", copiedTrack}, {"kind", "audio"}, {"contents", trackCopy}}) &&
                      project->db().execAndGet("SELECT count(*) FROM clip_ram r JOIN clips c ON c.id=r.clip_id "
                                               "WHERE c.track_id=" + std::to_string(copiedTrack)).getInt() == 3,
                  "Duplicate Track gives the three copied clips in RAM their flags");
    if (!made) return;
    made = record(commit("track.delete", {{"id", copiedTrack}}) && ramRows(project->db()) == "ram: 31 34 35 launch:",
                  "deleting the copied track takes its clips' rows with it");
    if (!made) return;
    // Into a Session slot: the launch settings take the clip's choice, and they rule it there.
    made = record(commit("scene.create", {{"id", 41}, {"ord", 0}}), "a scene") &&
           record(commit("session.setSlotClip", {{"track", 11}, {"scene", 41}, {"clip", 35}}) &&
                      ramRows(project->db()) == "ram: 31 34 35 launch: 35",
                  "a clip in RAM moved into a slot launches from RAM");
    if (!made) return;
    check(!commit("audioClip.setRam", {{"id", 35}, {"ram", false}}),
          "the clip's own switch cannot go behind its slot's launch settings");
    made = record(commit("session.setLaunchSettings", {{"clip", 35}, {"ram", false}}) &&
                      ramRows(project->db()) == "ram: 31 34 launch:",
                  "switching RAM off in the launch settings takes the clip's own row with it") &&
           record(commit("clip.delete", {{"id", 31}}), "deleting the Verse takes its row");
    if (!made) return;
    const auto authored = states.back();
    check(authored == "ram: 34 launch:", "one row is left, the copy's left piece: " + authored);
    check(!commit("audioClip.setRam", {{"id", 33}, {"ram", true}}) &&
              !commit("audioClip.setRam", {{"id", 99}, {"ram", true}}) && ramRows(project->db()) == authored,
          "a MIDI clip and a missing clip are refused and change nothing");
    const auto heard = playedRam(*project);
    check(project->close(), "the song closes");
    project.reset();

    project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor(),
          "the song opens again for writing, with no upgrade");
    if (!project) return;
    check(ramRows(project->db()) == authored && playedRam(*project) == heard && heard == "own: 34 launch:",
          "the copy's RAM flag is intact, and the player reads it: " + heard);
    History history(*project);
    bool undone = true;
    for (auto step = states.size() - 1; step > 0 && undone; --step) {
        const auto result = history.undo();
        undone = result.ok && ramRows(project->db()) == states[step - 1];
        check(undone, "Undo after reopen restores step " + std::to_string(step - 1) + ": " + result.error + " " +
                          ramRows(project->db()));
    }
    check(undone && ramRows(project->db()) == "ram: launch:",
          "after reopening, Undo takes every edit back, one by one, to the song with no clip in RAM");
    bool redone = true;
    for (std::size_t step = 1; step < states.size() && redone; ++step)
        redone = history.redo().ok && ramRows(project->db()) == states[step];
    check(redone && ramRows(project->db()) == authored && playedRam(*project) == heard, "Redo brings every flag back");
    check(checkProject(*project).clean() && project->close(), "the song checks clean and closes after Undo and Redo");
    project.reset();
    project = Store::open(file, error);
    check(project && ramRows(project->db()) == authored && project->close(), "and opens once more with it");
}

/// Step test d. 1.34 carries no marker, as staged: a reader without clip_ram
/// streams the same sound from disk, and a Session clip keeps its RAM mode in
/// clip_launch, which every format since 1.25 reads. So the gate a 1.33
/// reader runs has nothing to name, and SPEC 11 decides: a build one minor
/// older opens the song for writing with the sentence for a newer format
/// (test_ui_document's clipRamSaveAndReopen) and keeps every row. This build
/// stands in for it by opening a song one minor newer than itself.
void testOlderReaderAndRamSong() {
    section("schema 1.34: an older reader and a song with a clip in RAM (step test d)");
    adi::test::TempDirectory temp("migrate", "ram-older");
    const auto file = temp.path() / "ram-song.adi";
    {
        StoreError error{};
        auto project = Store::create(file, error);
        check(project != nullptr, "create a song with a clip in RAM");
        if (!project) return;
        project->db().exec("INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Loops');"
                           "INSERT INTO mixer_strip(track_id) VALUES(11);"
                           "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
                           "VALUES(70,'ram-older-source','loop.wav',48000,2,96000);"
                           "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
                           "(31,11,'audio','Verse',0,23063040);"
                           "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
                           "VALUES(31,70,0,96000)");
        check(OpJournal(*project).commit(sessionOp("audioClip.setRam", {{"id", 31}, {"ram", true}})).ok,
              "load the Verse into RAM");
        check(project->db().execAndGet("SELECT count(*) FROM extensions WHERE min_reader > 1031").getInt() == 0 &&
                  project->essentialExtensionProblem(kClipProgramSchemaUserVersion).empty(),
              "the song carries no marker above 1.31, so a 1.33 reader's gate names nothing");
        check(project->close(), "the song closes");
    }
    const auto rows = [&] {
        SQLite::Database db(media::pathUtf8(file), SQLite::OPEN_READONLY);
        return ramRows(db);
    };
    check(rows() == "ram: 31 launch:", "the row is saved");
    {
        SQLite::Database newer(media::pathUtf8(file), SQLite::OPEN_READWRITE);
        newer.exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok && !project->readOnly() && !project->upgradedFromMinor() &&
              project->schemaMinor() == kSchemaMinor + 1,
          "a build that knows the table opens the newer song for writing and upgrades nothing");
    if (!project) return;
    check(playedRam(*project) == "own: 31 launch:", "it reads the clip's RAM flag: " + playedRam(*project));
    const auto rename = OpJournal(*project).commit(sessionOp("clip.setName", {{"id", 31}, {"name", "Verse 2"}}));
    const auto cleared = OpJournal(*project).commit(sessionOp("audioClip.setRam", {{"id", 31}, {"ram", false}}));
    History history(*project);
    const auto restored = history.undo();
    check(rename.ok && cleared.ok && restored.ok && rows() == "ram: 31 launch:",
          "an edit, switching RAM off and its Undo keep the row: " + rename.error + cleared.error + restored.error);
    check(project->close(), "the newer song closes");
    project.reset();
    check(userVersion(file) == kUserVersion + 1 && rows() == "ram: 31 launch:",
          "and keeps its newer version stamp and its row");
}

std::string clipRows(SQLite::Database& db) {
    std::string out;
    SQLite::Statement rows(db, "SELECT id,track_id,kind,name,pos_ticks,length_ticks,fade_in_ticks,fade_out_ticks,"
                               "gain_db FROM clips ORDER BY id");
    while (rows.executeStep()) {
        for (int column = 0; column < 9; ++column)
            out += rows.getColumn(column).getString() + "|";
        out += "\n";
    }
    return out;
}

void testFadeMigration() {
    section("schema 1.24: the fade tables reach an existing 1.23 song");
    const auto& steps = migrationSteps();
    const auto fadeStep = std::find_if(steps.begin(), steps.end(), [](const auto& step) {
        return step.toMinor == kFadeSchemaUserVersion % 1000;
    });
    check(kFadeSchemaUserVersion == 1024 && kUserVersion >= kFadeSchemaUserVersion && fadeStep != steps.end() &&
              fadeStep->objects.size() == 7,
          "the fade step is the released 1.24 step: three tables and four triggers");

    adi::test::TempDirectory temp("migrate", "fades");
    const auto file = buildSongAt23(temp.path(), "before-fades.adi");
    std::set<Object> before;
    std::string clipsBefore;
    {
        SQLite::Database old(media::pathUtf8(file), SQLite::OPEN_READONLY);
        before = objectsOf(old);
        clipsBefore = clipRows(old);
        check(old.execAndGet("PRAGMA user_version").getInt() == 1023 && !old.tableExists("clip_volume_envelopes") &&
                  !old.tableExists("clip_fade_shapes") && !old.tableExists("auto_fade_settings"),
              "the fixture is a real 1.23 file without a fade table");
    }
    StoreError error{};
    auto project = Store::open(file, error);
    check(project && error == StoreError::Ok, "the 1.23 song opens for writing");
    if (!project) return;
    auto& db = project->db();
    const auto backup = project->upgradeBackupPath();
    check(project->upgradedFromMinor() == 23 && !backup.empty() && fs::is_regular_file(backup) &&
              userVersion(backup) == 1023,
          "the upgrade is reported and the copy made before it is still a 1.23 file" + refusalOf(project));
    if (!backup.empty() && fs::is_regular_file(backup)) {
        SQLite::Database original(media::pathUtf8(backup), SQLite::OPEN_READONLY);
        check(clipRows(original) == clipsBefore && !original.tableExists("clip_volume_envelopes") &&
                  original.execAndGet("PRAGMA quick_check").getString() == "ok",
              "the copy holds the song as it was, without the fade tables");
    }
    const auto after = objectsOf(db);
    check(std::includes(after.begin(), after.end(), before.begin(), before.end()),
          "the fade step rewrites no existing definition");
    check(db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "both version fields advance");
    check(clipRows(db) == clipsBefore &&
              db.execAndGet("SELECT count(*) FROM audio_clips").getInt() == 2 &&
              db.execAndGet("SELECT hex(data) FROM extensions WHERE ns='example.addon'").getString() == "0102" &&
              db.execAndGet("SELECT name FROM project").getString() == "Song before the fades",
          "every clip, its fade lengths and gain, and a foreign extension row are kept");
    check(db.execAndGet("SELECT count(*) FROM clip_volume_envelopes").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM clip_fade_shapes").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM auto_fade_settings").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential' "
                            "AND ns NOT IN ('org.adidaw.clip-warp','org.adidaw.track-routing')").getInt() == 0,
          "the upgrade authors no curve, shape, Auto Fades row or fade marker");
    check(project->essentialExtensionProblem().empty(),
          "the upgraded song has nothing a reader must be warned of");

    db.exec("INSERT INTO clip_volume_envelopes VALUES(21,X'00');"
            "INSERT INTO clip_fade_shapes VALUES(21,NULL,X'00');");
    // The markers leave min_reader at 0: a reader that has the tables keeps editing the song,
    // and one without them still finds an essential marker it does not know.
    const auto markers = [&](const char* ns) {
        SQLite::Statement count(db, "SELECT count(*) FROM extensions WHERE criticality='essential' AND ns=? "
                                    "AND min_reader=0 AND scope_kind='project' AND scope_id IS NULL");
        count.bind(1, ns);
        return count.executeStep() ? count.getColumn(0).getInt() : -1;
    };
    check(markers("org.adidaw.clip-volume") == 1 && markers("org.adidaw.clip-fade-shapes") == 1 &&
              db.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential' "
                            "AND ns NOT IN ('org.adidaw.clip-warp','org.adidaw.track-routing')").getInt() == 2,
          "the first curve and the first shape each write a marker that names no minimum reader");
    check(onlyWarpMarker(project->essentialExtensionProblem(kFadeSchemaUserVersion - 1)) &&
              project->essentialExtensionProblem().empty(),
          "a 1.23 reader that has the tables finds no fade marker to refuse; this build reads them");
    db.exec("DELETE FROM clip_volume_envelopes");
    check(markers("org.adidaw.clip-volume") == 0 && markers("org.adidaw.clip-fade-shapes") == 1,
          "the volume marker leaves with the last curve; the shape marker stays");
    db.exec("DELETE FROM clip_fade_shapes");
    check(db.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential' "
                        "AND ns NOT IN ('org.adidaw.clip-warp','org.adidaw.track-routing')").getInt() == 0 &&
              onlyWarpMarker(project->essentialExtensionProblem(kFadeSchemaUserVersion - 1)),
          "with no curve and no shape no fade marker is left");

    db.exec("INSERT INTO extensions(ns,key,criticality) VALUES('org.adidaw.clip-fade-shapes','shapes','essential');"
            "DROP TABLE clip_fade_shapes");
    check(project->essentialExtensionProblem().find("org.adidaw.clip-fade-shapes/shapes") != std::string::npos,
          "a shape marker without its table remains unsupported");
    check(project->close(), "the upgraded song closes");
    project.reset();

    section("the second open upgrades nothing");
    const auto folder = temp.path() / "twice";
    fs::create_directories(folder);
    const auto again = buildSongAt23(folder, "twice.adi");
    {
        auto first = Store::open(again, error);
        check(first && first->upgradedFromMinor() == 23, "first open upgrades" + refusalOf(first));
    }
    auto second = Store::open(again, error);
    check(second && error == StoreError::Ok && !second->upgradedFromMinor().has_value() &&
              second->upgradeBackupPath().empty() && second->schemaMinor() == kSchemaMinor,
          "the next open finds a 1.24 file and makes no second copy");
    if (!second) return;
    int copies = 0;
    for (const auto& entry : fs::directory_iterator(folder))
        if (entry.is_regular_file() && entry.path().filename().string().rfind("Before upgrade from 1.23-", 0) == 0)
            ++copies;
    check(copies == 1, "exactly one copy was made before the format upgrade: " + std::to_string(copies));
}

void testFadeTablesInANewProject() {
    section("schema 1.24: a new project is created with the fade tables");
    adi::test::TempDirectory temp("migrate", "fades-new");
    StoreError error{};
    auto project = Store::createEmpty(temp.path() / "new.adi", error);
    check(project != nullptr, "create an empty project");
    if (!project) return;
    auto& db = project->db();
    check(db.tableExists("auto_fade_settings") && db.tableExists("clip_volume_envelopes") &&
              db.tableExists("clip_fade_shapes") &&
              db.execAndGet("SELECT count(*) FROM sqlite_master WHERE type='trigger' AND name IN "
                            "('clip_volume_mark_essential','clip_volume_unmark_essential',"
                            "'clip_fade_shapes_mark_essential','clip_fade_shapes_unmark_essential')").getInt() == 4,
          "a fresh project has all three tables and both pairs of marker triggers");
    check(db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() ==
                  std::to_string(kSchemaMinor),
          "and says it is the current schema");
}

void testUpgradeSafety() {
    section("upgrade safety: never execute sqlite_master SQL, and check essential extensions before upgrading");
    // 1. Direct minor-9 migration must not execute SQL stored in sqlite_master for project.
    {
        adi::test::TempDirectory temp("migrate", "no-master-sql");
        const auto p = buildOld(temp.path(), 8);
        SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
        db.exec("CREATE INDEX project_custom_idx ON project(author);"
                "CREATE TABLE marker_log(n INTEGER);"
                "CREATE TRIGGER project_custom_trig AFTER INSERT ON project BEGIN "
                "INSERT INTO marker_log VALUES(1); END;");
        std::string err;
        check(migrateToCurrent(db, 8, err), "direct minor-8 migration succeeds without executing master SQL");
        check(db.execAndGet("SELECT count(*) FROM sqlite_master WHERE name IN "
                            "('project_custom_idx','project_custom_trig')").getInt() == 0,
              "migration rebuilds project from ADI's own schema instead of re-executing sqlite_master SQL");
        check(db.execAndGet("SELECT count(*) FROM marker_log").getInt() == 0,
              "untrusted trigger on project never ran");
    }
    // 2. Older minor with an unknown essential extension must not be upgraded on open.
    {
        adi::test::TempDirectory temp("migrate", "ext-before-upgrade");
        const auto p = buildOld(temp.path(), 23);
        {
            SQLite::Database db(media::pathUtf8(p), SQLite::OPEN_READWRITE);
            db.exec("INSERT INTO extensions(ns,key,criticality,min_reader) "
                    "VALUES('example.addon','future','essential',1099)");
        }
        const auto before = readFile(p);
        StoreError error{};
        auto s = Store::open(p, error);
        check(s != nullptr && error == StoreError::Ok && s->readOnly() && !s->upgradedFromMinor() &&
                  s->lastError().find("example.addon/future") != std::string::npos,
              "older minor with unsupported essential extension opens read-only without upgrading");
        s.reset();
        check(userVersion(p) == 1023 && readFile(p) == before,
              "the older minor file is byte-identical on disk");
    }
}

// --- when the safety copy or the upgrade has no room ----------------------------------

/// How this thread's safety copies are published while it lives.
struct SafetyCopyVolume {
    explicit SafetyCopyVolume(const media::PublishHooks& hooks) { Store::setSafetyCopyVolumeForTest(hooks); }
    ~SafetyCopyVolume() { Store::setSafetyCopyVolumeForTest({}); }
    SafetyCopyVolume(const SafetyCopyVolume&) = delete;
    SafetyCopyVolume& operator=(const SafetyCopyVolume&) = delete;
};

std::error_code noExclusiveRename(const fs::path&, const fs::path&) {
    return std::make_error_code(std::errc::operation_not_supported);
}
const std::string kOccupant = "another program's file";
std::error_code occupyThenRefuse(const fs::path&, const fs::path& target) {
    std::ofstream(target, std::ios::binary) << kOccupant;
    return std::make_error_code(std::errc::operation_not_supported);
}
std::error_code cannotFlush(const fs::path&) { return std::make_error_code(std::errc::operation_not_supported); }
std::error_code flushFails(const fs::path&) { return std::make_error_code(std::errc::io_error); }
std::error_code quotaUsedUp(const fs::path&) {
#ifdef _WIN32
    return {1295, std::system_category()}; // ERROR_DISK_QUOTA_EXCEEDED
#else
    return {EDQUOT, std::generic_category()};
#endif
}

/// A full disk under one folder: SQLite may add no page to a file there.
struct FullDisk {
    std::string folder;
    bool roomForCopy = false; // only the upgrade itself runs out
};
FullDisk* activeFullDisk = nullptr;

int limitPages(sqlite3* db, char**, const sqlite3_api_routines*) {
    const auto* file = activeFullDisk ? sqlite3_db_filename(db, "main") : nullptr;
    if (!file) return SQLITE_OK;
    const std::string_view name(file);
    if (name.find(activeFullDisk->folder) == std::string_view::npos ||
        (activeFullDisk->roomForCopy && name.find(".adi-save-") != std::string_view::npos))
        return SQLITE_OK;
    return sqlite3_exec(db, "PRAGMA main.max_page_count=1", nullptr, nullptr, nullptr);
}

class ScopedFullDisk {
public:
    explicit ScopedFullDisk(FullDisk& disk) {
        if (sqlite3_auto_extension(extension()) != SQLITE_OK)
            throw std::runtime_error("could not install the full-disk test");
        activeFullDisk = &disk;
    }
    ~ScopedFullDisk() {
        sqlite3_cancel_auto_extension(extension());
        activeFullDisk = nullptr;
    }
    ScopedFullDisk(const ScopedFullDisk&) = delete;
    ScopedFullDisk& operator=(const ScopedFullDisk&) = delete;
private:
    using Extension = void (*)();
    static Extension extension() { return reinterpret_cast<Extension>(limitPages); }
};

std::vector<std::string> namesIn(const fs::path& folder) {
    std::vector<std::string> names;
    for (const auto& entry : fs::directory_iterator(folder))
        names.push_back(media::pathUtf8(entry.path().filename()));
    std::sort(names.begin(), names.end());
    return names;
}

/// The 1.24 song opens to look at, says what to do, is not touched, and Save
/// As to another folder makes an editable, upgraded song of it.
void checkOpensWithoutUpgrade(const fs::path& song, StoreError writerRefusal, const std::string& when,
                              bool noRoom = true) {
    const auto bytes = readFile(song);
    const auto names = namesIn(song.parent_path());
    adi::test::TempDirectory elsewhere("migrate", "another-disk");
    for (int attempt = 0; attempt < 3; ++attempt) {
        StoreError error{};
        const auto opened = Store::open(song, error);
        check(opened && error == StoreError::Ok && opened->readOnly(),
              when + ": the song opens read-only (" + toString(error) + ")");
        if (!opened) return;
        check(opened->schemaMinor() == 24 && !opened->upgradedFromMinor() && opened->upgradeBackupPath().empty(),
              when + ": it is not upgraded");
        check(opened->db().execAndGet("SELECT count(*) FROM clips").getInt() == 5 &&
                  opened->db().execAndGet("SELECT count(*) FROM scenes").getInt() == 0,
              when + ": its music is there, and the tables it lacks read as empty");
        check((opened->lastError().find("space") != std::string::npos) == noRoom &&
                  opened->lastError().find("pen it again") != std::string::npos &&
                  opened->lastError().find("Save As") != std::string::npos,
              when + ": the message names both ways out, and space only where the disk is full: " + opened->lastError());
        check(!opened->upgradeRefusalCause().empty(), when + ": the technical cause is kept for a log");
        check(!addRemark(*opened), when + ": an edit is refused");
        if (attempt == 0) {
            const auto saved = opened->saveAs(elsewhere.path() / "Saved.adi");
            check(saved.ok && !opened->readOnly() && opened->schemaMinor() == kSchemaMinor &&
                      opened->db().execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
                      opened->db().execAndGet("SELECT count(*) FROM clips").getInt() == 5,
                  when + ": Save As on another disk gives an editable song: " + saved.error);
            OpRequest rename;
            rename.opType = "project.setName";
            rename.payload = {{"name", "Kept by Save As"}};
            check(OpJournal(*opened).commit(rename).ok, when + ": the saved song takes an edit");
        }
    }
    check(namesIn(elsewhere.path()) == std::vector<std::string>{"Saved.adi"},
          when + ": Save As leaves one file, for the song it came from is untouched");
    StoreError writerError{};
    const auto writer = Store::openForHeadlessApply(song, writerError);
    check(!writer && writerError == writerRefusal, when + ": an exclusive writer is still refused");
    check(readFile(song) == bytes && namesIn(song.parent_path()) == names,
          when + ": repeated tries leave the song and its folder as they were");
}

void testSafetyCopyWithoutExclusiveRename() {
    section("a volume without exclusive rename still takes the safety copy");
    {
        adi::test::TempDirectory temp("migrate", "no-exclusive-rename");
        const auto song = buildSongAt24(temp.path(), "song.adi");
        media::PublishHooks hooks;
        hooks.rename = noExclusiveRename;
        const SafetyCopyVolume volume(hooks);
        StoreError error{};
        const auto opened = Store::open(song, error);
        check(opened && error == StoreError::Ok && !opened->readOnly() && opened->upgradedFromMinor() == 24,
              std::string("the song is upgraded for writing (") + toString(error) + ")" + refusalOf(opened));
        check(opened && fs::is_regular_file(opened->upgradeBackupPath()) &&
                  userVersion(opened->upgradeBackupPath()) == 1024,
              "the safety copy holds the original version");
    }
    adi::test::TempDirectory temp("migrate", "copy-name-taken");
    const auto song = buildSongAt24(temp.path(), "song.adi");
    const auto bytes = readFile(song);
    media::PublishHooks hooks;
    hooks.rename = occupyThenRefuse;
    const SafetyCopyVolume volume(hooks);
    StoreError error{};
    const auto opened = Store::open(song, error);
    check(opened && opened->readOnly() && readFile(song) == bytes, "a taken name stops the upgrade");
    int kept = 0;
    for (const auto& entry : fs::directory_iterator(temp.path()))
        if (entry.path().filename() != song.filename()) kept += readFile(entry.path()) == kOccupant ? 1 : 100;
    check(kept == 1, "the file that took the name is never overwritten");
}

/// A lease names a file by its inode number on POSIX, and ext4 gives a deleted file's number to the next new file
/// at once. The safety copy is such a new file: it must not meet the lease of a song that is gone.
void testDeletedSongsLease() {
    section("a lease still held on a deleted song does not stop another song's upgrade");
    adi::test::TempDirectory temp("migrate", "deleted-lease");
    const auto song = buildOld(temp.path(), 19);
    std::vector<fs::path> gone;
    std::vector<std::shared_ptr<media::ProjectFileLease>> leases;
    for (int i = 0; i < 16; ++i) {
        gone.push_back(temp.path() / ("gone-" + std::to_string(i)));
        std::ofstream(gone.back()) << "a song";
        std::error_code error;
        leases.push_back(media::ProjectFileLease::openShared(gone.back(), error));
        check(leases.back() != nullptr, "the song to delete takes its lease: " + error.message());
    }
#ifndef _WIN32 // there a leased file cannot be deleted
    for (const auto& path : gone) fs::remove(path);
#endif
    StoreError error{};
    const auto opened = Store::open(song, error);
    check(opened && error == StoreError::Ok && !opened->readOnly() && opened->upgradedFromMinor() == 19,
          std::string("the 1.19 song is upgraded for writing (") + toString(error) + ")" + refusalOf(opened));
}

void testSafetyCopyFlush() {
    section("a safety copy whose flush is not confirmed");
    for (const bool file : {false, true}) {
        const std::string what = file ? "a volume that cannot flush files" : "a volume that cannot flush folders";
        adi::test::TempDirectory temp("migrate", "cannot-flush");
        const auto song = buildSongAt24(temp.path(), "song.adi");
        media::PublishHooks hooks;
        (file ? hooks.syncFile : hooks.syncDirectory) = cannotFlush;
        const SafetyCopyVolume volume(hooks);
        StoreError error{};
        const auto opened = Store::open(song, error);
        check(opened && !opened->readOnly() && opened->upgradedFromMinor() == 24 &&
                  fs::is_regular_file(opened->upgradeBackupPath()),
              what + " keeps its safety copy and the song is upgraded (" + toString(error) + ")" + refusalOf(opened));
    }
    adi::test::TempDirectory temp("migrate", "flush-fails");
    const auto song = buildSongAt24(temp.path(), "song.adi");
    media::PublishHooks hooks;
    hooks.syncDirectory = flushFails;
    const SafetyCopyVolume volume(hooks);
    checkOpensWithoutUpgrade(song, StoreError::MigrationBackupFailed, "a failed flush", false);
    hooks.syncDirectory = quotaUsedUp;
    Store::setSafetyCopyVolumeForTest(hooks);
    checkOpensWithoutUpgrade(song, StoreError::MigrationBackupFailed, "a flush refused by a used-up quota");
    hooks = {};
    hooks.syncFile = quotaUsedUp;
    Store::setSafetyCopyVolumeForTest(hooks);
    checkOpensWithoutUpgrade(song, StoreError::MigrationBackupFailed, "a write refused by a used-up quota");
    hooks = {};
    hooks.rename = [](const fs::path&, const fs::path&) { return std::make_error_code(std::errc::permission_denied); };
    Store::setSafetyCopyVolumeForTest(hooks);
    checkOpensWithoutUpgrade(song, StoreError::MigrationBackupFailed, "a folder that refuses the copy's name", false);
}

void testReadOnlySaveAs() {
    adi::test::TempDirectory source("migrate", "protected-source"), dest("migrate", "saved");
    const auto file = buildSongAt24(source.path(), "Song.adi");
    const auto bytes = readFile(file);
    StoreError error{};
    auto song = Store::open(file, error, true);
    check(song && song->readOnly() && song->schemaMinor() == 24 && song->upgradeRefusal().empty(),
          "the older project opens read-only without attempting an upgrade");
    if (!song) return;
    media::PublishHooks hooks;
    hooks.syncDirectory = flushFails;
    const SafetyCopyVolume noExtraBackup(hooks);
    const auto saved = song->saveAs(dest.path() / "Saved.adi");
    check(saved.ok && !song->readOnly() && song->schemaMinor() == kSchemaMinor &&
              song->db().execAndGet("SELECT count(*) FROM clips").getInt() == 5 && addRemark(*song),
          "Save As directly upgrades an editable copy without a second safety copy: " + saved.error);
    song.reset();
    check(readFile(file) == bytes && namesIn(dest.path()) == std::vector<std::string>{"Saved.adi"},
          "the old project remains untouched and only the requested file is created");
}

void testUpgradeOnAFullDisk() {
    section("a full disk opens an older song read-only");
    for (const bool roomForCopy : {false, true}) {
        adi::test::TempDirectory temp("migrate", "full-disk");
        const auto song = buildSongAt24(temp.path(), "song.adi");
        FullDisk disk{media::pathUtf8(temp.path().filename()), roomForCopy};
        const ScopedFullDisk full(disk);
        checkOpensWithoutUpgrade(song, roomForCopy ? StoreError::MigrationFailed : StoreError::MigrationBackupFailed,
                                 roomForCopy ? "a disk with room for the copy alone" : "a full disk");
    }
}

void testSaveAsUpgradeActivatesSessionLaunch() {
    section("Save As upgrading a read-only 1.24 song activates Session launch without reopen");
    adi::test::TempDirectory temp("migrate", "saveas-session");
    adi::test::TempDirectory elsewhere("migrate", "saveas-session-dest");
    const auto song = temp.path() / "pre-session.adi";
    {
        SQLite::Database old(media::pathUtf8(song), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        old.exec("PRAGMA page_size = 4096");
        old.exec(readFile(fs::path(ADI_SCHEMA_HISTORY_DIR) / "schema-1.24.sql"));
        old.exec("INSERT INTO project(id,name) VALUES(1,'Pre-Session Save As');"
                 "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120.0);"
                 "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4);"
                 "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Keys',0),(9,'master','Main',1);"
                 "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(1,0,0),(9,0,0);"
                 "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(41,1,'midi','Loop',0,23063040);");
    }
    StoreError error{};
    std::unique_ptr<Store> opened;
    {
        FullDisk disk{media::pathUtf8(temp.path().filename()), false};
        const ScopedFullDisk full(disk);
        opened = Store::open(song, error);
    }
    check(opened && error == StoreError::Ok && opened->readOnly() && opened->schemaMinor() == 24 &&
              !opened->db().tableExists("clip_slots") && !opened->upgradeRefusal().empty(),
          "the 1.24 song opens read-only with TEMP clip_slots");
    if (!opened) return;
    engine::Session session;
    engine::SessionSpec spec;
    spec.maxFrames = 64;
    check(session.load(*opened, {}, spec) && session.launchIncarnation() == 0,
          "Session loads the read-only 1.24 song cleanly before Save As: " + session.error());
    const auto saved = opened->saveAs(elsewhere.path() / "Upgraded.adi");
    check(saved.ok && !opened->readOnly() && opened->schemaMinor() == kSchemaMinor &&
              opened->db().tableExists("clip_slots"),
          "Save As upgrades the copy to the current schema: " + saved.error);
    check(session.refresh(*opened), "Session refreshes onto the upgraded copy: " + session.error());
    check(OpJournal(*opened).commit(sessionOp("scene.create", {{"id", 10}, {"ord", 0}})).ok &&
              OpJournal(*opened).commit(sessionOp("session.setSlotClip", {{"track", 1}, {"scene", 10}, {"clip", 41}})).ok,
          "add a Session scene and assign MIDI clip 41 to slot (1,10) on the upgraded copy");
    check(session.refresh(*opened), "Session refreshes after adding Session rows: " + session.error());
    const auto stamp = session.launchIncarnation();
    check(stamp != 0, "Save As upgrade exposes a live Session launch incarnation without reopen");
    check(OpJournal(*opened).commit(sessionOp("session.launchScene", {{"scene", 10}, {"incarnation", stamp}})).ok,
          "commit an audited Session scene launch on the upgraded copy");
    session.transport().play();
    std::array<float, 64> left{}, right{};
    float* out[]{left.data(), right.data()};
    engine::AudioIo io{out, nullptr, 2, 0, 64, 0};
    session.process(io);
    std::array<engine::LaunchTrackStatus, 2> status{};
    engine::LaunchStatusHeader header{};
    check(session.readLaunchStatus(status, header) && header.trackCount == 1 &&
              status[0].track == 1 && status[0].clip == 41 && status[0].scene == 10,
          "audited Session launch actually starts clip 41 on the upgraded copy without reopen");
}

int runAll(int argc, char **argv) {
    test::Groups groups(argc, argv, g_checks);
    std::printf("adi_migrate_tests -- ADR-0144, SPEC 11\n\n");
    groups.run("versions", "testUpgradeEachMinor", testUpgradeEachMinor);
    groups.run("files", "testEmbeddedMediaSurvives", testEmbeddedMediaSurvives);
    groups.run("files", "testReadOnlyNeverWrites", testReadOnlyNeverWrites);
    groups.run("files", "testNewerMinorUntouched", testNewerMinorUntouched);
    groups.run("files", "testFailureLeavesTheOldFile", testFailureLeavesTheOldFile);
    groups.run("files", "testProjectDefaultMigration", testProjectDefaultMigration);
    groups.run("files", "testProjectMigrationRefusesDataLoss", testProjectMigrationRefusesDataLoss);
    groups.run("files", "testUpgradeCopiesCommittedWal", testUpgradeCopiesCommittedWal);
#ifndef _WIN32
    groups.run("files", "testUpgradeRefusesReplacedPath", testUpgradeRefusesReplacedPath);
    groups.run("files", "testUpgradeRequiresSafetyCopy", testUpgradeRequiresSafetyCopy);
#endif
    groups.run("files", "testOrder", testOrder);
    groups.run("files", "testEmptyMinors", testEmptyMinors);
    groups.run("session", "testSessionMigration", testSessionMigration);
    groups.run("session", "testNegativeTrackIdAfterSessionStep", testNegativeTrackIdAfterSessionStep);
    groups.run("session", "testSessionSongSavesAndReopens", testSessionSongSavesAndReopens);
    groups.run("session", "testOlderReaderRefusesSessionSong", testOlderReaderRefusesSessionSong);
    groups.run("session", "testSessionOwnership", testSessionOwnership);
    groups.run("session", "testMpeMigration", testMpeMigration);
    groups.run("session", "testMpeSongSavesAndReopens", testMpeSongSavesAndReopens);
    groups.run("session", "testOlderReaderKeepsMpe", testOlderReaderKeepsMpe);
    groups.run("warp", "testWarpMigration", testWarpMigration);
    groups.run("warp", "testWarpSongSavesAndReopens", testWarpSongSavesAndReopens);
    groups.run("warp", "testOlderReaderAndWarpSong", testOlderReaderAndWarpSong);
    groups.run("warp", "testWarpMarkerKeepsOlderUndo", testWarpMarkerKeepsOlderUndo);
    groups.run("warp", "testWarpMarkerKeepsOlderRedo", testWarpMarkerKeepsOlderRedo);
    groups.run("warp", "testWarpMarkerBesideRowAtZero", testWarpMarkerBesideRowAtZero);
    groups.run("routing", "testRoutingMigration", testRoutingMigration);
    groups.run("routing", "testRoutingSongSavesAndReopens", testRoutingSongSavesAndReopens);
    groups.run("routing", "testOlderReaderAndRoutingSong", testOlderReaderAndRoutingSong);
    groups.run("routing", "testRoutingMarkerKeepsOlderUndo", testRoutingMarkerKeepsOlderUndo);
    groups.run("routing", "testRoutingMarkerKeepsOlderRedo", testRoutingMarkerKeepsOlderRedo);
    groups.run("routing", "testRoutingMarkerBesideForeignRows", testRoutingMarkerBesideForeignRows);
    groups.run("program", "testProgramMigration", testProgramMigration);
    groups.run("program", "testProgramSongSavesAndReopens", testProgramSongSavesAndReopens);
    groups.run("program", "testOlderReaderAndProgramSong", testOlderReaderAndProgramSong);
    groups.run("ram", "testRamMigration", testRamMigration);
    groups.run("ram", "testRamSongSavesAndReopens", testRamSongSavesAndReopens);
    groups.run("ram", "testOlderReaderAndRamSong", testOlderReaderAndRamSong);
    groups.run("warp", "testFadeMigration", testFadeMigration);
    groups.run("warp", "testFadeTablesInANewProject", testFadeTablesInANewProject);
    groups.run("warp", "testUpgradeSafety", testUpgradeSafety);
    groups.run("warp", "testSafetyCopyWithoutExclusiveRename", testSafetyCopyWithoutExclusiveRename);
    groups.run("warp", "testDeletedSongsLease", testDeletedSongsLease);
    groups.run("warp", "testSafetyCopyFlush", testSafetyCopyFlush);
    groups.run("warp", "testUpgradeOnAFullDisk", testUpgradeOnAFullDisk);
    groups.run("files", "testReadOnlySaveAs", testReadOnlySaveAs);
    groups.run("session", "testSaveAsUpgradeActivatesSessionLaunch", testSaveAsUpgradeActivatesSessionLaunch);
    if (!groups.complete()) return 2;
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}

}  // namespace

int main(int argc, char **argv) {
    // Unbuffered, so the last line before a crash survives (see test_history).
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        return runAll(argc, argv);
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
