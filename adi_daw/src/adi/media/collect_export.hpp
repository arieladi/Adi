// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/publish_file.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>
namespace adi { class Store; }
namespace adi::media {
class MediaRetirementLedger;
namespace detail {
std::string portableFilename(std::string name, std::string_view fallback);
std::string portableFilenameKey(const std::filesystem::path& filename);
std::filesystem::path portableMediaFilename(const std::filesystem::path& source,
                                            const std::string& original, const std::string& hash);
std::filesystem::path numberedFilename(const std::filesystem::path& filename, unsigned ordinal);
using MediaNames = std::map<std::string, std::filesystem::path>;
MediaNames occupiedMediaNames(const std::filesystem::path& directory);
struct StagedAudioMember {
    std::string relativePath, hash;
    std::int64_t sampleRate = 0, channels = 0, frames = 0;
};
std::vector<StagedAudioMember> stagedPackageAudio(Store&, std::stop_token);
}
struct FileResult {
    bool ok = false;
    std::string error;
    std::string warning{};
    bool cancelled = false;
};
// Maintenance, not a schema upgrade or an undoable embedding operation.
// One SQL transaction covers all extracted rows. Windows rollback removes only
// the expected published file by an exclusive DELETE handle. Changed, busy or
// unsupported paths remain and are named in warning; other hosts conservatively
// retain public files rather than race a pathname unlink. A crash may leave
// harmless unreferenced files.
FileResult extractMedia(Store&);

// Collection on a private copy still reports locations relative to the original
// song's folder. The callback runs synchronously before collection copies files.
struct CollectionEstimate {
    std::uintmax_t audioBytes = 0;
    std::size_t files = 0;
    bool allAvailable = true;
};
struct PackageSizeEstimate {
    CollectionEstimate presentOnly;
    CollectionEstimate withUndo;
    std::string presentOnlyOutside;
    std::string withUndoOutside;
};
struct CollectionControl {
    std::filesystem::path originalFolder;
    std::stop_token stop;
    std::function<void(std::string_view)> preflight;
    std::function<void(CollectionEstimate)> sizePreflight{};
    const MediaRetirementLedger* retirement = nullptr;
};

enum class ArchivePhase { Snapshot, CollectMedia, WriteArchive, Publish };
struct ArchiveProgress {
    ArchivePhase phase;
    std::size_t entriesWritten = 0;
};
struct ArchiveControl {
    std::stop_token stop;
    std::function<void(ArchiveProgress)> progress;
    // The move check's outside locations, including known unavailable files.
    // Runs on the worker and borrows the report for the duration of the call.
    std::function<void(std::string_view)> mediaPreflight{};
    std::function<void(CollectionEstimate)> sizePreflight{};
    // Both audio totals are measured on a single pinned committed source,
    // before the database backup or legacy chunk extraction writes payloads.
    std::function<void(PackageSizeEstimate)> packagePreflight{};
    std::optional<FileIdentity> expectedProject{};
};
// Snapshot includes committed WAL data. Undo is optional. The source is opened read-only;
// all relocation/extraction affects the copy. Existing ZIPs are never replaced.
// Progress runs on the worker. Cancellation is observed between phases and
// completed ZIP entries, until the final atomic publication starts.
FileResult collectExport(const std::filesystem::path& input,
                         const std::filesystem::path& output,
                         const ArchiveControl& control = {},
                         bool keepUndoHistory = false);
// The caller owns the source's native job admission for this entire call.
FileResult collectExport(const std::filesystem::path& input, const std::filesystem::path& output,
                         const ArchiveControl& control, bool keepUndoHistory,
                         const FileIdentity* expectedSource);
enum class PackageContents { WithUndo, PresentOnly };
// Measure unique source audio payload bytes from one committed read revision.
// Leave the result untouched on error or cancellation. No output is staged.
FileResult estimateSongPackage(const std::filesystem::path& input, PackageSizeEstimate& result,
                               std::stop_token = {});
FileResult packageSong(const std::filesystem::path& input, const std::filesystem::path& output,
                       const ArchiveControl& control = {}, PackageContents = PackageContents::WithUndo);
} // namespace adi::media
