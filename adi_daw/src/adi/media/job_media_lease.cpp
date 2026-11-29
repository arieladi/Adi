// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/job_media_lease.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/referenced_files.hpp"
#include "adi/media/media_ops.hpp"
#include <algorithm>
#include <stdexcept>
#include <system_error>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

fs::path preferredPath(fs::path path) {
    path.make_preferred();
    return path;
}

bool holdsPath(const std::set<fs::path>& paths, const fs::path& path) {
    if (paths.contains(path)) return true;
#if defined(_WIN32)
    // A missing leaf has no file identity and retains the casing used by
    // its caller. Treat another case spelling as a possible job reference.
    return std::ranges::any_of(paths, [&](const fs::path& held) {
        const auto match = CompareStringOrdinal(held.c_str(), -1, path.c_str(), -1, TRUE);
        if (match == 0) throw std::runtime_error("could not compare media job paths");
        return match == CSTR_EQUAL;
    });
#else
    return false;
#endif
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
            paths.insert(preferredPath(alias));
            std::error_code error;
            const auto physical = fs::canonical(alias, error);
            if (missing(error)) {
                // Keep the location if a source becomes available while the job runs.
                const auto prospective = fs::weakly_canonical(alias, error);
                if (!error) paths.insert(preferredPath(prospective));
                else if (!missing(error)) throw fs::filesystem_error("inspect media job path", alias, error);
                continue;
            }
            if (error) throw fs::filesystem_error("inspect media job path", alias, error);
            paths.insert(preferredPath(physical));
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
    const auto& jobs = registry().jobs;
    if (jobs.empty()) return JobMediaProtection::clear;
    const auto locator = preferredPath(path);
    std::error_code error;
    // Normalize the existing prefix even when the counted source is already
    // in the vault and has no native identity at this locator.
    const auto physical = preferredPath(fs::weakly_canonical(locator, error));
    bool pending = false;
    for (const auto* job : jobs) {
        if (job->files_.contains(identity) || holdsPath(job->paths_, locator) ||
            (!error && physical != locator && holdsPath(job->paths_, physical)))
            return JobMediaProtection::held;
        pending = pending || !job->published_;
    }
    return pending || error ? JobMediaProtection::unknown : JobMediaProtection::clear;
}

} // namespace adi::media
