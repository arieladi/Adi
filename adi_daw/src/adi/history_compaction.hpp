// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
namespace adi {
struct UndoRetentionPolicy {
    std::int64_t maxTransactions = 2000;
    std::int64_t maxBytes = 1000000000;
    bool collaboration = false;
    // A contiguous acknowledgement of ALL local journal seqs through this point.
    // Missing in collaboration mode protects the entire log.
    std::optional<std::int64_t> uploadedThroughSeq;
};
struct UndoRetentionStatus {
    std::int64_t maxTransactions = 0, maxBytes = 0;
    std::int64_t transactions = 0, bytes = 0;
    std::int64_t protectedTransactions = 0, protectedBytes = 0;
    bool stepBoundary = false, byteBoundary = false;
    [[nodiscard]] bool stepLimit() const noexcept { return transactions > maxTransactions; }
    [[nodiscard]] bool byteLimit() const noexcept { return bytes > maxBytes; }
    [[nodiscard]] bool protectedOverBudget() const noexcept {
        return protectedTransactions > maxTransactions || protectedBytes > maxBytes;
    }
};
struct UndoCompactionResult {
    bool ok = false, protectedHistory = false;
    std::int64_t baseSeq = 0, transactions = 0, bytes = 0, removedOps = 0;
    std::string error;
    UndoRetentionStatus retention;
};
namespace history_detail {
// Called only inside the owner's SQLite transaction; never from audio.
UndoRetentionPolicy undoPolicy(SQLite::Database &);
bool undoDefinitelyWithinBudget(SQLite::Database &, const UndoRetentionPolicy &);
UndoRetentionStatus undoRetentionStatus(SQLite::Database &, std::int64_t baseSeq);
void writeUndoPolicy(SQLite::Database &, const UndoRetentionPolicy &);
UndoCompactionResult compactUndo(Store &, const UndoRetentionPolicy &);
// Isolate optional retention work from an existing edit transaction.
UndoCompactionResult tryCompactUndo(Store &);
// SC-170 (DF-E143): reclaim freed database pages and truncate WAL after compaction commits.
// Must be called outside a transaction; best-effort and never blocks on concurrent readers.
// SC-170: rewrites the .adi file with VACUUM only when stopped (not playing/recording),
// outside any active transaction, and at least 25% of the file AND 4 MiB are free.
// Called only on song close and when the director changes the undo limit.
void reclaimDatabasePages(Store &) noexcept;
// Content-addressed typed rows, used by the current checkpoint and stored states.
std::string storeCheckpointContent(SQLite::Database &, const Payload &);
Payload readCheckpointContent(SQLite::Database &, const std::string &);
Payload checkpointState(Store &);
Payload checkpointAt(Store &, std::optional<std::int64_t> seq);
void installCheckpoint(Store &, const Payload &, bool preserveContentPools = false);
// Convert a legacy recorded state inside the caller's transaction. A history
// jump also needs a fresh baseline for subsequent edits on that line.
bool upgradeBuiltinRangesForCheckpoint(Store &, bool navigating = false);
void copyCheckpointPools(const Store &, Store &);
} // namespace history_detail
} // namespace adi
