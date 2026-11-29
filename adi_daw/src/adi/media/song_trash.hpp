// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/media/publish_file.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace SQLite { class Database; }

namespace adi::media {

class MediaRetirementLedger;

struct OwnedMediaRetirement {
    std::filesystem::path relativePath;
    std::string blake3;
    friend bool operator==(const OwnedMediaRetirement&, const OwnedMediaRetirement&) = default;
};

enum class MediaProtection { clear, held, unknown };
using MediaProtectionCheck = std::function<MediaProtection(
    const OwnedMediaRetirement&, const std::filesystem::path& currentPhysicalPath)>;

enum class TrashMoveStatus { retained, moved, failed };

struct TrashMoveResult {
    TrashMoveStatus status = TrashMoveStatus::failed;
    std::string error;
};

struct SongTrashEntry {
    OwnedMediaRetirement source;
    std::filesystem::path storedPath;
    std::chrono::sys_seconds movedAt;
    std::uint64_t sizeBytes = 0;
};

struct SongTrashListing {
    std::vector<SongTrashEntry> entries;
    std::uint64_t totalBytes = 0;
    std::string error;
};

struct SongTrashRemoval {
    std::uint64_t removedBytes = 0;
    std::size_t removedCount = 0;
    std::size_t retainedCount = 0;
    std::vector<std::string> errors;
};

// Off the audio callback. The caller supplies a song-local folder component and
// a known, formerly owned file, with its verified hash and captured revision.
// The caller serializes Store writers and file-hold admissions across these
// commands, so the final protection check remains valid through the mutation.
[[nodiscard]] TrashMoveResult moveToSongTrash(
    const std::filesystem::path& songRoot, const std::filesystem::path& trashDirectoryName,
    const OwnedMediaRetirement&, const FileRevision& expectedSource,
    const MediaProtectionCheck&, std::chrono::sys_seconds now);

// Display only exact, committed move receipts. A missing or changed payload
// and a physically moved but unacknowledged entry contribute no bytes.
[[nodiscard]] SongTrashListing listSongTrash(
    SQLite::Database&, const MediaRetirementLedger&,
    const std::filesystem::path& songRoot, const std::filesystem::path& trashDirectoryName);

// Delete only an exact acknowledged vault location and revision. The project
// connection must be idle on entry. The final protection check reads through
// the writer fence and must also account for other readers and admitted jobs.
[[nodiscard]] SongTrashRemoval emptySongTrash(
    SQLite::Database&, const MediaRetirementLedger&,
    const std::filesystem::path& songRoot, const std::filesystem::path& trashDirectoryName,
    const MediaProtectionCheck&);

// Zero or negative age leaves the folder untouched. The minimum age measures
// elapsed time since the move, independently of the source's modification time.
[[nodiscard]] SongTrashRemoval purgeSongTrash(
    SQLite::Database&, const MediaRetirementLedger&,
    const std::filesystem::path& songRoot, const std::filesystem::path& trashDirectoryName,
    const MediaProtectionCheck&, std::chrono::days minimumAge, std::chrono::sys_seconds now);

namespace detail {

// Physical inventory is for reconciliation before a completed move receives
// its ledger acknowledgement. It is not an authoritative display total.
[[nodiscard]] SongTrashListing listSongTrashForRecovery(
    const std::filesystem::path& songRoot, const std::filesystem::path& trashDirectoryName);

// Directory namespace guarantee required by retirement. Ordinary file
// publication keeps its existing platform-specific reporting policy.
std::error_code syncTrashDirectory(const std::filesystem::path&) noexcept;

enum class TrashDirectoryPhase { beforeMove, afterMove, beforeRemove, afterRemove };
// Per-call fault injection. Returning success still runs the native barrier.
using TrashDirectoryFault = std::function<std::error_code(const std::filesystem::path&, TrashDirectoryPhase)>;
TrashMoveResult moveToSongTrashWithFault(
    const std::filesystem::path& songRoot, const std::filesystem::path& trashDirectoryName,
    const OwnedMediaRetirement&, const FileRevision&, const MediaProtectionCheck&,
    std::chrono::sys_seconds, const TrashDirectoryFault&);
SongTrashRemoval emptySongTrashWithFault(
    SQLite::Database&, const MediaRetirementLedger&, const std::filesystem::path& songRoot,
    const std::filesystem::path& trashDirectoryName, const MediaProtectionCheck&, const TrashDirectoryFault&);

} // namespace detail
} // namespace adi::media
