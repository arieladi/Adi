// SPDX-License-Identifier: GPL-3.0-or-later
//
// Upgrading an older 1.x file: ADR-0144, SPEC §11.
//
// The old files are built from the schema.sql each minor actually shipped,
// frozen under docs/format/history/, not by dropping objects from a fresh file:
// dropping would only prove the migration inverts itself. A frozen 1.0 carries
// everything 1.0 really had, comments in its DDL included, and the upgraded
// file must then match a fresh one object for object.

#include "adi/media/media_ops.hpp"
#include "temp_directory.hpp"
#include "session_schema_fixture.hpp"

#include "adi/check.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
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
    db.exec("PRAGMA page_size = 4096");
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
    for (int minor = 0; minor < kSchemaMinor; ++minor) {
        const std::string v = "1." + std::to_string(minor);
        std::printf("[a %s file opened for writing is upgraded to 1.%d]\n", v.c_str(),
                    kSchemaMinor);
        adi::test::TempDirectory temp("migrate", ("up" + std::to_string(minor)).c_str());
        const auto p = buildOld(temp.path(), minor);
        const auto fresh = freshObjects(temp.path());
        fs::path backupPath;
        check(userVersion(p) == 1000 + minor, v + ": the fixture really is " + v);

        StoreError e = StoreError::Ok;
        {
            auto s = Store::open(p, e);
            check(s != nullptr && e == StoreError::Ok, v + ": opens for writing");
            if (!s) continue;
            check(s->upgradedFromMinor() == minor, v + ": reports what it upgraded from");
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
          "the first writable open both upgrades and assigns the project's id");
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
          "writable open migrates after publishing the safety copy");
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
    section("one step per minor, in order, user_version last");
    const auto& steps = migrationSteps();
    bool contiguous = !steps.empty() && steps.back().toMinor == kSchemaMinor;
    for (std::size_t i = 0; i < steps.size(); ++i)
        contiguous = contiguous && steps[i].toMinor == static_cast<int>(i) + 1;
    check(contiguous, "the step table covers 1.1 to the current minor, once each");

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

void testReservedSessionSchema() {
    section("reserved Session 1.25 additive objects");
    adi::test::TempDirectory temp("migrate", "session");
    const auto file = temp.path() / "session.adi";
    StoreError error = StoreError::Ok;
    auto project = Store::createEmpty(file, error);
    check(project && error == StoreError::Ok, "base project created for pending Session migration");
    if (!project)
        return;
    auto& db = project->db();
    db.exec("INSERT INTO tracks(id,kind) VALUES(10,'midi'),(20,'audio');"
            "INSERT INTO lanes(id,track_id) VALUES(1,10);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) "
            "VALUES(1,10,'midi',0,500),(2,10,'midi',20,500),(3,10,'midi',0,500);"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(10,20,'audio',1,0,2000);");
    const auto before = objectsOf(db);
    adi::test::applySessionSchema(db, fs::path(ADI_SCHEMA_HISTORY_DIR).parent_path() /
                                       "schema-session-1.26.sql");
    const auto after = objectsOf(db);
    check(std::includes(after.begin(), after.end(), before.begin(), before.end()),
          "Session objects do not rewrite an existing SQLite definition");
    check(db.execAndGet("PRAGMA user_version").getInt() == kUserVersion &&
          db.execAndGet("SELECT count(*) FROM clips").getInt() == 4,
          "staged migration preserves version bookkeeping and old clips");
    check(db.execAndGet("SELECT count(*) FROM scenes").getInt() == 0 &&
          db.execAndGet("SELECT count(*) FROM clip_slots").getInt() == 0 &&
          db.execAndGet("SELECT count(*) FROM clip_launch").getInt() == 0,
          "old arrangement upgrades with an empty Session");

    db.exec("INSERT INTO scenes(id,ord,name,tempo_bpm,signature_numerator,signature_denominator) "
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
          "nonzero arrangement clip cannot appear in a slot");
    check(denied("INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(20,3,3)"),
          "slot rejects another track's clip");
    check(denied("UPDATE clips SET pos_ticks=1 WHERE id=1") &&
          denied("UPDATE clips SET track_id=20 WHERE id=1") &&
          denied("UPDATE clips SET lane_id=1 WHERE id=1") &&
          denied("UPDATE clips SET pos_ticks=1 WHERE id=10"),
          "owned clip cannot change its track, lane or zero origin");
    check(denied("INSERT INTO clip_launch(clip_id) VALUES(3)") &&
          denied("UPDATE clip_launch SET launch_quant=15 WHERE clip_id=1"),
          "launch row requires slot ownership and valid quantization");
    check(denied("DELETE FROM scenes WHERE id=3") &&
          denied("UPDATE scenes SET follow_a=9 WHERE id=2"),
          "a Jump keeps its stable target identity until explicitly changed");

    {
        SQLite::Transaction transaction(db);
        db.exec("INSERT INTO clip_launch(clip_id) VALUES(90);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(20,4,90);"
                "INSERT INTO clips(id,track_id,kind,pos_ticks) VALUES(90,20,'midi',0);"
                "INSERT INTO scenes(id,ord) VALUES(4,3);");
        transaction.commit();
    }
    check(db.execAndGet("SELECT count(*) FROM clip_launch WHERE clip_id=90").getInt() == 1,
          "alphabetical history ingest can restore settings before slots, clips and scenes");
    check(denied("INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(20,3,91);"
                 "INSERT INTO clips(id,track_id,kind,pos_ticks) VALUES(91,20,'midi',5);"),
          "reverse-order history ingest still validates a slotted clip's origin");
    check(SQLite::Statement(db, "PRAGMA foreign_key_check").executeStep() == false,
          "Session foreign keys are clean");

    adi::test::seedSessionMarker(db);
    const auto outdated = project->essentialExtensionProblem(1023);
    check(outdated.find("org.adidaw.session/clip_slots") != std::string::npos &&
          outdated.find("minimum reader 1.25") != std::string::npos,
          "protected reader names the Session marker and required minor");
    check(project->essentialExtensionProblem(kSessionSchemaUserVersion).empty(),
          "1.25 reader recognizes the Session marker");
    db.exec("INSERT INTO extensions(ns,key,criticality) VALUES('example.addon','metadata','advisory')");
    check(project->essentialExtensionProblem(kSessionSchemaUserVersion).empty(),
          "advisory rows do not block playback");
    db.exec("INSERT INTO extensions(ns,key,criticality,min_reader) "
            "VALUES('example.addon','performance','essential',1020)");
    check(project->essentialExtensionProblem(kSessionSchemaUserVersion).find("example.addon/performance") !=
              std::string::npos,
          "unknown essential data stays unknown even when its minimum version is older");
    check(project->close(), "Session fixture closes");
    project = Store::open(file, error, true);
    check(project && error == StoreError::Ok &&
          project->lastError().find("example.addon/performance") != std::string::npos,
          "open leaves the project readable and records the warning");
    if (!project)
        return;
    check(project->db().execAndGet("SELECT count(*) FROM extensions").getInt() == 3,
          "open preserves essential and advisory rows");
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
          "the upgrade is reported and the copy made before it is still a 1.23 file");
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
              db.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 0,
          "the upgrade authors no curve, shape, Auto Fades row or marker");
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
              db.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 2,
          "the first curve and the first shape each write a marker that names no minimum reader");
    check(project->essentialExtensionProblem(kFadeSchemaUserVersion - 1).empty() &&
              project->essentialExtensionProblem().empty(),
          "a 1.23 reader that has the tables finds nothing to refuse; this build reads them");
    db.exec("DELETE FROM clip_volume_envelopes");
    check(markers("org.adidaw.clip-volume") == 0 && markers("org.adidaw.clip-fade-shapes") == 1,
          "the volume marker leaves with the last curve; the shape marker stays");
    db.exec("DELETE FROM clip_fade_shapes");
    check(db.execAndGet("SELECT count(*) FROM extensions WHERE criticality='essential'").getInt() == 0 &&
              project->essentialExtensionProblem(kFadeSchemaUserVersion - 1).empty(),
          "with no curve and no shape no marker is left");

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
        check(first && first->upgradedFromMinor() == 23, "first open upgrades");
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
    check(db.execAndGet("PRAGMA user_version").getInt() == 1024 &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='schema_minor'").getString() == "24",
          "and says it is schema 1.24");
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

int runAll() {
    std::printf("adi_migrate_tests -- ADR-0144, SPEC 11\n\n");
    testUpgradeEachMinor();
    testEmbeddedMediaSurvives();
    testReadOnlyNeverWrites();
    testNewerMinorUntouched();
    testFailureLeavesTheOldFile();
    testProjectDefaultMigration();
    testProjectMigrationRefusesDataLoss();
    testUpgradeCopiesCommittedWal();
#ifndef _WIN32
    testUpgradeRefusesReplacedPath();
    testUpgradeRequiresSafetyCopy();
#endif
    testOrder();
    testReservedSessionSchema();
    testFadeMigration();
    testFadeTablesInANewProject();
    testUpgradeSafety();
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}

}  // namespace

int main() {
    // Unbuffered, so the last line before a crash survives (see test_history).
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        return runAll();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
