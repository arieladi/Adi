// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/media/referenced_files.hpp"
#include "adi/media/song_trash.hpp"
#include <functional>
#include <span>

namespace adi::media {

struct OwnedMediaRevision {
    OwnedMediaRetirement source;
    FileRevision revision;
};

struct MediaRetirementPlan {
    std::vector<OwnedMediaRevision> candidates;
    std::string error;
    explicit operator bool() const noexcept { return error.empty(); }
};

// The publisher supplies ownership and a native revision for each path it
// created. Take both history inventories in the owning transaction. Keep the
// candidates only if that transaction commits. Planning performs no file I/O.
[[nodiscard]] MediaRetirementPlan planMediaRetirement(
    const ReferencedFilesResult& before, const ReferencedFilesResult& after,
    std::span<const OwnedMediaRevision> owned);

struct MediaReferenceRoot {
    std::filesystem::path mediaBase;
    std::reference_wrapper<const ReferencedFilesResult> inventory;
};

struct MediaRetirementReferenceCheck {
    MediaProtection protection = MediaProtection::unknown;
    std::string error;
};

// Verify reachability for the original path and identity, including when the
// source is absent during recovery of an interrupted retirement.
[[nodiscard]] MediaRetirementReferenceCheck checkMediaRetirementReferences(
    const std::filesystem::path& songRoot, const OwnedMediaRevision& candidate,
    const ReferencedFilesResult& current, std::span<const MediaReferenceRoot> otherProtectingRoots = {},
    std::stop_token = {});

enum class RetirementProof { verified, referenced, unproved };

struct MediaRetirementVerification {
    RetirementProof proof = RetirementProof::unproved;
    std::string error;
};

// Recheck an existing candidate against current project, sibling and backup
// inventories, then verify that its bytes and native revision still match the
// ownership proof. Run on a worker or owner outside the journal transaction.
// A drain still needs serialized job admission and the mover's final checks.
[[nodiscard]] MediaRetirementVerification verifyMediaRetirement(
    const std::filesystem::path& songRoot, const OwnedMediaRevision& candidate,
    const ReferencedFilesResult& current, std::span<const MediaReferenceRoot> otherProtectingRoots = {},
    std::stop_token = {});

} // namespace adi::media
