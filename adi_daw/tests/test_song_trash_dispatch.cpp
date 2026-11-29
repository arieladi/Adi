// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/history.hpp"
#include "adi/media/job_media_lease.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace {
using namespace adi;
using namespace adi::media;
namespace fs = std::filesystem;
void require(bool passed, const std::string& message) {
    if (!passed) throw std::runtime_error(message);
}

constexpr auto authorityKey = "test.trash.authority";

MediaRetirementLedger authorityFor(const Store& song) {
    return MediaRetirementLedger::forStore(authorityKey, song);
}

std::string authorityImage(const Store& song) {
    SQLite::Statement row(song.db(), "SELECT value FROM adi_meta WHERE key=?");
    row.bind(1, authorityKey);
    require(row.executeStep(), "the retirement image exists");
    return row.getColumn(0).getString();
}

void admittedJobDefersRetirement() {
    test::TempDirectory temporary{"trash_dispatch", "project"};
    const auto root = fs::canonical(temporary.path());
    const auto project = root / "Song.adi";
    StoreError openError{};
    auto song = Store::create(project, openError);
    require(song != nullptr, toString(openError));
    const auto ledger = MediaRetirementLedger::forStore("test.retirement.dispatch", *song);
    constexpr auto domain = std::uint32_t{5};
    constexpr auto trash = "TestVault";
    const fs::path relative = "audio/example.bin";
    fs::create_directory(root / relative.parent_path());
    const auto source = root / relative;
    std::ofstream(root / "stage", std::ios::binary) << "protected media bytes";
    const auto publication = publishFile(root / "stage", source);
    require(publication.status == PublishStatus::published && publication.durabilityConfirmed, "publish a managed source");
    const auto digest = blake3FileWithRevision(source, {});
    require(digest.hash && digest.revision, "verify the source before the edit");
    const OwnedMediaRevision receipt{{relative, digest.hash.hex}, *digest.revision};
    {
        SQLite::Transaction writer(song->db());
        require(ledger.recordPublication(song->db(), receipt, publication), "enroll the owned source");
        writer.commit();
    }
    require(importMedia(*song, source, 1, 1).ok, "add the original reference");
    const auto* owner = song->boundFileLease();
    require(owner != nullptr, "read the open project's native lease binding");
    std::error_code lockError;
    auto entering = ProjectJobAdmission::acquire(owner->path(), owner->identity(), domain,
                                                 ProjectJobAdmissionMode::shared, lockError);
    require(entering != nullptr, "admit a job before it reads the database: " + lockError.message());

    History history(*song);
    require(history.undo().ok, "undo the media import");
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Another line"}};
    const auto fork = OpJournal(*song).commit(rename);
    require(fork.ok && fork.keptRedoBranch, "fork a line without the media");
    require(history.dropBranch(*fork.keptRedoBranch, ledger).ok, "drop the retained line and stage its media");
    require(ledger.load(song->db()).pending.size() == 1 && fs::exists(source), "history stages an intent before any move");
    const std::chrono::sys_seconds now{std::chrono::seconds{123456}};
    const auto deferred = retireUnreachableSongMedia(*song, ledger, trash, domain, {}, now);
    require(deferred.moved == 0 && fs::exists(source) && !fs::exists(root / trash),
            "an admitted job protects the source before it has read or opened it");
    require(ledger.load(song->db()).pending.size() == 1, "the refusal retains the durable intent");
    entering.reset();
    const auto retired = retireUnreachableSongMedia(*song, ledger, trash, domain, {}, now);
    const auto listing = listSongTrash(song->db(), ledger, root, trash);
    require(retired.errors.empty() && retired.moved == 1 && retired.pending == 0 && !fs::exists(source) &&
            listing.entries.size() == 1 && listing.error.empty() && listing.totalBytes == digest.revision->size,
            "the same intent moves once with its byte count after the job releases it");
    const auto stored = listing.entries.front().storedPath;
    const auto ageOff = purgeRetiredSongMedia(*song, ledger, trash, domain, {}, std::chrono::days::zero(),
                                              now + std::chrono::days(31));
    require(ageOff.removedCount == 0 && ageOff.errors.empty() && fs::is_regular_file(stored),
            "the zero default leaves the acknowledged audio untouched after a month");
    const auto protectedBackup = ReferencedFilesResult{{{relative, {}, "example.bin", receipt.source.blake3}}, {}};
    const MediaReferenceRoot backup{root, std::cref(protectedBackup)};
    const auto held = emptyRetiredSongMedia(*song, ledger, trash, domain, std::span(&backup, 1));
    require(held.removedCount == 0 && fs::is_regular_file(stored),
            "explicit Empty preserves a retired file that another included root now refers to");
    {
        // This job has no native domain admission and the relocated bytes
        // have no identity at its original path. It only holds that locator.
        JobMediaLease job;
        auto original = relative.parent_path() / ".." / relative.parent_path() / relative.filename();
#if defined(_WIN32)
        original.replace_filename("EXAMPLE.BIN");
#endif
        const std::array references{MediaFileReference{original, {}, {}, receipt.source.blake3}};
        job.publish(root, references);
        const auto heldEmpty = emptyRetiredSongMedia(*song, ledger, trash, domain, {});
        require(heldEmpty.errors.empty() && heldEmpty.removedCount == 0 && heldEmpty.retainedCount == 1 &&
                fs::is_regular_file(stored),
                "explicit Empty preserves a vault entry leased only by its missing original locator");
        const auto heldPurge = purgeRetiredSongMedia(*song, ledger, trash, domain, {}, std::chrono::days(1),
                                                    now + std::chrono::days(31));
        require(heldPurge.errors.empty() && heldPurge.removedCount == 0 && heldPurge.retainedCount == 1 &&
                fs::is_regular_file(stored),
                "aged purge preserves the same original-locator lease");
    }
    const auto empty = emptyRetiredSongMedia(*song, ledger, trash, domain, {});
    require(empty.errors.empty() && empty.removedCount == 1 && empty.removedBytes == digest.revision->size &&
            !fs::exists(stored), "explicit Empty removes exactly the acknowledged unreachable bytes");
}

void configuredHistoryDispatchesAfterCommit() {
    test::TempDirectory temporary{"trash_coordinator", "project"};
    const auto root = fs::canonical(temporary.path());
    StoreError openError{};
    auto song = Store::create(root / "Song.adi", openError);
    require(song != nullptr, toString(openError));
    const char* key = "test.retirement.coordinator";
    const auto ledger = MediaRetirementLedger::forStore(key, *song);
    const auto relative = fs::path("Managed.bin");
    const auto file = root / relative;
    const auto vault = fs::path("FixtureTrash");
    const std::uint32_t domain = 27;
    std::vector<SongTrashRetirementJob> queued;
    const auto enqueue = [&](SongTrashRetirementJob job) {
        StoreError observerError{};
        const auto observer = Store::open(song->path(), observerError, true);
        require(observer && ledger.forReopenedStore(*observer).load(observer->db()).pending.size() == 1,
                "dispatcher only sees a committed retirement intent");
        queued.push_back(std::move(job));
    };
    require(!song->configureSongTrash({vault, MediaRetirementLedger(key), domain, enqueue}),
            "configured retirement refuses a key without native song authority");
    require(!song->configureSongTrash({"../escape", ledger, domain, enqueue}), "reject an invalid configured trash folder");
    require(song->configureSongTrash({vault, ledger, domain, enqueue}) &&
                !song->configureSongTrash({"OtherVault", ledger, domain, enqueue}) &&
                song->songTrashLedger(),
            "capture one explicit configuration for this native song");
    require(song->listSongTrash().error.empty() && song->listSongTrash().entries.empty(),
            "configured listing starts with no acknowledged bytes");

    std::ofstream(root / "stage", std::ios::binary) << "managed fixture payload";
    const auto publication = publishFile(root / "stage", file);
    const auto digest = blake3FileWithRevision(file, {});
    require(digest.hash && digest.revision && publication.durabilityConfirmed, "verify the published fixture");
    {
        SQLite::Transaction writer(song->db());
        require(song->songTrashLedger()->recordPublication(song->db(), {{relative, digest.hash.hex}, *digest.revision},
                                                             publication),
                "publisher uses the same configured ledger as History");
        writer.commit();
    }
    require(importMedia(*song, file, 1, 1).ok, "import the managed file");
    History history(*song);
    require(history.undo().ok && queued.empty(), "Undo retains the redo reachability and never dispatches");
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Another line"}};
    const auto fork = OpJournal(*song).commit(rename);
    require(fork.ok && fork.keptRedoBranch && queued.empty(), "retain the old line until it is explicitly dropped");

    song->db().exec("CREATE TEMP TRIGGER refuse_retirement BEFORE UPDATE OF value ON adi_meta WHEN NEW.key='" +
                    std::string(key) + "' BEGIN SELECT RAISE(ABORT,'retirement commit refused'); END");
    require(!history.dropBranch(*fork.keptRedoBranch).ok && queued.empty() && fs::is_regular_file(file) &&
                ledger.load(song->db()).pending.empty(),
            "normal branch drop rolls back with its staging veto and never dispatches");
    song->db().exec("DROP TRIGGER refuse_retirement");
    require(history.dropBranch(*fork.keptRedoBranch).ok && queued.size() == 1 && fs::is_regular_file(file),
            "normal branch drop commits one intent and dispatches the original native song");
    require(song->listSongTrash().entries.empty(), "pending bytes are not counted before the queued move");
    const std::chrono::sys_seconds now{std::chrono::seconds{123456}};
    const auto* lease = song->boundFileLease();
    std::error_code lockError;
    auto admitted = ProjectJobAdmission::acquire(lease->path(), lease->identity(), domain,
                                                  ProjectJobAdmissionMode::shared, lockError);
    require(admitted && queued.front().run({}, now).moved == 0 && fs::is_regular_file(file),
            "a job admitted in the supplied native domain defers the configured worker");
    admitted.reset();
    require(queued.front().run({}, now).moved == 1 && !fs::exists(file),
            "the original queued intent moves once after the admitted job releases");
    const auto listing = song->listSongTrash();
    require(listing.error.empty() && listing.entries.size() == 1 && listing.totalBytes == digest.revision->size &&
                fs::is_regular_file(listing.entries.front().storedPath) && fs::is_directory(root / vault),
            "the configured vault shows acknowledged bytes and keeps the payload until Empty");
    const auto empty = song->emptySongTrash({});
    require(empty.errors.empty() && empty.removedCount == 1 && empty.removedBytes == digest.revision->size &&
                song->listSongTrash().entries.empty(),
            "explicit Empty uses the same configured identity, folder, ledger and admission domain");

    fs::create_directory(root / "Copy");
    require(song->saveAs(root / "Copy" / "Song.adi").ok && !song->songTrashLedger() &&
                !song->listSongTrash().error.empty() && !song->emptySongTrash({}).errors.empty(),
            "Save As does not activate this song's retirement capability on the adopted copy");
    require(queued.front().run({}, now).moved == 0, "previously queued work still targets the original song");
}

void removingTheLastArchivedSnapshotRetiresItsMedia() {
    test::TempDirectory temporary{"trash_snapshot", "song"};
    const auto root = fs::canonical(temporary.path());
    const auto project = root / "Song.adi";
    StoreError openError{};
    auto song = Store::create(project, openError);
    require(song != nullptr, toString(openError));
    auto& db = song->db();
    const char* key = "test.retirement.archived-snapshot";
    const auto ledger = MediaRetirementLedger::forStore(key, *song);
    const fs::path relative = "Snapshot source.bin";
    const auto file = root / relative;
    std::vector<SongTrashRetirementJob> queued;
    require(song->configureSongTrash({"FixtureVault", ledger, 37, [&](auto job) {
        StoreError observerError{};
        const auto reader = Store::open(project, observerError, true);
        require(reader && reader->db().execAndGet("SELECT COUNT(*) FROM history_snapshots").getInt() == 0 &&
                ledger.forReopenedStore(*reader).load(reader->db()).pending.size() == 1 && fs::is_regular_file(file),
                "post-commit dispatch sees the last name removed and one durable intent");
        queued.push_back(std::move(job));
    }}), "configure the archived snapshot fixture");

    std::ofstream(root / "stage", std::ios::binary) << "snapshot retains this wave";
    const auto publication = publishFile(root / "stage", file);
    const auto digest = blake3FileWithRevision(file, {});
    require(digest.hash && digest.revision && publication.durabilityConfirmed, "publish the owned snapshot source");
    {
        SQLite::Transaction writer(db);
        require(ledger.recordPublication(db, {{relative, digest.hash.hex}, *digest.revision}, publication),
                "enroll the verified snapshot source");
        writer.commit();
    }
    require(importMedia(*song, file, 1, 1).ok, "import the snapshot source");
    History history(*song);
    const auto one = history.takeSnapshot("One name", 1, 0);
    const auto last = history.takeSnapshot("Another name", 2, 0);
    require(one.ok && last.ok, "take two real snapshots at the same state");
    OpJournal journal(*song);
    const auto edit = [&](const char* type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return journal.commit(request);
    };
    require(edit("media.unlink", {{"id", 1}}).ok &&
            edit("project.setName", {{"name", "Second line"}}).ok &&
            edit("project.setName", {{"name", "Later line"}}).ok,
            "release live media and move the journal ahead of both snapshots");
    UndoRetentionPolicy policy;
    policy.maxTransactions = 1;
    const auto compacted = history.setUndoRetentionPolicy(policy);
    const auto timeline = history.readTimeline();
    require(compacted.ok && compacted.removedOps > 0 && timeline.snapshots.size() == 2 &&
            timeline.snapshots.front().opSeq && timeline.snapshots.front().storedStateHash &&
            timeline.snapshots.front().opSeq == timeline.snapshots.back().opSeq &&
            timeline.snapshots.front().storedStateHash == timeline.snapshots.back().storedStateHash,
            "native compaction archives two names onto one still-reachable structural row");
    const auto archivedSeq = *timeline.snapshots.front().opSeq;
    const auto archivedHash = [&] {
        SQLite::Statement find(db, "SELECT state_hash FROM history_roots WHERE seq=?");
        find.bind(1, archivedSeq);
        return find.executeStep() ? find.getColumn(0).getString() : std::string{};
    };
    const auto referencesSource = [&] {
        const auto inventory = referencedFiles(*song);
        require(bool(inventory), inventory.error);
        return std::ranges::any_of(inventory.references, [&](const auto& item) {
            return item.relativePath == relative && item.blake3 == digest.hash.hex;
        });
    };
    const auto fingerprint = archivedHash();
    require(!fingerprint.empty() && referencesSource() && queued.empty() && ledger.load(db).pending.empty(),
            "the named archive protects the file while its actual clip/media ops are gone");
    require(history.removeSnapshot(one.id).ok && referencesSource() && queued.empty() &&
            archivedHash() == fingerprint && ledger.load(db).pending.empty(),
            "removing one of two names leaves the managed file reachable");

    db.exec("CREATE TEMP TRIGGER veto_snapshot_retirement BEFORE UPDATE OF value ON adi_meta WHEN NEW.key='" +
            std::string(key) + "' BEGIN SELECT RAISE(ABORT,'refuse snapshot retirement'); END");
    const auto refused = history.removeSnapshot(last.id);
    require(!refused.ok && refused.error.find("refuse snapshot retirement") != std::string::npos &&
            history.readTimeline().snapshots.size() == 1 && referencesSource() && fs::is_regular_file(file) &&
            archivedHash() == fingerprint && ledger.load(db).pending.empty() && queued.empty(),
            "staging veto rolls back removal of the final name and emits no dispatch");
    db.exec("DROP TRIGGER veto_snapshot_retirement");

    require(history.removeSnapshot(last.id).ok && !referencesSource() && archivedHash() == fingerprint &&
            ledger.load(db).pending.size() == 1 && queued.size() == 1 && fs::is_regular_file(file),
            "last name removal commits one staged retirement while retaining the detached structural row");
    require(!history.removeSnapshot(last.id).ok && queued.size() == 1,
            "a repeated removal cannot dispatch the existing intent a second time");
    const std::chrono::sys_seconds now{std::chrono::seconds(123456)};
    require(queued.front().run({}, now).moved == 1 && !fs::exists(file) && song->listSongTrash().entries.size() == 1,
            "the queued job retires the unreferenced managed file after snapshot removal");
}

void queuedJobOwnsItsOriginalProject() {
    test::TempDirectory temporary{"trash_job", "project"};
    const auto root = fs::canonical(temporary.path());
    const auto project = root / "Song.adi";
    const auto replacement = root / "Replacement.adi";
    const auto original = root / "Original.adi";
    const auto mediaFile = root / "original.bin";
    StoreError openError{};
    auto song = Store::create(project, openError);
    require(song != nullptr, "create original project");
    const auto ledger = MediaRetirementLedger::forStore("test.trash.job-source", *song);
    std::ofstream(root / "private-stage", std::ios::binary) << "separate song media";
    const auto publication = publishFile(root / "private-stage", mediaFile);
    const auto hash = blake3FileWithRevision(mediaFile, {});
    require(hash.hash && hash.revision && publication.durabilityConfirmed, "publish owned file");
    const OwnedMediaRevision owned{{mediaFile.filename(), hash.hash.hex}, *hash.revision};
    {
        SQLite::Transaction writer(song->db());
        require(ledger.recordPublication(song->db(), owned, publication), "retain native publisher receipt");
        ledger.stage(song->db(), {{owned}, {}});
        writer.commit();
    }
    const auto job = captureSongTrashJobSource(*song);
    require(job.has_value(), "capture maintenance for original native file");
    require(song->saveCopy(replacement, StoreFileCollision::Fail, StoreCopyPolicy::preserve).ok,
            "make a different project image with the same pending intent");
    song.reset();
    fs::rename(project, original);
    fs::rename(replacement, project);
    const std::chrono::sys_seconds now{std::chrono::seconds(123456)};
    const auto stale = runSongTrashJob(*job, ledger, "TestVault", 5, {}, now);
    require(stale.moved == 0 && !stale.errors.empty() && fs::is_regular_file(mediaFile) &&
            !fs::exists(root / "TestVault"), "a different database at the saved pathname cannot run the queued job");
    fs::rename(project, replacement);
    fs::rename(original, project);
    const auto drained = runSongTrashJob(*job, ledger, "TestVault", 5, {}, now);
    require(drained.errors.empty() && drained.moved == 1 && !fs::exists(mediaFile),
            "the original native file can run the same pending receipt once");
}
OwnedMediaRevision enrollPending(Store& song, const MediaRetirementLedger& ledger,
    const fs::path& root, const fs::path& name) {
    const auto stage = root / "private-stage";
    const auto path = root / name;
    std::ofstream(stage, std::ios::binary) << "private receipt for " << pathUtf8(name);
    const auto receipt = publishFile(stage, path);
    const auto digest = blake3FileWithRevision(path, {});
    require(receipt.durabilityConfirmed && digest.hash && digest.revision, "create fresh caller-owned native bytes");
    const OwnedMediaRevision owned{{name, digest.hash.hex}, *digest.revision};
    SQLite::Transaction writer(song.db());
    require(ledger.recordPublication(song.db(), owned, receipt), "enroll the fresh receipt under this database");
    ledger.stage(song.db(), {{owned}, {}});
    writer.commit();
    return owned;
}

void reopeningResumesCommittedRetirement() {
    test::TempDirectory temporary{"trash_restart", "project"};
    const auto root = fs::canonical(temporary.path());
    const auto project = root / "Song.adi";
    const auto relative = fs::path("Retire after reopen.bin");
    constexpr auto key = "test.retirement.resume";
    StoreError openError{};
    {
        auto song = Store::create(project, openError);
        require(bool(song), toString(openError));
        const auto ledger = MediaRetirementLedger::forStore(key, *song);
        (void)enrollPending(*song, ledger, root, relative);
    }
    auto reopened = Store::open(project, openError);
    require(bool(reopened), toString(openError));
    const auto rebound = MediaRetirementLedger::forStore(key, *reopened);
    std::vector<SongTrashRetirementJob> queued;
    require(reopened->configureSongTrash({"FixtureVault", rebound, 39, [&](auto job) {
        queued.push_back(std::move(job));
    }}), "configure the same native song after reopen");
    require(queued.size() == 1 && fs::is_regular_file(root / relative),
            "configuring after reopen queues the committed pending intent before moving bytes");
    const std::chrono::sys_seconds now{std::chrono::seconds(123456)};
    require(queued.front().run({}, now).moved == 1 &&
                !fs::exists(root / relative) && reopened->listSongTrash().entries.size() == 1,
            "the resumed worker acknowledges the original publication once");
}

void preservedCopyCannotAcquireTheOriginalAuthority() {
    test::TempDirectory temporary{"trash_authority", "project"};
    const auto root = fs::canonical(temporary.path());
    const auto project = root / "Song.adi";
    const auto duplicate = root / "Copy.adi";
    constexpr auto trash = "TestVault";
    const std::chrono::sys_seconds now{std::chrono::seconds(123456)};
    StoreError openError{};
    auto song = Store::create(project, openError);
    require(song != nullptr, "create original project");
    const auto originalLedger = authorityFor(*song);
    const auto owned = enrollPending(*song, originalLedger, root, "original.bin");
    const auto sourcePath = root / owned.source.relativePath;
    const auto originalImage = authorityImage(*song);
    require(song->saveCopy(duplicate, StoreFileCollision::Fail, StoreCopyPolicy::preserve).ok,
            "make a preserved same-folder copy with the inherited pending receipt");
    auto copy = Store::open(duplicate, openError);
    require(copy != nullptr && copy->projectUuid() == song->projectUuid() &&
            copy->boundFileLease()->identity() != song->boundFileLease()->identity() &&
            authorityImage(*copy) == originalImage, "copy shares UUID and receipts, with a different database file");

    const auto copyLedger = authorityFor(*copy);
    bool wrongConnection = false;
    try {
        (void)originalLedger.load(copy->db());
    } catch (const std::runtime_error&) {
        wrongConnection = true;
    }
    require(wrongConnection, "an original ledger object cannot be used with a copy's SQLite connection");
    const auto refused = retireUnreachableSongMedia(*copy, copyLedger, trash, 5, {}, now);
    require(refused.moved == 0 && refused.reconciled == 0 && fs::is_regular_file(sourcePath) &&
            !fs::exists(root / trash) && authorityImage(*copy) == originalImage,
            "a freshly configured preserved copy must not retire the original's media");
    require(copyLedger.load(copy->db()).owned.empty() && copyLedger.load(copy->db()).pending.empty(),
            "the copied ledger exposes no original receipts as local authority");

    const auto copyOwned = enrollPending(*copy, copyLedger, root, "new-copy-media.bin");
    require(copyLedger.load(copy->db()).pending.size() == 1 &&
            copyLedger.load(copy->db()).pending.front().revision == copyOwned.revision &&
            authorityImage(*song) == originalImage, "copy has one new authority without altering the original ledger");
    const auto copyRetired = retireUnreachableSongMedia(*copy, copyLedger, trash, 5, {}, now);
    require(copyRetired.errors.empty() && copyRetired.moved == 1 && copyRetired.pending == 0 &&
            fs::is_regular_file(sourcePath) && !fs::exists(root / copyOwned.source.relativePath),
            "only the copy's new native publication can move");

    copy.reset();
    song.reset();
    song = Store::open(project, openError);
    require(song != nullptr, "reopen the unchanged physical project");
    const auto reopenedLedger = authorityFor(*song);
    const auto retired = retireUnreachableSongMedia(*song, reopenedLedger, trash, 5, {}, now);
    require(retired.errors.empty() && retired.moved == 1 && !fs::exists(sourcePath),
            "ordinary reopen retains the original database's retirement authority");
    const auto moved = listSongTrash(song->db(), reopenedLedger, root, trash);
    require(moved.entries.size() == 1 && moved.entries.front().source.relativePath == owned.source.relativePath,
            "each database can see only the move it authorized");
    const auto after = root / "AfterMove.adi";
    require(song->saveCopy(after, StoreFileCollision::Fail, StoreCopyPolicy::preserve).ok,
            "copy a database that already acknowledged a move");
    auto afterCopy = Store::open(after, openError);
    require(afterCopy != nullptr, "open the copy with an inherited trash receipt");
    const auto afterLedger = authorityFor(*afterCopy);
    const auto emptied = emptyRetiredSongMedia(*afterCopy, afterLedger, trash, 5, {});
    require(emptied.removedCount == 0 && fs::is_regular_file(moved.entries.front().storedPath),
            "an inherited acknowledged receipt cannot authorize deletion in a copy");
}

void unboundStoreMutationsAreRefused() {
    enum class Mutation { retire, queued, empty, purge };
    const std::array cases{
        std::pair{Mutation::retire, "direct retirement"},
        std::pair{Mutation::queued, "queued retirement"},
        std::pair{Mutation::empty, "Empty"},
        std::pair{Mutation::purge, "age purge"}
    };
    constexpr auto trash = "TestVault";
    constexpr std::uint32_t domain = 49;
    const std::chrono::sys_seconds now{std::chrono::seconds{123456}};
    std::string bypasses;
    for (const auto& [mutation, name] : cases) {
        test::TempDirectory temporary{"trash_unbound_mutation", "project"};
        const auto root = fs::canonical(temporary.path());
        StoreError openError{};
        const auto song = Store::create(root / "Song.adi", openError);
        require(song != nullptr, "create the song for an unbound ledger attempt");
        require(song->configureSongTrash({trash, authorityFor(*song), domain, [](SongTrashRetirementJob) {}}),
                "configure native authority using a distinct ledger");
        const MediaRetirementLedger unbound{"test.trash.unbound_mutation"};
        const auto owned = enrollPending(*song, unbound, root, "native.wav");
        const auto original = root / owned.source.relativePath;
        bool refused = false;
        if (mutation == Mutation::retire || mutation == Mutation::queued) {
            const auto job = captureSongTrashJobSource(*song);
            require(job.has_value(), "capture the real native job source");
            const auto result = mutation == Mutation::retire
                ? retireUnreachableSongMedia(*song, unbound, trash, domain, {}, now)
                : runSongTrashJob(*job, unbound, trash, domain, {}, now);
            refused = result.moved == 0 && result.reconciled == 0 && !result.errors.empty() &&
                      fs::is_regular_file(original) && !fs::exists(root / trash) &&
                      unbound.load(song->db()).pending.size() == 1u;
        } else {
            // Raw SQLite remains available for a lower-level fixture to model
            // an old vault with committed receipts but no native authority.
            const auto inventory = [&](SQLite::Database&, std::stop_token stop) {
                return referencedFiles(*song, stop);
            };
            const auto moved = drainMediaRetirement(song->db(), unbound, root, trash, inventory, {},
                [](const auto&, const auto&) { return MediaProtection::clear; }, now);
            const auto listed = listSongTrash(song->db(), unbound, root, trash);
            require(moved.errors.empty() && moved.moved == 1 && listed.error.empty() && listed.entries.size() == 1u,
                    "prepare one acknowledged legacy vault payload through the raw SQL seam");
            const auto result = mutation == Mutation::empty
                ? emptyRetiredSongMedia(*song, unbound, trash, domain, {})
                : purgeRetiredSongMedia(*song, unbound, trash, domain, {}, std::chrono::days(1),
                                        now + std::chrono::days(2));
            refused = result.removedCount == 0 && !result.errors.empty() &&
                      fs::is_regular_file(listed.entries.front().storedPath) &&
                      unbound.load(song->db()).acknowledged.size() == 1u;
        }
        if (!refused) {
            if (!bypasses.empty()) bypasses += ", ";
            bypasses += name;
        }
    }
    require(bypasses.empty(), "unbound Store mutation paths accepted legacy authority: " + bypasses);
}

void boundAuthorityNeverPromotesLegacyReceipts() {
    test::TempDirectory temporary{"trash_legacy_authority", "project"};
    const auto root = fs::canonical(temporary.path());
    StoreError openError{};
    const auto song = Store::create(root / "Song.adi", openError);
    require(song != nullptr, "create a native project with a pre-binding ledger");
    const MediaRetirementLedger unbound{authorityKey};
    const auto owned = enrollPending(*song, unbound, root, "legacy-media.bin");
    const auto image = authorityImage(*song);
    const auto authority = authorityFor(*song);
    const auto refused = retireUnreachableSongMedia(*song, authority, "TestVault", 5, {}, {});
    require(refused.moved == 0 && !refused.errors.empty() && fs::is_regular_file(root / owned.source.relativePath) &&
            authorityImage(*song) == image && unbound.load(song->db()).pending.size() == 1,
            "opting in leaves unbound legacy media and metadata intact without promoting ownership");
}
} // namespace

int main() {
    try {
        admittedJobDefersRetirement();
        queuedJobOwnsItsOriginalProject();
        configuredHistoryDispatchesAfterCommit();
        removingTheLastArchivedSnapshotRetiresItsMedia();
        reopeningResumesCommittedRetirement();
        preservedCopyCannotAcquireTheOriginalAuthority();
        boundAuthorityNeverPromotesLegacyReceipts();
        unboundStoreMutationsAreRefused();
        std::puts("PASS admitted job fences actual history retirement");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
