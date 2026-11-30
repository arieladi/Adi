// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include <juce_core/juce_core.h>
#include <functional>

namespace adi::backup {

// Recycle one expired backup, leaving it in place when recycling is unavailable.
[[nodiscard]] bool moveToTrash(const juce::File&);

// Revalidate the listed backup and hold its exclusive lease through the native recycler.
[[nodiscard]] inline bool trashExpiredBackup(const ProjectBackup& obsolete,
                                             const std::function<bool(const juce::File&)>& recycle = moveToTrash) {
    const auto lease = obsolete.leaseForTrash();
    return lease && recycle(juce::File(juce::String(media::pathUtf8(obsolete.path))));
}

}  // namespace adi::backup
