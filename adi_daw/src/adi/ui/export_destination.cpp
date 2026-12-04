// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/ui/export_destination.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/provisional_delivery.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace adi::ui {
namespace fs = std::filesystem;
namespace {
constexpr std::string_view stagePrefix = ".adi-export-files-";
constexpr auto stageLock = "owner.lock";
constexpr auto stageReady = ".adi-export-stage-v1";

std::optional<media::FileRevision> revisionAt(const fs::path& path) {
    std::error_code error;
    const auto revision = media::readFileRevision(path, error);
    if (!revision && error != std::errc::no_such_file_or_directory)
        throw fs::filesystem_error("Inspect export file", path, error);
    return revision;
}

bool ordinaryDirectory(const fs::path& path) {
    return fs::is_directory(fs::symlink_status(path)) && fs::canonical(path) == path;
}

bool numberedJob(std::string_view name) {
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool ordinaryRenderPayload(const fs::path& job) {
    if (!ordinaryDirectory(job))
        return false;
    for (const auto& entry : fs::directory_iterator(job)) {
        if (fs::is_regular_file(entry.symlink_status()))
            continue;
        if (!media::pathUtf8(entry.path().filename()).starts_with(".adi-render-") || !ordinaryDirectory(entry.path()))
            return false;
        for (const auto& work : fs::directory_iterator(entry.path()))
            if (!fs::is_regular_file(work.symlink_status()))
                return false;
    }
    return true;
}

void sweepStage(const fs::path& stage) {
    // Markerless stages can belong to a running older application. Their
    // names alone cannot authorize any cleanup.
    const auto ready = stage / stageReady;
    if (!ordinaryDirectory(stage) || !ordinaryDirectory(ready) || !fs::is_empty(ready))
        return;

    const auto lockPath = stage / stageLock;
    std::error_code error;
    const auto revision = media::readFileRevision(lockPath, error);
    if (!revision || revision->size != 0)
        return;
    const auto owner = media::ProjectFileLease::openExclusive(lockPath, error);
    if (!owner || owner->identity() != revision->identity ||
        !ordinaryDirectory(stage) || !ordinaryDirectory(ready) || !fs::is_empty(ready) ||
        media::readFileRevision(lockPath, error) != revision)
        return;

    std::vector<fs::path> renders;
    fs::path recovery;
    for (const auto& entry : fs::directory_iterator(stage)) {
        const auto name = media::pathUtf8(entry.path().filename());
        if (name == stageLock || name == stageReady)
            continue;
        if (name == "recovery" && ordinaryDirectory(entry.path()))
            recovery = entry.path();
        else if (numberedJob(name) && ordinaryRenderPayload(entry.path()))
            renders.push_back(entry.path());
        else
            return;
    }

    for (const auto& render : renders)
        fs::remove_all(render);
    // A partially written recovery copy can look complete. Leave recovery
    // files in place, without reading or publishing any of them.
    if (!recovery.empty() && (!ordinaryDirectory(recovery) || !fs::is_empty(recovery) ||
                              !fs::remove(recovery, error)))
        return;
    if (owner->removeExclusive(*revision, error, {})) {
        fs::remove(ready);
        fs::remove(stage); // preserve anything new or unexpected in the directory
    }
}

void sweepAbandonedStages(const fs::path& directory) noexcept {
    try {
        for (const auto& entry : fs::directory_iterator(directory)) {
            try {
                if (media::pathUtf8(entry.path().filename()).starts_with(stagePrefix))
                    sweepStage(entry.path());
            } catch (...) {
                // A path may change or be inaccessible during a best-effort sweep.
            }
        }
    } catch (...) {
        // Failure to enumerate old stages does not prevent a new export.
    }
}

fs::path createStage(const fs::path& directory, std::shared_ptr<media::ProjectFileLease>& stageOwner) {
    static std::atomic<unsigned long long> serial{0};
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 128; ++attempt) {
        auto path = directory / (std::string(stagePrefix) + std::to_string(tick) + "-" +
                                 std::to_string(serial.fetch_add(1)));
        std::error_code error;
        if (!fs::create_directory(path, error)) {
            if (error && error != std::errc::file_exists)
                throw fs::filesystem_error("Create export staging folder", path, error);
            continue;
        }

        const auto lockPath = path / stageLock;
        try {
            auto created = media::ProjectFileLease::createShared(lockPath, error);
            if (!created)
                throw fs::filesystem_error("Create export staging lock", lockPath, error);
            const auto identity = created->identity();
            created.reset();
            auto owner = media::ProjectFileLease::openExclusive(lockPath, error);
            if (!owner)
                throw fs::filesystem_error("Lock export staging folder", lockPath, error);
            if (owner->identity() != identity || !fs::create_directory(path / stageReady))
                throw std::runtime_error("The export staging folder changed during setup.");
            // Until this marker exists, scanners must leave an incompletely
            // initialized stage alone, including during the lease handoff.
            stageOwner = std::move(owner);
            return path;
        } catch (...) {
            fs::remove(lockPath, error);
            fs::remove(path, error);
            throw;
        }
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

std::error_code cleanStage(const fs::path& path) noexcept {
    std::error_code error;
    if (path.empty())
        return error;
    try {
        fs::remove_all(path, error);
    } catch (const std::bad_alloc&) {
        error = std::make_error_code(std::errc::not_enough_memory);
    } catch (...) {
        error = std::make_error_code(std::errc::io_error);
    }
    return error;
}

std::error_code restoreRecoveryLink(const fs::path& backup, const fs::path& destination,
                                    const media::FileIdentity& expected) noexcept {
    try {
        std::error_code error;
        const auto before = media::readFileRevision(backup, error);
        if (!before || before->identity != expected)
            return error ? error : std::make_error_code(std::errc::state_not_recoverable);
        const auto lease = media::ProjectFileLease::openExclusive(backup, error);
        if (!lease || lease->identity() != expected || media::readFileRevision(backup, error) != before)
            return error ? error : std::make_error_code(std::errc::state_not_recoverable);
        // The backup already proved that this volume supports hard links.
        // Link the same inode to the absent name without a replacing rename.
        fs::create_hard_link(backup, destination, error);
        if (error)
            return error;
        const auto restored = media::readFileRevision(destination, error);
        if (!restored || restored->identity != expected)
            return error ? error : std::make_error_code(std::errc::state_not_recoverable);
        return {};
    } catch (const fs::filesystem_error& error) {
        return error.code();
    } catch (const std::bad_alloc&) {
        return std::make_error_code(std::errc::not_enough_memory);
    } catch (...) {
        return std::make_error_code(std::errc::io_error);
    }
}

std::error_code restoreRecoveryCopy(const fs::path& backup, const fs::path& destination,
                                    const media::FileRevision& expected, const ExportDestinationHooks& hooks,
                                    bool& checkedRename) noexcept {
    try {
        std::error_code error;
        if (media::readFileRevision(backup, error) != expected)
            return error ? error : std::make_error_code(std::errc::state_not_recoverable);
        // This volume has no hard links. Move the private copy into the absent
        // name with the exclusive rename, which never replaces a later arrival.
        // exFAT, FAT32 and some SMB or FUSE volumes lack that rename too: then
        // the name is checked free right before a plain rename, and reported.
        media::PublishHooks publish;
        publish.rename = hooks.restoreRename;
        const auto restored = media::publishFile(backup, destination, publish,
                                                 media::PublishPolicy::CheckedRenameFallback);
        checkedRename = restored.usedFallback && restored.status == media::PublishStatus::published;
        if (restored.status == media::PublishStatus::published)
            return {};
        return std::make_error_code(restored.status == media::PublishStatus::exists ? std::errc::file_exists
                                                                                    : std::errc::state_not_recoverable);
    } catch (const std::bad_alloc&) {
        return std::make_error_code(std::errc::not_enough_memory);
    } catch (...) {
        return std::make_error_code(std::errc::io_error);
    }
}

std::error_code linkRecovery(const fs::path& existing, const fs::path& link) {
    std::error_code error;
    fs::create_hard_link(existing, link, error);
    return error;
}
}

ConfirmedExportDestination confirmExportDestination(const fs::path& path) {
    if (path.filename().empty())
        throw std::invalid_argument("The export needs a filename.");
    auto destination = fs::canonical(fs::absolute(path).parent_path()) / path.filename();
    auto revision = revisionAt(destination);
    return {std::move(destination), revision};
}

ExportDestinationTransaction::ExportDestinationTransaction(fs::path directory, ExportDestinationHooks hooks)
    : directory_(fs::canonical(directory)), hooks_(hooks) {
    sweepAbandonedStages(directory_);
    stage_ = createStage(directory_, stageOwner_);
}

ExportDestinationTransaction::~ExportDestinationTransaction() {
    try {
        (void)rollback();
    } catch (...) {
        // If an explicit rollback could not be attempted, keep private recovery bytes.
    }
}

void ExportDestinationTransaction::prepare(std::vector<render::Job>& jobs,
                                           const std::optional<ConfirmedExportDestination>& confirmed,
                                           const std::function<bool(const fs::path&, const media::FileRevision&)>& moveToTrash,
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

    // A hard link retains the original inode and its metadata independently
    // of how the OS Trash moves the selected name. A volume without hard
    // links (exFAT, FAT32, many SMB shares) keeps a private copy instead.
    const auto recoveryDirectory = stage_ / "recovery";
    fs::create_directory(recoveryDirectory);
    const auto backup = recoveryDirectory / confirmed->path.filename();
    std::error_code error;
    auto lease = media::ProjectFileLease::openExclusive(confirmed->path, error);
    if (!lease)
        throw fs::filesystem_error("Reserve the previous export", confirmed->path, error);
    const auto& original = *confirmed->existing;
    if (lease->identity() != original.identity || revisionAt(confirmed->path) != original)
        throw std::runtime_error("The export destination changed after confirmation. Choose it again.");
    checkCancellation(stop);
    std::optional<media::FileRevision> kept;
    error = hooks_.createRecoveryLink ? hooks_.createRecoveryLink(confirmed->path, backup)
                                      : linkRecovery(confirmed->path, backup);
    if (!error) {
        kept = revisionAt(backup);
        // Creating the link can change ctime. Check the original identity and
        // data metadata, then require the exact new revision at the Trash path.
        if (!kept || kept->identity != original.identity || kept->size != original.size ||
            kept->modified != original.modified || revisionAt(confirmed->path) != kept)
            throw std::runtime_error("The export destination changed while its recovery link was made. Choose it again.");
    } else {
        // Copy the bytes and the former modification time. Reading leaves the
        // file's revision alone, so an unchanged revision afterwards proves the
        // copy holds what was confirmed. Cancel restores it under the old name.
        lease.reset(); // a Windows lock on the file would refuse the copy's reads
        std::error_code copyError;
        const auto writeTime = fs::last_write_time(confirmed->path, copyError);
        if (!copyError)
            fs::copy_file(confirmed->path, backup, copyError);
        if (!copyError)
            fs::last_write_time(backup, writeTime, copyError);
        // The old file goes to the Trash next: its copy must be on disk first.
        // A volume that cannot flush at all keeps the copy, with a warning.
        if (!copyError) {
            const auto flushed = media::syncPublishedFile(backup);
            if (flushed && media::syncUnsupported(flushed))
                recoveryUnflushed_ = true;
            else
                copyError = flushed;
        }
        if (!copyError)
            (void)media::syncPublishedDirectory(recoveryDirectory); // best effort, as for every publication
        if (copyError)
            throw fs::filesystem_error("Cannot preserve the previous export for rollback. Choose an unused filename",
                                       confirmed->path, copyError);
        checkCancellation(stop);
        const auto copied = revisionAt(backup);
        if (!copied || copied->size != original.size || revisionAt(confirmed->path) != original)
            throw std::runtime_error("The export destination changed while its recovery copy was made. Choose it again.");
        recoveryCopy_ = copied;
        kept = original;
    }
    replacement_ = ConfirmedExportDestination{confirmed->path, kept};
    recovery_ = backup;
    lease.reset(); // leave the native Trash operation free to open the file
    checkCancellation(stop);
    if (!moveToTrash || !moveToTrash(confirmed->path, *kept)) {
        checkCancellation(stop);
        throw std::runtime_error("The existing export could not be moved to the Trash.");
    }
    if (revisionAt(confirmed->path))
        throw std::runtime_error("A file occupies the export destination after moving the former output to the Trash.");
    checkCancellation(stop);
}

std::string ExportDestinationTransaction::publish(std::vector<render::Entry>& entries, std::stop_token stop,
                                                  media::PublicationReceiptHooks hooks) {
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
    const auto recoveryDirectory = stage_ / "recovery";
    fs::create_directory(recoveryDirectory);
    std::string warnings;
    if (recoveryUnflushed_)
        appendWarning(warnings, "This volume cannot flush files to disk, so the former export's private copy "
                                "was kept without that guarantee.");
    for (auto& entry : entries) {
        checkCancellation(stop);
        const auto source = entry.result.output;
        render::Result delivery;
        delivery.output = directory_ / source.filename();
        // The refusal names the file that is in the way.
        const auto collision = "The export destination already exists: " + media::pathUtf8(source.filename()) + ".";
        render::detail::prepareOutput(delivery, entry.job.collision, render::pcmSuffix(entry.job.container),
                                      collision.c_str());
        const auto displaced = recoveryDirectory / (".delivery-" + std::to_string(published_.size()));
        auto& publication = published_.emplace_back(Publication{
            delivery.output, displaced, media::PublicationReceipt(displaced)});
        render::detail::publishOutput(source, delivery, publication.receipt, hooks, collision.c_str());
        if (publication.receipt.inspect())
            throw std::runtime_error("An export file changed during delivery.");
        appendWarning(warnings, delivery.publication->warning);
        entry.result.output = std::move(delivery.output);
        entry.result.publication = std::move(delivery.publication);
        entry.job.directory = directory_;
    }

    checkCancellation(stop);
    readyToCommit_ = true;
    return warnings;
}

bool ExportDestinationTransaction::commit(std::stop_token stop, std::error_code* cleanupError) noexcept {
    if (settled_ || !readyToCommit_ || stop.stop_requested())
        return false;
    settled_ = true;
    published_.clear();
    const auto error = cleanOwnedStage(false);
    if (cleanupError)
        *cleanupError = error;
    return true;
}

std::error_code ExportDestinationTransaction::cleanOwnedStage(bool keepRecovery) noexcept {
    std::error_code error;
    for (const auto& directory : jobDirectories_) {
        const auto removed = cleanStage(directory);
        if (!error)
            error = removed;
    }
    if (!keepRecovery && !error) {
        try {
            error = cleanStage(stage_ / "recovery");
        } catch (...) {
            error = std::make_error_code(std::errc::not_enough_memory);
        }
    }
    stageOwner_.reset();
    // A Win reader or filesystem can delay private cleanup. Keep the
    // ownership markers for the next sweep until the payloads have gone.
    if (!keepRecovery && !error)
        error = cleanStage(stage_);
    return error;
}

std::string ExportDestinationTransaction::rollback() {
    if (settled_)
        return {};
    bool keepRecovery = false;
    for (auto it = published_.rbegin(); it != published_.rend(); ++it) {
        it->rollbackError = it->receipt.rollback();
        keepRecovery |= it->receipt.retainsDisplacedFile();
        it->receipt.release();
    }

    bool keepFormerExport = false, restorationSyncFailed = false, checkedRename = false;
    if (replacement_ && replacement_->existing && !recovery_.empty()) {
        std::error_code error;
        const auto& path = replacement_->path;
        const auto present = media::readFileRevision(path, error);
        if (!present && error == std::errc::no_such_file_or_directory) {
            keepFormerExport = bool(recoveryCopy_ ? restoreRecoveryCopy(recovery_, path, *recoveryCopy_, hooks_, checkedRename)
                                                  : restoreRecoveryLink(recovery_, path, replacement_->existing->identity));
            restorationSyncFailed = !keepFormerExport && bool(media::syncPublishedDirectory(directory_));
        } else {
            // The same inode already at the selected name is the former file.
            // Its ctime can have changed during the Trash attempt.
            keepFormerExport = !present || present->identity != replacement_->existing->identity;
        }
        keepRecovery |= keepFormerExport;
    }
    settled_ = true;
    const auto cleanupError = cleanOwnedStage(keepRecovery);

    // Every disk action is settled before allocating any diagnostic text.
    std::string warnings;
    for (const auto& publication : published_) {
        if (publication.rollbackError)
            appendWarning(warnings, "A delivered path could not be cleared safely: " + media::pathUtf8(publication.path) + ".");
        if (publication.receipt.retainsDisplacedFile())
            appendWarning(warnings, "A file moved during rollback is at " + media::pathUtf8(publication.recovery) + ".");
    }
    published_.clear();
    if (keepFormerExport)
        appendWarning(warnings, "The former export could not be restored at " + media::pathUtf8(replacement_->path) +
                                    "; its recovery copy is at " + media::pathUtf8(recovery_) + ".");
    if (checkedRename)
        appendWarning(warnings, "The former export was restored at " + media::pathUtf8(replacement_->path) +
                                    " with a plain rename, because this volume has no exclusive rename; the name was"
                                    " free just before, but a file saved there at that instant could have been replaced.");
    if (restorationSyncFailed)
        appendWarning(warnings, "The former export was restored, but its directory sync could not be confirmed.");
    if (cleanupError)
        appendWarning(warnings, "Could not remove export staging at " + media::pathUtf8(stage_) +
                                    " (" + cleanupError.message() + ").");
    return warnings;
}

} // namespace adi::ui
