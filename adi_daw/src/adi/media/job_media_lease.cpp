// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/job_media_lease.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/referenced_files.hpp"
#include "adi/media/media_ops.hpp"
#include <stdexcept>
#include <system_error>

namespace adi::media {
namespace {
namespace fs = std::filesystem;

struct Registry {
    std::mutex mutex;
    std::set<const JobMediaLease*> jobs;
};

Registry& registry() {
    static Registry state;
    return state;
}

bool missing(const std::error_code& error) {
    return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory;
}
} // namespace

JobMediaLease::JobMediaLease() {
    if (audio::onAudioThread) throw std::logic_error("media job admission requires an owner or worker thread");
    auto& state = registry();
    const std::lock_guard lock(state.mutex);
    state.jobs.insert(this);
}

JobMediaLease::~JobMediaLease() {
    auto& state = registry();
    const std::lock_guard lock(state.mutex);
    state.jobs.erase(this);
}

void JobMediaLease::publish(const fs::path& folder, std::span<const MediaFileReference> references) {
    if (audio::onAudioThread) throw std::logic_error("media job admission requires an owner or worker thread");
    std::set<fs::path> paths;
    std::map<FileIdentity, std::shared_ptr<ProjectFileLease>> files;
    for (const auto& reference : references) {
        for (const auto& alias : mediaReferencePaths(folder, reference)) {
            if (!alias.is_absolute()) throw std::runtime_error("media source path has no absolute base");
            paths.insert(alias);
            std::error_code error;
            const auto physical = fs::canonical(alias, error);
            if (missing(error)) {
                // Keep the location if a source becomes available while the job runs.
                const auto prospective = fs::weakly_canonical(alias, error);
                if (!error) paths.insert(prospective);
                else if (!missing(error)) throw fs::filesystem_error("inspect media job path", alias, error);
                continue;
            }
            if (error) throw fs::filesystem_error("inspect media job path", alias, error);
            paths.insert(physical);
            const auto status = fs::status(physical, error);
            if (error) throw fs::filesystem_error("inspect media job source", alias, error);
            if (!fs::is_regular_file(status)) continue;
            const auto before = readFileIdentity(physical, error);
            if (!before) throw fs::filesystem_error("identify media job source", alias, error);
            if (!files.contains(*before)) {
                auto lease = ProjectFileLease::openShared(physical, error);
                if (!lease) throw fs::filesystem_error("hold media job source", alias, error);
                if (lease->identity() != *before)
                    throw std::runtime_error("media job source changed during capture: " + pathUtf8(alias));
                files.emplace(*before, std::move(lease));
            }
            if (readFileIdentity(alias, error) != before)
                throw std::runtime_error("media job source changed during capture: " + pathUtf8(alias));
        }
    }
    const std::lock_guard lock(registry().mutex);
    if (published_) throw std::logic_error("media job sources were already captured");
    paths_ = std::move(paths);
    files_ = std::move(files);
    published_ = true;
}

MediaRetirementGuard::MediaRetirementGuard() : lock_(registry().mutex, std::defer_lock) {
    if (audio::onAudioThread) throw std::logic_error("media retirement requires an owner or worker thread");
    lock_.lock();
}

JobMediaProtection MediaRetirementGuard::protection(const fs::path& path, const FileIdentity& identity) const {
    if (!path.is_absolute()) return JobMediaProtection::unknown;
    bool pending = false;
    for (const auto* job : registry().jobs) {
        if (job->paths_.contains(path) || job->files_.contains(identity)) return JobMediaProtection::held;
        pending = pending || !job->published_;
    }
    return pending ? JobMediaProtection::unknown : JobMediaProtection::clear;
}

} // namespace adi::media
