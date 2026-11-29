// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/retirement_plan.hpp"

namespace adi::media {

struct BackupMediaInventory {
    std::filesystem::path folder;
    ReferencedFilesResult files;
};
struct BackupMediaInventories {
    std::vector<BackupMediaInventory> backups;
    std::string error;

    // Throws when the backup inventory is incomplete.
    std::vector<MediaReferenceRoot> roots() const;
};

// An optional additional retirement root. The song owner selects whether timed
// backups are protected. Each backup's own paths were rebased during capture.
[[nodiscard]] BackupMediaInventories timedBackupReferences(const Store&, std::stop_token = {});

} // namespace adi::media
