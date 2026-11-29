// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/retirement_drain.hpp"

namespace adi::media {

struct SongTrashJobSource {
    std::filesystem::path project;
    FileIdentity identity;
};

[[nodiscard]] std::optional<SongTrashJobSource> captureSongTrashJobSource(const Store&);
[[nodiscard]] MediaRetirementDrainResult runSongTrashJob(
    const SongTrashJobSource&, const MediaRetirementLedger&, const std::filesystem::path& trashFolder,
    std::uint32_t admissionDomain, std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::sys_seconds now, std::stop_token = {});

// Coordinator for the owner after a durable history edit. The caller assigns
// the same native admission domain to jobs and supplies any other roots.
[[nodiscard]] MediaRetirementDrainResult retireUnreachableSongMedia(
    Store&, const MediaRetirementLedger&, const std::filesystem::path& trashFolder,
    std::uint32_t admissionDomain, std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::sys_seconds now, std::stop_token = {});

[[nodiscard]] SongTrashRemoval emptyRetiredSongMedia(
    Store&, const MediaRetirementLedger&, const std::filesystem::path& trashFolder,
    std::uint32_t admissionDomain, std::span<const MediaReferenceRoot> otherRoots);
[[nodiscard]] SongTrashRemoval purgeRetiredSongMedia(
    Store&, const MediaRetirementLedger&, const std::filesystem::path& trashFolder,
    std::uint32_t admissionDomain, std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::days minimumAge, std::chrono::sys_seconds now);

} // namespace adi::media
