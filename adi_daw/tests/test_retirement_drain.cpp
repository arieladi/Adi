// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/retirement_drain.hpp"
#include "adi/media/media_ops.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace {
using namespace adi::media;
using std::chrono::seconds;
using std::chrono::sys_seconds;
namespace fs = std::filesystem;
constexpr auto vault = "TestVault";
constexpr auto key = "tests.song-retirement-drain";
constexpr auto relative = "audio/source.wav";
constexpr std::string_view original = "sample bytes";
constexpr std::string_view impostor = "bogus sample";
constexpr sys_seconds testTime{seconds{12345678}};
const MediaProtectionCheck clear = [](const auto&, const auto&) { return MediaProtection::clear; };
const ReferencedFilesResult current;
int checks = 0;
int failures = 0;

void check(bool value, const char* label) {
    ++checks;
    if (value) return;
    ++failures;
    std::printf("FAIL: %s\n", label);
}

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Fixture {
    adi::test::TempDirectory directory{"retirement_drain", "song"};
    fs::path root = fs::canonical(directory.path());
    SQLite::Database db{pathUtf8(root / "Song.adi"), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE};
    MediaRetirementLedger ledger{key};
    OwnedMediaRevision owned;

    Fixture() {
        db.exec("CREATE TABLE adi_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL) STRICT");
        fs::create_directory(root / "audio");
        std::ofstream(root / "stage", std::ios::binary) << original;
        const auto receipt = publishFile(root / "stage", path());
        require(receipt.status == PublishStatus::published && receipt.durabilityConfirmed, "publish owned fixture");
        const auto digest = blake3FileWithRevision(path(), {});
        require(digest.hash && digest.revision.has_value(), "verify owned fixture");
        owned = {{relative, digest.hash.hex}, *digest.revision};
        SQLite::Transaction publish(db);
        require(ledger.recordPublication(db, owned, receipt), "record publisher proof");
        publish.commit();
    }

    fs::path path() const { return root / relative; }

    void stage() {
        const ReferencedFilesResult before{{{relative, {}, "source.wav", owned.source.blake3}}, {}};
        const auto state = ledger.load(db);
        ledger.stage(db, planMediaRetirement(before, current, state.owned));
    }

    void commitStage() {
        SQLite::Transaction transaction(db);
        stage();
        transaction.commit();
    }

    MediaRetirementDrainResult drain(const MediaProtectionCheck& protection = clear,
                                     const ReferencedFilesResult& references = current) {
        return drainWith([&](SQLite::Database&, std::stop_token) { return references; }, protection);
    }

    MediaRetirementDrainResult drainWith(const MediaRetirementInventory& read, const MediaProtectionCheck& protection) {
        return drainMediaRetirement(db, ledger, root, vault, read, {}, protection, testTime);
    }
};

void holdAndRetry() {
    Fixture f;
    f.commitStage();
    const auto held = f.drain([](const auto&, const auto&) { return MediaProtection::held; });
    check(held.pending == 1 && held.moved == 0 && held.errors.empty() && !fs::exists(f.root / vault),
          "a running-job hold leaves a committed candidate pending before creating a vault entry");
    const auto noProtection = f.drain({});
    check(noProtection.pending == 1 && !noProtection.errors.empty() && fs::exists(f.path()),
          "an omitted protection check cannot authorize a move");
    const ReferencedFilesResult fallback{{{{}, {}, "source.wav", {}}}, {}};
    const auto referenced = f.drain(clear, fallback);
    check(referenced.pending == 1 && referenced.moved == 0 && fs::exists(f.path()),
          "a fresh fallback reference overrides a clear job gate");
    const auto retried = f.drain();
    check(retried.moved == 1 && retried.reconciled == 0 && retried.pending == 0 && retried.errors.empty() && !fs::exists(f.path()),
          "the same intent moves and is acknowledged after the job releases it");
    const auto complete = f.ledger.load(f.db);
    check(complete.pending.empty() && complete.owned.empty(), "successful acknowledgement retires exactly the original ownership claim");
    const auto listing = detail::listSongTrashForRecovery(f.root, vault);
    check(listing.error.empty() && listing.entries.size() == 1, "a successful drain creates one readable vault entry");
}

void noPreCommitMove() {
    Fixture f;
    {
        SQLite::Transaction staged(f.db);
        f.stage();
        require(f.ledger.load(f.db).pending.size() == 1, "tentative intent is visible in the owner transaction");
        int protections = 0;
        const auto refused = f.drain([&](const auto&, const auto&) {
            ++protections;
            return MediaProtection::clear;
        });
        check(refused.moved == 0 && !refused.errors.empty() && protections == 0 && fs::exists(f.path()) && !fs::exists(f.root / vault),
              "drain refuses an active SQL transaction before any file mutation or protection callback");
    }
    check(f.ledger.load(f.db).pending.empty() && fs::exists(f.path()), "rollback preserves source and discards tentative retirement");
    f.commitStage();
    SQLite::Statement activeRead(f.db, "SELECT value FROM adi_meta");
    require(activeRead.executeStep(), "hold an implicit read transaction on the same SQLite connection");
    const auto refused = f.drain();
    check(refused.moved == 0 && !refused.errors.empty() && fs::exists(f.path()) && !fs::exists(f.root / vault),
          "an unfinished read cursor cannot be upgraded into retirement and acknowledgement");
}

void fenceSecondWriter() {
    Fixture f;
    f.db.exec("PRAGMA journal_mode=WAL");
    f.db.exec("CREATE TABLE live_media_ref(path TEXT PRIMARY KEY) STRICT");
    f.commitStage();
    SQLite::Database writer(pathUtf8(f.root / "Song.adi"), SQLite::OPEN_READWRITE);
    writer.setBusyTimeout(0);

    bool inventoriedUnderWriteLock = false;
    const auto read = [&](SQLite::Database& connection, std::stop_token) {
        inventoriedUnderWriteLock = &connection == &f.db &&
            sqlite3_txn_state(connection.getHandle(), "main") == SQLITE_TXN_WRITE;
        ReferencedFilesResult refs;
        SQLite::Statement live(connection, "SELECT path FROM live_media_ref");
        while (live.executeStep())
            refs.references.push_back({pathFromUtf8(live.getColumn(0).getString()), {}, {}, {}});
        return refs;
    };
    const auto attemptReference = [&] {
        return sqlite3_exec(writer.getHandle(), "INSERT OR IGNORE INTO live_media_ref(path) "
                            "VALUES('audio/source.wav')", nullptr, nullptr, nullptr);
    };
    std::optional<int> duringFinalProtection, afterMove;
    const MediaProtectionCheck protect = [&](const auto&, const fs::path& path) {
        if (fs::exists(f.root / vault)) {
            if (fs::exists(path) && !duringFinalProtection)
                duringFinalProtection = attemptReference();
            else if (!fs::exists(path) && !afterMove)
                afterMove = attemptReference();
        }
        return MediaProtection::clear;
    };
    const auto result = f.drainWith(read, protect);
    check(inventoriedUnderWriteLock, "the live reference inventory samples the candidate's writer transaction");
    check(duringFinalProtection == SQLITE_BUSY,
          "a second SQLite writer cannot attach the source during the mover's final protection check");
    check(afterMove == SQLITE_BUSY,
          "the second writer remains blocked after rename and before acknowledgement");
    check(result.moved == 1 && result.pending == 0 && result.errors.empty() && !fs::exists(f.path()),
          "the guarded move and its acknowledgement both succeed");
    check(f.db.execAndGet("SELECT count(*) FROM live_media_ref").getInt() == 0,
          "no new reference entered SQLite during the retirement window");
    writer.exec("BEGIN IMMEDIATE");
    writer.exec("ROLLBACK");
    check(sqlite3_txn_state(f.db.getHandle(), "main") == SQLITE_TXN_NONE,
          "another writer can acquire the lock after the candidate finishes");
}

void interruptAfterRename() {
    Fixture f;
    f.commitStage();
    f.db.exec("CREATE TEMP TRIGGER fail_ack BEFORE UPDATE OF value ON adi_meta "
              "BEGIN SELECT RAISE(ABORT, 'interrupt before durable acknowledgement'); END");
    const auto failed = f.drain();
    check(failed.moved == 1 && failed.pending == 1 && !failed.errors.empty() && !fs::exists(f.path()),
          "a failed acknowledgement leaves the verified move in the vault and intent durable");
    {
        SQLite::Database reopened(pathUtf8(f.root / "Song.adi"), SQLite::OPEN_READONLY);
        const auto state = f.ledger.load(reopened);
        check(state.pending.size() == 1 && state.owned.size() == 1, "interrupted intent is persisted for the next dispatcher");
    }
    f.db.exec("DROP TRIGGER fail_ack");
#if defined(_WIN32)
    constexpr auto restoredPath = "AuDio/./SOURCE.wav";
#else
    constexpr auto restoredPath = "audio/./source.wav";
#endif
    const ReferencedFilesResult restored{{{restoredPath, {}, {}, f.owned.source.blake3}}, {}};
    const auto held = f.drain(clear, restored);
    if (held.pending != 1 || held.reconciled != 0 || !held.errors.empty()) {
        std::printf("restored path drain pending %zu, reconciled %zu\n", held.pending, held.reconciled);
        for (const auto& message : held.errors) std::printf("restored path drain error: %s\n", message.c_str());
    }
    check(held.pending == 1 && held.reconciled == 0 && held.errors.empty(),
          "an original path still reachable in a restored state defers even absent-source reconciliation");
    const auto recovered = f.drain();
    if (recovered.pending != 0 || recovered.reconciled != 1 || !recovered.errors.empty())
        for (const auto& message : recovered.errors) std::printf("retry drain error: %s\n", message.c_str());
    check(recovered.moved == 0 && recovered.reconciled == 1 && recovered.pending == 0 && recovered.errors.empty(),
          "a retry verifies the vault receipt and acknowledges the previously completed rename");
    const auto idempotent = f.drain();
    check(idempotent.moved == 0 && idempotent.reconciled == 0 && idempotent.pending == 0,
          "the acknowledged move is not retried");
}

void unprovedAbsence() {
    {
        Fixture f;
        f.commitStage();
        fs::rename(f.path(), f.root / "removed.wav");
        const auto missing = f.drain();
        check(missing.moved == 0 && missing.reconciled == 0 && missing.pending == 1 && !missing.errors.empty(),
              "an absent source without a receipt never acknowledges");
    }
    {
        Fixture f;
        f.commitStage();
        fs::rename(f.path(), f.root / "removed.wav");
        std::ofstream(f.path(), std::ios::binary) << original;
        const auto foreign = blake3FileWithRevision(f.path(), {});
        require(foreign.hash && foreign.revision && foreign.hash.hex == f.owned.source.blake3 &&
                foreign.revision->identity != f.owned.revision.identity, "create same bytes with a different identity");
        require(moveToSongTrash(f.root, vault, f.owned.source, *foreign.revision, clear, testTime).status == TrashMoveStatus::moved,
                "move the replacement, which has a different identity from the recorded intent");
        const auto mismatched = f.drain();
        check(mismatched.reconciled == 0 && mismatched.pending == 1 && !mismatched.errors.empty(),
              "matching vault path and digest cannot replace the original native identity");
    }
    {
        Fixture f;
        f.commitStage();
        const fs::path differentRelative = "audio/different.wav";
        const auto differentSource = f.root / differentRelative;
        fs::rename(f.path(), differentSource);
        const auto remapped = blake3FileWithRevision(differentSource, {});
        require(remapped.hash && remapped.revision && remapped.revision->identity == f.owned.revision.identity,
                "rename the same source inode to a different declared path");
        const OwnedMediaRetirement different{differentRelative, f.owned.source.blake3};
        require(moveToSongTrash(f.root, vault, different, *remapped.revision, clear, testTime).status == TrashMoveStatus::moved,
                "publish a receipt for the different original path");
        const auto mismatched = f.drain();
        check(mismatched.reconciled == 0 && mismatched.pending == 1 && !mismatched.errors.empty(),
              "matching vault identity and bytes cannot replace the original relative path");
    }
    {
        Fixture f;
        f.commitStage();
        require(moveToSongTrash(f.root, vault, f.owned.source, f.owned.revision, clear, testTime).status == TrashMoveStatus::moved,
                "move the original before the drain sees an acknowledgement");
        const auto listing = detail::listSongTrashForRecovery(f.root, vault);
        require(listing.entries.size() == 1 && impostor.size() == original.size(), "locate the receipt for a same-size mutation");
        std::ofstream(listing.entries.front().storedPath, std::ios::binary | std::ios::trunc) << impostor;
        const auto changed = f.drain();
        check(changed.reconciled == 0 && changed.pending == 1 && !changed.errors.empty(),
              "matching receipt metadata and inode cannot replace digest verification");
    }
}
void deletionRequiresAcknowledgedReceipt() {
    using std::chrono::days;
    {
        Fixture f;
        f.commitStage();
        require(f.drain().pending == 0, "acknowledge the authentic retirement before making a lookalike");
        const auto real = detail::listSongTrashForRecovery(f.root, vault);
        require(real.entries.size() == 1, "find the acknowledged vault entry");
        const auto directory = real.entries.front().storedPath.parent_path();
        auto name = directory.filename().string();
        name.replace(name.find_last_of('-') + 1, std::string::npos, "17");
        const auto lookalike = directory.parent_path() / name;
        fs::copy(directory, lookalike, fs::copy_options::recursive);
        require(detail::listSongTrashForRecovery(f.root, vault).entries.size() == 2, "manifest and copied bytes form an accepted lookalike");
        f.db.exec("CREATE TABLE fixture_live(path TEXT PRIMARY KEY) STRICT; "
                  "INSERT INTO fixture_live VALUES('audio/source.wav')");
        const auto freshReferences = [&](const auto& source, const auto& path) {
            require(fs::exists(path), "recheck live references while the canonical payload remains");
            SQLite::Statement found(f.db, "SELECT 1 FROM fixture_live WHERE path=?");
            found.bind(1, pathUtf8(source.relativePath));
            return found.executeStep() ? MediaProtection::held : MediaProtection::clear;
        };
        const auto blocked = emptySongTrash(f.db, f.ledger, f.root, vault, freshReferences);
        check(blocked.removedCount == 0 && fs::exists(real.entries.front().storedPath),
              "a newly reachable item survives Empty even after move acknowledgement");
        {
            SQLite::Transaction alreadyActive(f.db);
            const auto refused = emptySongTrash(f.db, f.ledger, f.root, vault, clear);
            check(refused.removedCount == 0 && !refused.errors.empty() && fs::exists(real.entries.front().storedPath),
                  "an uncommitted project transaction cannot authorize Empty");
        }
        f.db.exec("DELETE FROM fixture_live");
        const auto emptied = emptySongTrash(f.db, f.ledger, f.root, vault, freshReferences);
        check(emptied.removedCount == 1 && !fs::exists(real.entries.front().storedPath) &&
                  fs::exists(lookalike / real.entries.front().storedPath.filename()) &&
                  f.ledger.load(f.db).acknowledged.empty(),
              "Empty consumes only the acknowledged vault entry and retains a filesystem lookalike");
    }
    {
        Fixture f;
        f.commitStage();
        require(f.drain().pending == 0, "acknowledge the retirement before replacing its inode");
        const auto listing = detail::listSongTrashForRecovery(f.root, vault);
        require(listing.entries.size() == 1, "find the original vault payload for replacement");
        const auto target = listing.entries.front().storedPath;
        const auto parked = f.root / "acknowledged-but-moved.wav";
        fs::rename(target, parked);
        fs::copy_file(parked, target);
        const auto outsider = blake3FileWithRevision(target, {});
        require(outsider.hash && outsider.hash.hex == f.owned.source.blake3 && outsider.revision &&
                    outsider.revision->identity != f.owned.revision.identity,
                "replace with equal bytes at the same vault path but a different inode");
        const auto purged = purgeSongTrash(f.db, f.ledger, f.root, vault, clear, days{1}, testTime + days{30});
        check(purged.removedCount == 0 && fs::exists(target),
              "age purge leaves an exact-content replacement inode at the acknowledged vault location");
    }
    {
        Fixture f;
        f.commitStage();
        require(moveToSongTrash(f.root, vault, f.owned.source, f.owned.revision, clear, testTime).status ==
                    TrashMoveStatus::moved,
                "simulate interruption after a real rename but before acknowledgement");
        const auto listing = detail::listSongTrashForRecovery(f.root, vault);
        require(listing.entries.size() == 1, "find the unacknowledged payload");
        const auto target = listing.entries.front().storedPath;
        const auto interrupted = emptySongTrash(f.db, f.ledger, f.root, vault, clear);
        check(interrupted.removedCount == 0 && fs::exists(target),
              "Empty cannot remove even real retired bytes until the move ledger has acknowledged them");
        if (!fs::exists(target)) return;
        const auto recovered = f.drain();
        check(recovered.reconciled == 1 && recovered.pending == 0, "drain reconciles the interrupted move");
        check(purgeSongTrash(f.db, f.ledger, f.root, vault, clear, days{1}, testTime + days{30}).removedCount == 1 &&
                    !fs::exists(target),
              "a positive age can remove the same bytes after ledger acknowledgement");
    }
    {
        Fixture f;
        f.commitStage();
        require(f.drain().pending == 0, "acknowledge retirement before relocation");
        const auto receipt = f.ledger.load(f.db).acknowledged.front();
        const auto sourceDirectory = (f.root / receipt.storedRelativePath).parent_path();
        auto name = sourceDirectory.filename().string();
        name.replace(name.find_last_of('-') + 1, std::string::npos, "21");
        const auto relocated = sourceDirectory.parent_path() / name;
        fs::rename(sourceDirectory, relocated);
        const auto target = relocated / receipt.storedRelativePath.filename();
        std::error_code error;
        require(readFileRevision(target, error) == receipt.storedRevision,
                "relocating the containing directory kept the payload revision identical");
        check(listSongTrash(f.db, f.ledger, f.root, vault).entries.empty(),
              "display does not count the same inode at a different vault locator");
        check(emptySongTrash(f.db, f.ledger, f.root, vault, clear).removedCount == 0 && fs::exists(target),
              "the same acknowledged inode and bytes cannot be deleted from a different vault location");
    }
}
void displayRequiresExactAcknowledgement() {
    {
        Fixture f;
        f.commitStage();
        require(f.drain().pending == 0, "create an acknowledged display fixture");
        const auto physical = detail::listSongTrashForRecovery(f.root, vault);
        require(physical.entries.size() == 1, "locate the original vault entry");
        const auto directory = physical.entries.front().storedPath.parent_path();
        auto name = directory.filename().string();
        name.replace(name.find_last_of('-') + 1, std::string::npos, "19");
        fs::copy(directory, directory.parent_path() / name, fs::copy_options::recursive);
        require(detail::listSongTrashForRecovery(f.root, vault).entries.size() == 2, "recovery can see both physical records");

        SQLite::Database readOnly(pathUtf8(f.root / "Song.adi"), SQLite::OPEN_READONLY);
        const auto visible = listSongTrash(readOnly, f.ledger, f.root, vault);
        check(visible.error.empty() && visible.entries.size() == 1 && visible.totalBytes == original.size() &&
                  visible.entries.front().source == f.owned.source &&
                  visible.entries.front().storedPath == physical.entries.front().storedPath &&
                  visible.entries.front().sizeBytes == original.size(),
              "display counts only the acknowledged file and its exact bytes even with a forged record present");

        const auto record = directory / "record";
        auto manifest = [&] {
            std::ifstream input(record, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(input), {});
        }();
        const auto origin = manifest.rfind(relative);
        require(origin != std::string::npos, "find the acknowledged source locator in its record");
        manifest.replace(origin, std::char_traits<char>::length(relative), "audio/unrelated.wav");
        std::ofstream(record, std::ios::binary | std::ios::trunc) << manifest;
        require(detail::listSongTrashForRecovery(f.root, vault).entries.size() == 2,
                "the changed original locator is still a valid physical record");
        const auto changed = listSongTrash(readOnly, f.ledger, f.root, vault);
        check(changed.error.empty() && changed.entries.empty() && changed.totalBytes == 0,
              "display rejects a changed original path even when vault locator, digest and revision still match");
    }
    {
        Fixture f;
        f.commitStage();
        require(f.drain().pending == 0, "create an acknowledged file for the replacement fixture");
        const auto physical = detail::listSongTrashForRecovery(f.root, vault);
        require(physical.entries.size() == 1, "locate the file before replacing it");
        const auto target = physical.entries.front().storedPath;
        const auto parked = f.root / "original-vault-payload.wav";
        fs::rename(target, parked);
        fs::copy_file(parked, target);
        const auto replacement = blake3FileWithRevision(target, {});
        require(replacement.hash && replacement.hash.hex == f.owned.source.blake3 && replacement.revision &&
                    replacement.revision->identity != f.owned.revision.identity,
                "same bytes at the same locator now have a different native identity");
        const auto visible = listSongTrash(f.db, f.ledger, f.root, vault);
        check(visible.error.empty() && visible.entries.empty() && visible.totalBytes == 0 &&
                  detail::listSongTrashForRecovery(f.root, vault).entries.size() == 1,
              "display excludes an exact-content replacement that raw recovery still observes");
    }
    {
        Fixture f;
        f.commitStage();
        require(moveToSongTrash(f.root, vault, f.owned.source, f.owned.revision, clear, testTime).status ==
                    TrashMoveStatus::moved,
                "move the payload without acknowledging it yet");
        const auto physical = detail::listSongTrashForRecovery(f.root, vault);
        const auto provisional = listSongTrash(f.db, f.ledger, f.root, vault);
        check(provisional.error.empty() && provisional.entries.empty() && provisional.totalBytes == 0 &&
                  physical.entries.size() == 1,
              "an unacknowledged rename remains recoverable but contributes no display bytes");
        require(physical.entries.size() == 1, "inspect the pending fixture's exact vault locator");
        {
            SQLite::Transaction tentative(f.db);
            const auto target = physical.entries.front().storedPath;
            std::error_code error;
            const auto revision = readFileRevision(target, error);
            require(revision && f.ledger.acknowledgeMove(f.db, f.owned,
                        {f.owned.source, target.lexically_relative(f.root), *revision}),
                    "make a tentative, uncommitted acknowledgement");
            const auto inTransaction = listSongTrash(f.db, f.ledger, f.root, vault);
            check(!inTransaction.error.empty() && inTransaction.entries.empty() && inTransaction.totalBytes == 0,
                  "display refuses to count a tentative acknowledgement before commit");
        }
        const auto drained = f.drain();
        const auto visible = listSongTrash(f.db, f.ledger, f.root, vault);
        check(drained.reconciled == 1 && visible.error.empty() && visible.totalBytes == original.size() &&
                  visible.entries.size() == 1,
              "the same payload becomes visible after its pending move is acknowledged");
    }
}

void retirementDurabilityBoundaries() {
    using detail::TrashDirectoryPhase;
    const auto unsupported = std::make_error_code(std::errc::operation_not_supported);
    for (const auto& directory : {fs::path{"audio"}, fs::path{vault}}) {
        Fixture f;
        f.commitStage();
        int refusedSyncs = 0;
        const auto failBefore = [&](const fs::path& path, TrashDirectoryPhase phase) {
            if (phase != TrashDirectoryPhase::beforeMove || path != f.root / directory)
                return std::error_code{};
            ++refusedSyncs;
            return unsupported;
        };
        const auto result = detail::moveToSongTrashWithFault(
            f.root, vault, f.owned.source, f.owned.revision, clear, testTime, failBefore);
        check(refusedSyncs == 1 && result.status == TrashMoveStatus::failed && !result.error.empty() &&
                  fs::exists(f.path()) && f.ledger.load(f.db).pending.size() == 1 &&
                  detail::listSongTrashForRecovery(f.root, vault).entries.empty(),
              "a source or vault preflight sync fault leaves the payload and its pending intent before rename");
    }
    {
        Fixture f;
        f.commitStage();
        const auto failAfter = [&](const fs::path& path, TrashDirectoryPhase phase) {
            return phase == TrashDirectoryPhase::afterMove && path == f.path().parent_path()
                ? unsupported : std::error_code{};
        };
        const auto partial = detail::moveToSongTrashWithFault(
            f.root, vault, f.owned.source, f.owned.revision, clear, testTime, failAfter);
        const auto listing = detail::listSongTrashForRecovery(f.root, vault);
        require(listing.entries.size() == 1, "post-rename sync fault leaves a readable provisional entry");
        check(partial.status == TrashMoveStatus::moved && !partial.error.empty() &&
                  !fs::exists(f.path()) && f.ledger.load(f.db).pending.size() == 1 &&
                  f.ledger.load(f.db).acknowledged.empty() &&
                  emptySongTrash(f.db, f.ledger, f.root, vault, clear).removedCount == 0,
              "failed post-rename barrier leaves the committed intent and forbids deleting the moved bytes");
        const auto retry = f.drain();
        check(retry.reconciled == 1 && retry.pending == 0 && retry.errors.empty() &&
                  f.ledger.load(f.db).acknowledged.size() == 1,
              "verified retry synchronizes both directories and acknowledges the interrupted rename");
    }
    for (const bool atEntry : {false, true}) {
        Fixture f;
        f.commitStage();
        require(f.drain().pending == 0, "acknowledge the fixture before injecting a removal fault");
        const auto receipts = f.ledger.load(f.db).acknowledged;
        require(receipts.size() == 1, "read the exact payload authorized for removal");
        const auto stored = f.root / receipts.front().storedRelativePath;
        const auto directory = atEntry ? stored.parent_path() : stored.parent_path().parent_path();
        int refusedSyncs = 0;
        const auto failBefore = [&](const fs::path& path, TrashDirectoryPhase phase) {
            if (phase != TrashDirectoryPhase::beforeRemove || path != directory)
                return std::error_code{};
            ++refusedSyncs;
            return unsupported;
        };
        const auto result = detail::emptySongTrashWithFault(f.db, f.ledger, f.root, vault, clear, failBefore);
        check(refusedSyncs == 1 && result.removedCount == 0 && !result.errors.empty() &&
                  fs::exists(stored) && f.ledger.load(f.db).acknowledged == receipts,
              "an entry or vault preflight sync fault prevents unlink and preserves acknowledgment");
        check(emptySongTrash(f.db, f.ledger, f.root, vault, clear).removedCount == 1 && !fs::exists(stored),
              "an acknowledged removal can be retried after the native barrier succeeds");
    }
    {
        Fixture f;
        f.commitStage();
        require(f.drain().pending == 0, "acknowledge a payload before a post-unlink barrier fault");
        const auto prior = f.ledger.load(f.db).acknowledged;
        require(prior.size() == 1, "capture its last durable receipt");
        const auto failAfter = [&](const fs::path&, TrashDirectoryPhase phase) {
            return phase == TrashDirectoryPhase::afterRemove ? unsupported : std::error_code{};
        };
        const auto outcome = detail::emptySongTrashWithFault(f.db, f.ledger, f.root, vault, clear, failAfter);
        check(outcome.removedCount == 1 && !outcome.errors.empty() &&
                  !fs::exists(f.root / prior.front().storedRelativePath) &&
                  f.ledger.load(f.db).acknowledged == prior,
              "an already completed unlink reports the failed barrier and retains its durable receipt");
    }
}
} // namespace

int main() {
    try {
        holdAndRetry();
        noPreCommitMove();
        fenceSecondWriter();
        interruptAfterRename();
        unprovedAbsence();
        deletionRequiresAcknowledgedReceipt();
        displayRequiresExactAcknowledgement();
        retirementDurabilityBoundaries();
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("retirement drain: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
