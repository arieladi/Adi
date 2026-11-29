// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/media/song_trash.hpp"

namespace SQLite { class Database; }
namespace adi { class Store; }

namespace adi::media {

struct OwnedMediaRevision {
    OwnedMediaRetirement source;
    FileRevision revision;
};

struct MediaRetirementPlan {
    std::vector<OwnedMediaRevision> candidates;
    std::string error;
    explicit operator bool() const noexcept { return error.empty(); }
};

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

// The owner supplies the project metadata key and records receipts from
// managed publishers and the trash mover in the same SQLite transaction.
class MediaRetirementLedger {
public:
    // The raw ledger supports existing unbound records. Store owners bind
    // against the native database before authorizing a file operation.
    explicit MediaRetirementLedger(std::string metadataKey);
    [[nodiscard]] static MediaRetirementLedger forStore(std::string metadataKey, const Store&);
    [[nodiscard]] MediaRetirementLedger forReopenedStore(const Store&) const;
    [[nodiscard]] bool hasNativeAuthority() const noexcept { return authority_.has_value(); }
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
    struct Authority {
        const SQLite::Database* database;
        std::weak_ptr<ProjectFileLease> lease;
        FileIdentity identity;
        std::array<std::int64_t, 2> birth;
    };
    std::string key_;
    std::optional<Authority> authority_;
    void checkAuthority(SQLite::Database&) const;
    void save(SQLite::Database&, const MediaRetirementLedgerState&) const;
};

} // namespace adi::media
