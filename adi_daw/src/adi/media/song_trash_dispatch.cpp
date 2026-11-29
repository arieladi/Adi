// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/job_media_lease.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <stdexcept>
#include <utility>

namespace adi::media {
namespace {

void requireNativeSongAuthority(const MediaRetirementLedger& ledger) {
    if (!ledger.hasNativeAuthority())
        throw std::runtime_error("song trash requires native song authority");
}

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
        requireNativeSongAuthority(ledger);
        const auto admission = lockSongRetirement(song, admissionDomain);
        const MediaRetirementGuard jobs;
        const auto root = projectFolder(song);
        const MediaProtectionCheck protection = [&](const OwnedMediaRetirement& source, const std::filesystem::path& stored) {
            const auto original = jobProtection(jobs, root / source.relativePath);
            if (original != MediaProtection::clear) return original;
            const auto vault = jobProtection(jobs, stored);
            if (vault != MediaProtection::clear) return vault;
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

SongTrashRetirementJob::SongTrashRetirementJob(SongTrashJobSource source, MediaRetirementLedger ledger,
    std::filesystem::path folder, std::uint32_t domain)
    : source_(std::move(source)), ledger_(std::move(ledger)), folder_(std::move(folder)), admissionDomain_(domain) {}

MediaRetirementDrainResult SongTrashRetirementJob::run(std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::sys_seconds now, std::stop_token stop) const {
    return runSongTrashJob(source_, ledger_, folder_, admissionDomain_, otherRoots, now, stop);
}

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
    try {
        requireNativeSongAuthority(ledger);
        StoreError openError{};
        const auto song = Store::openBound(source.project, source.identity, openError);
        if (!song)
            return {0, 0, 0, {std::string("could not reopen the song captured for media retirement. ") + toString(openError)}};
        const auto reopenedLedger = ledger.forReopenedStore(*song);
        return retireUnreachableSongMedia(*song, reopenedLedger, trashFolder, admissionDomain, otherRoots, now, stop);
    } catch (const std::exception& failure) {
        return {0, 0, 0, {failure.what()}};
    }
}

MediaRetirementDrainResult retireUnreachableSongMedia(
    Store& song, const MediaRetirementLedger& ledger, const std::filesystem::path& trashFolder,
    std::uint32_t admissionDomain, std::span<const MediaReferenceRoot> otherRoots,
    std::chrono::sys_seconds now, std::stop_token stop) {
    MediaRetirementDrainResult refused;
    if (audio::onAudioThread) return refused;
    try {
        requireNativeSongAuthority(ledger);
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


namespace adi {

bool Store::configureSongTrash(media::SongTrashConfiguration configuration) {
    if (configuration.admissionDomain == 0) {
        lastError_ = "song trash requires a nonzero media-job admission domain";
        return false;
    }
    if (songTrash_ || !configuration.enqueue || !media::captureSongTrashJobSource(*this)) return false;
    if (!configuration.ledger.hasNativeAuthority()) {
        lastError_ = "song trash requires native song authority";
        return false;
    }
    try {
        const auto listing = media::listSongTrash(db(), configuration.ledger, media::projectFolder(*this),
                                                  configuration.folder);
        if (!listing.error.empty()) {
            lastError_ = listing.error;
            return false;
        }
        songTrash_ = std::make_shared<const media::SongTrashConfiguration>(std::move(configuration));
        // A previous session can leave committed intent while an old reader
        // held the bytes. The bound worker checks current protections again.
        (void)dispatchSongTrash();
        return true;
    } catch (const std::exception& failure) {
        lastError_ = failure.what();
        return false;
    }
}

const media::MediaRetirementLedger* Store::songTrashLedger() const noexcept {
    return songTrash_ ? &songTrash_->ledger : nullptr;
}
std::optional<std::uint32_t> Store::songTrashAdmissionDomain() const noexcept {
    return songTrash_ ? std::optional{songTrash_->admissionDomain} : std::nullopt;
}

bool Store::dispatchSongTrash() {
    const auto configuration = songTrash_;
    if (!configuration) return true;
    try {
        const auto source = media::captureSongTrashJobSource(*this);
        if (!source || sqlite3_get_autocommit(db().getHandle()) == 0)
            throw std::runtime_error("song trash dispatch requires a committed writable project view");
        if (!configuration->ledger.load(db()).pending.empty()) {
            configuration->enqueue(media::SongTrashRetirementJob{
                *source, configuration->ledger, configuration->folder, configuration->admissionDomain});
        }
        return true;
    } catch (const std::exception& failure) {
        lastError_ = failure.what();
    } catch (...) {
        lastError_ = "song trash dispatcher failed";
    }
    return false;
}

media::SongTrashListing Store::listSongTrash() {
    const auto configuration = songTrash_;
    if (!configuration || !media::captureSongTrashJobSource(*this)) return {{}, 0, "song trash is not configured"};
    try {
        return media::listSongTrash(db(), configuration->ledger, media::projectFolder(*this), configuration->folder);
    } catch (const std::exception& failure) {
        return {{}, 0, failure.what()};
    }
}

media::SongTrashRemoval Store::emptySongTrash(std::span<const media::MediaReferenceRoot> otherRoots) {
    const auto configuration = songTrash_;
    if (!configuration || !media::captureSongTrashJobSource(*this))
        return {0, 0, 0, {"song trash is not configured"}};
    return media::emptyRetiredSongMedia(*this, configuration->ledger, configuration->folder,
                                        configuration->admissionDomain, otherRoots);
}

media::SongTrashRemoval Store::purgeConfiguredSongTrashByAge(
    std::span<const media::MediaReferenceRoot> otherRoots, std::chrono::days minimumAge,
    std::chrono::sys_seconds now) {
    if (minimumAge <= std::chrono::days::zero()) return {};
    const auto configuration = songTrash_;
    if (!configuration || !media::captureSongTrashJobSource(*this)) return {};
    return media::purgeRetiredSongMedia(*this, configuration->ledger, configuration->folder,
                                       configuration->admissionDomain, otherRoots, minimumAge, now);
}

} // namespace adi
