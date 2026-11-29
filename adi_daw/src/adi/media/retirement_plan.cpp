// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/retirement_plan.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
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

bool ownedPath(const fs::path& path) {
    return !path.empty() && !path.has_root_path() && std::ranges::all_of(path, [](const fs::path& part) {
        const auto& name = part.native();
        if (part.empty() || part == "." || part == ".." ||
            name.find(fs::path::value_type{}) != fs::path::string_type::npos) return false;
#if defined(_WIN32)
        if (name.find(L':') != std::wstring::npos || name.back() == L'.' || name.back() == L' ') return false;
#endif
        return true;
    });
}

bool verifiedDigest(std::string_view hash) {
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool missing(const std::error_code& error) {
    return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory;
}

struct Cancelled {};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw Cancelled{};
}

bool refersTo(const MediaReferenceRoot& root, const fs::path& source,
              const FileIdentity& identity, std::stop_token stop) {
    if (!root.inventory.get()) throw std::runtime_error("incomplete media reference inventory: " + root.inventory.get().error);
    if (!root.mediaBase.is_absolute()) throw std::runtime_error("media inventory has no absolute base");
    for (const auto& reference : root.inventory.get().references) {
        checkStop(stop);
        for (const auto& alias : mediaReferencePaths(root.mediaBase, reference)) {
            if (alias == source) return true;
            std::error_code error;
            const auto status = fs::status(alias, error);
            if (missing(error)) {
                // A restored reference can name the original pathname while its
                // bytes are already in trash. Resolve the existing prefix too.
                auto intended = fs::weakly_canonical(alias, error);
                if (error) throw fs::filesystem_error("inspect retained media alias", alias, error);
#if defined(_WIN32)
                auto preferredSource = source;
                // A ledger path is encoded with portable '/' separators. The
                // canonical prefix on Windows uses '\\'. CompareStringOrdinal
                // folds case but treats those separators as different text.
                preferredSource.make_preferred();
                intended.make_preferred();
                const auto spelling = CompareStringOrdinal(intended.c_str(), -1, preferredSource.c_str(), -1, TRUE);
                if (spelling == CSTR_EQUAL) return true;
                if (spelling == 0) throw std::runtime_error("could not compare retained media path");
#else
                if (intended == source) return true;
#endif
                continue;
            }
            if (error) throw fs::filesystem_error("inspect retained media alias", alias, error);
            if (!fs::is_regular_file(status)) continue;
            const auto actual = readFileIdentity(alias, error);
            if (!actual) throw fs::filesystem_error("identify retained media alias", alias, error);
            if (*actual == identity) return true;
        }
    }
    return false;
}
bool isReferenced(const fs::path& root, const OwnedMediaRevision& candidate,
                  const ReferencedFilesResult& current, std::span<const MediaReferenceRoot> others,
                  std::stop_token stop) {
    const auto source = root / candidate.source.relativePath;
    if (refersTo({root, current}, source, candidate.revision.identity, stop)) return true;
    for (const auto& protecting : others)
        if (refersTo(protecting, source, candidate.revision.identity, stop)) return true;
    return false;
}
} // namespace

MediaRetirementPlan planMediaRetirement(const ReferencedFilesResult& before, const ReferencedFilesResult& after,
                                       std::span<const OwnedMediaRevision> owned) {
    if (!before) return {{}, before.error};
    if (!after) return {{}, after.error};
    std::map<fs::path, std::set<std::string_view>> prior;
    std::set<fs::path> surviving;
    for (const auto& reference : before.references)
        if (!reference.relativePath.empty()) prior[reference.relativePath].insert(reference.blake3);
    for (const auto& reference : after.references)
        if (!reference.relativePath.empty()) surviving.insert(reference.relativePath);

    std::map<fs::path, const OwnedMediaRevision*> claims;
    for (const auto& candidate : owned) {
        const auto& path = candidate.source.relativePath;
        const auto& digest = candidate.source.blake3;
        if (!ownedPath(path) || !verifiedDigest(digest)) return {{}, "invalid owned media proof"};
        const auto [existing, inserted] = claims.try_emplace(path, &candidate);
        if (!inserted && (existing->second->source.blake3 != digest || existing->second->revision != candidate.revision))
            return {{}, "conflicting ownership proofs for " + pathUtf8(path)};
    }
    MediaRetirementPlan result;
    for (const auto& [path, claim] : claims) {
        const auto previous = prior.find(path);
        if (previous != prior.end() && previous->second.contains(claim->source.blake3) && !surviving.contains(path))
            result.candidates.push_back(*claim);
    }
    return result;
}

MediaRetirementReferenceCheck checkMediaRetirementReferences(const fs::path& songRoot, const OwnedMediaRevision& candidate,
                                                               const ReferencedFilesResult& current,
                                                               std::span<const MediaReferenceRoot> others, std::stop_token stop) {
    if (audio::onAudioThread) return {MediaProtection::unknown, "media retirement requires an owner or worker"};
    try {
        checkStop(stop);
        if (!ownedPath(candidate.source.relativePath) || !verifiedDigest(candidate.source.blake3))
            return {MediaProtection::unknown, "invalid owned media proof"};
        const auto held = isReferenced(fs::canonical(songRoot), candidate, current, others, stop);
        return {held ? MediaProtection::held : MediaProtection::clear, {}};
    } catch (const Cancelled&) {
        return {MediaProtection::unknown, "media retirement verification cancelled"};
    } catch (const std::exception& error) {
        return {MediaProtection::unknown, error.what()};
    }
}

MediaRetirementVerification verifyMediaRetirement(const fs::path& songRoot, const OwnedMediaRevision& candidate,
                                                  const ReferencedFilesResult& current,
                                                  std::span<const MediaReferenceRoot> otherProtectingRoots,
                                                  std::stop_token stop) {
    if (audio::onAudioThread) return {RetirementProof::unproved, "media retirement requires an owner or worker"};
    try {
        checkStop(stop);
        if (!ownedPath(candidate.source.relativePath) || !verifiedDigest(candidate.source.blake3))
            return {RetirementProof::unproved, "invalid owned media proof"};
        if (!current) return {RetirementProof::unproved, "incomplete current media inventory: " + current.error};
        const auto root = fs::canonical(songRoot);
        const auto source = root / candidate.source.relativePath;
        if (fs::canonical(source) != source || !fs::is_regular_file(fs::symlink_status(source)))
            return {RetirementProof::unproved, "owned media path is not an ordinary local file: " + pathUtf8(source)};
        std::error_code error;
        if (readFileRevision(source, error) != candidate.revision)
            return {RetirementProof::unproved, "owned media revision changed: " + pathUtf8(source)};
        if (isReferenced(root, candidate, current, otherProtectingRoots, stop))
            return {RetirementProof::referenced, {}};
        const auto verified = blake3FileWithRevision(source, stop);
        checkStop(stop);
        if (!verified.hash || verified.hash.hex != candidate.source.blake3 || verified.revision != candidate.revision)
            return {RetirementProof::unproved, "owned media bytes or revision changed: " + pathUtf8(source)};
        return {RetirementProof::verified, {}};
    } catch (const Cancelled&) {
        return {RetirementProof::unproved, "media retirement verification cancelled"};
    } catch (const std::exception& error) {
        return {RetirementProof::unproved, error.what()};
    }
}

} // namespace adi::media
