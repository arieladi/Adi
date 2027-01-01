// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "volume.hpp"
#include "sample_settings.hpp"
#include "adi/media/blake3.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <system_error>
#include <vector>
namespace adi::library {
namespace detail {
// Directory entries can contain unconvertible names or untranslated byte sequences.
std::optional<std::string> scanName(const std::filesystem::path& filename);
// POSIX EACCES (permission_denied) and macOS TCC / FUSE EPERM (operation_not_permitted)
// both report an unreadable child directory during Place traversal.
inline bool isScanAccessDenied(const std::error_code& ec) noexcept {
    return ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted;
}
} // namespace detail
struct SampleAnalysisOverrides;
struct SampleAnalysisResolution;
struct SampleAnalysisResolutionChanges;
struct SampleAnalysisMetadata;
struct Entry {
    std::string volumeId, relativePath, hash, error;
    std::uintmax_t size = 0;
    std::int64_t modifiedNs = 0;
    bool present = true;
    std::vector<std::string> tags{};
};
struct ScanResult {
    bool ok = false;
    std::uint64_t files = 0, unchanged = 0, queued = 0;
    std::string error;
    bool cancelled = false;
    // Subdirectories of the scanned folder, relative to the volume root, on success.
    std::vector<std::filesystem::path> directories;
};
struct ScanProgress {
    enum class Phase { Discovering, Publishing };
    Phase phase = Phase::Discovering;
    std::uint64_t visited = 0, files = 0;
};
using ScanObserver = std::function<void(const ScanProgress &)>;
struct WorkerStats { std::uint64_t hashed = 0, failed = 0; bool lowPriority = false; };
// Off-callback, application-scoped persistent library, one indexing owner per database.
// File-index rows are rebuildable; authored annotations/sample defaults are user
// data. Never delete this database as part of decoding/analysis-cache cleanup.
// Public operations are serialized; hashing runs outside the database lock.
// JSON metadata is keyed only by BLAKE3, never location. An ADI project is
// refused as the index database; a scan can record its directory entry.
class Index {
public:
    static constexpr int applicationId = 0x4144494c; // ADIL, distinct from ADI project/registry
    static constexpr int version = 1;
    using Hasher = std::function<media::HashResult(const std::filesystem::path&, std::stop_token)>;
    static std::unique_ptr<Index> open(const std::filesystem::path&, std::string& error,
                                       bool autoStart = true, Hasher testHasher = {});
    ~Index();
    Index(const Index&) = delete;
    Index& operator=(const Index&) = delete;
    // Metadata pass returns before hashes; relativeFolder cannot escape root.
    // Incomplete scans fail without marking unseen files missing.
    // Cooperative stop between filesystem/SQL operations, including waiting
    // for the database mutex. Cancellation preserves the last complete index
    // and queues no hashes. A stop after commit is a completed scan.
    // Observer runs synchronously during discovery and before publication,
    // always outside the database mutex. It may inspect entries/request stop;
    // do not recursively scan or mutate the index from it. Return reports the
    // terminal state; no fallible observer is called after a durable commit.
    ScanResult scan(const Volume &, const std::filesystem::path &relativeFolder = {},
                    std::stop_token stop = {}, ScanObserver observer = {});
    std::vector<Entry> entries() const;
    // Authored tags follow the content. Run on the library worker, including
    // when background hashing is off, and keep unrelated annotations intact.
    bool editTag(const std::string &volume, const std::string &relative, const std::string &tag,
                 bool assigned, std::string &error);
    void start();
    void cancel(); // Cooperative stop + join. Pending rows remain restartable.
    void waitIdle(); // Call only with worker started; paused work is not complete.
    WorkerStats stats() const;
    // Authored per-source defaults live in this persistent data database,
    // independent of file presence, scans, decoding and analysis-cache cleanup.
    // Off-callback; returned values own all data. No .adi operation is emitted.
    [[nodiscard]] SampleSettingsResult sampleSettings(const std::string& hash) const;
    [[nodiscard]] SampleSettingsProblem saveSampleSettings(const std::string& hash,const SampleSettings&,std::string& error);
    [[nodiscard]] SampleSettingsProblem clearSampleSettings(const std::string& hash,std::string& error);
    [[nodiscard]] SampleAnalysisOverrides analysisOverrides(const std::string& hash) const;
    [[nodiscard]] SampleAnalysisResolution analysisResolution(const std::string& hash) const;
    // Committed mutations made through this Index. Polling an unchanged
    // revision does no database work. A missed journal window supplies the
    // current resolution inputs. Empty entries in a delta clear the overlay.
    [[nodiscard]] SampleAnalysisResolutionChanges analysisResolutionSince(std::uint64_t revision) const;
    // V3 observations live in this Index after a successful import. Callers
    // may also receive the original observations for explicit re-export.
    std::string exportJson(std::span<const SampleAnalysisMetadata> = {}) const;
    bool importJson(const std::string&, std::string& error,
                    std::vector<SampleAnalysisMetadata>* observations = nullptr);
private:
    struct Impl;
    explicit Index(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
}
