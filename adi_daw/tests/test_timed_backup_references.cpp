// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/timed_backup_references.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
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

void backupProtectsMediaAfterBranchDrop() {
    test::TempDirectory temporary{"backup_media", "project"};
    const auto folder = fs::canonical(temporary.path());
    const auto project = folder / "Song.adi";
    StoreError openError{};
    auto song = Store::create(project, openError);
    require(song != nullptr, toString(openError));
    const fs::path relative = "audio/example.bin";
    const auto file = folder / relative;
    fs::create_directory(file.parent_path());
    std::ofstream(file, std::ios::binary) << "protected media bytes";
    const auto digest = blake3FileWithRevision(file, {});
    require(digest.hash && digest.revision, "verify the source before backup");
    require(importMedia(*song, file, 1, 1).ok, "add the original reference");
    const auto saved = Store::writeProjectBackup(project, 1700000001000000LL);
    require(saved.ok, "write a real timed backup: " + saved.error);
    const auto backups = Store::projectBackups(project, true);
    require(backups.size() == 1, "locate a real managed timed backup");
    History history(*song);
    require(history.undo().ok, "undo the media import");
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Another line"}};
    const auto fork = OpJournal(*song).commit(rename);
    require(fork.ok && fork.keptRedoBranch, "fork a line without the media");
    require(history.dropBranch(*fork.keptRedoBranch).ok, "drop the retained line");
    const auto present = referencedFiles(*song);
    require(present && present.references.empty(), "current and reachable project history no longer have it");
    const OwnedMediaRevision pending{{relative, digest.hash.hex}, *digest.revision};
    const auto without = verifyMediaRetirement(folder, pending, present);
    require(without.proof == RetirementProof::verified, "no other root holds the verified file");
    const auto protecting = timedBackupReferences(*song);
    require(protecting.error.empty(), protecting.error);
    require(protecting.backups.size() == 1 && protecting.backups.front().folder == backups.front().path.parent_path(),
            "use the real managed backup and its rebased media folder");
    const auto roots = protecting.roots();
    const auto held = verifyMediaRetirement(folder, pending, present, roots);
    require(held.proof == RetirementProof::referenced && blake3FileWithRevision(file, {}).revision == digest.revision,
            "a backup-only reference preserves the verified original revision");

    auto sidecar = backups.front().path;
    sidecar += "-journal";
    std::ofstream(sidecar, std::ios::binary) << "unrecovered backup sidecar";
    require(Store::projectBackups(project, true).empty(), "the backup picker still hides unavailable backups");
    const auto unavailable = timedBackupReferences(*song);
    bool refused = false;
    try {
        (void)unavailable.roots();
    } catch (const std::runtime_error&) {
        refused = true;
    }
    require(!unavailable.error.empty() && refused && blake3FileWithRevision(file, {}).revision == digest.revision,
            "an unavailable managed backup leaves retirement protection unproved");
    fs::remove(sidecar);

    const auto unrelatedPath = backups.front().path.parent_path() / "Song - unrelated.adi";
    auto unrelated = Store::create(unrelatedPath, openError);
    require(unrelated != nullptr, "create an ordinary project with a similar filename");
    unrelated.reset();
    fs::remove(backups.front().path);
    const auto expired = timedBackupReferences(*song);
    require(expired.error.empty() && expired.backups.empty() &&
            verifyMediaRetirement(folder, pending, present, expired.roots()).proof == RetirementProof::verified,
            "an expired backup stops protecting the file");
}
} // namespace

int main() {
    try {
        backupProtectsMediaAfterBranchDrop();
        std::puts("PASS managed backup-only media protection");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
}
