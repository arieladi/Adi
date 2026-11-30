// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
#include <functional>
#include <set>
namespace adi::history_detail {
inline constexpr std::string_view kRestoreRedoOp = "history.restoreState";

// The owner has already read the manifest blob. Renewed or changed bytes are
// decoded even when the content key was seen earlier in this Store.
[[nodiscard]] std::shared_ptr<const std::vector<std::string>>
checkpointManifestRows(Store &, std::string_view hash, std::span<const std::byte> encoded);

// In the owner's journal transaction, read the still-live tip into memory
// before applying an inverse. Persist it only after the history move succeeds.
struct PendingRedoTip {
    std::int64_t seq;
    Payload state;
};
std::optional<PendingRedoTip> capturePendingRedoTip(Store&, std::optional<std::int64_t> tip);
void recordPendingRedoTip(SQLite::Database&, const std::optional<PendingRedoTip>&);
bool hasPendingRedoTip(SQLite::Database&, std::int64_t tip);
void finishPendingRedoTip(SQLite::Database&, std::int64_t tip);
// Promote the recorded tip when an edit diverts Redo. Older projects can
// still keep the branch pointer when no trustworthy state can be captured.
std::int64_t keepRedoState(Store&, std::int64_t tip, std::string_view name, std::int64_t nowUtc);
std::optional<std::string> keptRedoStateHash(SQLite::Database&, std::int64_t branch);
std::set<std::string> historyRestoreStateHashes(SQLite::Database&);
void copyHistoryRestoreState(SQLite::Database& source, SQLite::Database& target,
                             const std::string& hash);

// Owner transaction: visit a legacy checkpoint's typed state, including media
// absent from the current pool. Rewrites refresh the optional content link.
// Older read-only backups may lack the new main-schema content tables.
void visitCheckpointState(SQLite::Database&,const std::function<bool(Payload&)>&,bool write);
// Owner transaction: remove old objects left behind by rewritten roots.
void pruneCheckpointContent(SQLite::Database&, const std::function<void()>& checkCancellation,
                            Store* memoOwner = nullptr);
}
