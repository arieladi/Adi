// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace {
using namespace adi;
using namespace adi::media;
namespace fs = std::filesystem;
void require(bool passed, const std::string& message) {
    if (!passed) throw std::runtime_error(message);
}

void admittedJobDefersRetirement() {
    test::TempDirectory temporary{"trash_dispatch", "project"};
    const auto root = fs::canonical(temporary.path());
    const auto project = root / "Song.adi";
    StoreError openError{};
    auto song = Store::create(project, openError);
    require(song != nullptr, toString(openError));
    const MediaRetirementLedger ledger{"test.retirement.dispatch"};
    constexpr auto domain = std::uint32_t{5};
    constexpr auto trash = "TestVault";
    const fs::path relative = "audio/example.bin";
    fs::create_directory(root / relative.parent_path());
    const auto source = root / relative;
    std::ofstream(root / "stage", std::ios::binary) << "protected media bytes";
    const auto publication = publishFile(root / "stage", source);
    require(publication.status == PublishStatus::published && publication.durabilityConfirmed, "publish a managed source");
    const auto digest = blake3FileWithRevision(source, {});
    require(digest.hash && digest.revision, "verify the source before the edit");
    const OwnedMediaRevision receipt{{relative, digest.hash.hex}, *digest.revision};
    {
        SQLite::Transaction writer(song->db());
        require(ledger.recordPublication(song->db(), receipt, publication), "enroll the owned source");
        writer.commit();
    }
    require(importMedia(*song, source, 1, 1).ok, "add the original reference");
    const auto* owner = song->boundFileLease();
    require(owner != nullptr, "read the open project's native lease binding");
    std::error_code lockError;
    auto entering = ProjectJobAdmission::acquire(owner->path(), owner->identity(), domain,
                                                 ProjectJobAdmissionMode::shared, lockError);
    require(entering != nullptr, "admit a job before it reads the database: " + lockError.message());

    History history(*song);
    require(history.undo().ok, "undo the media import");
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Another line"}};
    const auto fork = OpJournal(*song).commit(rename);
    require(fork.ok && fork.keptRedoBranch, "fork a line without the media");
    require(history.dropBranch(*fork.keptRedoBranch, ledger).ok, "drop the retained line and stage its media");
    require(ledger.load(song->db()).pending.size() == 1 && fs::exists(source), "history stages an intent before any move");
    const std::chrono::sys_seconds now{std::chrono::seconds{123456}};
    const auto deferred = retireUnreachableSongMedia(*song, ledger, trash, domain, {}, now);
    require(deferred.moved == 0 && fs::exists(source) && !fs::exists(root / trash),
            "an admitted job protects the source before it has read or opened it");
    require(ledger.load(song->db()).pending.size() == 1, "the refusal retains the durable intent");
    entering.reset();
    const auto retired = retireUnreachableSongMedia(*song, ledger, trash, domain, {}, now);
    const auto listing = listSongTrash(song->db(), ledger, root, trash);
    require(retired.errors.empty() && retired.moved == 1 && retired.pending == 0 && !fs::exists(source) &&
            listing.entries.size() == 1 && listing.error.empty() && listing.totalBytes == digest.revision->size,
            "the same intent moves once with its byte count after the job releases it");
    const auto stored = listing.entries.front().storedPath;
    const auto ageOff = purgeRetiredSongMedia(*song, ledger, trash, domain, {}, std::chrono::days::zero(),
                                              now + std::chrono::days(31));
    require(ageOff.removedCount == 0 && ageOff.errors.empty() && fs::is_regular_file(stored),
            "the zero default leaves the acknowledged audio untouched after a month");
    const auto protectedBackup = ReferencedFilesResult{{{relative, {}, "example.bin", receipt.source.blake3}}, {}};
    const MediaReferenceRoot backup{root, std::cref(protectedBackup)};
    const auto held = emptyRetiredSongMedia(*song, ledger, trash, domain, std::span(&backup, 1));
    require(held.removedCount == 0 && fs::is_regular_file(stored),
            "explicit Empty preserves a retired file that another included root now refers to");
    const auto empty = emptyRetiredSongMedia(*song, ledger, trash, domain, {});
    require(empty.errors.empty() && empty.removedCount == 1 && empty.removedBytes == digest.revision->size &&
            !fs::exists(stored), "explicit Empty removes exactly the acknowledged unreachable bytes");
}

void queuedJobOwnsItsOriginalProject() {
    test::TempDirectory temporary{"trash_job", "project"};
    const auto root = fs::canonical(temporary.path());
    const auto project = root / "Song.adi";
    const auto replacement = root / "Replacement.adi";
    const auto original = root / "Original.adi";
    const auto mediaFile = root / "original.bin";
    StoreError openError{};
    auto song = Store::create(project, openError);
    require(song != nullptr, "create original project");
    const MediaRetirementLedger ledger{"test.trash.job-source"};
    std::ofstream(root / "private-stage", std::ios::binary) << "separate song media";
    const auto publication = publishFile(root / "private-stage", mediaFile);
    const auto hash = blake3FileWithRevision(mediaFile, {});
    require(hash.hash && hash.revision && publication.durabilityConfirmed, "publish owned file");
    const OwnedMediaRevision owned{{mediaFile.filename(), hash.hash.hex}, *hash.revision};
    {
        SQLite::Transaction writer(song->db());
        require(ledger.recordPublication(song->db(), owned, publication), "retain native publisher receipt");
        ledger.stage(song->db(), {{owned}, {}});
        writer.commit();
    }
    const auto job = captureSongTrashJobSource(*song);
    require(job.has_value(), "capture maintenance for original native file");
    require(song->saveCopy(replacement, StoreFileCollision::Fail, StoreCopyPolicy::preserve).ok,
            "make a different project image with the same pending intent");
    song.reset();
    fs::rename(project, original);
    fs::rename(replacement, project);
    const std::chrono::sys_seconds now{std::chrono::seconds(123456)};
    const auto stale = runSongTrashJob(*job, ledger, "TestVault", 5, {}, now);
    require(stale.moved == 0 && !stale.errors.empty() && fs::is_regular_file(mediaFile) &&
            !fs::exists(root / "TestVault"), "a different database at the saved pathname cannot run the queued job");
    fs::rename(project, replacement);
    fs::rename(original, project);
    const auto drained = runSongTrashJob(*job, ledger, "TestVault", 5, {}, now);
    require(drained.errors.empty() && drained.moved == 1 && !fs::exists(mediaFile),
            "the original native file can run the same pending receipt once");
}
} // namespace

int main() {
    try {
        admittedJobDefersRetirement();
        queuedJobOwnsItsOriginalProject();
        std::puts("PASS admitted job fences actual history retirement");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
