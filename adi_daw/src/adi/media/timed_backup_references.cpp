// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/media/timed_backup_references.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include <stdexcept>

namespace adi::media {

std::vector<MediaReferenceRoot> BackupMediaInventories::roots() const {
    if (!error.empty()) throw std::runtime_error(error);
    std::vector<MediaReferenceRoot> result;
    for (const auto& backup : backups) result.push_back({backup.folder, std::cref(backup.files)});
    return result;
}

BackupMediaInventories timedBackupReferences(const Store& project, std::stop_token stop) {
    if (audio::onAudioThread) return {{}, "backup media inventory requires an owner or worker thread"};
    try {
        const auto checkStop = [&] {
            if (stop.stop_requested()) throw std::runtime_error("backup media inventory cancelled");
        };
        checkStop();
        BackupMediaInventories result;
        for (const auto& backup : Store::projectBackupsForProtection(project.path())) {
            checkStop();
            std::error_code pathError;
            if (readFileRevision(backup.path, pathError) != backup.revision)
                throw std::runtime_error("timed backup changed before media inventory: " + pathUtf8(backup.path));
            StoreError openError{};
            const auto stored = Store::open(backup.path, openError, true);
            if (!stored || openError != StoreError::Ok)
                throw std::runtime_error("cannot open timed backup for media inventory: " + pathUtf8(backup.path));
            auto files = referencedFiles(*stored, stop);
            if (!files) throw std::runtime_error(pathUtf8(backup.path) + ": " + files.error);
            if (readFileRevision(backup.path, pathError) != backup.revision)
                throw std::runtime_error("timed backup changed during media inventory: " + pathUtf8(backup.path));
            result.backups.push_back({projectFolder(*stored), std::move(files)});
        }
        checkStop();
        return result;
    } catch (const std::exception& failure) {
        return {{}, failure.what()};
    }
}

} // namespace adi::media
