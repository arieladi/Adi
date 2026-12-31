// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/check.hpp"
#include "adi/applied_batches.hpp"
#include "adi/media/blake3.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <string_view>
#include <algorithm>
#include <cstdio>
#include <stdexcept>
namespace {
using namespace adi;
int checks = 0, failures = 0;
void check(bool value, const char *message) {
    ++checks;
    if (!value) {
        ++failures;
        std::printf("FAIL: %s\n", message);
    }
}
struct Project {
    test::TempDirectory folder{"history_compaction", "project"};
    std::unique_ptr<Store> store;
    Project() {
        StoreError error{};
        store = Store::create(folder.path() / "song.adi", error);
        if (!store)
            throw std::runtime_error(toString(error));
    }
    CommitResult edit(const std::string &name) {
        OpRequest request;
        request.opType = "project.setName";
        request.payload = {{"name", name}};
        return OpJournal(*store).commit(request);
    }
    void edits(int first, int last) {
        for (int i = first; i <= last; ++i) {
            const auto result = edit(std::to_string(i));
            if (!result.ok)
                throw std::runtime_error(result.error);
        }
    }
    std::string name() {
        return store->db().execAndGet("SELECT name FROM project WHERE id=1").getString();
    }
};
UndoRetentionPolicy budget(std::int64_t steps) {
    UndoRetentionPolicy p;
    p.maxTransactions = steps;
    return p;
}
bool manifestExists(Store &store, const std::string &hash) {
    SQLite::Statement manifest(store.db(), "SELECT 1 FROM history_state_manifests WHERE hash=?");
    manifest.bind(1, hash);
    return manifest.executeStep();
}
void underBudgetWork() {
    Project p;
    p.edits(1, 128);
    auto& db = p.store->db();
    auto policy = budget(128);
    std::int64_t scans = 0;
    sqlite3_trace_v2(db.getHandle(), SQLITE_TRACE_PROFILE, [](unsigned, void* out, void* raw, void*) {
        auto* stmt = static_cast<sqlite3_stmt*>(raw);
        *static_cast<std::int64_t*>(out) += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_FULLSCAN_STEP, 0);
        return 0;
    }, &scans);
    const bool within = history_detail::undoDefinitelyWithinBudget(db, policy);
    sqlite3_trace_v2(db.getHandle(), 0, nullptr, nullptr);
    std::printf("SC-1100: %lld scan steps for 128 edits\n", static_cast<long long>(scans));
    check(within && scans < 16, "SC-1100: enough space for the whole file avoids walking the Undo log");
    --policy.maxTransactions;
    check(!history_detail::undoDefinitelyWithinBudget(db, policy), "SC-1100: respect the step cap");
    policy.maxTransactions = 128;
    policy.maxBytes = 128 * 80;
    check(!history_detail::undoDefinitelyWithinBudget(db, policy), "SC-1100: count payloads at a tight byte cap");
    policy.maxBytes = 1000000000;
    db.exec("INSERT INTO ops(seq,txn_id,ts_utc,actor,op_type) VALUES(-1,129,0,'user','project.setName')");
    check(!history_detail::undoDefinitelyWithinBudget(db, policy), "SC-1100: count negative journal keys too");
}
void linear() {
    Project p;
    History h(*p.store);
    check(h.setUndoRetentionPolicy(budget(3)).ok, "owner can lower the project undo budget");
    p.edits(1, 7);
    auto retained = h.compactUndo();
    check(retained.ok && retained.baseSeq == 4 && retained.transactions == 3 &&
              OpJournal(*p.store).count() == 4,
          "commits compact to three complete transactions plus the checkpoint root");
    check(p.store->db().execAndGet("SELECT count(*) FROM history_checkpoint_content c JOIN history_state_manifests m ON m.hash=c.state_hash WHERE c.id=1").getInt64()==1,"automatic compaction attaches its root to a real content manifest");
    check(p.name() == "7" && checkProject(*p.store).clean(),
          "checkpoint capture restores the live state and keeps integrity");
    int undone = 0;
    while (h.canUndo()) {
        if (!h.undo().ok)
            throw std::runtime_error("undo failed");
        ++undone;
    }
    check(undone == 3 && p.name() == "4" && h.head() == std::optional<std::int64_t>(4),
          "undo stops at retained state rather than offering an inverse-less root");
    check(!h.undo().ok && h.redo().ok && h.redo().ok && h.redo().ok && p.name() == "7",
          "redo round trip remains valid after compaction");
    check(!OpJournal(*p.store).setHeadSeq(std::nullopt) && !OpJournal(*p.store).setHeadSeq(3),
          "journal refuses a direct head move below its checkpoint root");
    const auto path = p.store->path();
    p.store.reset();
    StoreError error{};
    p.store = Store::open(path, error);
    check(p.store && History(*p.store).compactUndo().baseSeq == 4 && History(*p.store).canUndo(),
          "checkpoint and policy survive reopen");
}
void transactionsAndReplay() {
    Project p;
    History h(*p.store);
    check(h.setUndoRetentionPolicy(budget(2)).ok, "batched fixture policy");
    for (int i = 1; i <= 5; ++i) {
        std::vector<OpRequest> batch;
        for (int k = 1; k <= 2; ++k) {
            OpRequest request;
            request.opType = "project.setName";
            request.payload = {{"name", std::to_string(2 * (i - 1) + k)}};
            batch.push_back(request);
        }
        const auto result = OpJournal(*p.store).commit(batch);
        if (!result.ok)
            throw std::runtime_error(result.error);
        if (i == 3)
            check(p.store->db().execAndGet("SELECT base_seq FROM history_checkpoint WHERE id=1").getInt64() ==
                          4 &&
                      OpJournal(*p.store).count() == 3,
                  "first batch compaction stops at the complete oldest transaction immediately");
    }
    check(h.compactUndo().baseSeq == 8 && OpJournal(*p.store).count() == 3,
          "multi-op transactions are never split by the retained boundary");
    check(h.undo().opsApplied == 2 && !h.canUndo() && p.name() == "8",
          "each retained batch remains one undo step");
    check(h.redo().ok && p.name() == "10", "batch redo returns to final state");
    Project target;
    target.store->db().exec("INSERT INTO session_state(key,value) VALUES('checkpoint-test','keep-ui')");
    const auto restored = History::restoreReplayBase(*p.store, *target.store);
    check(restored.ok && restored.baseSeq == 8 && target.name() == "8",
          "replay begins with checkpoint state, including edits no longer in ops");
    auto log = OpJournal(*p.store).recent(100);
    std::reverse(log.begin(), log.end());
    for (const auto &op : log)
        if (std::find(restored.retainedSeqs.begin(), restored.retainedSeqs.end(), op.seq) !=
            restored.retainedSeqs.end()) {
            OpRequest request;
            request.opType = op.opType;
            request.payload = op.payload;
            const auto result = OpJournal(*target.store).commit(request);
            if (!result.ok)
                throw std::runtime_error(result.error);
        }
    check(digestProject(*target.store).text == digestProject(*p.store).text,
          "checkpoint plus retained forward log reproduces the full project");
    check(target.store->db()
                  .execAndGet("SELECT value FROM session_state WHERE key='checkpoint-test'")
                  .getString() == "keep-ui",
          "replay base preserves target UI metadata");
    check(!History::restoreReplayBase(*p.store, *target.store).ok,
          "replay base refuses a nonempty target journal");
}
void richCheckpoint() {
    Project p;
    p.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(-20,'group','Parent'),(-10,'audio','Child')");
    p.store->db().exec("UPDATE tracks SET parent_id=-20,color=NULL WHERE id=-10");
    p.store->db().exec("INSERT INTO mixer_strip(track_id,pan,volume_db) VALUES(-10,0.123456789012345,-7.25)");
    p.store->db().exec("INSERT INTO state_blobs(hash_blake3,data,size_bytes) "
                       "VALUES('opaque',X'0001FF0002',5),('empty',X'',0)");
    History h(*p.store);
    check(h.setUndoRetentionPolicy(budget(2)).ok, "rich checkpoint fixture policy");
    p.edits(1, 4);
    Project target;
    const auto restored = History::restoreReplayBase(*p.store, *target.store);
    check(restored.ok && target.name() == "2", "rich checkpoint restores the actual retained state");
    check(target.store->db().execAndGet("SELECT parent_id FROM tracks WHERE id=-10").getInt64() == -20 &&
              target.store->db()
                      .execAndGet("SELECT COUNT(*) FROM tracks WHERE id=-10 AND color IS NULL")
                      .getInt() == 1,
          "negative IDs, hierarchy references and SQL NULL survive checkpoint round trip");
    check(target.store->db().execAndGet("SELECT pan FROM mixer_strip WHERE track_id=-10").getDouble() ==
              0.123456789012345,
          "floating-point state survives checkpoint without text conversion");
    check(target.store->db()
                      .execAndGet("SELECT hex(data) FROM state_blobs WHERE hash_blake3='opaque'")
                      .getString() == "0001FF0002" &&
              target.store->db()
                      .execAndGet("SELECT typeof(data) FROM state_blobs WHERE hash_blake3='empty'")
                      .getString() == "blob",
          "binary and zero-length BLOB remain BLOB rather than text or NULL");
    check(checkProject(*target.store).clean(), "restored rich checkpoint passes project integrity");
    p.store->db().exec("UPDATE history_checkpoint SET state=X'00'");
    check(!checkProject(*p.store).clean(), "integrity checking reports a corrupted checkpoint envelope");
}
void exactBytesAndLegacy() {
    Project p;
    History h(*p.store);
    p.edits(1, 3);
    const auto size = h.compactUndo().bytes;
    auto policy = budget(2000);
    policy.maxBytes = size;
    check(h.setUndoRetentionPolicy(policy).baseSeq == 0,
          "exact byte budget does not evict a transaction early");
    policy.maxBytes = size - 1;
    check(h.setUndoRetentionPolicy(policy).baseSeq == 1,
          "one byte above budget compacts the oldest whole transaction");
    const auto clipped = h.readTimeline();
    check(clipped.error.empty() && clipped.undoSteps == 2 && clipped.retention.byteBoundary &&
              !clipped.retention.stepBoundary && !clipped.retention.byteLimit(),
          "the byte cap that set the retained boundary remains visible below its threshold");
    policy.maxBytes = 1000000001;
    check(!h.setUndoRetentionPolicy(policy).ok, "byte budget cannot exceed 1000 decimal MB");
    Project legacy;
    History old(*legacy.store);
    legacy.store->db().exec("DROP TRIGGER media_never_embedded_insert");
    legacy.store->db().exec("INSERT INTO media_files(id,hash_blake3,embedded) VALUES(1,'legacy',1)");
    legacy.edits(1, 4);
    const auto result = old.setUndoRetentionPolicy(budget(2));
    check(result.ok && result.protectedHistory && result.baseSeq == 0 &&
              OpJournal(*legacy.store).count() == 4,
          "legacy embedded-media rows retain their replay log until extraction");
}
void anchors() {
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    Project p;
    History h(*p.store);
    p.edits(1, 2);
    const auto named = h.takeSnapshot("Pinned", 1, 0);
    p.edits(3, 7);
    const auto retained = h.setUndoRetentionPolicy(budget(2));
    check(named.ok && retained.ok && !retained.protectedHistory && retained.baseSeq == 6 &&
              retained.transactions == 1,
          "named snapshots become stored states without blocking the active undo cap");
    const auto before = digestProject(*p.store).text;
    const auto oldHead = h.head();
    const auto refused = h.revertToSnapshot(named.id, 2);
    check(!refused.ok && refused.sessionReloadRequired && h.head() == oldHead &&
              digestProject(*p.store).text == before,
          "cross-baseline default refuses before mutation and requests document reload");
    const auto restored = h.revertToSnapshot(named.id, 2, prepared);
    check(restored.ok && restored.sessionReloadRequired && p.name() == "2" && !h.canUndo(),
          "prepared stored snapshot restores its exact point without fabricated undo history");
    check(h.listSnapshots().front().storedStateHash.has_value() && checkProject(*p.store).clean(),
          "stored named point exposes a content identity and passes integrity");
    Project origin;
    History root(*origin.store);
    const auto emptyName = origin.name();
    const auto point = root.takeSnapshot("Before edits", 1, 0);
    origin.edits(1, 5);
    const auto capped = root.setUndoRetentionPolicy(budget(2));
    check(point.ok && capped.ok && !capped.protectedHistory && capped.transactions == 1 &&
              capped.baseSeq == 4,
          "a named original root no longer pins the edit prefix");
    check(root.revertToSnapshot(point.id, 2, prepared).ok && origin.name() == emptyName &&
              !root.canUndo(),
          "synthetic origin metadata restores the actual pre-edit state");
    check(checkProject(*origin.store).clean() && root.readTimeline().error.empty(),
          "a later synthetic origin sequence is a valid structural parent");
    Project fork;
    History tree(*fork.store);
    fork.edits(1, 6);
    check(tree.undo().ok && tree.undo().ok && tree.undo().ok, "fork fixture rewinds");
    check(fork.edit("B1").ok && fork.edit("B2").ok, "fork fixture creates second reachable line");
    std::int64_t old = 0;
    for (const auto &branch : tree.branches())
        if (!branch.isCurrent)
            old = branch.id;
    const auto cap = tree.setUndoRetentionPolicy(budget(2));
    check(cap.ok && cap.protectedHistory && cap.baseSeq == 7 && cap.transactions == 7 && old != 0,
          "a low step budget compacts plain edits independently of a reachable old branch");
    check(cap.retention.protectedTransactions == 6 && cap.retention.stepLimit() &&
              !cap.retention.byteLimit() && cap.retention.protectedOverBudget(),
          "the step limit remains soft when the saved line alone exceeds it");
    const auto next = fork.edit("B3");
    check(next.ok && !next.retentionWarning.empty() && fork.name() == "B3",
          "ordinary work commits and reports the soft step overage");
    check(tree.switchToBranch(old, prepared).ok && fork.name() == "6" && tree.canUndo(),
          "the old branch opens with its full edits after current-line compaction");
    for (int step = 5; step >= 1; --step)
        check(tree.undo().ok && fork.name() == std::to_string(step), "the old branch still undoes one edit at a time");
    check(tree.undo().ok && !tree.canUndo() && checkProject(*fork.store).clean(),
          "the saved branch's original project remains its Undo boundary");
}

void softByteBudgetAndBranchDrop() {
    Project project;
    History history(*project.store);
    const auto initial = project.name();
    const auto savedSnapshot = history.takeSnapshot("Named original", 1, 0);
    const auto alias = history.takeSnapshot("Same point", 2, 0);
    project.edits(1, 4);
    auto policy = budget(2);
    check(history.setUndoRetentionPolicy(policy).ok, "checkpoint the two names for a single project point");
    const auto named = history.readTimeline();
    check(savedSnapshot.ok && alias.ok && named.snapshots.size() == 2 &&
              named.snapshots[0].storedStateHash && named.snapshots[0].storedStateHash == named.snapshots[1].storedStateHash &&
              named.retention.protectedBytes > 100,
          "two named snapshots share the exact protected checkpoint content");
    const auto namedBytes = named.retention.protectedBytes;
    check(history.removeSnapshot(alias.id).ok && history.readTimeline().retention.protectedBytes < namedBytes &&
              history.readTimeline().retention.protectedBytes > 100,
          "dropping an alias releases its metadata and keeps the single shared checkpoint");
    policy.maxTransactions = 2000;
    policy.maxBytes = 100;
    check(history.setUndoRetentionPolicy(policy).ok, "set a budget smaller than the remaining named point");
    const auto edit = project.edit("Allowed above the byte cap");
    const auto over = history.readTimeline();
    check(edit.ok && !edit.retentionWarning.empty() && over.retention.byteLimit() &&
              !over.retention.stepLimit() && over.retention.protectedOverBudget(),
          "a protected saved state alone passes the byte limit and never refuses a valid edit");
    check(history.revertToSnapshot(savedSnapshot.id, 3, History::StoredRestore::SessionReloadPrepared).ok &&
              project.name() == initial && history.removeSnapshot(savedSnapshot.id).ok,
          "the protected point restores exactly and the user can drop it independently");

    Project branchProject;
    History branchHistory(*branchProject.store);
    branchProject.edits(1, 5);
    check(branchHistory.undo().ok && branchHistory.undo().ok && branchProject.edit("Fork").ok &&
              branchProject.edit("Continue").ok,
          "detached branch fixture");
    const auto branches = branchHistory.branches();
    const auto saved = std::find_if(branches.begin(), branches.end(), [](const auto &b) { return !b.isCurrent; });
    if (saved == branches.end() || !saved->keptRedoStateHash)
        throw std::runtime_error("no detached line with captured state");
    const auto protectedLine = branchHistory.setUndoRetentionPolicy(budget(2));
    const auto before = digestProject(*branchProject.store).text;
    const auto storedRows = [&] {
        return branchProject.store->db().execAndGet("SELECT count(*) FROM history_state_rows").getInt64();
    };
    const auto capturedRows = storedRows();
    check(manifestExists(*branchProject.store, *saved->keptRedoStateHash), "the abandoned branch owns a manifest");
    check(protectedLine.ok && protectedLine.protectedHistory && branchHistory.dropBranch(saved->id).ok &&
              !branchHistory.dropBranch(saved->id).ok && branchHistory.branches().size() == 1 &&
              digestProject(*branchProject.store).text == before && checkProject(*branchProject.store).clean(),
          "dropping one protected branch releases only its old line and keeps current content");
    check(!manifestExists(*branchProject.store, *saved->keptRedoStateHash) && storedRows() < capturedRows,
          "dropping also reclaims the branch's unreferenced manifest and rows");
    const auto released = branchHistory.compactUndo();
    check(released.ok && !released.protectedHistory && released.retention.protectedTransactions == 0 &&
              branchHistory.branches().size() == 1,
          "freed ordinary transactions can compact without recreating a dropped branch");
}

void releasedRestoreBudget() {
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    Project project;
    auto &store = *project.store;
    History history(store);
    // Both recorded states share this unchanged row. Only their content pool
    // exceeds the cap, so the newer plain edits can all fit if it is released.
    SQLite::Statement notes(store.db(), "UPDATE project SET notes=? WHERE id=1");
    notes.bind(1, std::string(65536, 'A'));
    notes.exec();
    project.edits(1, 2);
    if (!history.undo().ok) throw std::runtime_error("undo prior to restore fixture fork");
    const auto fork = project.edit("Fork");
    if (!fork.ok || !fork.keptRedoBranch) throw std::runtime_error("create a captured restore fixture fork");
    const auto restored = history.restoreKeptRedo(*fork.keptRedoBranch, prepared);
    if (!restored.ok) throw std::runtime_error(restored.error);
    const auto op = OpJournal(store).recent(1).front();
    const auto forward = op.payload.at("state_hash").get<std::string>();
    const auto inverse = op.inverse->at("state_hash").get<std::string>();
    check(forward != inverse && history.dropBranch(*fork.keptRedoBranch).ok &&
              manifestExists(store, forward) && manifestExists(store, inverse),
          "dropping a kept branch preserves both manifests referenced by its restore step");
    check(history.undo(prepared).ok && project.name() == "Fork" &&
              history.redo(prepared).ok && project.name() == "2",
          "the kept restore step reverses and redoes after the original branch was dropped");
    project.edits(3, 5);
    const auto before = history.readTimeline();
    check(before.error.empty() && before.retention.bytes > 65536 && before.retention.protectedBytes == 0,
          "the plain restore step still owns its shared checkpoint bytes before compaction");
    UndoRetentionPolicy policy;
    policy.maxBytes = 4096;
    const auto retained = history.setUndoRetentionPolicy(policy);
    const auto timeline = history.readTimeline();
    check(retained.ok && !retained.protectedHistory && retained.baseSeq == op.seq &&
              timeline.error.empty() && timeline.undoSteps == 3 && project.name() == "5",
          "reclaiming the restore's recorded states leaves the three newer edits within budget");
    check(!manifestExists(store, inverse), "compaction removes the unreferenced inverse manifest");
    check(history.undo().ok && project.name() == "4" && history.undo().ok && project.name() == "3" &&
              history.undo().ok && project.name() == "2" && !history.canUndo() && checkProject(store).clean(),
          "all three retained plain edits undo to the compacted restore boundary");
}

void openingState() {
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    Project project;
    History history(*project.store);
    project.edits(1, 2);
    const auto opening = history.head();
    project.store->retainOpeningHistory(opening);
    check(history.setUndoRetentionPolicy(budget(3)).ok, "SC-155: set the open project undo budget");
    project.edits(3, 12);
    const auto after = history.compactUndo();
    const auto tip = history.head();
    check(after.ok && opening && after.baseSeq > *opening && after.transactions <= 3 &&
              history.listSnapshots().empty() && history.branches().size() == 1,
          "SC-155: repeated compaction caps the edit log with no snapshot or branch at the opening point");
    const auto requiresReload = history.moveTo(opening, 1);
    check(requiresReload.sessionReloadRequired && history.head() == tip && project.name() == "12",
          "SC-155: restorable opening point requests reload before changing the live state");
    check(history.moveTo(opening, 2, prepared).ok && project.name() == "2" && history.head() == opening &&
              checkProject(*project.store).clean(),
          "SC-155: the archived opening restores the original state and sequence");
    check(history.moveTo(tip, 3, prepared).ok && project.name() == "12",
          "SC-155: restoring the opening preserves the later edits");

    Project origin;
    History atOrigin(*origin.store);
    const auto nameBeforeEdits = origin.name();
    origin.store->retainOpeningHistory(std::nullopt);
    check(atOrigin.setUndoRetentionPolicy(budget(3)).ok, "SC-155: set the new project undo budget");
    origin.edits(1, 12);
    const auto timeline = atOrigin.readTimeline();
    check(timeline.error.empty() && timeline.originSeq && timeline.steps.size() <= 3 &&
              timeline.snapshots.empty() && timeline.branches.size() == 1,
          "SC-155: the pre-edit opening survives repeated compaction and gets a structural sequence");
    check(atOrigin.moveTo(std::nullopt, 1, prepared).ok && origin.name() == nameBeforeEdits &&
              atOrigin.readTimeline().headSeq == timeline.originSeq && checkProject(*origin.store).clean(),
          "SC-155: the logical opening restores the pre-edit state at its new sequence");
}

UndoCompactionResult compactWith(History &history, Store &store, std::int64_t steps) {
    // Stage the policy independently of the navigation and compaction calls.
    SQLite::Transaction transaction(store.db());
    history_detail::writeUndoPolicy(store.db(), budget(steps));
    transaction.commit();
    return history.compactUndo();
}

void undoneHead() {
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    Project project;
    History history(*project.store);
    project.edits(1, 12);
    for (int i = 0; i < 11; ++i)
        if (!history.undo().ok)
            throw std::runtime_error("rewind to first edit");
    const auto capped = compactWith(history, *project.store, 8);
    check(capped.ok && capped.baseSeq == 1 && capped.transactions == 7 &&
              history.head() == 1 && project.name() == "1",
          "compaction at an undone head preserves its exact stored state");
    check(!history.canUndo() && history.redo().error == "nothing to redo",
          "the pruned bridge offers neither Undo nor Redo at the stored head");
    const auto branches = history.branches();
    const auto saved = std::find_if(branches.begin(), branches.end(), [](const auto &branch) {
        return !branch.isCurrent && branch.headSeq == 12 && branch.name == "before compaction at 12";
    });
    check(branches.size() == 2 && saved != branches.end(), "the severed redo tip gets one system branch");
    if (saved == branches.end()) return;
    const auto opened = history.switchToBranch(saved->id, prepared);
    check(opened.ok && opened.sessionReloadRequired && project.name() == "12",
          "opening the system branch restores the old redo tip");
    int undone = 0;
    while (history.canUndo() && undone < 12) {
        if (!history.undo().ok) throw std::runtime_error("undo saved branch");
        ++undone;
    }
    check(undone == 7 && project.name() == "5" && !history.canUndo(),
          "the recovered line retains exactly seven undo steps");

    const auto again = compactWith(history, *project.store, 2);
    const auto later = history.branches();
    const auto replacement = std::find_if(later.begin(), later.end(), [&](const auto &branch) {
        return !branch.isCurrent && branch.headSeq == 12 && branch.name != saved->name;
    });
    check(again.ok && again.baseSeq == 5 && history.head() == 5 && later.size() == 3 &&
              replacement != later.end(),
          "a second severed bridge gets a distinct name while the previous branch keeps its head");
    check(history.compactUndo().ok && history.branches().size() == later.size(),
          "retrying compaction neither replaces nor duplicates its branches");
    if (replacement != later.end())
        check(history.switchToBranch(replacement->id, prepared).ok && project.name() == "12" &&
                  history.undo().ok && project.name() == "11" && !history.canUndo() &&
                  checkProject(*project.store).clean(),
              "both compactions preserve their stored points and the surviving tip");
}

void connectedRedo() {
    for (const std::int64_t head : {5, 6}) {
        Project project;
        History history(*project.store);
        project.edits(1, 12);
        for (auto i = head; i < 12; ++i)
            if (!history.undo().ok) throw std::runtime_error("rewind into the retained line");
        const auto capped = compactWith(history, *project.store, 8);
        check(capped.ok && capped.baseSeq == 5 && history.head() == head &&
                  history.branches().size() == 1,
              "compaction leaves a reachable live redo tip without a system branch");
        int redone = 0;
        while (history.canRedo() && redone < 12) {
            if (!history.redo().ok) throw std::runtime_error("redo retained step");
            ++redone;
        }
        check(redone == 12 - head && project.name() == "12" && checkProject(*project.store).clean(),
              "Redo reaches the original tip whether the head is at or above the cut");
    }
}

void collaborationAndFailures() {
    Project p;
    History h(*p.store);
    p.edits(1, 6);
    auto policy = budget(2);
    policy.collaboration = true;
    auto result = h.setUndoRetentionPolicy(policy);
    check(result.ok && result.protectedHistory && result.baseSeq == 0,
          "collaboration without an upload acknowledgement never compacts");
    policy.uploadedThroughSeq = 3;
    result = h.setUndoRetentionPolicy(policy);
    check(result.ok && result.protectedHistory && result.baseSeq == 3,
          "only the contiguous uploaded prefix can compact");
    policy.uploadedThroughSeq = 4;
    result = h.setUndoRetentionPolicy(policy);
    check(result.ok && !result.protectedHistory && result.baseSeq == 4 && h.canUndo(),
          "advancing upload acknowledgement allows the remaining safe compaction");
    Project failure;
    History journal(*failure.store);
    check(journal.setUndoRetentionPolicy(budget(2)).ok, "failure fixture policy");
    failure.edits(1, 2);
    failure.store->db().exec("CREATE TRIGGER refuse_checkpoint BEFORE INSERT ON history_checkpoint BEGIN "
                             "SELECT RAISE(ABORT,'planted checkpoint failure'); END");
    const auto deferred=failure.edit("3");
    check(deferred.ok && !deferred.retentionWarning.empty() && deferred.error.empty() &&
              failure.name()=="3" && OpJournal(*failure.store).count()==3 && !journal.compactUndo().ok,
          "checkpoint failure reports deferral while preserving the edit, state and log");
    failure.store->db().exec("DROP TRIGGER refuse_checkpoint");
    const auto retry=journal.compactUndo();const auto subsequent=failure.edit("4");
    check(retry.ok && retry.baseSeq==2 && subsequent.ok && subsequent.retentionWarning.empty(),
          "successful retry compacts deferred history and later commits clear the warning");
    Project late;
    History lateHistory(*late.store);
    if (!lateHistory.setUndoRetentionPolicy(budget(2)).ok)
        throw std::runtime_error("late hook policy");
    late.edits(1, 2);
    OpRequest request;
    request.opType = "project.setName";
    request.payload = {{"name", "3"}};
    CommitOptions options;
    options.beforeCommit = [](SQLite::Database &, std::int64_t, std::string &error) {
        error = "planted late hook failure";
        return false;
    };
    const auto rejected = OpJournal(*late.store).commit(std::span<const OpRequest>(&request, 1), options);
    check(!rejected.ok && late.name() == "2" && OpJournal(*late.store).count() == 2 &&
              lateHistory.compactUndo().baseSeq == 0,
          "final caller-hook rejection rolls back a successfully prepared checkpoint and edit");
    Project target;
    const auto before = digestProject(*target.store).text;
    const auto malformed = encodePayload({{"format", 1},
                                          {"schema_major", kSchemaMajor},
                                          {"schema_minor", kSchemaMinor},
                                          {"tables", Payload::array({{{"name", "not-a-project-table"},
                                                                      {"columns", Payload::array()},
                                                                      {"rows", Payload::array()}}})}});
    SQLite::Statement corrupt(failure.store->db(), "UPDATE history_checkpoint SET state=?");
    corrupt.bind(1, malformed.data(), static_cast<int>(malformed.size()));
    corrupt.exec();
    check(!History::restoreReplayBase(*failure.store, *target.store).ok &&
              digestProject(*target.store).text == before,
          "corrupt checkpoint cannot alter the replay target");
    auto invalid = budget(2001);
    check(!h.setUndoRetentionPolicy(invalid).ok, "project budget cannot exceed the director's maximum");
}
std::string internState(SQLite::Database& db,const Payload& state) {
    SQLite::Transaction transaction(db);const auto hash=history_detail::storeCheckpointContent(db,state);transaction.commit();return hash;
}
void contentAndBestEffort() {
    Project p;auto& db=p.store->db();
    const std::string extension="CREATE TABLE future_content(id INTEGER PRIMARY KEY,i INTEGER,r REAL,t TEXT,b BLOB,n TEXT) STRICT;";
    db.exec(extension+"INSERT INTO future_content VALUES(1,1,1.25,'1',X'',NULL),(2,2,-0.5,'α',X'0001FF','');");
    const auto digest=digestProject(*p.store).text;
    const auto initial=history_detail::checkpointState(*p.store);
    const auto hash=internState(db,initial);
    const auto rowCount=db.execAndGet("SELECT count(*) FROM history_state_rows").getInt64();
    const auto manifestCount=db.execAndGet("SELECT count(*) FROM history_state_manifests").getInt64();
    check(hash.size()==64 && rowCount>0 && manifestCount==1,"checkpoint content stores typed rows and one manifest by hash");
    const auto beforeRepeat=db.execAndGet("SELECT total_changes()").getInt64();
    check(internState(db,initial)==hash && db.execAndGet("SELECT count(*) FROM history_state_rows").getInt64()==rowCount && db.execAndGet("SELECT count(*) FROM history_state_manifests").getInt64()==manifestCount && db.execAndGet("SELECT total_changes()").getInt64()==beforeRepeat,"repeated checkpoint content reuses every immutable row and manifest");
    check(digestProject(*p.store).text==digest,"content-addressed history is excluded from the musical digest");
    Project target;target.store->db().exec(extension);{SQLite::Transaction restore(target.store->db());history_detail::installCheckpoint(*target.store,history_detail::readCheckpointContent(db,hash));restore.commit();}
    check(digestProject(*target.store).text==digest,"row-deduplicated checkpoint restores the same typed project");
    check(p.edit("Changed").ok,"content change fixture");
    const auto changed=internState(db,history_detail::checkpointState(*p.store));
    check(changed!=hash && db.execAndGet("SELECT count(*) FROM history_state_rows").getInt64()==rowCount+1 && db.execAndGet("SELECT count(*) FROM history_state_manifests").getInt64()==manifestCount+1,"a one-row edit adds exactly one content row and one manifest");
    db.exec("UPDATE project SET name='Untitled'");
    check(internState(db,history_detail::checkpointState(*p.store))==hash,"returning to an earlier state reuses its original content identity");
    Payload altered;std::string rowHash;
    for(const auto& table:initial.at("tables"))if(table.at("name")=="project"){
        altered=table.at("rows").at(0);const auto original=encodePayload(altered);rowHash=media::blake3Bytes(original).hex;
        const auto columns=table.at("columns").get<std::vector<std::string>>();const auto name=std::find(columns.begin(),columns.end(),"name");if(name==columns.end())throw std::runtime_error("project name column missing");
        altered.at(static_cast<std::size_t>(name-columns.begin()))=Payload::array({"text","Tampered valid row"});
    }
    const auto tampered=encodePayload(altered);{SQLite::Statement corrupt(db,"UPDATE history_state_rows SET data=? WHERE hash=?");corrupt.bind(1,tampered.data(),static_cast<int>(tampered.size()));corrupt.bind(2,rowHash);corrupt.exec();}
    bool refused=false;
    try{(void)history_detail::readCheckpointContent(db,hash);}catch(const std::exception&){refused=true;}
    check(refused,"corrupt content bytes cannot masquerade as a referenced row hash");
    refused=false;try{(void)internState(db,initial);}catch(const std::exception&){refused=true;}
    check(refused,"interning never trusts a corrupt pre-existing immutable object");

    Project failure;History history(*failure.store);check(history.setUndoRetentionPolicy(budget(2)).ok,"late-compaction failure policy");failure.edits(1,2);
    struct Observer final:AppliedObserver {unsigned deliveries=0;std::optional<std::int64_t> after;void committed(std::shared_ptr<const AppliedBatch> batch)override{++deliveries;after=batch->afterHead();}void sourceInvalidated(const AppliedSource&,AppliedSourceInvalidation)override{}};
    auto observer=std::make_shared<Observer>();auto subscription=appliedSource(*failure.store).observe(observer);check(subscription.ok,"observe the edit across optional retention failure");
    failure.store->db().exec("CREATE TRIGGER refuse_prune BEFORE DELETE ON ops WHEN OLD.seq=1 BEGIN SELECT RAISE(ABORT,'late prune failure'); END");
    bool hook=false;CommitOptions options;options.beforeCommit=[&](SQLite::Database& database,std::int64_t,std::string&){hook=database.execAndGet("SELECT name FROM project").getString()=="3";return true;};
    OpRequest request;request.opType="project.setName";request.payload={{"name","3"}};
    const auto edit=OpJournal(*failure.store).commit(std::span<const OpRequest>(&request,1),options);
    check(edit.ok && edit.error.empty() && edit.retentionWarning.find("late prune failure")!=std::string::npos && failure.name()=="3" && edit.seqs.size()==1,"late pruning failure preserves the complete actual edit and reports why");
    check(hook && observer->deliveries==1 && observer->after==history.head(),"caller hook and applied delivery still run after optional retention rollback");
    check(failure.store->db().execAndGet("SELECT count(*) FROM history_checkpoint").getInt64()==0 && failure.store->db().execAndGet("SELECT count(*) FROM history_state_rows").getInt64()==0 && failure.store->db().execAndGet("SELECT count(*) FROM history_state_manifests").getInt64()==0,"failed compaction rolls back its checkpoint, content objects and root retapping");
    check(OpJournal(*failure.store).count()==3 && failure.store->db().execAndGet("SELECT count(*) FROM op_clocks").getInt64()==3 && checkProject(*failure.store).clean(),"deferred compaction retains journal clocks and a valid undo tree");
    failure.store->db().exec("DROP TRIGGER refuse_prune");check(history.compactUndo().ok && history.canUndo(),"late-failure history remains compactable and undoable on retry");

    Project denied;
    sqlite3_set_authorizer(denied.store->db().getHandle(),+[](void*,int action,const char* operation,const char* name,const char*,const char*){
        return action==SQLITE_SAVEPOINT && operation && name && std::string_view(operation)=="BEGIN" && std::string_view(name)=="adi_optional_compaction"?SQLITE_DENY:SQLITE_OK;
    },nullptr);
    const auto deniedSavepoint=denied.edit("Still committed");sqlite3_set_authorizer(denied.store->db().getHandle(),nullptr,nullptr);
    check(deniedSavepoint.ok && !deniedSavepoint.retentionWarning.empty() && denied.name()=="Still committed","inability to start optional compaction cannot reject a valid edit");

    Project daily;History dailyHistory(*daily.store);check(dailyHistory.setUndoRetentionPolicy(budget(3)).ok,"daily non-anchor fixture policy");
    const auto automatic=dailyHistory.takeSnapshot("Daily",1,0,true);check(automatic.ok,"daily automatic root snapshot fixture");daily.edits(1,10);
    const auto retained=dailyHistory.compactUndo();check(retained.ok && !retained.protectedHistory && retained.baseSeq>0 && dailyHistory.listSnapshots().empty(),"automatic snapshots never block compaction and compacted daily metadata is removed");
}
void bytesAndDefault() {
    Project p;
    History h(*p.store);
    auto policy = budget(2000);
    policy.maxBytes = 500;
    check(h.setUndoRetentionPolicy(policy).ok, "byte fixture policy");
    for (int i = 0; i < 6; ++i) {
        if (!p.edit(std::string(100, static_cast<char>('A' + i))).ok)
            throw std::runtime_error("byte edit");
    }
    const auto retained = h.compactUndo();
    check(retained.ok && retained.baseSeq > 0 && retained.bytes <= 500 && h.canUndo(),
          "byte cap can trigger before the transaction count limit");
    Project actual;
    actual.edits(1, 2001);
    History real(*actual.store);
    const auto cap = real.compactUndo();
    check(cap.ok && cap.baseSeq == 201 && cap.transactions == 1800 && OpJournal(*actual.store).count() == 1801,
          "default compaction triggers above 2000 and retains the 1800-step low-water budget");
    const auto path = actual.store->path();
    actual.store.reset();
    StoreError error{};
    actual.store = Store::open(path, error, true);
    check(actual.store && !History(*actual.store).compactUndo().ok &&
              !History(*actual.store).setUndoRetentionPolicy(budget(2)).ok,
          "readonly projects refuse compaction and policy writes");
}
} // namespace
int main() {
    try {
        underBudgetWork();
        linear();
        transactionsAndReplay();
        richCheckpoint();
        exactBytesAndLegacy();
        anchors();
        softByteBudgetAndBranchDrop();
        releasedRestoreBudget();
        openingState();
        undoneHead();
        connectedRedo();
        collaborationAndFailures();
        contentAndBestEffort();
        bytesAndDefault();
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::printf("history compaction: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
