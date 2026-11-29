// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/job_media_lease.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include <stdexcept>

namespace adi::media {
namespace {

std::unique_ptr<ProjectJobAdmission> lockSongRetirement(Store& song, std::uint32_t domain) {
    const auto* bound = song.boundFileLease();
    if (song.readOnly() || !bound)
        throw std::runtime_error("media retirement needs a writable song with a bound native file");
    std::error_code admissionError;
    auto admission = ProjectJobAdmission::acquire(bound->path(), bound->identity(), domain,
                                                   ProjectJobAdmissionMode::exclusive, admissionError);
    if (!admission)
        throw std::filesystem::filesystem_error("could not take exclusive media-job admission", bound->path(), admissionError);
    return admission;
}

MediaProtection jobProtection(const MediaRetirementGuard& jobs, const std::filesystem::path& path) {
    std::error_code pathError;
    const auto identity = readFileIdentity(path, pathError);
    if (!identity && pathError != std::errc::no_such_file_or_directory) return MediaProtection::unknown;
    const auto state = jobs.protection(path, identity.value_or(FileIdentity{}));
    if (state == JobMediaProtection::held) return MediaProtection::held;
    return state == JobMediaProtection::clear ? MediaProtection::clear : MediaProtection::unknown;
}

SongTrashRemoval removeRetiredMedia(Store& song, const MediaRetirementLedger& ledger,
    const std::filesystem::path& trashFolder, std::uint32_t admissionDomain,
    std::span<const MediaReferenceRoot> otherRoots, std::optional<std::chrono::days> age,
    std::chrono::sys_seconds now) {
    if (audio::onAudioThread || (age && *age <= std::chrono::days::zero())) return {};
    try {
        const auto admission = lockSongRetirement(song, admissionDomain);
        const MediaRetirementGuard jobs;
        const auto root = projectFolder(song);
        const MediaProtectionCheck protection = [&](const OwnedMediaRetirement& source, const std::filesystem::path& stored) {
            const auto held = jobProtection(jobs, stored);
            if (held != MediaProtection::clear) return held;
            std::error_code pathError;
            const auto revision = readFileRevision(stored, pathError);
            if (!revision) return MediaProtection::unknown;
            const auto refs = checkMediaRetirementReferences(root, {source, *revision}, referencedFiles(song), otherRoots);
            if (!refs.error.empty()) throw std::runtime_error(refs.error);
            return refs.protection;
        };
        if (age) return purgeSongTrash(song.db(), ledger, root, trashFolder, protection, *age, now);
        return emptySongTrash(song.db(), ledger, root, trashFolder, protection);
    } catch (const std::exception& failure) {
        SongTrashRemoval refused;
        refused.errors.emplace_back(failure.what());
        return refused;
    }
}

} // namespace

std::optional<SongTrashJobSource> captureSongTrashJobSource(const Store& song) {
    if (audio::onAudioThread || song.readOnly() || !song.boundFileLease()) return {};
    const auto& lease = *song.boundFileLease();
    return SongTrashJobSource{lease.path(), lease.identity()};
}

MediaRetirementDrainResult runSongTrashJob(
    const SongTrashJobSource& source, const MediaRetirementLedger& ledger, const std::filesystem::path& trashFolder,
    std::uint32_t admissionDomain, std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::sys_seconds now, std::stop_token stop) {
    if (audio::onAudioThread || stop.stop_requested()) return {};
    StoreError openError{};
    const auto song = Store::openBound(source.project, source.identity, openError);
    if (!song) return {0, 0, 0, {std::string("could not reopen the song captured for media retirement. ") + toString(openError)}};
    return retireUnreachableSongMedia(*song, ledger, trashFolder, admissionDomain, otherRoots, now, stop);
}

MediaRetirementDrainResult retireUnreachableSongMedia(
    Store& song, const MediaRetirementLedger& ledger, const std::filesystem::path& trashFolder,
    std::uint32_t admissionDomain, std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::sys_seconds now, std::stop_token stop) {
    MediaRetirementDrainResult refused;
    if (audio::onAudioThread) return refused;
    try {
        const auto admission = lockSongRetirement(song, admissionDomain);
        const MediaRetirementGuard jobs;
        const MediaProtectionCheck protection = [&](const auto&, const std::filesystem::path& physicalPath) {
            return jobProtection(jobs, physicalPath);
        };
        const auto inventory = [&](SQLite::Database& writer, std::stop_token token) {
            if (&writer == &song.db()) return referencedFiles(song, token);
            return ReferencedFilesResult{{}, "retirement inventory must read the active song writer"};
        };
        return drainMediaRetirement(song.db(), ledger, projectFolder(song), trashFolder, inventory,
                                    otherRoots, protection, now, stop);
    } catch (const std::exception& failure) {
        refused.errors.emplace_back(failure.what());
        return refused;
    }
}

SongTrashRemoval emptyRetiredSongMedia(Store& song, const MediaRetirementLedger& ledger,
    const std::filesystem::path& trashFolder, std::uint32_t domain, std::span<const MediaReferenceRoot> otherRoots) {
    return removeRetiredMedia(song, ledger, trashFolder, domain, otherRoots, {}, {});
}
SongTrashRemoval purgeRetiredSongMedia(Store& song, const MediaRetirementLedger& ledger,
    const std::filesystem::path& trashFolder, std::uint32_t domain, std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::days age, std::chrono::sys_seconds now) {
    return removeRetiredMedia(song, ledger, trashFolder, domain, otherRoots, age, now);
}

} // namespace adi::media
