// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/retirement_drain.hpp"

#include <functional>

namespace adi::media {

struct SongTrashJobSource {
    std::filesystem::path project;
    FileIdentity identity;
};

// This job owns its original song binding and configuration. The worker
// supplies current inventories for any other roots that can refer to its media.
class SongTrashRetirementJob {
public:
    [[nodiscard]] MediaRetirementDrainResult run(std::span<const MediaReferenceRoot> otherRoots,
        std::chrono::sys_seconds now, std::stop_token = {}) const;
private:
    SongTrashJobSource source_;
    MediaRetirementLedger ledger_;
    std::filesystem::path folder_;
    std::uint32_t admissionDomain_;
    SongTrashRetirementJob(SongTrashJobSource, MediaRetirementLedger, std::filesystem::path, std::uint32_t);
    friend class adi::Store;
};

struct SongTrashConfiguration {
    std::filesystem::path folder;
    MediaRetirementLedger ledger;
    std::uint32_t admissionDomain;
    std::function<void(SongTrashRetirementJob)> enqueue;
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
