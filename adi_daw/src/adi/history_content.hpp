// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
#include <functional>
#include <set>
namespace adi::history_detail {
inline constexpr std::string_view kRestoreRedoOp = "history.restoreState";

// Keep the abandoned tip before writing the edit that diverts Redo. The
// caller owns the edit transaction; the probe leaves its working rows alone.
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
void pruneCheckpointContent(SQLite::Database&, const std::function<void()>& checkCancellation);
}
