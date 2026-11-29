// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/history.hpp"
#include "adi/media/job_media_lease.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_ledger.hpp"
#include "adi/media/retirement_plan.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <system_error>

namespace {
using namespace adi;
using namespace adi::media;
namespace fs = std::filesystem;
constexpr auto relative = "audio/take.wav";
constexpr auto branchLedgerKey = "test.retirement.branch_drop";
constexpr auto compactionLedgerKey = "test.retirement.compaction";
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
    test::TempDirectory tmp{"retirement_plan", "project"};
    fs::path dir = tmp.path() / "song";
    std::unique_ptr<Store> store;

    Fixture() {
        fs::create_directories(dir / "audio");
        StoreError error{};
        store = Store::createEmpty(dir / "Song.adi", error);
        require(store != nullptr, "create project");
        store->db().exec("INSERT INTO project(id,name) VALUES(1,'Original')");
    }

    void write(const fs::path& path, float value = 0.25f) {
        audio::WavWriter writer(dir / path, 48000, 1, audio::WavFormat::Float32);
        std::array<float, 128> pcm{};
        pcm.fill(value);
        writer.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
    }

    OwnedMediaRevision ownership(const fs::path& path) {
        auto native = blake3FileWithRevision(dir / path, {});
        require(native.hash && native.revision.has_value(), "verify fixture ownership and revision");
        return {{path, native.hash.hex}, *native.revision};
    }

    OwnedMediaRevision import() {
        write(relative);
        const auto imported = importMedia(*store, dir / relative, 10, 0);
        require(imported.ok, "import take: " + imported.error);
        return ownership(relative);
    }

    OwnedMediaRevision publishAndImport(const fs::path& path, float value, std::int64_t id,
                                       const MediaRetirementLedger& ledger, bool keepReceipt = true) {
        const auto stage = path.filename();
        write(stage, value);
        PublishHooks hooks;
        // Keep the real atomic rename and native identity proof while making the
        // directory sync receipt independent of the fixture filesystem.
        hooks.syncDirectory = keepReceipt ? +[](const fs::path&) { return std::error_code{}; }
                                          : +[](const fs::path&) { return std::make_error_code(std::errc::io_error); };
        const auto receipt = publishFile(dir / stage, dir / path, hooks, PublishPolicy::AtomicOnly);
        require(receipt.status == PublishStatus::published && receipt.durabilityConfirmed == keepReceipt,
                "publish branch fixture media with the injected durability outcome");
        const auto claim = ownership(path);
        {
            SQLite::Transaction transaction(store->db());
            require(ledger.recordPublication(store->db(), claim, receipt) == keepReceipt,
                    "only a durable publication supplies ownership");
            transaction.commit();
        }
        const auto imported = importMedia(*store, dir / path, id, 0);
        require(imported.ok, "refer to published fixture media: " + imported.error);
        return claim;
    }

    CommitResult rename(const CommitOptions& options = {}) {
        OpRequest request;
        request.opType = "project.setName";
        request.payload = {{"name", "Renamed"}};
        return OpJournal(*store).commit({&request, 1}, options);
    }

    ReferencedFilesResult references() {
        auto result = referencedFiles(*store);
        require(static_cast<bool>(result), "read history inventory: " + result.error);
        return result;
    }
};

void branchWithRunningJob() {
    Fixture f;
    const auto ownership = f.import();
    f.write("audio/ordinary.wav", 0.1f);
    const auto unmanaged = f.ownership("audio/ordinary.wav");
    const std::array owned{ownership, unmanaged};
    History history(*f.store);
    const auto present = f.references();
    auto job = std::make_unique<JobMediaLease>();
    job->publish(media::projectFolder(*f.store), present.references);
    require(history.undo().ok, "undo the imported take");
    const auto undone = f.references();
    check(planMediaRetirement(present, undone, owned).candidates.empty(), "Undo alone keeps its live Redo source");
    const auto fork = f.rename();
    require(fork.ok && fork.keptRedoBranch, "fork with a retained Redo line");
    const auto beforeDrop = f.references();
    require(history.dropBranch(*fork.keptRedoBranch).ok, "drop its only saved branch");
    const auto afterDrop = f.references();
    const auto plan = planMediaRetirement(beforeDrop, afterDrop, owned);
    require(static_cast<bool>(plan), "plan branch-drop retirement");
    check(plan.candidates.size() == 1 && plan.candidates.front().source.relativePath == relative,
          "branch drop queues only explicitly owned audio that left the reachable graph");
    if (plan.candidates.size() != 1) return;
    const auto& candidate = plan.candidates.front();
    const auto source = fs::canonical(f.dir / relative);
    check(candidate.revision == ownership.revision && candidate.source.blake3 == ownership.source.blake3,
          "retirement retains the original identity, revision and content proof");
    {
        MediaRetirementGuard guard;
        check(guard.protection(source, candidate.revision.identity) == JobMediaProtection::held,
              "a live job defers execution without suppressing the candidate");
    }
    job.reset();
    {
        MediaRetirementGuard guard;
        check(guard.protection(source, candidate.revision.identity) == JobMediaProtection::clear,
              "a previously queued candidate can be retried after its last job ends");
    }
    check(verifyMediaRetirement(f.dir, candidate, afterDrop).proof == RetirementProof::verified,
          "retry revalidates the unchanged source before handoff to the mover");
    check(fs::is_regular_file(f.dir / relative) && fs::is_regular_file(f.dir / "audio/ordinary.wav"),
          "planning and verification keep all source paths in place");
}

void branchDropStagesDurableIntents() {
    Fixture f;
    const MediaRetirementLedger ledger{branchLedgerKey};
    History history(*f.store);
    const auto guarded = f.publishAndImport("audio/snapshot.wav", 0.2f, 20, ledger);
    const auto snapshot = history.takeSnapshot("Media protection", 1000, 0);
    require(snapshot.ok, "take a named snapshot of the protected media: " + snapshot.error);
    const auto owned = f.publishAndImport("audio/pruned-owned.wav", 0.3f, 21, ledger);
    const auto foreign = f.publishAndImport("audio/no-durable-receipt.wav", 0.4f, 22, ledger, false);
    require(history.undo().ok && history.undo().ok && history.undo().ok,
            "retreat before every media row while preserving the named snapshot");
    const auto fork = f.rename();
    require(fork.ok && fork.keptRedoBranch, "fork a line that owns none of the media");
    const auto branch = *fork.keptRedoBranch;
    const auto dropped = history.dropBranch(branch, ledger);
    require(dropped.ok, "drop the retained branch: " + dropped.error);
    const auto current = f.references();
    const auto stillReferenced = [&](const OwnedMediaRevision& claim) {
        return std::ranges::any_of(current.references, [&](const auto& reference) {
            return reference.relativePath == claim.source.relativePath;
        });
    };
    check(stillReferenced(guarded) && !stillReferenced(owned) && !stillReferenced(foreign) &&
          history.listSnapshots().size() == 1,
          "the real drop prunes the old line while the named snapshot retains its file");
    require(f.store->close(), "close the project after its branch drop");
    StoreError error{};
    auto reopened = Store::open(f.dir / "Song.adi", error);
    require(reopened != nullptr, "reopen the project after its branch drop");
    const auto saved = ledger.load(reopened->db());
    check(saved.pending.size() == 1 && saved.pending.front().source.relativePath == owned.source.relativePath &&
          saved.pending.front().source.blake3 == owned.source.blake3 && saved.pending.front().revision == owned.revision,
          "only the pruned, durably owned file has a persistent retirement intent");
    check(fs::is_regular_file(f.dir / guarded.source.relativePath) &&
          fs::is_regular_file(f.dir / owned.source.relativePath) &&
          fs::is_regular_file(f.dir / foreign.source.relativePath),
          "queuing a drop performs no physical media move");
}

void branchDropRollsBackOnLedgerFailure() {
    Fixture f;
    const MediaRetirementLedger ledger{branchLedgerKey};
    const auto owned = f.publishAndImport("audio/pruned-owned.wav", 0.3f, 21, ledger);
    History history(*f.store);
    require(history.undo().ok, "undo before branching");
    const auto fork = f.rename();
    require(fork.ok && fork.keptRedoBranch, "retain the old import line");
    auto& db = f.store->db();
    db.exec("CREATE TEMP TRIGGER veto_retirement BEFORE UPDATE ON adi_meta WHEN NEW.key='" +
            std::string(branchLedgerKey) + "' BEGIN SELECT RAISE(ABORT,'fixture rejected retirement'); END");
    const auto dropped = history.dropBranch(*fork.keptRedoBranch, ledger);
    const auto after = f.references();
    const bool stillReferenced = std::ranges::any_of(after.references, [&](const auto& reference) {
        return reference.relativePath == owned.source.relativePath;
    });
    check(!dropped.ok && dropped.error.find("fixture rejected retirement") != std::string::npos &&
          stillReferenced && history.branches().size() == 2 && ledger.load(db).pending.empty(),
          "the retirement write and branch drop roll back together");
    db.exec("DROP TRIGGER veto_retirement");
    if (dropped.ok) return;
    check(history.dropBranch(*fork.keptRedoBranch).ok && ledger.load(db).pending.empty() &&
          fs::is_regular_file(f.dir / owned.source.relativePath),
          "the original one-argument drop still works without a retirement ledger");
}

void compactionAndVeto() {
    Fixture f;
    History history(*f.store);
    UndoRetentionPolicy policy;
    policy.maxTransactions = 2;
    require(history.setUndoRetentionPolicy(policy).ok, "set a two-step cap");
    const std::array owned{f.import()};
    OpRequest unlink;
    unlink.opType = "media.unlink";
    unlink.payload = {{"id", 10}};
    require(OpJournal(*f.store).commit(unlink).ok, "unlink the old take");
    const auto before = f.references();
    bool sawTentativePlan = false;
    CommitOptions options;
    options.beforeCommit = [&](SQLite::Database&, std::int64_t, std::string& why) {
        const auto tentative = planMediaRetirement(before, f.references(), owned);
        sawTentativePlan = tentative && tentative.candidates.size() == 1;
        why = "test veto";
        return false;
    };
    const auto refused = f.rename(options);
    check(!refused.ok && refused.error == "test veto" && sawTentativePlan,
          "optional compaction can produce only a tentative candidate before a commit veto");
    check(planMediaRetirement(before, f.references(), owned).candidates.empty(),
          "rollback keeps the original retained audio reference");
    require(f.rename().ok, "retry and commit the compacting edit");
    const auto committed = planMediaRetirement(before, f.references(), owned);
    check(committed && committed.candidates.size() == 1 && fs::is_regular_file(f.dir / relative),
          "committed compaction exposes the candidate and leaves the source unchanged");
}

void compactingEditStagesDurableIntents() {
    Fixture f;
    const MediaRetirementLedger ledger{compactionLedgerKey};
    History history(*f.store);
    UndoRetentionPolicy policy;
    policy.maxTransactions = 2;
    require(history.setUndoRetentionPolicy(policy).ok, "set a cap that triggers real edit-time compaction");
    const auto owned = f.publishAndImport(relative, 0.3f, 10, ledger);
    OpJournal journal(*f.store);
    OpRequest unlink;
    unlink.opType = "media.unlink";
    unlink.payload = {{"id", 10}};
    require(journal.commit(unlink).ok, "remove the media from the present pool but keep Undo");
    const auto originalHead = history.head();
    const auto related = [&] {
        const auto inventory = f.references();
        return std::ranges::any_of(inventory.references, [&](const auto& reference) {
            return reference.relativePath == owned.source.relativePath;
        });
    };
    const auto exactIntent = [&](const MediaRetirementLedgerState& state) {
        return state.pending.size() == 1 && state.pending.front().source.relativePath == owned.source.relativePath &&
               state.pending.front().source.blake3 == owned.source.blake3 && state.pending.front().revision == owned.revision;
    };
    check(related() && ledger.load(f.store->db()).pending.empty(),
          "the original Undo reference still protects the owned take before compaction");

    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Compacting edit"}};
    bool sawTentativeIntent = false;
    CommitOptions veto;
    veto.beforeCommit = [&](SQLite::Database& db, std::int64_t, std::string& reason) {
        sawTentativeIntent = exactIntent(ledger.load(db)) && !related();
        reason = "fixture vetoed outer commit";
        return false;
    };
    const auto refused = journal.commit({&rename, 1}, veto, ledger);
    check(!refused.ok && refused.error == "fixture vetoed outer commit" && sawTentativeIntent,
          "the outer commit hook sees the tentative intent after successful optional compaction");
    auto& db = f.store->db();
    check(history.head() == originalHead && related() && ledger.load(db).pending.empty() &&
          db.execAndGet("SELECT name FROM project WHERE id=1").getString() == "Original",
          "an outer commit veto rolls back the edit, compaction and pending intent");

    db.exec("CREATE TEMP TRIGGER veto_compaction_intent BEFORE UPDATE ON adi_meta WHEN NEW.key='" +
            std::string(compactionLedgerKey) + "' BEGIN SELECT RAISE(ABORT,'fixture rejected optional intent'); END");
    const auto deferred = journal.commit({&rename, 1}, {}, ledger);
    check(deferred.ok && deferred.retentionWarning.find("fixture rejected optional intent") != std::string::npos &&
          related() && ledger.load(db).pending.empty() &&
          db.execAndGet("SELECT name FROM project WHERE id=1").getString() == "Compacting edit",
          "a ledger refusal rolls back only the optional compaction savepoint and the edit still commits");
    db.exec("DROP TRIGGER veto_compaction_intent");

    rename.payload = {{"name", "Compaction retried"}};
    const auto retry = journal.commit({&rename, 1}, {}, ledger);
    check(retry.ok && retry.retentionWarning.empty() && !related() && fs::is_regular_file(f.dir / relative),
          "a later edit can retry compaction while leaving the owned file in place");
    require(f.store->close(), "close the committed compaction fixture");
    StoreError openError{};
    const auto reopened = Store::open(f.dir / "Song.adi", openError);
    require(reopened != nullptr, "reopen the committed compaction fixture");
    check(exactIntent(ledger.load(reopened->db())),
          "a successful outer commit durably queues the pruned owned revision exactly once");
}

void collectAfterArchivedMediaRetirement() {
    Fixture f;
    const auto ledger = MediaRetirementLedger::forStore(compactionLedgerKey, *f.store);
    History history(*f.store);
    const auto retired = f.publishAndImport("audio/retired.wav", 0.2f, 20, ledger);
    const auto expired = history.takeSnapshot("Archived take", 10, 0);
    require(expired.ok, expired.error);
    const auto unlink = [&](std::int64_t id) {
        OpRequest request;
        request.opType = "media.unlink";
        request.payload = {{"id", id}};
        const auto result = OpJournal(*f.store).commit(request);
        require(result.ok, result.error);
    };
    unlink(20);

    const auto outside = f.tmp.path() / "outside.wav";
    f.write(outside, -0.25f);
    const auto imported = importMedia(*f.store, outside, 21, 0);
    require(imported.ok, imported.error);
    const auto kept = history.takeSnapshot("Kept outside take", 11, 0);
    require(kept.ok, kept.error);
    unlink(21);
    require(f.rename().ok && f.rename().ok, "create current work without either take");
    UndoRetentionPolicy policy;
    policy.maxTransactions = 1;
    const auto compacted = history.setUndoRetentionPolicy(policy);
    require(compacted.ok && compacted.removedOps > 0, "archive both named points: " + compacted.error);
    const auto timeline = history.readTimeline();
    const auto oldPoint = std::ranges::find_if(timeline.snapshots, [&](const auto& point) {
        return point.id == expired.id;
    });
    require(timeline.error.empty() && timeline.snapshots.size() == 2u &&
            std::ranges::all_of(timeline.snapshots, [](const auto& point) { return point.storedStateHash.has_value(); }) &&
            oldPoint != timeline.snapshots.end() && oldPoint->opSeq,
            "both audio files live in archived history states");

    const auto before = f.references();
    require(history.removeSnapshot(expired.id).ok, "remove only the old archived name");
    const auto plan = planMediaRetirement(before, f.references(), std::span(&retired, 1));
    require(plan && plan.candidates.size() == 1u, "the remaining structural root no longer protects the retired WAV");
    {
        SQLite::Transaction writer(f.store->db());
        ledger.stage(f.store->db(), plan);
        writer.commit();
    }
    const std::chrono::sys_seconds now{std::chrono::seconds{123456}};
    const auto moved = retireUnreachableSongMedia(*f.store, ledger, "TestVault", 5, {}, now);
    require(moved.errors.empty() && moved.moved == 1u && !fs::exists(f.dir / retired.source.relativePath),
            "the verified native vault move removes the old source path");
    const auto listing = listSongTrash(f.store->db(), ledger, f.dir, "TestVault");
    require(listing.entries.size() == 1u && listing.error.empty(), "keep the acknowledged retired WAV in the vault");
    const auto archivedRootExists = [&] {
        SQLite::Statement root(f.store->db(), "SELECT 1 FROM history_roots WHERE seq=?");
        root.bind(1, *oldPoint->opSeq);
        return root.executeStep();
    };
    require(archivedRootExists(), "the detached structural root is still physically present");

    const auto collected = f.store->collectAllAndSave();
    require(collected.ok, "collect ordinary reachable history after retirement: " + collected.error);
    check(archivedRootExists() && fs::is_regular_file(listing.entries.front().storedPath),
          "Collect leaves the detached structural root and its vault payload alone");
    fs::rename(outside, f.tmp.path() / "outside.offline");
    const auto restored = history.revertToSnapshot(kept.id, 12, History::StoredRestore::SessionReloadPrepared);
    require(restored.ok, restored.error);
    const auto row = mediaRow(f.store->db(), 21);
    check(row.at("rel_path") == "audio/outside.wav" && row.at("abs_path_hint").is_null() &&
          blake3File(f.dir / "audio" / "outside.wav").hex == row.at("hash_blake3").get<std::string>(),
          "Collect still copies and rewrites the reachable archived WAV");
}

void proofsAndAliases() {
    Fixture f;
    f.write(relative);
    const auto other = f.dir / "other.wav";
    std::error_code error;
    fs::create_hard_link(f.dir / relative, other, error);
    const bool hardLink = !error;
    const auto owned = f.ownership(relative);
    const std::array claims{owned};
    ReferencedFilesResult before{{{relative, {}, "take.wav", owned.source.blake3}}, {}};
    const ReferencedFilesResult empty;
    ReferencedFilesResult fallback{{{{}, {}, "take.wav", {}}}, {}};
    ReferencedFilesResult samePath{{{relative, {}, {}, std::string(64, 'a')}}, {}};
    const ReferencedFilesResult uncertain{{}, "unreadable project snapshot"};
    check(planMediaRetirement(before, samePath, claims).candidates.empty(),
          "a path still referenced with a different digest is protected");
    check(planMediaRetirement(before, empty, {}).candidates.empty(),
          "a relative media row gives no ownership proof by itself");
    check(!planMediaRetirement(before, uncertain, claims), "an incomplete after-state cannot plan retirement");
    check(verifyMediaRetirement(f.dir, owned, fallback).proof == RetirementProof::referenced,
          "an existing legacy basename fallback holds the file even while its hash is pending");
    const std::array roots{MediaReferenceRoot{fs::canonical(f.dir), uncertain}};
    check(verifyMediaRetirement(f.dir, owned, empty, roots).proof == RetirementProof::unproved,
          "an unreadable backup or sibling blocks verification");
    if (hardLink) {
        const ReferencedFilesResult alias{{{{}, other, {}, {}}}, {}};
        const std::array aliases{MediaReferenceRoot{fs::canonical(f.dir), alias}};
        check(verifyMediaRetirement(f.dir, owned, empty, aliases).proof == RetirementProof::referenced,
              "a sibling or backup can hold an aliased instance of the same file");
    }
    auto wrongDigest = owned;
    wrongDigest.source.blake3 = std::string(64, 'f');
    check(verifyMediaRetirement(f.dir, wrongDigest, empty).proof == RetirementProof::unproved,
          "verified native identity does not authorize mismatched bytes");
    std::stop_source cancelled;
    cancelled.request_stop();
    check(verifyMediaRetirement(f.dir, owned, empty, {}, cancelled.get_token()).proof == RetirementProof::unproved,
          "cancelled verification cannot authorize retirement");
    f.write("replacement.wav");
    const auto replacement = f.ownership("replacement.wav");
    require(replacement.source.blake3 == owned.source.blake3, "replacement has identical bytes");
    fs::rename(f.dir / relative, f.dir / "displaced.wav");
    fs::rename(f.dir / "replacement.wav", f.dir / relative);
    check(verifyMediaRetirement(f.dir, owned, empty).proof == RetirementProof::unproved,
          "identical replacement bytes do not inherit the publisher's native ownership proof");
}
} // namespace

int main() {
    try {
        branchWithRunningJob();
        branchDropStagesDurableIntents();
        branchDropRollsBackOnLedgerFailure();
        compactionAndVeto();
        compactingEditStagesDurableIntents();
        proofsAndAliases();
        collectAfterArchivedMediaRetirement();
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("retirement planner: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
