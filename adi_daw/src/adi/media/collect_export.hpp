// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>
namespace adi { class Store; }
namespace adi::media {
struct FileIdentity;
class MediaRetirementLedger;
namespace detail {
std::string portableFilename(std::string name, std::string_view fallback);
std::string portableFilenameKey(const std::filesystem::path& filename);
std::filesystem::path portableMediaFilename(const std::filesystem::path& source,
                                            const std::string& original, const std::string& hash);
std::filesystem::path numberedFilename(const std::filesystem::path& filename, unsigned ordinal);
using MediaNames = std::map<std::string, std::filesystem::path>;
MediaNames occupiedMediaNames(const std::filesystem::path& directory);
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
struct CollectionControl {
    std::filesystem::path originalFolder;
    std::stop_token stop;
    std::function<void(std::string_view)> preflight;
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
} // namespace adi::media
