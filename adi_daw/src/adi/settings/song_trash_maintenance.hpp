// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/media/song_trash_dispatch.hpp"
#include "adi/settings/store.hpp"
#include "adi/store.hpp"

namespace adi::settings {

// The caller chooses when to run maintenance and supplies complete current
// protection roots. Read the current preference at invocation on the owner.
[[nodiscard]] inline media::SongTrashRemoval runSongTrashAgeMaintenance(
    Store& song, const AppSettings& preferences, std::span<const media::MediaReferenceRoot> otherRoots,
    std::chrono::sys_seconds now) {
    if (preferences.app() != appdata::App::Daw) return {};
    const auto age = preferences.get("files.trashPurgeDays");
    if (!age.is_number_integer()) return {};
    return song.purgeConfiguredSongTrashByAge(otherRoots, std::chrono::days{age.get<int>()}, now);
}

} // namespace adi::settings
