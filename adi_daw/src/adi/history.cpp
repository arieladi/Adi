// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/freeze_state.hpp"

#include "adi/applied_batches_detail.hpp"
#include "adi/gesture_navigation_detail.hpp"
#include "adi/history.hpp"
#include "adi/history_content.hpp"
#include "adi/history_roots.hpp"
#include "adi/plugin_editor_save.hpp"
#include "adi/rack_auto_select.hpp"

#include "adi/store.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/cue_settings.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <stdexcept>

namespace adi {

namespace {

bool mutationAllowed(const Store& store, std::string& error) {
    if (detail::appliedDispatchActive(store)) {
        error = "reentrant history mutation during applied-batch delivery";
        return false;
    }
    if (!appliedSource(store).alive()) {
        error = "project is closed";
        return false;
    }
    return gesture::detail::mutationAllowed(store, error);
}

detail::PreparedAppliedDelivery finishApplied(detail::AppliedBatchBuilder& builder,
    const Store& store, std::optional<std::int64_t> after) {
    std::string error;
    auto result = builder.finish(store, after, error);
    if (!result) throw std::runtime_error("cannot capture applied history batch: " + error);
    return std::move(*result);
}

/// One op as undo/redo needs it.
struct ChainOp {
    std::int64_t seq = 0;
    std::int64_t txnId = 0;
    std::optional<std::int64_t> parentSeq;
    std::string opType;
    std::vector<std::byte> payload;
    std::vector<std::byte> inverse;
    bool hasInverse = false;
};

bool hasStoredRedoRestore(const std::vector<ChainOp>& ops) {
    return std::any_of(ops.begin(), ops.end(), [](const ChainOp& op) {
        return op.opType == history_detail::kRestoreRedoOp;
    });
}

std::vector<std::byte> blobOf(const SQLite::Column& c) {
    if (c.isNull()) return {};
    const auto* p = static_cast<const std::byte*>(c.getBlob());
    return {p, p + c.getBytes()};
}

/// Every non-ephemeral op in a transaction, in seq order.
std::vector<ChainOp> txnOps(SQLite::Database& db, std::int64_t txnId) {
    std::vector<ChainOp> out;
    SQLite::Statement st(
        db,
        "SELECT seq, parent_seq, op_type, payload, inverse FROM ops "
        "WHERE txn_id = ? AND tags <> 'ephemeral' AND op_type<>'history.root' ORDER BY seq ASC");
    st.bind(1, txnId);
    while (st.executeStep()) {
        ChainOp o;
        o.seq = st.getColumn(0).getInt64();
        o.txnId = txnId;
        if (!st.getColumn(1).isNull()) o.parentSeq = st.getColumn(1).getInt64();
        o.opType = st.getColumn(2).getString();
        o.payload = blobOf(st.getColumn(3));
        o.inverse = blobOf(st.getColumn(4));
        o.hasInverse = !st.getColumn(4).isNull();
        out.push_back(std::move(o));
    }
    return out;
}

/// Redo follows the last undone line. A new edit must preserve the same tip.
std::optional<std::int64_t> childOf(SQLite::Database& db,
                                    std::optional<std::int64_t> head) {
    return history_detail::redoChildOf(db, head);
}

bool applyOne(OpContext& ctx, const ChainOp& recorded, bool asInverse, std::string& err,
              detail::AppliedBatchBuilder* applied = nullptr) {
    const auto& opType = recorded.opType;
    const auto& cbor = asInverse ? recorded.inverse : recorded.payload;
    const auto* d = OpRegistry::instance().find(opType);
    if (!d) { err = "unknown op in log: " + opType; return false; }

    // Which op runs the payload. For a symmetric inverse it is the same op with
    // the previous values; for a paired one it is the declared opposite --
    // track.delete's inverse replays through track.create (OPS.md §6.2).
    const std::string_view targetName =
        (asInverse && !d->inverseOp.empty()) ? d->inverseOp : d->name;
    const auto* target = OpRegistry::instance().find(targetName);
    if (!target || !target->apply) {
        err = "no handler for " + std::string(targetName);
        return false;
    }

    auto payload = decodeFromLog(cbor, err);
    if (!payload) { err = "cannot decode payload for " + opType + ": " + err; return false; }
    OpContext replayContext{ctx.store, ctx.db};
    replayContext.replay = OpReplayMetadata{recorded.opType, recorded.inverse,
                                           recorded.hasInverse, asInverse};
    if (!filter_scale::apply(*target, replayContext, *payload, err)) return false;
    reconcileCueTargets(ctx.db, targetName);
    return applied == nullptr || applied->append(ctx.store, opType, targetName, *payload,
        recorded.seq, recorded.txnId, asInverse, err);
}

/// One op, by seq, as a move between points needs it.
std::optional<ChainOp> opAt(SQLite::Database& db, std::int64_t seq) {
    SQLite::Statement st(db,
        "SELECT seq, parent_seq, op_type, payload, inverse, txn_id FROM ops WHERE seq = ?");
    st.bind(1, seq);
    if (!st.executeStep()) return std::nullopt;
    ChainOp o;
    o.seq = st.getColumn(0).getInt64();
    if (!st.getColumn(1).isNull()) o.parentSeq = st.getColumn(1).getInt64();
    o.opType = st.getColumn(2).getString();
    o.payload = blobOf(st.getColumn(3));
    o.inverse = blobOf(st.getColumn(4));
    o.hasInverse = !st.getColumn(4).isNull();
    o.txnId = st.getColumn(5).getInt64();
    return o;
}

/// `seq` and its ancestors' sequence numbers only (nearest first), ending at a
/// root op, without reading `payload` or `inverse` BLOBs. Bounded by the op
/// count, so a corrupt parent cycle ends in an error rather than a hang.
bool parentChainOf(SQLite::Database& db, std::optional<std::int64_t> seq,
                   std::vector<std::int64_t>& out, std::string& err) {
    out.clear();
    const auto limit = db.execAndGet("SELECT COUNT(*) FROM ops").getInt64();
    SQLite::Statement st(db, "SELECT parent_seq FROM ops WHERE seq = ?");
    while (seq) {
        st.reset();
        st.clearBindings();
        st.bind(1, *seq);
        if (!st.executeStep()) {
            err = "op " + std::to_string(*seq) + " is not in the log";
            return false;
        }
        if (static_cast<std::int64_t>(out.size()) > limit) {
            err = "the parent chain loops";
            return false;
        }
        out.push_back(*seq);
        if (st.getColumn(0).isNull())
            seq.reset();
        else
            seq = st.getColumn(0).getInt64();
    }
    return true;
}

/// Both navigation and fork preservation use the same destination.
std::optional<std::int64_t> tipOf(SQLite::Database& db, std::optional<std::int64_t> from) {
    return history_detail::redoTipOf(db, from);
}

void keepBranchTip(Store& store, std::optional<std::int64_t> from, std::int64_t tip, const std::string& name,
                   std::int64_t nowUtc) {
    auto& db = store.db();
    // From an undone position even an older project can sometimes recover its
    // Redo before-image. Probe while the material still belongs to this line.
    if (from != tip || history_detail::hasPendingRedoTip(db, tip)) {
        (void)history_detail::keepRedoState(store, tip, name, nowUtc);
        return;
    }
    SQLite::Statement held(db, "SELECT 1 FROM op_branches WHERE is_current=0 AND head_seq=?");
    held.bind(1, tip);
    if (held.executeStep()) return;
    SQLite::Statement keep(db,
        "INSERT INTO op_branches(name,head_seq,created_utc,is_current,created_by) "
        "VALUES(?,?,?,0,'system')");
    keep.bind(1, name);
    keep.bind(2, tip);
    keep.bind(3, nowUtc);
    keep.exec();
}

bool namedSnapshotHoldsRoot(SQLite::Database& db, std::int64_t seq) {
    SQLite::Statement held(db,
        "SELECT 1 FROM history_snapshots s JOIN history_roots r ON r.seq=s.op_seq "
        "WHERE s.op_seq=? AND s.auto=0 LIMIT 1");
    held.bind(1, seq);
    return held.executeStep();
}

bool requiresReloadBetween(SQLite::Database& db, std::optional<std::int64_t> from,
                           std::optional<std::int64_t> to) {
    if (from == to) return false;
    if (history_detail::rootForPoint(db, from) != history_detail::rootForPoint(db, to))
        return true;
    // A recorded restore is only executed when it is on exactly one side of
    // the common ancestor. A restore in the shared ancestry is not traversed.
    SQLite::Statement query(db, R"sql(
        WITH RECURSIVE
        departing(seq, parent) AS (
            SELECT seq,parent_seq FROM ops WHERE seq=?1
            UNION SELECT o.seq,o.parent_seq FROM ops o JOIN departing d ON o.seq=d.parent),
        arriving(seq, parent) AS (
            SELECT seq,parent_seq FROM ops WHERE seq=?2
            UNION SELECT o.seq,o.parent_seq FROM ops o JOIN arriving a ON o.seq=a.parent)
        SELECT 1 FROM ops WHERE op_type=?3 AND
            (seq IN (SELECT seq FROM departing)) <> (seq IN (SELECT seq FROM arriving))
        LIMIT 1
    )sql");
    if (from) query.bind(1, *from); else query.bind(1);
    if (to) query.bind(2, *to); else query.bind(2);
    query.bind(3, std::string(history_detail::kRestoreRedoOp));
    return query.executeStep();
}

/// Rewinds from `from` to the common ancestor with `to`, then replays forward
/// to `to`. The caller holds the transaction and moves the head afterwards.
///
/// Op by op rather than transaction by transaction: both points are
/// transaction boundaries (a head only ever rests on one), so the path between
/// them is whole transactions, and inverting its ops newest-first is exactly
/// what undoing each transaction in turn would do.
bool moveBetween(OpContext& ctx, std::optional<std::int64_t> from,
                 std::optional<std::int64_t> to, int& applied, std::string& err,
                 detail::AppliedBatchBuilder* notice = nullptr) {
    const auto sourceRoot = history_detail::rootForPoint(ctx.db, from);
    const auto targetRoot = history_detail::rootForPoint(ctx.db, to);
    if (sourceRoot != targetRoot) {
        std::vector<std::int64_t> up;
        if (!parentChainOf(ctx.db, to, up, err)) return false;
        const auto hash = history_detail::storedRootHash(ctx.db, targetRoot);
        if (!hash) {
            err = "target history baseline is missing";
            return false;
        }
        history_detail::installCheckpoint(
            ctx.store, history_detail::readCheckpointContent(ctx.db, *hash), true);
        for (std::size_t i = up.size(); i-- > 0;) {
            if (up[i] == targetRoot)
                continue;
            const auto o = opAt(ctx.db, up[i]);
            if (!o) {
                err = "op " + std::to_string(up[i]) + " is not in the log";
                return false;
            }
            if (o->opType == "history.root") {
                err = "history line crosses stored baselines";
                return false;
            }
            // ReplayBaseReset invalidates the old runtime; do not invent an op
            // sequence for the full-state transition or its reconstruction.
            if (!applyOne(ctx, *o, false, err, nullptr))
                return false;
            ++applied;
        }
        return true;
    }

    std::vector<std::int64_t> down, up;
    if (!parentChainOf(ctx.db, from, down, err) || !parentChainOf(ctx.db, to, up, err)) return false;

    std::vector<std::int64_t> onDown = down;
    std::sort(onDown.begin(), onDown.end());

    // The common ancestor: the first op on `to`'s chain that is also on
    // `from`'s. None means the two lines meet only at the root.
    std::size_t k = 0;
    while (k < up.size() && !std::binary_search(onDown.begin(), onDown.end(), up[k])) ++k;
    const std::optional<std::int64_t> meet =
        k < up.size() ? std::optional<std::int64_t>(up[k]) : std::nullopt;

    for (const auto seq : down) {
        if (meet && seq == *meet) break;
        const auto o = opAt(ctx.db, seq);
        if (!o) {
            err = "op " + std::to_string(seq) + " is not in the log";
            return false;
        }
        if (!o->hasInverse) {
            err = "op " + std::to_string(o->seq) + " (" + o->opType + ") has no stored inverse";
            return false;
        }
        if (!applyOne(ctx, *o, /*asInverse=*/true, err, notice)) {
            err = "rewinding " + o->opType + ": " + err;
            return false;
        }
        ++applied;
    }
    for (std::size_t i = k; i-- > 0;) {
        const auto o = opAt(ctx.db, up[i]);
        if (!o) {
            err = "op " + std::to_string(up[i]) + " is not in the log";
            return false;
        }
        if (!applyOne(ctx, *o, /*asInverse=*/false, err, notice)) {
            err = "replaying " + o->opType + ": " + err;
            return false;
        }
        ++applied;
    }
    return true;
}

/// Proleptic Gregorian date from days since 1970-01-01 (H. Hinnant's
/// civil_from_days). Arithmetic rather than gmtime/localtime: those read the
/// process's time zone, and nothing in History may read ambient state.
void civilFromDays(std::int64_t z, std::int64_t& y, int& m, int& d) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = yoe + era * 400 + (m <= 2 ? 1 : 0);
}

}  // namespace

History::History(Store& s) : store_(s), journal_(s) {}

std::optional<std::int64_t> History::head() const { return journal_.headSeq(); }

std::optional<History::Step> History::nextUndo() const {
    const auto h = head();
    if (!h) return std::nullopt;   // at the root
    try {
        auto& db = store_.db();
        SQLite::Statement st(db,
            "SELECT txn_id, label, actor, actor_detail FROM ops WHERE seq = ?");
        st.bind(1, *h);
        if (!st.executeStep()) return std::nullopt;

        Step s;
        s.txnId = st.getColumn(0).getInt64();
        s.label = st.getColumn(1).getString();
        s.actor = st.getColumn(2).getString();
        s.actorDetail = st.getColumn(3).getString();

        const auto ops = txnOps(db, s.txnId);
        if (ops.empty()) return std::nullopt;
        SQLite::Statement base(db, "SELECT base_seq FROM history_checkpoint WHERE id=1");
        if (!history_detail::hasStoredRoots(db) && base.executeStep() &&
            *h <= base.getColumn(0).getInt64())
            return std::nullopt;
        s.firstSeq = ops.front().seq;
        s.lastSeq = ops.back().seq;
        s.opCount = static_cast<int>(ops.size());
        s.sessionReloadRequired = hasStoredRedoRestore(ops);
        // The label users see is the transaction's, which is the first op's.
        SQLite::Statement lb(db, "SELECT label FROM ops WHERE seq = ?");
        lb.bind(1, s.firstSeq);
        if (lb.executeStep()) s.label = lb.getColumn(0).getString();
        return s;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::optional<History::Step> History::nextRedo() const {
    try {
        auto& db = store_.db();
        const auto child = childOf(db, head());
        if (!child) return std::nullopt;

        SQLite::Statement st(db,
            "SELECT txn_id, label, actor, actor_detail FROM ops WHERE seq = ?");
        st.bind(1, *child);
        if (!st.executeStep()) return std::nullopt;

        Step s;
        s.txnId = st.getColumn(0).getInt64();
        s.label = st.getColumn(1).getString();
        s.actor = st.getColumn(2).getString();
        s.actorDetail = st.getColumn(3).getString();

        const auto ops = txnOps(db, s.txnId);
        if (ops.empty()) return std::nullopt;
        s.firstSeq = ops.front().seq;
        s.lastSeq = ops.back().seq;
        s.opCount = static_cast<int>(ops.size());
        s.sessionReloadRequired = hasStoredRedoRestore(ops);
        return s;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

History::Result History::undo(StoredRestore access, std::optional<std::int64_t> expectedHead) {
    return undoStep(access, expectedHead, {});
}

History::Result History::takeBackStep(std::int64_t expectedTxn) {
    return undoStep(StoredRestore::Refuse, {}, expectedTxn);
}

History::Result History::undoStep(StoredRestore access, std::optional<std::int64_t> expectedHead,
                                  std::optional<std::int64_t> transientTxn) {
    Result r;
    if (!mutationAllowed(store_, r.error)) return r;
    auto navigation = gesture::detail::beginNavigation(store_);
    if (!navigation.status.ok()) { r.error = navigation.status.message; return r; }
    if (store_.readOnly()) { r.error = "project is open read-only"; return r; }

    auto& db = store_.db();
    OpContext ctx{store_, db};
    try {
        // One IMMEDIATE transaction for reading the step, applying inverses AND
        // moving the head, so a concurrent writer cannot slip between them or
        // fail a WAL snapshot upgrade.
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        const auto step = nextUndo();
        if (!step) { r.error = "nothing to undo"; return r; }
        r.sessionReloadRequired = step->sessionReloadRequired;
        if (r.sessionReloadRequired && access != StoredRestore::SessionReloadPrepared) {
            r.error = "this Undo step requires a prepared document reload";
            return r;
        }
        const auto here = head();
        if (here != step->lastSeq || (expectedHead && here != expectedHead)) {
            r.error = "The project changed before Undo.";
            return r;
        }
        if (transientTxn) {
            if (*transientTxn != step->txnId || !here || childOf(db, here)) {
                r.error = "This edit is no longer the latest unbranched step.";
                return r;
            }
            SQLite::Statement pinned(db,
                "SELECT EXISTS(SELECT 1 FROM history_snapshots WHERE op_seq=?1) "
                "OR EXISTS(SELECT 1 FROM op_branches WHERE is_current=0 AND head_seq=?1) "
                "OR EXISTS(SELECT 1 FROM history_checkpoint WHERE base_seq=?1) "
                "OR EXISTS(SELECT 1 FROM history_roots WHERE seq=?1)");
            pinned.bind(1, *here);
            if (pinned.executeStep() && pinned.getColumn(0).getInt() != 0) {
                r.error = "This edit is kept by a snapshot, branch or checkpoint.";
                return r;
            }
        }
        const auto tip = transientTxn ? std::nullopt : tipOf(db, here);
        const auto pending = history_detail::capturePendingRedoTip(
            store_, tip, tip && tip == here);
        detail::AppliedBatchBuilder applied(store_, r.sessionReloadRequired ? AppliedBatchKind::ReplayBaseReset
                                                                            : AppliedBatchKind::Undo, here);

        const auto ops = txnOps(db, step->txnId);

        // Reverse order: within a transaction, later ops may depend on earlier
        // ones, so their inverses have to come off in the opposite order they
        // went on.
        for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
            if (!it->hasInverse) {
                r.error = "op " + std::to_string(it->seq) + " (" + it->opType +
                          ") has no stored inverse";
                return r;   // rolls back
            }
            std::string err;
            if (!applyOne(ctx, *it, /*asInverse=*/true, err, r.sessionReloadRequired ? nullptr : &applied)) {
                r.error = "undoing " + it->opType + ": " + err;
                return r;
            }
        }

        // The selection hint belongs to the transaction, so it is on its first
        // op. Advisory: a caller that ignores it is still correct.
        SQLite::Statement sel(db, "SELECT sel_before FROM ops WHERE seq = ?");
        sel.bind(1, ops.front().seq);
        if (sel.executeStep() && !sel.getColumn(0).isNull()) {
            std::string err;
            r.selBefore = decodeFromLog(blobOf(sel.getColumn(0)), err);
        }

        if (!journal_.writeHeadSeq(ops.front().parentSeq)) {
            r.error = "could not move the undo head";
            return r;
        }

        if (transientTxn) {
            // Preserve sequence numbers, but keep this temporary step out of the replay tree.
            SQLite::Statement retire(db, "UPDATE ops SET tags='ephemeral', parent_seq=NULL WHERE txn_id=?");
            retire.bind(1, *transientTxn);
            retire.exec();
            history_detail::finishPendingRedoTip(db, *here);
        }
        freeze::validate(store_);
        auto delivery = finishApplied(applied, store_, ops.front().parentSeq);
        history_detail::recordPendingRedoTip(db, pending);
        txn.commit();
        freeze::remember(store_);
        r.ok = true;
        r.opsApplied = static_cast<int>(ops.size());
        r.txnId = step->txnId;
        delivery.publish();
        return r;
    } catch (const std::exception& e) {
        r.error = e.what();
        r.opsApplied = 0;
        return r;
    }
}

History::Result History::redo(StoredRestore access) {
    Result r;
    if (!mutationAllowed(store_, r.error)) return r;
    auto navigation = gesture::detail::beginNavigation(store_);
    if (!navigation.status.ok()) { r.error = navigation.status.message; return r; }
    if (store_.readOnly()) { r.error = "project is open read-only"; return r; }

    auto& db = store_.db();
    OpContext ctx{store_, db};
    try {
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        const auto step = nextRedo();
        if (!step) { r.error = "nothing to redo"; return r; }
        r.sessionReloadRequired = step->sessionReloadRequired;
        if (r.sessionReloadRequired && access != StoredRestore::SessionReloadPrepared) {
            r.error = "this Redo step requires a prepared document reload";
            return r;
        }
        const auto here = head();
        detail::AppliedBatchBuilder applied(store_, r.sessionReloadRequired ? AppliedBatchKind::ReplayBaseReset
                                                                            : AppliedBatchKind::Redo, here);

        const auto ops = txnOps(db, step->txnId);
        if (ops.empty() || ops.front().parentSeq != here) {
            r.error = "The project changed before Redo.";
            return r;
        }
        // Forward order, forward payloads -- redo replays what was originally
        // done, it does not invert anything.
        for (const auto& o : ops) {
            std::string err;
            if (!applyOne(ctx, o, /*asInverse=*/false, err, r.sessionReloadRequired ? nullptr : &applied)) {
                r.error = "redoing " + o.opType + ": " + err;
                return r;
            }
        }

        if (!journal_.writeHeadSeq(ops.back().seq)) {
            r.error = "could not move the undo head";
            return r;
        }
        if (!childOf(db, ops.back().seq))
            history_detail::finishPendingRedoTip(db, ops.back().seq);

        freeze::validate(store_);
        auto delivery = finishApplied(applied, store_, ops.back().seq);
        txn.commit();
        freeze::remember(store_);
        r.ok = true;
        r.opsApplied = static_cast<int>(ops.size());
        r.txnId = step->txnId;
        delivery.publish();
        return r;
    } catch (const std::exception& e) {
        r.error = e.what();
        r.opsApplied = 0;
        return r;
    }
}

std::vector<History::Branch> History::branches() const {
    std::vector<Branch> out;
    try {
        SQLite::Statement st(store_.db(),
            "SELECT id, name, head_seq, is_current, created_utc FROM op_branches b "
            "WHERE NOT EXISTS(SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || b.id) "
            "ORDER BY id");
        while (st.executeStep()) {
            Branch b;
            b.id = st.getColumn(0).getInt64();
            b.name = st.getColumn(1).getString();
            if (!st.getColumn(2).isNull()) b.headSeq = st.getColumn(2).getInt64();
            b.isCurrent = st.getColumn(3).getInt() != 0;
            b.createdUtc = st.getColumn(4).getInt64();
            if (b.headSeq)
                b.storedStateHash = history_detail::storedRootHash(store_.db(), *b.headSeq);
            b.keptRedoStateHash = history_detail::keptRedoStateHash(store_.db(), b.id);
            out.push_back(std::move(b));
        }
    } catch (const std::exception&) {
    }
    return out;
}

History::Result History::restoreKeptRedo(std::int64_t branchId, StoredRestore access) {
    Result result;
    if (!mutationAllowed(store_, result.error)) return result;
    if (store_.readOnly()) { result.error = "project is open read-only"; return result; }
    try {
        auto& db = store_.db();
        SQLite::Statement branch(db, "SELECT name FROM op_branches WHERE id=?");
        branch.bind(1, branchId);
        if (!branch.executeStep()) {
            result.error = "That Redo line is no longer in this project.";
            return result;
        }
        const auto name = branch.getColumn(0).getString();
        branch.reset();
        const auto hash = history_detail::keptRedoStateHash(db, branchId);
        if (!hash) {
            result.error = "That branch has no recorded Redo state.";
            return result;
        }
        result.sessionReloadRequired = true;
        if (access != StoredRestore::SessionReloadPrepared) {
            result.error = "recorded Redo restore requires a prepared document reload";
            return result;
        }
        OpRequest edit;
        edit.opType = history_detail::kRestoreRedoOp;
        edit.targetKind = "history_branch";
        edit.targetId = branchId;
        edit.payload = {{"state_hash", *hash}};
        edit.label = "Restore Redo Line" + (name.empty() ? std::string{} : " (" + name + ")");
        CommitOptions options;
        options.expectHead = head();
        options.storedHistoryReloadPrepared = true;
        const auto commit = journal_.commit({&edit, 1}, options);
        result.ok = commit.ok;
        result.error = commit.error;
        result.txnId = commit.txnId;
        result.opsApplied = commit.ok ? 1 : 0;
    } catch (const std::exception& error) {
        result.error = error.what();
    }
    return result;
}

History::Result History::moveTo(std::optional<std::int64_t> target, std::int64_t nowUtc,
                                StoredRestore access) {
    Result r;
    if (!mutationAllowed(store_, r.error))
        return r;
    auto navigation = gesture::detail::beginNavigation(store_);
    if (!navigation.status.ok()) {
        r.error = navigation.status.message;
        return r;
    }
    if (store_.readOnly()) {
        r.error = "project is open read-only";
        return r;
    }
    auto &db = store_.db();
    try {
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        // NULL is the original pre-edit state. Once roots are materialized its
        // native address is the origin root, never a new head below a checkpoint.
        if (!target) {
            if (history_detail::hasStoredRoots(db)) {
                target = history_detail::originRoot(db);
                if (!target)
                    throw std::runtime_error("original history state is no longer retained");
            } else if (db.execAndGet("SELECT EXISTS(SELECT 1 FROM history_checkpoint WHERE id=1)")
                           .getInt() != 0) {
                throw std::runtime_error("original history state is no longer retained");
            }
        }
        auto boundary = [&](std::optional<std::int64_t> seq) {
            if (!seq)
                return;
            SQLite::Statement row(db, "SELECT txn_id,tags,op_type FROM ops WHERE seq=?");
            row.bind(1, *seq);
            if (!row.executeStep() || row.getColumn(1).getString() == "ephemeral")
                throw std::runtime_error("history target is not a retained edit boundary");
            if (row.getColumn(2).getString() == "history.root") {
                if (!history_detail::hasStoredRoots(db) ||
                    !history_detail::storedRootHash(db, *seq))
                    throw std::runtime_error("history target has no stored baseline metadata");
                (void)history_detail::rootForPoint(db, seq);
                return;
            }
            const auto group = txnOps(db, row.getColumn(0).getInt64());
            if (group.empty() || group.back().seq != *seq)
                throw std::runtime_error("history target splits an edit transaction");
        };
        const auto here = head();
        boundary(here);
        boundary(target);
        const bool reset = requiresReloadBetween(db, here, target);
        r.sessionReloadRequired = reset;
        if (reset && access != StoredRestore::SessionReloadPrepared) {
            r.error = "stored history point requires a prepared document reload";
            return r;
        }
        if (here == target) {
            r.ok = true;
            return r;
        }
        OpContext ctx{store_, db};
        detail::AppliedBatchBuilder applied(
            store_, reset ? AppliedBatchKind::ReplayBaseReset : AppliedBatchKind::HistoryMove,
            here);
        // Preserve the line beyond the current head too: it may contain undone
        // work. Following redo from the destination preserves the same line
        // without new metadata; otherwise keep an unheld departing tip once.
        const auto tip = tipOf(db, here);
        const auto targetTip =
            (tip && history_detail::isAncestorOf(db, target, tip)) ? tip : tipOf(db, target);
        auto pending = history_detail::capturePendingRedoTip(
            store_, targetTip && target != targetTip ? targetTip : std::nullopt,
            here == targetTip);
        // A named snapshot keeps a stored root addressable through compaction.
        // An unheld childless root still needs a branch when its head moves.
        if (tip && tip != targetTip &&
            (tip != here || !namedSnapshotHoldsRoot(db, *tip)))
            keepBranchTip(store_, here, *tip, "before history move", nowUtc);
        std::string error;
        if (!moveBetween(ctx, here, target, r.opsApplied, error, reset ? nullptr : &applied))
            throw std::runtime_error(error);
        if (!journal_.writeHeadSeq(target))
            throw std::runtime_error("could not move the undo head");
        if (target && target == targetTip)
            history_detail::finishPendingRedoTip(db, *target);
        bool upgradedCheckpoint = false;
        if (history_detail::upgradeBuiltinRangesForCheckpoint(store_, true)) {
            if (!reset && access != StoredRestore::SessionReloadPrepared) {
                r.sessionReloadRequired = true;
                r.error = "stored history point requires a prepared document reload";
                r.opsApplied = 0;
                return r;
            }
            r.sessionReloadRequired = true;
            upgradedCheckpoint = true;
            target = head();
            pending.reset();
        }
        freeze::validate(store_);
        std::optional<detail::AppliedBatchBuilder> upgradedApplied;
        if (upgradedCheckpoint && !reset)
            upgradedApplied.emplace(store_, AppliedBatchKind::ReplayBaseReset, here);
        auto delivery = finishApplied(upgradedApplied ? *upgradedApplied : applied, store_, target);
        history_detail::recordPendingRedoTip(db, pending);
        txn.commit();
        freeze::remember(store_);
        r.ok = true;
        delivery.publish();
        return r;
    } catch (const std::exception &error) {
        r.error = error.what();
        r.opsApplied = 0;
        return r;
    }
}

History::Result History::switchToBranch(std::int64_t branchId, StoredRestore access) {
    Result r;
    if (!mutationAllowed(store_, r.error)) return r;
    auto navigation = gesture::detail::beginNavigation(store_);
    if (!navigation.status.ok()) { r.error = navigation.status.message; return r; }
    if (store_.readOnly()) { r.error = "project is open read-only"; return r; }

    auto& db = store_.db();
    try {
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        SQLite::Statement look(db, "SELECT head_seq FROM op_branches b WHERE id=? AND "
                                   "NOT EXISTS(SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || b.id)");
        look.bind(1, branchId);
        if (!look.executeStep()) { r.error = "no such branch"; return r; }
        std::optional<std::int64_t> target;
        if (!look.getColumn(0).isNull()) target = look.getColumn(0).getInt64();
        look.reset();

        const auto here = head();
        const bool reset = requiresReloadBetween(db, here, target);
        r.sessionReloadRequired = reset;
        if (reset && access != StoredRestore::SessionReloadPrepared) {
            r.error = "stored history point requires a prepared document reload";
            return r;
        }
        if (here == target) {
            detail::AppliedBatchBuilder applied(
                store_,
                (reset ? AppliedBatchKind::ReplayBaseReset : AppliedBatchKind::BranchSwitch), here);
            db.exec("UPDATE op_branches SET is_current = 0 WHERE is_current = 1");
            SQLite::Statement up(db, "UPDATE op_branches SET is_current = 1 WHERE id = ?");
            up.bind(1, branchId);
            up.exec();
            auto delivery = finishApplied(applied, store_, target);
            txn.commit();
            r.ok = true;
            delivery.publish();
            return r;
        }

        // The current branch keeps its head. If an undo left a separate
        // redo tip beyond that head, give the tip its own address.
        OpContext ctx{store_, db};
        const auto tip = tipOf(db, here);
        const auto targetTip =
            (tip && history_detail::isAncestorOf(db, target, tip)) ? tip : tipOf(db, target);
        auto pending = history_detail::capturePendingRedoTip(
            store_, targetTip && target != targetTip ? targetTip : std::nullopt,
            here == targetTip);
        if (tip && tip != here && tip != targetTip) {
            using namespace std::chrono;
            const auto nowUtc = duration_cast<microseconds>(system_clock::now().time_since_epoch());
            keepBranchTip(store_, here, *tip, "before branch switch", nowUtc.count());
        }
        detail::AppliedBatchBuilder applied(
            store_, (reset ? AppliedBatchKind::ReplayBaseReset : AppliedBatchKind::BranchSwitch),
            here);
        std::string err;
        if (!moveBetween(ctx, here, target, r.opsApplied, err, reset ? nullptr : &applied)) {
            r.error = err;
            r.opsApplied = 0;
            return r;   // rolls back
        }
        db.exec("UPDATE op_branches SET is_current = 0 WHERE is_current = 1");
        SQLite::Statement up(db, "UPDATE op_branches SET is_current = 1 WHERE id = ?");
        up.bind(1, branchId);
        up.exec();
        if (target && target == targetTip)
            history_detail::finishPendingRedoTip(db, *target);
        bool upgradedCheckpoint = false;
        if (history_detail::upgradeBuiltinRangesForCheckpoint(store_, true)) {
            if (!reset && access != StoredRestore::SessionReloadPrepared) {
                r.sessionReloadRequired = true;
                r.error = "stored history point requires a prepared document reload";
                r.opsApplied = 0;
                return r;
            }
            r.sessionReloadRequired = true;
            upgradedCheckpoint = true;
            target = head();
            pending.reset();
        }
        history_detail::syncCurrentRoot(store_);
        freeze::validate(store_);
        std::optional<detail::AppliedBatchBuilder> upgradedApplied;
        if (upgradedCheckpoint && !reset)
            upgradedApplied.emplace(store_, AppliedBatchKind::ReplayBaseReset, here);
        auto delivery = finishApplied(upgradedApplied ? *upgradedApplied : applied, store_, target);
        history_detail::recordPendingRedoTip(db, pending);
        txn.commit();
        freeze::remember(store_);
        r.ok = true;
        delivery.publish();
        return r;
    } catch (const std::exception& e) {
        r.error = e.what();
        r.opsApplied = 0;
        return r;
    }
}

// ---------------------------------------------------------------------------
// Snapshots -- ADR-0128
// ---------------------------------------------------------------------------

std::string History::defaultSnapshotName(const std::string& projectName,
                                         std::int64_t utcMicros, int utcOffsetMinutes) {
    constexpr std::int64_t kMicrosPerMinute = 60'000'000;
    // Floor division: a time before 1970 still lands on the right minute.
    std::int64_t minutes = utcMicros / kMicrosPerMinute;
    if (utcMicros % kMicrosPerMinute < 0) --minutes;
    minutes += utcOffsetMinutes;
    std::int64_t days = minutes / 1440;
    std::int64_t inDay = minutes % 1440;
    if (inDay < 0) { inDay += 1440; --days; }

    std::int64_t y = 0;
    int m = 0, d = 0;
    civilFromDays(days, y, m, d);
    char when[40];
    std::snprintf(when, sizeof when, "%04lld-%02d-%02d %02d:%02d",
                  static_cast<long long>(y), m, d, static_cast<int>(inDay / 60),
                  static_cast<int>(inDay % 60));
    return (projectName.empty() ? std::string("Untitled") : projectName) + " " + when;
}

History::SnapshotResult History::takeSnapshot(const std::string &name, std::int64_t createdUtc,
                                              int utcOffsetMinutes, bool automatic,
                                              const HistorySnapshotPolicy &policy,
                                              const plugin_editor_save::Image* openEditors,
                                              const RackAutoSelect* rackAutoSelect) {
    SnapshotResult r;
    if (!mutationAllowed(store_, r.error)) return r;
    if (store_.readOnly()) { r.error = "project is open read-only"; return r; }
    try {
        auto& db = store_.db();
        SQLite::Transaction transaction(db, SQLite::TransactionBehavior::IMMEDIATE);
        r.name = name;
        if (r.name.empty()) {
            SQLite::Statement pn(db, "SELECT name FROM project WHERE id = 1");
            r.name = defaultSnapshotName(pn.executeStep() ? pn.getColumn(0).getString()
                                                          : std::string{},
                                         createdUtc, utcOffsetMinutes);
        }
        if (!history_detail::trimSnapshots(db, history_detail::snapshotLimit(policy), 1, std::nullopt,
                                           r.error))
            return r;
        SQLite::Statement st(db,
            "INSERT INTO history_snapshots(name, op_seq, branch_id, created_utc, auto) "
            "VALUES (?,?,?,?,?)");
        st.bind(1, r.name);
        if (const auto h = head()) st.bind(2, *h); else st.bind(2);
        st.bind(3, journal_.currentBranchId());
        st.bind(4, createdUtc);
        st.bind(5, automatic ? 1 : 0);
        st.exec();
        r.id = db.getLastInsertRowid();
        if (openEditors && !automatic) plugin_editor_save::bookmark(db, r.id, *openEditors);
        if (rackAutoSelect && !automatic) rackAutoSelect->write(db);
        transaction.commit();
        r.ok = true;
    } catch (const std::exception& e) {
        r.error = e.what();
    }
    return r;
}

History::Result History::removeSnapshot(std::int64_t id) {
    Result result;
    if (!mutationAllowed(store_, result.error)) return result;
    if (store_.readOnly()) {
        result.error = "project is open read-only";
        return result;
    }
    try {
        auto &db = store_.db();
        SQLite::Transaction transaction(db, SQLite::TransactionBehavior::IMMEDIATE);
        SQLite::Statement remove(db, "DELETE FROM history_snapshots WHERE id=?");
        remove.bind(1, id);
        if (remove.exec() != 1) {
            result.error = "no such snapshot";
            return result;
        }
        history_detail::clearDailyReference(db, id);
        plugin_editor_save::discardSnapshot(db, id);
        transaction.commit();
        result.ok = true;
    } catch (const std::exception &error) {
        result.error = error.what();
    }
    return result;
}

History::Result History::dropBranch(std::int64_t branchId) {
    Result result;
    if (!mutationAllowed(store_, result.error)) return result;
    if (store_.readOnly()) {
        result.error = "project is open read-only";
        return result;
    }
    try {
        auto &db = store_.db();
        SQLite::Transaction transaction(db, SQLite::TransactionBehavior::IMMEDIATE);
        const auto key = "history.dropped_branch." + std::to_string(branchId);
        SQLite::Statement find(db, "SELECT head_seq FROM op_branches WHERE id=? AND is_current=0 AND "
                                   "NOT EXISTS(SELECT 1 FROM adi_meta WHERE key=?)");
        find.bind(1, branchId);
        find.bind(2, key);
        if (!find.executeStep()) {
            result.error = "that saved branch is unavailable or current";
            return result;
        }
        std::optional<std::int64_t> tip;
        if (!find.getColumn(0).isNull()) tip = find.getColumn(0).getInt64();
        find.reset();
        // Keep the branch id as provenance for any snapshots taken while it was
        // current. The dropped line has no live head or retained state of its own.
        SQLite::Statement mark(db, "INSERT INTO adi_meta(key,value) VALUES(?,?)");
        mark.bind(1, key);
        if (tip) mark.bind(2, std::to_string(*tip)); else mark.bind(2);
        mark.exec();
        SQLite::Statement release(db, "UPDATE op_branches SET head_seq=NULL WHERE id=?");
        release.bind(1, branchId);
        release.exec();
        SQLite::Statement state(db, "DELETE FROM adi_meta WHERE key=?");
        state.bind(1, "history.kept_redo." + std::to_string(branchId));
        state.exec();
        if (tip) {
            // Delete only this line's exclusive ancestry. Other branch heads,
            // snapshots, the opening point and the live Redo line remain reachable.
            const auto live = tipOf(db, head());
            const auto opening = store_.openingHistory();
            SQLite::Statement prune(db,
                "WITH RECURSIVE dropped(seq) AS (SELECT ?1 UNION SELECT o.parent_seq FROM ops o "
                "JOIN dropped d ON d.seq=o.seq WHERE o.parent_seq IS NOT NULL), kept(seq) AS ("
                "SELECT ?2 UNION SELECT ?3 UNION SELECT head_seq FROM op_branches "
                "UNION SELECT op_seq FROM history_snapshots UNION SELECT base_seq FROM history_checkpoint "
                "UNION SELECT o.seq FROM ops o WHERE o.seq<>?1 AND o.tags<>'ephemeral' AND "
                "NOT EXISTS(SELECT 1 FROM ops c WHERE c.parent_seq=o.seq) "
                "UNION SELECT o.parent_seq FROM ops o JOIN kept k ON k.seq=o.seq WHERE o.parent_seq IS NOT NULL) "
                "DELETE FROM ops WHERE op_type<>'history.root' AND seq IN (SELECT seq FROM dropped EXCEPT SELECT seq FROM kept)");
            prune.bind(1, *tip);
            if (live) prune.bind(2, *live); else prune.bind(2);
            if (opening && opening->seq) prune.bind(3, *opening->seq); else prune.bind(3);
            prune.exec();
            db.exec("DELETE FROM agent_requests WHERE NOT EXISTS(SELECT 1 FROM ops WHERE ops.txn_id=agent_requests.txn_id)");
        }
        history_detail::pruneCheckpointContent(db, [] {});
        transaction.commit();
        result.ok = true;
    } catch (const std::exception &error) {
        result.error = error.what();
    }
    return result;
}

History::Result History::renameSnapshot(std::int64_t snapshotId, const std::string& newName) {
    Result r;
    if (!mutationAllowed(store_, r.error)) return r;
    if (store_.readOnly()) { r.error = "project is open read-only"; return r; }
    if (newName.empty()) { r.error = "a snapshot name cannot be empty"; return r; }
    try {
        SQLite::Statement st(store_.db(), "UPDATE history_snapshots SET name = ?,auto=0 WHERE id = ?");
        st.bind(1, newName);
        st.bind(2, snapshotId);
        if (st.exec() == 0) { r.error = "no such snapshot"; return r; }
        r.ok = true;
    } catch (const std::exception& e) {
        r.error = e.what();
    }
    return r;
}

std::vector<History::Snapshot> History::listSnapshots() const {
    std::vector<Snapshot> out;
    try {
        SQLite::Statement st(store_.db(),
            "SELECT id, name, op_seq, branch_id, created_utc, auto FROM history_snapshots "
            "ORDER BY created_utc, id");
        while (st.executeStep()) {
            Snapshot s;
            s.id = st.getColumn(0).getInt64();
            s.name = st.getColumn(1).getString();
            if (!st.getColumn(2).isNull()) s.opSeq = st.getColumn(2).getInt64();
            s.branchId = st.getColumn(3).getInt64();
            s.createdUtc = st.getColumn(4).getInt64();
            s.automatic = st.getColumn(5).getInt() != 0;
            if (s.opSeq)
                s.storedStateHash = history_detail::storedRootHash(store_.db(), *s.opSeq);
            out.push_back(std::move(s));
        }
    } catch (const std::exception&) {
        // A file older than 1.3 has no history_snapshots table: no snapshots.
    }
    return out;
}

History::Result History::revertToSnapshot(std::int64_t snapshotId, std::int64_t nowUtc,
                                          StoredRestore access) {
    Result r;
    if (!mutationAllowed(store_, r.error)) return r;
    auto navigation = gesture::detail::beginNavigation(store_);
    if (!navigation.status.ok()) { r.error = navigation.status.message; return r; }
    if (store_.readOnly()) { r.error = "project is open read-only"; return r; }

    auto& db = store_.db();
    try {
        SQLite::Transaction txn(db, SQLite::TransactionBehavior::IMMEDIATE);
        SQLite::Statement look(db, "SELECT name, op_seq FROM history_snapshots WHERE id = ?");
        look.bind(1, snapshotId);
        if (!look.executeStep()) { r.error = "no such snapshot"; return r; }
        const std::string name = look.getColumn(0).getString();
        std::optional<std::int64_t> target;
        if (!look.getColumn(1).isNull()) target = look.getColumn(1).getInt64();

        const auto here = head();
        const bool hasEditorState = plugin_editor_save::hasSnapshot(db, snapshotId);
        const bool reset = hasEditorState || requiresReloadBetween(db, here, target);
        r.sessionReloadRequired = reset;
        if (reset && access != StoredRestore::SessionReloadPrepared) {
            r.error = "stored history point requires a prepared document reload";
            return r;
        }
        if (here == target) {
            if (hasEditorState) {
                plugin_editor_save::activateSnapshot(db, snapshotId);
                txn.commit();
            }
            r.ok = true;
            return r;
        }

        OpContext ctx{store_, db};
        detail::AppliedBatchBuilder applied(
            store_, (reset ? AppliedBatchKind::ReplayBaseReset : AppliedBatchKind::SnapshotRevert),
            here);

        // ADR-0128 d2: nothing is lost by clicking. The line the head is on
        // may run past the head (undone work still redoable); its TIP is what
        // must stay reachable. It already is if another branch holds it, or if
        // it is where redo from the snapshot leads -- the next commit from there
        // forks it off exactly as it would after an undo (SPEC 8.2). Otherwise
        // the current branch's head is about to leave it, so name it now.
        const auto tip = tipOf(db, here);
        const auto targetTip =
            (tip && history_detail::isAncestorOf(db, target, tip)) ? tip : tipOf(db, target);
        auto pending = history_detail::capturePendingRedoTip(
            store_, targetTip && target != targetTip ? targetTip : std::nullopt,
            here == targetTip);
        if (tip && tip != targetTip)
            keepBranchTip(store_, here, *tip, "before revert to '" + name + "'", nowUtc);

        std::string err;
        if (!moveBetween(ctx, here, target, r.opsApplied, err, reset ? nullptr : &applied)) {
            r.error = err;
            r.opsApplied = 0;
            return r;   // rolls back, the preserved branch row included
        }
        if (!journal_.writeHeadSeq(target)) {
            r.error = "could not move the undo head";
            r.opsApplied = 0;
            return r;
        }
        if (hasEditorState) plugin_editor_save::activateSnapshot(db, snapshotId);
        if (target && target == targetTip)
            history_detail::finishPendingRedoTip(db, *target);
        bool upgradedCheckpoint = false;
        if (history_detail::upgradeBuiltinRangesForCheckpoint(store_, true)) {
            if (!reset && access != StoredRestore::SessionReloadPrepared) {
                r.sessionReloadRequired = true;
                r.error = "stored history point requires a prepared document reload";
                r.opsApplied = 0;
                return r;
            }
            r.sessionReloadRequired = true;
            upgradedCheckpoint = true;
            target = head();
            pending.reset();
        }
        freeze::validate(store_);
        std::optional<detail::AppliedBatchBuilder> upgradedApplied;
        if (upgradedCheckpoint && !reset)
            upgradedApplied.emplace(store_, AppliedBatchKind::ReplayBaseReset, here);
        auto delivery = finishApplied(upgradedApplied ? *upgradedApplied : applied, store_, target);
        history_detail::recordPendingRedoTip(db, pending);
        txn.commit();
        freeze::remember(store_);
        r.ok = true;
        delivery.publish();
        return r;
    } catch (const std::exception& e) {
        r.error = e.what();
        r.opsApplied = 0;
        return r;
    }
}

}  // namespace adi

namespace adi {
namespace history_detail {
Payload checkpointAt(Store &store, std::optional<std::int64_t> seq) {
    auto &db = store.db();
    // A move across stored baselines installs a checkpoint, which turns
    // defer_foreign_keys on. SQLite clears that flag only when the OUTERMOST
    // transaction ends; ROLLBACK TO restores the deferred-violation counters
    // but not the flag. Unrestored, it outlived this rolled-back probe and
    // deferred every FK check (RESTRICT included) for the rest of the edit's
    // commit. Restore it right after ROLLBACK TO, as validatedContent does:
    // the counters are then back at their entry values, so nothing pending is
    // erased.
    const bool deferred = db.execAndGet("PRAGMA defer_foreign_keys").getInt() != 0;
    const auto restore = [&] {
        db.exec("ROLLBACK TO adi_history_checkpoint");
        db.exec("RELEASE adi_history_checkpoint");
        if (!deferred)
            db.exec("PRAGMA defer_foreign_keys=OFF");
    };
    db.exec("SAVEPOINT adi_history_checkpoint");
    try {
        OpContext ctx{store, db};
        int applied = 0;
        std::string error;
        if (!moveBetween(ctx, OpJournal(store).headSeq(), seq, applied, error))
            throw std::runtime_error(error);
        auto state = checkpointState(store);
        restore();
        return state;
    } catch (...) {
        restore();
        throw;
    }
}
} // namespace history_detail
UndoCompactionResult History::setUndoRetentionPolicy(const UndoRetentionPolicy &policy) {
    UndoCompactionResult result;
    if (!mutationAllowed(store_, result.error)) return result;
    if (store_.readOnly()) {
        result.error = "project is open read-only";
        return result;
    }
    try {
        {
            SQLite::Transaction transaction(store_.db(), SQLite::TransactionBehavior::IMMEDIATE);
            history_detail::writeUndoPolicy(store_.db(), policy);
            result = history_detail::compactUndo(store_, policy);
            if (result.ok)
                transaction.commit();
        }
        if (result.ok && !store_.transportActive())
            history_detail::reclaimDatabasePages(store_);
    } catch (const std::exception &error) {
        result.ok = false;
        result.error = error.what();
    }
    return result;
}
UndoCompactionResult History::compactUndo() {
    UndoCompactionResult result;
    if (!mutationAllowed(store_, result.error)) return result;
    if (store_.readOnly()) {
        result.error = "project is open read-only";
        return result;
    }
    try {
        SQLite::Transaction transaction(store_.db(), SQLite::TransactionBehavior::IMMEDIATE);
        result = history_detail::compactUndo(store_, history_detail::undoPolicy(store_.db()));
        if (result.ok)
            transaction.commit();
    } catch (const std::exception &error) {
        result.ok = false;
        result.error = error.what();
    }
    return result;
}
namespace {
History::ReplayBaseResult restoreReplayPoint(const Store &source, Store &target, bool current,
                                             std::optional<std::int64_t> point) {
    History::ReplayBaseResult result;
    if (!mutationAllowed(target, result.error)) return result;
    auto navigation = gesture::detail::beginNavigation(target);
    if (!navigation.status.ok()) { result.error = navigation.status.message; return result; }
    if (!appliedSource(source).alive()) { result.error = "source project is closed"; return result; }
    if (target.readOnly()) {
        result.error = "target is open read-only";
        return result;
    }
    try {
        if (&source == &target)
            throw std::runtime_error("replay target must be a different project");
        SQLite::Transaction transaction(target.db(), SQLite::TransactionBehavior::IMMEDIATE);
        detail::AppliedBatchBuilder applied(target, AppliedBatchKind::ReplayBaseReset,
                                             OpJournal(target).headSeq());
        std::optional<detail::PreparedAppliedDelivery> delivery;
        if (OpJournal(target).count() != 0)
            throw std::runtime_error("replay target journal is not empty");
        auto &sourceDb = const_cast<SQLite::Database &>(source.db());
        const auto sourceHead = OpJournal(const_cast<Store &>(source)).headSeq();
        if (current)
            point = sourceHead;
        std::vector<std::int64_t> line;
        std::string chainError;
        if (!parentChainOf(sourceDb, point, line, chainError))
            throw std::runtime_error(chainError);
        const bool roots = history_detail::hasStoredRoots(sourceDb);
        std::optional<Payload> state;
        if (roots) {
            result.baseSeq = history_detail::rootForPoint(sourceDb, point);
            state = history_detail::readCheckpointContent(
                sourceDb, *history_detail::storedRootHash(sourceDb, result.baseSeq));
            if (result.baseSeq == history_detail::rootForPoint(sourceDb, sourceHead)) {
                SQLite::Statement compatibility(
                    sourceDb, "SELECT base_seq,state FROM history_checkpoint WHERE id=1");
                std::string error;
                if (!compatibility.executeStep() ||
                    compatibility.getColumn(0).getInt64() != result.baseSeq)
                    throw std::runtime_error("replay checkpoint baseline mismatch");
                const auto legacy = decodeFromLog(blobOf(compatibility.getColumn(1)), error);
                if (!legacy || *legacy != *state)
                    throw std::runtime_error("replay checkpoint content mismatch");
            }
        } else {
            SQLite::Statement row(sourceDb,
                                  "SELECT base_seq,state FROM history_checkpoint WHERE id=1");
            if (row.executeStep()) {
                std::string error;
                state = decodeFromLog(blobOf(row.getColumn(1)), error);
                if (!state)
                    throw std::runtime_error("invalid history checkpoint: " + error);
                result.baseSeq = row.getColumn(0).getInt64();
            }
        }
        if (state && !point)
            throw std::runtime_error("snapshot precedes the available replay baseline");
        std::set<std::string> restoreHashes;
        SQLite::Statement opMeta(sourceDb,
            "SELECT op_type, CASE WHEN op_type = ? THEN payload ELSE NULL END FROM ops WHERE seq = ?");
        opMeta.bind(1, std::string(history_detail::kRestoreRedoOp));
        for (std::size_t i = line.size(); i-- > 0;) {
            if (line[i] != result.baseSeq) {
                opMeta.reset();
                opMeta.bind(2, line[i]);
                if (!opMeta.executeStep())
                    throw std::runtime_error("op " + std::to_string(line[i]) + " is not in the log");
                const auto opType = opMeta.getColumn(0).getString();
                if (opType == "history.root")
                    throw std::runtime_error("unexpected replay baseline");
                if (opType == history_detail::kRestoreRedoOp) {
                    std::string error;
                    const auto payload = decodeFromLog(blobOf(opMeta.getColumn(1)), error);
                    if (!payload)
                        throw std::runtime_error("invalid recorded restore state: " + error);
                    restoreHashes.insert(payload->at("state_hash").get<std::string>());
                }
                result.retainedSeqs.push_back(line[i]);
            }
        }
        opMeta.reset();
        for (const auto& hash : restoreHashes)
            history_detail::copyHistoryRestoreState(sourceDb, target.db(), hash);
        if (state) {
            history_detail::copyCheckpointPools(source, target);
            history_detail::installCheckpoint(target, *state, true);
            delivery = finishApplied(applied, target, OpJournal(target).headSeq());
        }
        transaction.commit();
        result.ok = true;
        if (delivery) delivery->publish();
    } catch (const std::exception &error) {
        result.error = error.what();
    }
    return result;
}
} // namespace
History::ReplayBaseResult History::restoreReplayBase(const Store &source, Store &target) {
    return restoreReplayPoint(source, target, true, std::nullopt);
}
History::ReplayBaseResult History::restoreStoredSnapshot(const Store &source, std::int64_t id,
                                                         Store &target) {
    ReplayBaseResult result;
    if (!appliedSource(source).alive()) {
        result.error = "source project is closed";
        return result;
    }
    try {
        SQLite::Statement row(const_cast<SQLite::Database &>(source.db()),
                              "SELECT s.op_seq,r.seq FROM history_snapshots s LEFT JOIN "
                              "history_roots r ON r.seq=s.op_seq WHERE s.id=?");
        row.bind(1, id);
        if (!row.executeStep())
            throw std::runtime_error("no such snapshot");
        if (row.getColumn(1).isNull())
            throw std::runtime_error("snapshot is still in stepwise history");
        std::optional<std::int64_t> point;
        if (!row.getColumn(0).isNull())
            point = row.getColumn(0).getInt64();
        return restoreReplayPoint(source, target, false, point);
    } catch (const std::exception &error) {
        result.error = error.what();
        return result;
    }
}
} // namespace adi
