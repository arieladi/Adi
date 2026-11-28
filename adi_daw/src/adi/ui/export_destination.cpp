// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/ui/export_destination.hpp"
#include "adi/media/media_ops.hpp"
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <utility>

namespace adi::ui {
namespace fs = std::filesystem;
namespace {
std::optional<media::FileRevision> revisionAt(const fs::path& path) {
    std::error_code error;
    const auto revision = media::readFileRevision(path, error);
    if (!revision && error != std::errc::no_such_file_or_directory)
        throw fs::filesystem_error("Inspect export file", path, error);
    return revision;
}

fs::path createStage(const fs::path& directory) {
    static std::atomic<unsigned long long> serial{0};
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 128; ++attempt) {
        const auto path = directory / (".adi-export-files-" + std::to_string(tick) + "-" +
                                       std::to_string(serial.fetch_add(1)));
        std::error_code error;
        if (fs::create_directory(path, error))
            return path;
        if (error && error != std::errc::file_exists)
            throw fs::filesystem_error("Create export staging folder", path, error);
    }
    throw std::runtime_error("Cannot reserve an export staging folder.");
}

void checkCancellation(std::stop_token stop) {
    if (stop.stop_requested())
        throw std::runtime_error("The export was cancelled.");
}

void appendWarning(std::string& warnings, const std::string& warning) {
    if (warning.empty())
        return;
    if (!warnings.empty())
        warnings += ' ';
    warnings += warning;
}

void cleanStage(const fs::path& path, std::string& warning) {
    if (path.empty())
        return;
    std::error_code error;
    fs::remove_all(path, error);
    if (error)
        appendWarning(warning, "Could not remove export staging at " + media::pathUtf8(path) + " (" +
                                   error.message() + ").");
}
}

ConfirmedExportDestination confirmExportDestination(const fs::path& path) {
    if (path.filename().empty())
        throw std::invalid_argument("The export needs a filename.");
    auto destination = fs::canonical(fs::absolute(path).parent_path()) / path.filename();
    auto revision = revisionAt(destination);
    return {std::move(destination), revision};
}

ExportDestinationTransaction::ExportDestinationTransaction(fs::path directory)
    : directory_(fs::canonical(directory)), stage_(createStage(directory_)) {}

ExportDestinationTransaction::~ExportDestinationTransaction() {
    try {
        (void)rollback();
    } catch (...) {
        // If an explicit rollback could not be attempted, keep private recovery bytes.
    }
}

void ExportDestinationTransaction::prepare(std::vector<render::Job>& jobs,
                                           const std::optional<ConfirmedExportDestination>& confirmed,
                                           const std::function<bool(const fs::path&)>& moveToTrash,
                                           std::stop_token stop) {
    if (settled_ || !jobDirectories_.empty() || jobs.empty())
        throw std::logic_error("The export must be prepared once and contain at least one file.");
    checkCancellation(stop);
    for (const auto& job : jobs)
        if (fs::canonical(job.directory) != directory_ || job.collision == render::Collision::Replace)
            throw std::invalid_argument("The export needs one destination folder and an unused output name.");
    if (confirmed) {
        const auto& job = jobs.front();
        const auto& filename = job.exactPcmFilename ? job.exactPcmFilename : job.exactWavFilename;
        if (jobs.size() != 1 || !filename || confirmed->path != directory_ / media::pathFromUtf8(*filename))
            throw std::invalid_argument("The export destination no longer matches the confirmed filename.");
        if (revisionAt(confirmed->path) != confirmed->existing)
            throw std::runtime_error("The export destination changed after confirmation. Choose it again.");
    }

    jobDirectories_.reserve(jobs.size());
    for (std::size_t i = 0; i < jobs.size(); ++i) {
        jobDirectories_.push_back(stage_ / std::to_string(i));
        fs::create_directory(jobDirectories_.back());
        jobs[i].directory = jobDirectories_.back();
    }
    if (!confirmed || !confirmed->existing)
        return;

    // Do not rely on shell Trash exposing a portable restore API. Keep a
    // private copy, including the former modification time, until commit.
    const auto recoveryDirectory = stage_ / "recovery";
    fs::create_directory(recoveryDirectory);
    const auto backup = recoveryDirectory / confirmed->path.filename();
    const auto writeTime = fs::last_write_time(confirmed->path);
    fs::copy_file(confirmed->path, backup);
    fs::last_write_time(backup, writeTime);
    checkCancellation(stop);
    const auto saved = revisionAt(backup);
    if (!saved || saved->size != confirmed->existing->size || revisionAt(confirmed->path) != confirmed->existing)
        throw std::runtime_error("The export destination changed while its recovery copy was made. Choose it again.");
    replacement_ = confirmed;
    recovery_ = backup;
    if (!moveToTrash || !moveToTrash(confirmed->path))
        throw std::runtime_error("The existing export could not be moved to the Trash.");
    if (revisionAt(confirmed->path))
        throw std::runtime_error("A file occupies the export destination after moving the former output to the Trash.");
    checkCancellation(stop);
}

std::string ExportDestinationTransaction::publish(std::vector<render::Entry>& entries, std::stop_token stop,
                                                  media::PublishHooks hooks) {
    constexpr auto collision = "The export destination already exists.";
    if (settled_ || entries.empty() || entries.size() != jobDirectories_.size() || !published_.empty())
        throw std::logic_error("The export must be prepared before delivery.");
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        const auto& result = entry.result;
        if (entry.job.collision == render::Collision::Replace || result.state != render::JobState::Completed ||
            result.output.parent_path() != jobDirectories_[i] ||
            !revisionAt(result.output))
            throw std::runtime_error("The export has an incomplete or missing staged file.");
    }

    published_.reserve(entries.size());
    std::string warnings;
    for (auto& entry : entries) {
        checkCancellation(stop);
        const auto source = entry.result.output;
        const auto revision = revisionAt(source);
        if (!revision)
            throw std::runtime_error("A staged export file disappeared before delivery.");
        render::Result delivery;
        delivery.output = directory_ / source.filename();
        render::detail::prepareOutput(delivery, entry.job.collision, render::pcmSuffix(entry.job.container), collision);
        auto& publication = published_.emplace_back(Publication{delivery.output, {}});
        try {
            render::detail::publishOutput(source, delivery, hooks, collision);
        } catch (...) {
            published_.pop_back();
            throw;
        }
        const auto placed = revisionAt(delivery.output);
        if (!placed || placed->identity != revision->identity || placed->size != revision->size ||
            placed->modified != revision->modified)
            throw std::runtime_error("An export file changed during delivery.");
        publication.revision = placed;
        appendWarning(warnings, delivery.publication->warning);
        entry.result.output = std::move(delivery.output);
        entry.result.publication = std::move(delivery.publication);
        entry.job.directory = directory_;
    }

    checkCancellation(stop);
    settled_ = true;
    cleanStage(stage_, warnings);
    return warnings;
}

std::string ExportDestinationTransaction::rollback() {
    if (settled_)
        return {};
    std::string warnings;
    for (auto it = published_.rbegin(); it != published_.rend(); ++it) {
        std::error_code error;
        const auto present = media::readFileRevision(it->path, error);
        if (!present && error == std::errc::no_such_file_or_directory)
            continue;
        if (it->revision && present == it->revision) {
            const auto lease = media::ProjectFileLease::openExclusive(it->path, error);
            if (lease && lease->removeExclusive(*it->revision, error, {}))
                continue;
        }
        appendWarning(warnings, "A delivered path could not be cleared safely: " + media::pathUtf8(it->path) + ".");
    }

    bool keepRecovery = false;
    if (replacement_ && !recovery_.empty()) {
        std::error_code error;
        const auto& path = replacement_->path;
        const auto present = media::readFileRevision(path, error);
        if (!present && error == std::errc::no_such_file_or_directory) {
            const auto restored = media::publishFile(recovery_, path, {}, media::PublishPolicy::AtomicOnly);
            keepRecovery = restored.status != media::PublishStatus::published;
            if (!restored.warning.empty())
                appendWarning(warnings, "The former export was restored, but its directory sync could not be confirmed.");
        } else {
            keepRecovery = present != replacement_->existing;
        }
        if (keepRecovery)
            appendWarning(warnings, "The former export could not be restored at " + media::pathUtf8(path) +
                                        "; its recovery copy is at " + media::pathUtf8(recovery_) + ".");
    }
    settled_ = true;
    if (keepRecovery) {
        for (const auto& directory : jobDirectories_)
            cleanStage(directory, warnings);
    } else {
        cleanStage(stage_, warnings);
    }
    return warnings;
}

} // namespace adi::ui
