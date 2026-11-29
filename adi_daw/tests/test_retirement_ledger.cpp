// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/retirement_ledger.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace {
using namespace adi::media;
namespace fs = std::filesystem;
using adi::test::TempDirectory;

int failures = 0;
int checks = 0;
void check(bool pass, const char* what) {
    ++checks;
    if (!pass) { ++failures; std::printf("FAIL: %s\n", what); }
}

void write(const fs::path& path, const char* content) {
    std::ofstream output(path, std::ios::binary);
    output << content;
    output.close();
    if (!output) throw std::runtime_error("failed to write fixture");
}

OwnedMediaRevision capture(const fs::path& root, const fs::path& relative) {
    const auto digest = blake3FileWithRevision(root / relative, {});
    if (!digest.hash || !digest.revision) throw std::runtime_error("fixture cannot identify source");
    return {{relative, digest.hash.hex}, *digest.revision};
}

const int openWritable = SQLite::OPEN_READWRITE;
const MediaRetirementLedger ledger{"test.fixture.retirement"};
const fs::path vault = "caller-selected-vault";

void lifecycle() {
    TempDirectory temp{"media_retirement", "ledger"};
    const auto root = fs::canonical(temp.path());
    const auto databasePath = (root / "test.sqlite").u8string();
    const std::string project(reinterpret_cast<const char*>(databasePath.data()), databasePath.size());

    write(root / "producer.part", "managed bytes");
    const auto delivered = publishFile(root / "producer.part", root / "owned.wav", {}, PublishPolicy::AtomicOnly);
    const auto owned = capture(root, "owned.wav");
    check(delivered.status == PublishStatus::published && delivered.identity == owned.revision.identity,
          "fixture creates an exclusive managed publication");
    write(root / "existing.wav", "an independently managed local file");
    write(root / "collided.part", "attempted publication");
    const auto collision = publishFile(root / "collided.part", root / "existing.wav", {}, PublishPolicy::AtomicOnly);
    const auto foreign = capture(root, "existing.wav");
    check(collision.status == PublishStatus::exists, "fixture reproduces a song-local use-in-place collision");

    {
        SQLite::Database db(project, openWritable | SQLite::OPEN_CREATE);
        db.exec("PRAGMA journal_mode=WAL; CREATE TABLE adi_meta(key TEXT PRIMARY KEY,value TEXT); "
                "CREATE TABLE fixture_live(path TEXT PRIMARY KEY);");
        bool mustJoinTransaction = false;
        try { (void)ledger.recordPublication(db, owned, delivered); }
        catch (const std::exception&) { mustJoinTransaction = true; }
        check(mustJoinTransaction, "provenance cannot be recorded outside the owning transaction");
        {
            SQLite::Transaction txn(db);
            db.exec("INSERT INTO fixture_live VALUES('owned.wav')");
            check(ledger.recordPublication(db, owned, delivered), "publisher provenance is visible to its transaction");
        }
        check(ledger.load(db).owned.empty() && fs::exists(root / "owned.wav"),
              "a veto rolls back provenance and leaves the actual publication recoverable");
        {
            SQLite::Transaction txn(db);
            db.exec("INSERT INTO fixture_live VALUES('owned.wav'),('existing.wav')");
            check(ledger.recordPublication(db, owned, delivered), "the real publisher can commit provenance");
            check(!ledger.recordPublication(db, foreign, collision), "an Exists receipt cannot claim used-in-place audio");
            txn.commit();
        }
    }
    {
        SQLite::Database db(project, openWritable);
        const auto live = ledger.load(db);
        check(live.owned.size() == 1 && live.owned.front().source.relativePath == owned.source.relativePath,
              "the durable publisher proof is exact after reopen");
        {
            SQLite::Transaction txn(db);
            bool refused = false;
            try { ledger.stage(db, {{foreign}, {}}); }
            catch (const std::exception&) { refused = true; }
            check(refused && ledger.load(db).pending.empty(),
                  "the retirement planner cannot queue a song-local use-in-place file");
        }
        {
            SQLite::Transaction txn(db);
            db.exec("DELETE FROM fixture_live");
            ledger.stage(db, {{owned}, {}});
            check(ledger.load(db).pending.size() == 1, "the pending intent joins the history mutation");
        }
    }
    {
        SQLite::Database db(project, openWritable);
        check(ledger.load(db).pending.empty() && db.execAndGet("SELECT count(*) FROM fixture_live").getInt() == 2,
              "a veto after staging cannot publish a retirement intent");
        {
            SQLite::Transaction txn(db);
            db.exec("DELETE FROM fixture_live");
            ledger.stage(db, {{owned}, {}});
            ledger.stage(db, {{owned}, {}});
            txn.commit();
        }
    }
    {
        SQLite::Database db(project, openWritable);
        const auto pending = ledger.load(db);
        check(pending.pending.size() == 1 && pending.pending.front().revision == owned.revision,
              "committed intent is durable and duplicate staging is idempotent");
        if (pending.pending.empty()) return;
        const auto hold = [](const auto&, const auto&) { return MediaProtection::held; };
        const auto now = std::chrono::sys_seconds{};
        check(moveToSongTrash(root, vault, owned.source, owned.revision, hold, now).status == TrashMoveStatus::retained &&
                  ledger.load(db).pending.size() == 1 && fs::exists(root / "owned.wav"),
              "a fresh reference or job hold preserves both audio bytes and the pending retry");
        const auto clear = [](const auto&, const auto&) { return MediaProtection::clear; };
        check(moveToSongTrash(root, vault, owned.source, owned.revision, clear, now).status == TrashMoveStatus::moved,
              "the outstanding move can run once the hold ends");
    }
    const auto trash = detail::listSongTrashForRecovery(root, vault);
    check(trash.entries.size() == 1 && !fs::exists(root / "owned.wav") && fs::exists(root / "existing.wav"),
          "only the known publisher's bytes moved");
    if (trash.entries.empty()) return;
    const auto stored = blake3FileWithRevision(trash.entries.front().storedPath, {});
    if (!stored.hash || !stored.revision) throw std::runtime_error("fixture trash receipt unavailable");
    write(root / "later.part", "a later committed delivery at the old path");
    const auto later = publishFile(root / "later.part", root / "owned.wav", {}, PublishPolicy::AtomicOnly);
    const auto laterClaim = capture(root, "owned.wav");
    {
        SQLite::Database db(project, openWritable);
        check(ledger.load(db).pending.size() == 1, "a stop after rename and before acknowledgement keeps the intent");
        {
            SQLite::Transaction txn(db);
            db.exec("INSERT INTO fixture_live VALUES('owned.wav')");
            check(ledger.recordPublication(db, laterClaim, later) && ledger.load(db).pending.size() == 1,
                  "a new delivery at the same path leaves the previous inode's receipt outstanding");
            txn.commit();
        }
        SQLite::Transaction txn(db);
        const auto locator = trash.entries.front().storedPath.lexically_relative(root);
        const MediaRetirementMoveReceipt receipt{trash.entries.front().source, locator, *stored.revision};
        check(!ledger.acknowledgeMove(db, owned, {foreign.source, locator, *stored.revision}) &&
                  !ledger.acknowledgeMove(db, owned, {owned.source, locator, foreign.revision}),
              "a foreign receipt or different inode cannot consume the pending work");
        check(stored.hash.hex == owned.source.blake3 &&
                  ledger.acknowledgeMove(db, owned, receipt),
              "the exact receipt reconciles the already completed move");
        check(!ledger.acknowledgeMove(db, owned, receipt),
              "a subsequent receipt replay is a no-op");
        txn.commit();
    }
    SQLite::Database db(project, openWritable);
    const auto after = ledger.load(db);
    check(after.pending.empty() && after.acknowledged.size() == 1 &&
              after.acknowledged.front().storedRevision == *stored.revision &&
              after.owned.size() == 1 && after.owned.front().revision == laterClaim.revision &&
              fs::exists(trash.entries.front().storedPath) && fs::exists(root / "existing.wav") &&
              blake3File(root / "owned.wav").hex == laterClaim.source.blake3,
          "acknowledgement preserves the newer publication and the trashed and foreign bytes");
}

} // namespace
int main() {
    try { lifecycle(); }
    catch (const std::exception& error) { check(false, error.what()); }
    std::printf("retirement ledger: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
