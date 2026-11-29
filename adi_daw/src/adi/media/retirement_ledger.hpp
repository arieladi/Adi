// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/media/retirement_plan.hpp"

namespace SQLite { class Database; }

namespace adi::media {

struct MediaRetirementMoveReceipt {
    OwnedMediaRetirement source;
    std::filesystem::path storedRelativePath;
    FileRevision storedRevision;
    friend bool operator==(const MediaRetirementMoveReceipt&, const MediaRetirementMoveReceipt&) = default;
};

struct MediaRetirementLedgerState {
    std::vector<OwnedMediaRevision> owned;
    std::vector<OwnedMediaRevision> pending;
    std::vector<MediaRetirementMoveReceipt> acknowledged;
};

// A scratch persistence proof. The caller supplies its project metadata key;
// this class does not choose a key or change the schema. A real integration
// must restrict receipt creation to managed publishers and the trash mover.
class MediaRetirementLedger {
public:
    explicit MediaRetirementLedger(std::string metadataKey);
    [[nodiscard]] MediaRetirementLedgerState load(SQLite::Database&) const;

    // All mutations join a caller-owned SQL transaction. A no-clobber
    // publisher's Exists or Failed result cannot claim someone else's bytes.
    [[nodiscard]] bool recordPublication(SQLite::Database&, const OwnedMediaRevision&, const PublishResult&) const;
    void stage(SQLite::Database&, const MediaRetirementPlan&) const;

    // Consume only after block-free reconciliation has verified the mover's
    // receipt. A blocked attempt and a missing/mismatched receipt are retries.
    [[nodiscard]] bool acknowledgeMove(SQLite::Database&, const OwnedMediaRevision&,
                                       const MediaRetirementMoveReceipt&) const;
    // Retire this exact authorization after its verified payload is removed.
    [[nodiscard]] bool forgetRemovedMove(SQLite::Database&, const MediaRetirementMoveReceipt&) const;
private:
    std::string key_;
    void save(SQLite::Database&, const MediaRetirementLedgerState&) const;
};

} // namespace adi::media
