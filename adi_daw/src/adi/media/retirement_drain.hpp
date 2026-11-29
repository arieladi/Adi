// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/media/retirement_ledger.hpp"
#include "adi/media/retirement_plan.hpp"
#include <functional>

namespace adi::media {

struct MediaRetirementDrainResult {
    std::size_t moved = 0;
    std::size_t reconciled = 0;
    std::size_t pending = 0;
    std::vector<std::string> errors;
};

using MediaRetirementInventory = std::function<ReferencedFilesResult(SQLite::Database&, std::stop_token)>;

// Call after the outer Store transaction commits. For each candidate the drain takes
// its own IMMEDIATE transaction, samples the current inventory through that
// connection, then holds the writer lock through move and acknowledgement.
// The inventory and protection callbacks must read without writing or
// controlling the transaction. The caller still serializes job, vault,
// additional project writers and readers beyond the supplied inventories.
// An unacknowledged move is reconciled from a verified vault receipt on retry.
[[nodiscard]] MediaRetirementDrainResult drainMediaRetirement(
    SQLite::Database&, const MediaRetirementLedger&, const std::filesystem::path& songRoot,
    const std::filesystem::path& trashFolder, const MediaRetirementInventory& readCurrent,
    std::span<const MediaReferenceRoot> otherProtectingRoots, const MediaProtectionCheck&,
    std::chrono::sys_seconds now, std::stop_token = {});

} // namespace adi::media
