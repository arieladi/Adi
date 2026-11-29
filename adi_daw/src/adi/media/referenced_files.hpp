// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <compare>
#include <filesystem>
#include <stop_token>
#include <string>
#include <vector>

namespace adi {
class Store;

namespace media {

struct MediaFileReference {
    std::filesystem::path relativePath;
    std::filesystem::path absoluteHint;
    std::string originalName;
    std::string blake3;

    friend auto operator<=>(const MediaFileReference&, const MediaFileReference&) = default;
};

struct ReferencedFilesResult {
    std::vector<MediaFileReference> references;
    std::string error;

    explicit operator bool() const noexcept { return error.empty(); }
};

// Read the pool and reachable history in one SQLite revision. On the Store's
// owning thread, may also join the caller's transaction. No filesystem lookup
// or hashing. A failed or cancelled inventory has no usable partial result.
// This covers the history navigation surfaced by live and saved lines. The
// retirement caller must also account for timed backups, job leases and any
// raw sequence navigation it supports.
[[nodiscard]] ReferencedFilesResult referencedFiles(Store&, std::stop_token = {});

enum class MediaReferenceScope { present, reachableHistory };
[[nodiscard]] ReferencedFilesResult referencedFiles(Store&, MediaReferenceScope, std::stop_token = {});

// The same path candidates as media playback and recovery, without checking
// the disk. Use the original song's media base when enumerating a timed backup.
// An invalid reference throws so callers cannot mistake it for an empty set.
[[nodiscard]] std::vector<std::filesystem::path> mediaReferencePaths(
    const std::filesystem::path& folder, const MediaFileReference&);

} // namespace media
} // namespace adi
