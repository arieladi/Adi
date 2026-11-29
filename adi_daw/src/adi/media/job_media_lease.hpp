// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/media/publish_file.hpp"
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>

namespace adi::media {

struct MediaFileReference;
enum class JobMediaProtection { clear, held, unknown };

// Admit before sampling the project. An unpublished admission blocks local
// retirement. Publication registers the source names and holds native source
// leases until the last reader is finished. All calls are off-callback.
class JobMediaLease final {
public:
    JobMediaLease();
    ~JobMediaLease();
    JobMediaLease(const JobMediaLease&) = delete;
    JobMediaLease& operator=(const JobMediaLease&) = delete;

    void publish(const std::filesystem::path& folder, std::span<const MediaFileReference>);

private:
    friend class MediaRetirementGuard;
    std::set<std::filesystem::path> paths_;
    std::map<FileIdentity, std::shared_ptr<ProjectFileLease>> files_;
    bool published_ = false;
};

// Keep this guard across the final in-process job check and the source move.
// Supply the current canonical path and identity; the mover must hold its own
// native exclusive lease across final revision validation and rename. Coverage
// of new admissions in other processes requires an interprocess protocol.
class MediaRetirementGuard final {
public:
    MediaRetirementGuard();
    MediaRetirementGuard(const MediaRetirementGuard&) = delete;
    MediaRetirementGuard& operator=(const MediaRetirementGuard&) = delete;

    [[nodiscard]] JobMediaProtection protection(const std::filesystem::path& canonicalPath,
                                                const FileIdentity&) const;

private:
    std::unique_lock<std::mutex> lock_;
};

} // namespace adi::media
