// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/history.hpp"
#include "adi/history_compaction.hpp"
#include "adi/history_content.hpp"
#include "adi/history_policy.hpp"
#include "adi/history_roots.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
namespace adi::history_detail {
namespace {
constexpr auto undoRowBytes =
    "COALESCE(length(payload),0)+COALESCE(length(inverse),0)+COALESCE(length(sel_before),0)+"
    "length(CAST(actor AS BLOB))+length(CAST(actor_detail AS BLOB))+length(CAST(op_type AS BLOB))+"
    "length(CAST(target_kind AS BLOB))+length(CAST(label AS BLOB))+length(CAST(tags AS BLOB))+80";
constexpr auto undoRowsFilter = " FROM ops WHERE tags<>'ephemeral' AND op_type<>'history.root' AND seq<>";
constexpr auto protectedMetadataBytes =
    "COALESCE((SELECT SUM(length(CAST(name AS BLOB))+40) FROM history_snapshots WHERE auto=0),0)+"
    "COALESCE((SELECT SUM(length(CAST(name AS BLOB))+40) FROM op_branches b WHERE is_current=0 "
    "AND NOT EXISTS(SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || b.id)),0)";
// SC-170: the plug-in states (state_blobs) the song itself does not hold. Only the history holds them
// (or nothing does), so they count toward its size cap. length(data), not size_bytes: a column after
// a large blob is read through the blob's overflow pages.
constexpr auto historyStateBlobBytes =
    "COALESCE((SELECT SUM(length(data)) FROM state_blobs WHERE hash_blake3 NOT IN "
    "(SELECT state_hash FROM plugin_state)),0)";

struct UndoRow {
    std::int64_t seq, txn, bytes;
    std::optional<std::int64_t> parent;
};

std::vector<UndoRow> undoRows(SQLite::Database &db, std::int64_t legacyBase) {
    SQLite::Statement query(db, std::string("SELECT seq,txn_id,") + undoRowBytes + ",parent_seq" +
                                undoRowsFilter + "? ORDER BY seq");
    query.bind(1, legacyBase);
    std::vector<UndoRow> rows;
    while (query.executeStep()) {
        UndoRow row{query.getColumn(0).getInt64(), query.getColumn(1).getInt64(), query.getColumn(2).getInt64(), {}};
        if (!query.getColumn(3).isNull()) row.parent = query.getColumn(3).getInt64();
        rows.push_back(row);
    }
    return rows;
}

constexpr auto protectedPoints =
    "WITH RECURSIVE branch_path(seq) AS ("
    "SELECT head_seq FROM op_branches WHERE is_current=0 AND head_seq IS NOT NULL "
    "UNION SELECT o.parent_seq FROM ops o JOIN branch_path p ON p.seq=o.seq WHERE o.parent_seq IS NOT NULL), "
    "protected_points(seq) AS (SELECT seq FROM branch_path UNION SELECT op_seq FROM history_snapshots WHERE auto=0) ";

std::set<std::int64_t> protectedGroups(SQLite::Database &db) {
    SQLite::Statement query(db, std::string(protectedPoints) +
        "SELECT DISTINCT o.txn_id FROM branch_path p JOIN ops o ON o.seq=p.seq WHERE o.op_type<>'history.root'");
    std::set<std::int64_t> result;
    while (query.executeStep()) result.insert(query.getColumn(0).getInt64());
    return result;
}

std::vector<std::byte> bytesOf(const SQLite::Column &column) {
    std::vector<std::byte> bytes;
    if (column.getBytes() > 0) {
        const auto *data = static_cast<const std::byte *>(column.getBlob());
        bytes.assign(data, data + column.getBytes());
    }
    return bytes;
}

// SC-170: every state hash of `wanted` that `column` names. A hash is 64 lowercase hex characters,
// stored as text inside an op's or a stored row's CBOR; every 64-character window of a longer hex run
// is tried, so a hash next to a hex-looking byte is still found (it can only keep more, never less).
template <class Wanted>
void namedHashes(const SQLite::Column &column, const Wanted &wanted, std::set<std::string> &out) {
    if (wanted.empty() || column.isNull())
        return;
    const auto *data = static_cast<const char *>(column.getBlob());
    const auto size = static_cast<std::size_t>(column.getBytes());
    std::size_t run = 0;
    for (std::size_t i = 0; i < size; ++i) {
        const char c = data[i];
        run = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ? run + 1 : 0;
        if (run >= 64) {
            std::string candidate(data + i - 63, 64);
            if (wanted.contains(candidate))
                out.insert(std::move(candidate));
        }
    }
}

struct CheckpointBytes {
    struct Object {
        std::int64_t bytes = 0;
        std::size_t references = 0;
        bool protectedState = false;
    };
    struct Manifest {
        Object object;
        std::set<std::string> rows;
    };
    std::int64_t all = 0, protectedOnly = 0;
    std::map<std::string, Manifest> manifests;
    std::map<std::string, Object> rows;
    std::map<std::int64_t, std::set<std::string>> byTransaction;
    // SC-170: plug-in states only the history holds, and the Undo steps that hold each.
    std::map<std::string, Object> blobs;
    std::map<std::int64_t, std::set<std::string>> blobsByTransaction;

    // A candidate only releases its edges. A saved point, other restore or
    // another manifest may still require the exact same immutable bytes.
    std::int64_t releaseTransaction(std::int64_t txn) {
        std::int64_t reclaimed = 0;
        if (const auto found = byTransaction.find(txn); found != byTransaction.end()) {
            for (const auto &hash : found->second) {
                auto &manifest = manifests.at(hash);
                if (--manifest.object.references != 0) continue;
                reclaimed += manifest.object.bytes;
                for (const auto &rowHash : manifest.rows) {
                    auto &row = rows.at(rowHash);
                    if (--row.references == 0) reclaimed += row.bytes;
                }
            }
            byTransaction.erase(found);
        }
        if (const auto held = blobsByTransaction.find(txn); held != blobsByTransaction.end()) {
            for (const auto &hash : held->second) {
                auto &blob = blobs.at(hash);
                if (--blob.references == 0) reclaimed += blob.bytes;
            }
            blobsByTransaction.erase(held);
        }
        return reclaimed;
    }
};

CheckpointBytes checkpointBytes(SQLite::Database &db, const std::set<std::int64_t> &protectedTxns) {
    SQLite::Statement references(db, std::string(protectedPoints) +
        "SELECT r.state_hash,1 FROM protected_points p JOIN history_roots r ON r.seq=p.seq "
        "UNION SELECT r.state_hash,1 FROM protected_points p JOIN history_origin_root o ON p.seq IS NULL "
        "JOIN history_roots r ON r.seq=o.root_seq "
        "UNION SELECT a.value,1 FROM adi_meta a JOIN op_branches b ON a.key='history.kept_redo.' || b.id "
        "UNION SELECT a.value,0 FROM adi_meta a JOIN ops o ON a.key='history.pending_redo.' || o.seq "
        "WHERE o.op_type<>'history.root'");
    CheckpointBytes result;
    while (references.executeStep()) {
        auto &object = result.manifests[references.getColumn(0).getString()].object;
        ++object.references;
        object.protectedState = object.protectedState || references.getColumn(1).getInt() != 0;
    }
    // A restored line is also reachable from its Undo entry after its original branch was dropped.
    SQLite::Statement restores(db, "SELECT txn_id,payload,inverse FROM ops WHERE op_type='history.restoreState'");
    while (restores.executeStep()) {
        const auto txn = restores.getColumn(0).getInt64();
        const bool protectedStep = protectedTxns.contains(txn);
        for (int column : {1, 2}) {
            std::string error;
            const auto edge = decodeFromLog(bytesOf(restores.getColumn(column)), error);
            if (!edge) throw std::runtime_error("invalid stored history restore edge: " + error);
            const auto hash = edge->at("state_hash").get<std::string>();
            auto &object = result.manifests[hash].object;
            if (result.byTransaction[txn].insert(hash).second) ++object.references;
            object.protectedState = object.protectedState || protectedStep;
        }
    }
    const auto metadata = db.execAndGet(std::string("SELECT ") + protectedMetadataBytes).getInt64();
    result.all = result.protectedOnly = metadata;
    SQLite::Statement manifest(db, "SELECT data FROM history_state_manifests WHERE hash=?");
    for (auto &[hash, content] : result.manifests) {
        manifest.reset();
        manifest.bind(1, hash);
        if (!manifest.executeStep()) throw std::runtime_error("retained history manifest is missing");
        const auto encoded = bytesOf(manifest.getColumn(0));
        content.object.bytes = static_cast<std::int64_t>(encoded.size());
        result.all += content.object.bytes;
        if (content.object.protectedState) result.protectedOnly += content.object.bytes;
        std::string error;
        const auto decoded = decodeFromLog(encoded, error);
        if (!decoded) throw std::runtime_error("invalid retained history manifest: " + error);
        for (const auto &table : decoded->at("tables"))
            for (const auto &rowHash : table.at("row_hashes")) {
                const auto name = rowHash.get<std::string>();
                if (!content.rows.insert(name).second) continue;
                auto &object = result.rows[name];
                ++object.references;
                object.protectedState = object.protectedState || content.object.protectedState;
            }
    }
    SQLite::Statement row(db, "SELECT length(data) FROM history_state_rows WHERE hash=?");
    for (auto &[hash, object] : result.rows) {
        row.reset();
        row.bind(1, hash);
        if (!row.executeStep()) throw std::runtime_error("retained history row is missing");
        object.bytes = row.getColumn(0).getInt64();
        result.all += object.bytes;
        if (object.protectedState) result.protectedOnly += object.bytes;
    }
    // SC-170: a plug-in state only the history holds counts toward the cap. Each Undo step whose ops
    // name it (as the state loaded or the one it replaced) holds it, and pruning the last of them
    // releases it; a root or a passing (ephemeral) op that names it keeps it. A stored state (and the
    // older whole-state checkpoint) keeps its own copy of the pool among its rows, counted with them,
    // so it does not hold this one. A state no op names is not counted.
    SQLite::Statement blobs(db, "SELECT hash_blake3,length(data) FROM state_blobs WHERE hash_blake3 NOT IN "
                                "(SELECT state_hash FROM plugin_state)");
    while (blobs.executeStep())
        result.blobs[blobs.getColumn(0).getString()].bytes = blobs.getColumn(1).getInt64();
    if (result.blobs.empty())
        return result;
    std::set<std::string> pinned;
    SQLite::Statement journal(db, "SELECT txn_id,op_type='history.root' OR tags='ephemeral',payload,inverse,sel_before FROM ops");
    while (journal.executeStep()) {
        std::set<std::string> named;
        for (int column : {2, 3, 4})
            namedHashes(journal.getColumn(column), result.blobs, named);
        if (named.empty())
            continue;
        if (journal.getColumn(1).getInt() != 0) {
            pinned.insert(named.begin(), named.end());
            continue;
        }
        const auto txn = journal.getColumn(0).getInt64();
        for (const auto &hash : named) {
            auto &object = result.blobs.at(hash);
            if (result.blobsByTransaction[txn].insert(hash).second) ++object.references;
            object.protectedState = object.protectedState || protectedTxns.contains(txn);
        }
    }
    for (auto &[hash, object] : result.blobs) {
        if (pinned.contains(hash)) {
            ++object.references;
            object.protectedState = true;
        }
        if (object.references == 0) continue;
        // A state that protected history holds (a step on a kept branch's path, a root, a passing op)
        // cannot be released by pruning, so it is reported as protected and does not drive the pruning:
        // counting it there dropped every unprotected step after one Undo and an edit (SC-170 review).
        if (object.protectedState) {
            result.protectedOnly += object.bytes;
            continue;
        }
        result.all += object.bytes;
    }
    return result;
}

UndoRetentionStatus budgetUsage(const UndoRetentionPolicy &policy, const std::vector<UndoRow> &rows,
                                const std::set<std::int64_t> &protectedTxns,
                                const CheckpointBytes &content) {
    UndoRetentionStatus result;
    result.maxTransactions = policy.maxTransactions;
    result.maxBytes = policy.maxBytes;
    result.protectedBytes = content.protectedOnly;
    result.bytes = content.all;
    std::set<std::int64_t> seen;
    std::optional<std::int64_t> previous;
    for (const auto &row : rows) {
        const auto isProtected = protectedTxns.contains(row.txn);
        if (previous != row.txn) {
            if (!seen.insert(row.txn).second)
                throw std::runtime_error("history transaction is not contiguous");
            previous = row.txn;
            ++result.transactions;
            if (isProtected) ++result.protectedTransactions;
        }
        result.bytes += row.bytes;
        if (isProtected) result.protectedBytes += row.bytes;
    }
    return result;
}

std::string boundaryKey(std::int64_t seq) { return "history.undo.boundary." + std::to_string(seq); }

// Validate the actual canonical row-content restore before discarding any log.
// This also expands an older checkpoint into the current schema/defaults.
std::string validatedContent(Store &store, const Payload &captured) {
    auto &db = store.db();
    const bool deferred = db.execAndGet("PRAGMA defer_foreign_keys").getInt() != 0;
    db.exec("SAVEPOINT adi_validate_history_state");
    try {
        installCheckpoint(store, captured);
        auto normalized = checkpointState(store);
        if (!captured.contains("loop_range"))
            normalized.erase("loop_range");
        db.exec("ROLLBACK TO adi_validate_history_state");
        db.exec("RELEASE adi_validate_history_state");
        if (!deferred)
            db.exec("PRAGMA defer_foreign_keys=OFF");
        const auto hash = storeCheckpointContent(db, normalized);
        db.exec("SAVEPOINT adi_validate_history_content");
        try {
            installCheckpoint(store, readCheckpointContent(db, hash));
            db.exec("ROLLBACK TO adi_validate_history_content");
            db.exec("RELEASE adi_validate_history_content");
            if (!deferred)
                db.exec("PRAGMA defer_foreign_keys=OFF");
        } catch (...) {
            db.exec("ROLLBACK TO adi_validate_history_content");
            db.exec("RELEASE adi_validate_history_content");
            if (!deferred)
                db.exec("PRAGMA defer_foreign_keys=OFF");
            throw;
        }
        return hash;
    } catch (...) {
        // The first validation savepoint may already have been released.
        // Its cleanup is local to that phase; the owner's optional-retention
        // savepoint remains the final atomic rollback boundary.
        try {
            db.exec("ROLLBACK TO adi_validate_history_state");
            db.exec("RELEASE adi_validate_history_state");
        } catch (...) {
        }
        if (!deferred)
            db.exec("PRAGMA defer_foreign_keys=OFF");
        throw;
    }
}
} // namespace
bool undoDefinitelyWithinBudget(SQLite::Database &db, const UndoRetentionPolicy &policy) {
    // SC-1100: Every charged field below occupies space in the same database,
    // including uncheckpointed pages. Add the per-row overhead separately.
    // Bare COUNT(*) counts B-tree cells without decoding the history. Even
    // counting every op as a separate step is often comfortably under budget.
    // A large song, a tight cap or many grouped ops still get the exact check.
    SQLite::Statement bound(db,
        "SELECT (SELECT count(*) FROM ops), page_count * page_size + "
        "40 * ((SELECT count(*) FROM history_snapshots) + (SELECT count(*) FROM op_branches)) "
        "FROM pragma_page_count, pragma_page_size");
    if (bound.executeStep()) {
        const auto rows = bound.getColumn(0).getInt64();
        const auto bytes = bound.getColumn(1).getInt64();
        if (rows <= policy.maxTransactions && bytes > 0 && bytes <= policy.maxBytes &&
            rows <= (policy.maxBytes - bytes) / 80)
            return true;
    }

    // Only the references followed by checkpointBytes can charge stored rows.
    // A baseline alone must not count the history's plug-in states twice.
    SQLite::Statement totals(db, std::string("SELECT COUNT(DISTINCT txn_id),COALESCE(SUM(") +
        undoRowBytes + "),0)+" + protectedMetadataBytes +
        "+CASE WHEN EXISTS(SELECT 1 FROM op_branches WHERE is_current=0 AND head_seq IS NOT NULL)"
        " OR EXISTS(SELECT 1 FROM history_snapshots WHERE auto=0)"
        " OR EXISTS(SELECT 1 FROM adi_meta WHERE key GLOB 'history.kept_redo.*' OR key GLOB 'history.pending_redo.*')"
        " OR EXISTS(SELECT 1 FROM ops WHERE op_type='history.restoreState')"
        " THEN COALESCE((SELECT SUM(length(data)) FROM history_state_manifests),0)"
        "+COALESCE((SELECT SUM(length(data)) FROM history_state_rows),0) ELSE 0 END+" + historyStateBlobBytes +
        undoRowsFilter + "COALESCE((SELECT base_seq FROM history_checkpoint WHERE id=1),0)");
    return totals.executeStep() && totals.getColumn(0).getInt64() <= policy.maxTransactions &&
           totals.getColumn(1).getInt64() <= policy.maxBytes;
}

UndoRetentionStatus undoRetentionStatus(SQLite::Database &db, std::int64_t baseSeq) {
    const auto protectedTxns = protectedGroups(db);
    auto result = budgetUsage(undoPolicy(db), undoRows(db, baseSeq), protectedTxns, checkpointBytes(db, protectedTxns));
    SQLite::Statement boundary(db, "SELECT value FROM adi_meta WHERE key=?");
    boundary.bind(1, boundaryKey(baseSeq));
    if (boundary.executeStep()) {
        const auto label = boundary.getColumn(0).getString();
        result.stepBoundary = label == "steps" || label == "both";
        result.byteBoundary = label == "bytes" || label == "both";
    }
    return result;
}

UndoCompactionResult compactStoredUndo(Store &store, const UndoRetentionPolicy &policy) {
    auto &db = store.db();
    UndoCompactionResult result;
    std::optional<std::int64_t> legacyBase;
    {
        SQLite::Statement row(db, "SELECT base_seq FROM history_checkpoint WHERE id=1");
        if (row.executeStep())
            legacyBase = row.getColumn(0).getInt64();
    }
    result.baseSeq = legacyBase.value_or(0);
    const auto rows = undoRows(db, result.baseSeq);
    const auto protectedTxns = protectedGroups(db);
    auto content = checkpointBytes(db, protectedTxns);
    const auto setUsage = [&](UndoRetentionStatus usage) {
        result.retention = usage;
        result.transactions = usage.transactions;
        result.bytes = usage.bytes;
        result.protectedHistory = usage.stepLimit() || usage.byteLimit() || usage.protectedOverBudget();
    };
    setUsage(budgetUsage(policy, rows, protectedTxns, content));
    if (!result.retention.stepLimit() && !result.retention.byteLimit()) {
        result.ok = true;
        return result;
    }
    const auto stepLimit = result.retention.stepLimit();
    const auto byteLimit = result.retention.byteLimit();
    if (db.execAndGet("SELECT count(*) FROM media_files WHERE embedded<>0").getInt64() != 0 ||
        db.execAndGet("SELECT count(*) FROM media_blobs").getInt64() != 0) {
        result.ok = true;
        result.protectedHistory = true;
        return result;
    }
    const auto lowTransactions = std::max(std::int64_t{1}, policy.maxTransactions * 9 / 10);
    const auto lowBytes = std::max(std::int64_t{1}, policy.maxBytes * 9 / 10);
    const auto upload = policy.collaboration ? policy.uploadedThroughSeq.value_or(0)
                                             : std::numeric_limits<std::int64_t>::max();
    std::int64_t cut = 0;
    std::vector<std::int64_t> prunedTransactions;
    std::set<std::int64_t> removed;
    std::set<std::string> releasedBlobs;
    for (std::size_t i = 0;
         i < rows.size() && (result.transactions > lowTransactions || result.bytes > lowBytes);) {
        const auto txn = rows[i].txn;
        std::size_t end = i;
        std::int64_t bytes = 0;
        while (end < rows.size() && rows[end].txn == txn) {
            bytes += rows[end].bytes;
            ++end;
        }
        if (end == rows.size() || rows[end - 1].seq > upload)
            break;
        if (!protectedTxns.contains(txn)) {
            cut = rows[end - 1].seq;
            prunedTransactions.push_back(txn);
            if (const auto held = content.blobsByTransaction.find(txn); held != content.blobsByTransaction.end())
                releasedBlobs.insert(held->second.begin(), held->second.end());
            for (auto j = i; j < end; ++j) removed.insert(rows[j].seq);
            --result.transactions;
            result.bytes -= bytes + content.releaseTransaction(txn);
        }
        i = end;
    }
    if (cut == 0) {
        result.ok = true;
        return result;
    }
    // The checkpoints keep their sequence numbers, but their incoming edges
    // are removed. Follow the pending line only through retained ops.
    std::map<std::optional<std::int64_t>, std::int64_t> redoChildren;
    std::map<std::int64_t, std::optional<std::int64_t>> retainedParents;
    for (const auto &row : rows)
        if (!removed.contains(row.seq)) {
            redoChildren[row.parent] = row.seq;
            retainedParents[row.seq] = row.parent;
        }
    auto liveTip = OpJournal(store).headSeq();
    if (const auto preferred = activeRedoTip(db); preferred && retainedParents.contains(*preferred)) {
        auto cur = std::optional<std::int64_t>(*preferred);
        for (std::size_t hops = 0; cur && hops <= retainedParents.size(); ++hops) {
            if (cur == liveTip) {
                liveTip = *preferred;
                break;
            }
            const auto it = retainedParents.find(*cur);
            if (it == retainedParents.end()) break;
            cur = it->second;
        }
        if (!liveTip && !cur && !hasStoredRoots(db))
            liveTip = *preferred;
    }
    for (std::size_t hops = 0;; ++hops) {
        const auto child = redoChildren.find(liveTip);
        if (child == redoChildren.end()) break;
        if (hops == redoChildren.size()) throw std::runtime_error("the redo chain loops");
        liveTip = child->second;
    }

    // Name unheld tips the current line can no longer reach after pruning.
    {
        SQLite::Statement tips(db, "SELECT o.seq,o.ts_utc FROM ops o WHERE o.tags<>'ephemeral' AND "
                                   "o.op_type<>'history.root' AND NOT EXISTS(SELECT 1 FROM ops c "
                                   "WHERE c.parent_seq=o.seq AND c.tags<>'ephemeral' AND "
                                   "c.op_type<>'history.root') AND NOT EXISTS(SELECT 1 FROM "
                                   "op_branches b WHERE b.head_seq=o.seq) AND NOT EXISTS(SELECT 1 FROM "
                                   "adi_meta WHERE key GLOB 'history.dropped_branch.*' AND value=CAST(o.seq AS TEXT))");
        std::vector<std::pair<std::int64_t, std::int64_t>> held;
        while (tips.executeStep()) {
            const auto seq = tips.getColumn(0).getInt64();
            if (seq != liveTip) held.emplace_back(seq, tips.getColumn(1).getInt64());
        }
        SQLite::Statement exists(db, "SELECT 1 FROM op_branches WHERE name=? LIMIT 1");
        for (const auto &[seq, time] : held) {
            // A previously named branch may itself have been opened and
            // undone before this cut. Keep its head and give the tip a new name.
            const auto base = "before compaction at " + std::to_string(seq);
            auto name = base;
            for (std::int64_t ordinal = 2;; ++ordinal) {
                exists.reset();
                exists.bind(1, name);
                if (!exists.executeStep()) break;
                name = base + " (" + std::to_string(ordinal) + ")";
            }
            SQLite::Statement branch(db, "INSERT INTO "
                                         "op_branches(name,head_seq,created_utc,is_"
                                         "current,created_by) VALUES(?,?,?,0,'system')");
            branch.bind(1, name);
            branch.bind(2, seq);
            branch.bind(3, time);
            branch.exec();
        }
    }
    std::set<std::int64_t> points;
    bool needsOrigin = false;
    const auto point = [&](std::optional<std::int64_t> seq) {
        if (!seq)
            needsOrigin = true;
        else if (!storedRootHash(db, *seq))
            points.insert(*seq);
    };
    if (legacyBase && !hasStoredRoots(db)) point(legacyBase);
    {
        SQLite::Statement refs(db, "SELECT op_seq FROM history_snapshots WHERE auto=0 "
                                   "UNION SELECT head_seq FROM op_branches b WHERE NOT EXISTS("
                                   "SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || b.id)");
        while (refs.executeStep()) {
            if (refs.getColumn(0).isNull())
                point({});
            else if (removed.contains(refs.getColumn(0).getInt64()))
                point(refs.getColumn(0).getInt64());
        }
    }
    for (const auto &row : rows)
        if (!removed.contains(row.seq) && (!row.parent || removed.contains(*row.parent)))
            point(row.parent);
    const auto opening = store.openingHistory();
    if (opening && (!opening->seq || removed.contains(*opening->seq)))
        point(opening->seq);
    std::map<std::int64_t, std::string> captures;
    std::optional<std::string> originHash;
    auto origin = originRoot(db);
    // No graph mutation until every required state is captured and verified.
    if (needsOrigin && !origin) {
        if (hasStoredRoots(db))
            throw std::runtime_error("history refers to an unavailable origin");
        if (legacyBase)
            throw std::runtime_error("history point precedes its available checkpoint");
        originHash = validatedContent(store, checkpointAt(store, std::nullopt));
    }
    for (const auto seq : points) {
        SQLite::Statement boundary(
            db, "SELECT MAX(seq) FROM ops WHERE txn_id=(SELECT txn_id FROM ops WHERE seq=?) AND "
                "tags<>'ephemeral' AND op_type<>'history.root'");
        boundary.bind(1, seq);
        if (!boundary.executeStep() || boundary.getColumn(0).isNull() ||
            boundary.getColumn(0).getInt64() != seq)
            throw std::runtime_error("stored history point splits a transaction");
        if (legacyBase && seq == *legacyBase && !hasStoredRoots(db)) {
            SQLite::Statement legacy(db, "SELECT state FROM history_checkpoint WHERE id=1");
            legacy.executeStep();
            std::string error;
            const auto state = decodeFromLog(bytesOf(legacy.getColumn(0)), error);
            if (!state)
                throw std::runtime_error("invalid legacy checkpoint: " + error);
            captures.emplace(seq, validatedContent(store, *state));
        } else
            captures.emplace(seq, validatedContent(store, checkpointAt(store, seq)));
    }
    if (originHash) {
        origin = materializeRoot(store, std::nullopt, *originHash);
        SQLite::Statement keep(db, "INSERT INTO history_origin_root(id,root_seq) VALUES(1,?)");
        keep.bind(1, *origin);
        keep.exec();
    }
    for (const auto &[seq, hash] : captures) {
        (void)materializeRoot(store, seq, hash);
        SQLite::Statement why(db, "INSERT INTO adi_meta(key,value) VALUES(?,?) "
                                  "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
        why.bind(1, boundaryKey(seq));
        why.bind(2, stepLimit && byteLimit ? "both" : stepLimit ? "steps" : "bytes");
        why.exec();
    }
    if (origin) {
        SQLite::Statement parents(db, "UPDATE ops SET parent_seq=? WHERE parent_seq IS NULL AND "
                                      "tags<>'ephemeral' AND op_type<>'history.root'");
        parents.bind(1, *origin);
        parents.exec();
        SQLite::Statement snapshots(db, "UPDATE history_snapshots SET op_seq=? "
                                        "WHERE op_seq IS NULL AND auto=0");
        snapshots.bind(1, *origin);
        snapshots.exec();
        SQLite::Statement branches(db, "UPDATE op_branches AS b SET head_seq=? WHERE head_seq IS NULL AND "
                                       "NOT EXISTS(SELECT 1 FROM adi_meta WHERE key='history.dropped_branch.' || b.id)");
        branches.bind(1, *origin);
        branches.exec();
    }
    std::vector<std::int64_t> automatic;
    {
        SQLite::Statement old(db, "SELECT id,op_seq FROM history_snapshots WHERE auto=1");
        while (old.executeStep())
            if (old.getColumn(1).isNull() || removed.contains(old.getColumn(1).getInt64()))
                automatic.push_back(old.getColumn(0).getInt64());
    }
    for (const auto id : automatic) {
        clearDailyReference(db, id);
        SQLite::Statement remove(db, "DELETE FROM history_snapshots WHERE id=?");
        remove.bind(1, id);
        remove.exec();
    }
    // The old compatibility row can reference a boundary being pruned.
    syncCurrentRoot(store);
    SQLite::Statement pruneEphemeral(db, "DELETE FROM ops WHERE seq<=? AND tags='ephemeral'");
    pruneEphemeral.bind(1, cut);
    result.removedOps = pruneEphemeral.exec();
    SQLite::Statement prune(db, "DELETE FROM ops WHERE txn_id=? AND op_type<>'history.root'");
    for (auto id = prunedTransactions.rbegin(); id != prunedTransactions.rend(); ++id) {
        prune.reset();
        prune.bind(1, *id);
        result.removedOps += prune.exec();
    }
    // Roots are metadata, not active edits. Keep every referenced baseline;
    // an unreferenced synthetic maximum stays until a newer edit preserves
    // the monotonic clock floor.
    std::string unused =
        "NOT EXISTS(SELECT 1 FROM ops c WHERE c.parent_seq=o.seq) AND NOT "
        "EXISTS(SELECT 1 FROM history_snapshots s WHERE s.op_seq=o.seq) AND NOT "
        "EXISTS(SELECT 1 FROM op_branches b WHERE b.head_seq=o.seq) AND NOT "
        "EXISTS(SELECT 1 FROM history_checkpoint c WHERE c.base_seq=o.seq)";
    if (opening) {
        const auto openingSeq = opening->seq ? opening->seq : origin;
        if (openingSeq)
            unused += " AND o.seq<>" + std::to_string(*openingSeq);
    }
    db.exec("DELETE FROM history_origin_root WHERE root_seq IN (SELECT o.seq "
            "FROM ops o WHERE " +
            unused + ")");
    db.exec("DELETE FROM ops AS o WHERE op_type='history.root' AND seq<(SELECT "
            "MAX(seq) FROM ops WHERE op_type<>'history.root') AND " +
            unused);
    db.exec("DELETE FROM agent_requests WHERE NOT EXISTS(SELECT 1 FROM ops WHERE "
            "ops.txn_id=agent_requests.txn_id)");
    {
        const auto currentHead = OpJournal(store).headSeq();
        const auto preferred = activeRedoTip(db);
        if (preferred && preferred != currentHead && !isAncestorOf(db, currentHead, preferred)) {
            // The named tip lost its connecting steps. Keep its recorded
            // state on the saved branch instead of choosing it for Redo.
            (void)keepRedoState(store, *preferred, "before compaction", 0);
        }
    }
    pruneCheckpointContent(db, [] {});
    // SC-170: the plug-in states only the pruned steps held go with them (SPEC 7.2 allows it during
    // compaction). One still named by the song or by a retained op stays. A stored state and the older
    // whole-state checkpoint keep their own copy of the pool among their rows, and restoring one puts
    // its states back, so they need not hold these. A file of a newer format minor is left alone: its
    // newer tables may name one.
    if (!releasedBlobs.empty() && store.schemaMinor() <= kSchemaMinor) {
        std::set<std::string> kept;
        SQLite::Statement song(db, "SELECT state_hash FROM plugin_state");
        while (song.executeStep())
            kept.insert(song.getColumn(0).getString());
        SQLite::Statement named(db, "SELECT payload FROM ops UNION ALL SELECT inverse FROM ops UNION ALL "
                                    "SELECT sel_before FROM ops");
        while (named.executeStep())
            namedHashes(named.getColumn(0), releasedBlobs, kept);
        SQLite::Statement collect(db, "DELETE FROM state_blobs WHERE hash_blake3=?");
        for (const auto &hash : releasedBlobs) {
            if (kept.contains(hash))
                continue;
            collect.reset();
            collect.bind(1, hash);
            (void)collect.exec();
        }
    }
    const auto current = rootForPoint(db, OpJournal(store).headSeq());
    result.baseSeq = current;
    setUsage(undoRetentionStatus(db, current));
    result.ok = true;
    return result;
}
} // namespace adi::history_detail
