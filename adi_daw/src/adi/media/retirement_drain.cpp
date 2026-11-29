// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/retirement_drain.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <memory>
#include <optional>
#include <stdexcept>
#include <system_error>

namespace adi::media {
namespace {
namespace fs = std::filesystem;

bool transactionIdle(SQLite::Database& db) {
    auto* handle = db.getHandle();
    return sqlite3_get_autocommit(handle) != 0 && sqlite3_txn_state(handle, nullptr) == SQLITE_TXN_NONE;
}

bool transactionWriting(SQLite::Database& db) {
    auto* handle = db.getHandle();
    return sqlite3_get_autocommit(handle) == 0 && sqlite3_txn_state(handle, "main") == SQLITE_TXN_WRITE;
}

bool sameCandidate(const OwnedMediaRevision& left, const OwnedMediaRevision& right) {
    return left.source.relativePath == right.source.relativePath &&
           left.source.blake3 == right.source.blake3 && left.revision == right.revision;
}

bool absent(const fs::path& path) {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    if (status.type() == fs::file_type::not_found &&
        (!error || error == std::errc::no_such_file_or_directory)) return true;
    if (error) throw fs::filesystem_error("inspect pending media source", path, error);
    return false;
}

struct VerifiedVaultEntry {
    fs::path path;
    FileRevision revision;
    std::shared_ptr<ProjectFileLease> lease;
};

VerifiedVaultEntry findVaultEntry(const fs::path& root, const fs::path& folder,
                                 const OwnedMediaRevision& candidate, std::stop_token stop) {
    const auto listing = detail::listSongTrashForRecovery(root, folder);
    if (!listing.error.empty()) throw std::runtime_error(listing.error);
    std::optional<VerifiedVaultEntry> proof;
    for (const auto& entry : listing.entries) {
        if (stop.stop_requested()) throw std::runtime_error("media retirement cancelled");
        if (entry.source.relativePath != candidate.source.relativePath || entry.source.blake3 != candidate.source.blake3 ||
            entry.sizeBytes != candidate.revision.size) continue;
        std::error_code error;
        const auto current = readFileRevision(entry.storedPath, error);
        if (!current || current->identity != candidate.revision.identity) continue;
        auto lease = ProjectFileLease::openShared(entry.storedPath, error);
        if (!lease) throw fs::filesystem_error("hold retirement receipt", entry.storedPath, error);
        if (lease->identity() != candidate.revision.identity)
            throw std::runtime_error("retirement receipt changed before verification");
        const auto verified = blake3FileWithRevision(entry.storedPath, stop);
        if (!verified.hash || verified.hash.hex != candidate.source.blake3 || verified.revision != current)
            throw std::runtime_error("retirement receipt bytes or revision changed");
        if (proof) throw std::runtime_error("more than one vault entry matches the retired media");
        proof.emplace(VerifiedVaultEntry{entry.storedPath, *current, std::move(lease)});
    }
    if (!proof) throw std::runtime_error("absent media has no verified vault receipt");
    return std::move(*proof);
}

void syncDirectory(const fs::path& path) {
    if (const auto error = detail::syncTrashDirectory(path))
        throw fs::filesystem_error("sync retirement directory", path, error);
}
} // namespace

MediaRetirementDrainResult drainMediaRetirement(SQLite::Database& db, const MediaRetirementLedger& ledger,
                                                const fs::path& songRoot, const fs::path& trashFolder,
                                                const MediaRetirementInventory& readCurrent,
                                                std::span<const MediaReferenceRoot> otherProtectingRoots,
                                                const MediaProtectionCheck& protection,
                                                std::chrono::sys_seconds now, std::stop_token stop) {
    MediaRetirementDrainResult result;
    if (audio::onAudioThread || !transactionIdle(db) || sqlite3_db_readonly(db.getHandle(), "main") != 0) {
        result.errors.emplace_back("media retirement requires an idle writable project off the audio callback");
        return result;
    }
    try {
        const auto ledgerState = ledger.load(db);
        result.pending = ledgerState.pending.size();
        if (ledgerState.pending.empty()) return result;
        if (!readCurrent || !protection) {
            result.errors.emplace_back("media retirement requires a complete protection check");
            return result;
        }
        const auto root = fs::canonical(songRoot);
        const MediaProtectionCheck finalProtection = [&](const OwnedMediaRetirement& source, const fs::path& path) {
            if (stop.stop_requested() || !transactionWriting(db)) return MediaProtection::unknown;
            const auto state = protection(source, path);
            return transactionWriting(db) ? state : MediaProtection::unknown;
        };
        for (const auto& candidate : ledgerState.pending) {
            if (stop.stop_requested()) {
                result.errors.emplace_back("media retirement cancelled");
                break;
            }
            const auto source = root / candidate.source.relativePath;
            try {
                SQLite::Transaction candidateWrite(db, SQLite::TransactionBehavior::IMMEDIATE);
                const auto latest = ledger.load(db);
                if (std::ranges::none_of(latest.pending, [&](const auto& active) {
                        return sameCandidate(active, candidate);
                    })) continue;
                const auto current = readCurrent(db, stop);
                if (!transactionWriting(db))
                    throw std::runtime_error("lost media retirement writer transaction during inventory");
                const auto refs = checkMediaRetirementReferences(root, candidate, current, otherProtectingRoots, stop);
                if (!refs.error.empty()) throw std::runtime_error(refs.error);
                if (refs.protection != MediaProtection::clear || finalProtection(candidate.source, source) != MediaProtection::clear)
                    continue;
                const bool alreadyMoved = absent(source);
                if (!alreadyMoved) {
                    const auto move = moveToSongTrash(root, trashFolder, candidate.source, candidate.revision, finalProtection, now);
                    if (move.status == TrashMoveStatus::moved) ++result.moved;
                    if (!move.error.empty()) throw std::runtime_error(move.error);
                    if (move.status != TrashMoveStatus::moved) continue;
                }
                if (finalProtection(candidate.source, source) != MediaProtection::clear) continue;
                const auto receipt = findVaultEntry(root, trashFolder, candidate, stop);
                const auto sourceParent = source.parent_path();
                if (fs::canonical(sourceParent) != sourceParent)
                    throw std::runtime_error("original media directory changed before acknowledgement");
                // Reconfirm rename durability after a process interruption.
                syncDirectory(receipt.path.parent_path());
                syncDirectory(receipt.path.parent_path().parent_path());
                syncDirectory(sourceParent);
                syncDirectory(root);
                std::error_code error;
                if (!absent(source) || readFileRevision(receipt.path, error) != receipt.revision)
                    throw std::runtime_error("media or receipt changed before acknowledgement");
                if (!ledger.acknowledgeMove(db, candidate,
                    {candidate.source, receipt.path.lexically_relative(root), receipt.revision}))
                    throw std::runtime_error("committed retirement intent changed before acknowledgement");
                candidateWrite.commit();
                if (alreadyMoved) ++result.reconciled;
            } catch (const std::exception& error) {
                result.errors.emplace_back(pathUtf8(candidate.source.relativePath) + ": " + error.what());
            }
        }
        result.pending = ledger.load(db).pending.size();
    } catch (const std::exception& error) {
        result.errors.emplace_back(error.what());
    }
    return result;
}

} // namespace adi::media
