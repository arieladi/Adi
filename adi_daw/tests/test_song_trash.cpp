// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/media/song_trash.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_ledger.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string_view>
#include <system_error>

namespace {
namespace fs = std::filesystem;
using namespace adi::media;
using namespace std::chrono;

struct Temp {
    fs::path path = fs::temp_directory_path() /
        ("adi-song-trash-" + std::to_string(steady_clock::now().time_since_epoch().count()));
    Temp() { fs::create_directory(path); }
    ~Temp() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

int failures = 0;

void check(bool condition, std::string_view message) {
    if (condition) return;
    std::cerr << "FAIL " << message << '\n';
    ++failures;
}

void write(const fs::path& path, std::string_view content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << content;
    if (!out) throw std::runtime_error("fixture write failed");
}

struct Candidate {
    OwnedMediaRetirement source;
    FileRevision revision;
};

Candidate acquire(const fs::path& root, const fs::path& relative) {
    const auto read = blake3FileWithRevision(root / relative, {});
    if (!read.hash || !read.revision) throw std::runtime_error("fixture identity unavailable");
    return {{relative, read.hash.hex}, *read.revision};
}

const fs::path vault = "caller-supplied";
constexpr sys_seconds start = sys_days{2026y / November / 29};
const MediaProtectionCheck clear = [](const auto&, const auto&) { return MediaProtection::clear; };

struct TestLedger {
    fs::path root;
    SQLite::Database db;
    MediaRetirementLedger ledger{"tests.song-trash-auth"};

    explicit TestLedger(const fs::path& directory)
        : root(fs::canonical(directory))
        , db(pathUtf8(root / "ledger.sqlite"), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE) {
        db.exec("CREATE TABLE adi_meta(key TEXT PRIMARY KEY, value TEXT NOT NULL) STRICT");
    }

    Candidate publish(const fs::path& relative) {
        const auto target = root / relative;
        const auto stage = root / "publisher.part";
        fs::rename(target, stage);
        const auto published = publishFile(stage, target, {}, PublishPolicy::AtomicOnly);
        const auto candidate = acquire(root, relative);
        const OwnedMediaRevision owned{candidate.source, candidate.revision};
        SQLite::Transaction transaction(db);
        if (!ledger.recordPublication(db, owned, published))
            throw std::runtime_error("fixture ownership could not be recorded");
        ledger.stage(db, {{owned}, {}});
        transaction.commit();
        return candidate;
    }

    void acknowledge(const Candidate& candidate) {
        const auto listing = detail::listSongTrashForRecovery(root, vault);
        for (const auto& entry : listing.entries) {
            if (entry.source != candidate.source) continue;
            const auto verified = blake3FileWithRevision(entry.storedPath, {});
            if (!verified.hash || verified.hash.hex != candidate.source.blake3 || !verified.revision ||
                verified.revision->identity != candidate.revision.identity) continue;
            SQLite::Transaction transaction(db);
            if (!ledger.acknowledgeMove(db, {candidate.source, candidate.revision},
                {entry.source, entry.storedPath.lexically_relative(root), *verified.revision}))
                throw std::runtime_error("fixture move could not be acknowledged");
            transaction.commit();
            return;
        }
        throw std::runtime_error("fixture did not find a moved file");
    }
};

void lifecycle() {
    Temp temp;
    const auto root = temp.path / "song";
    write(root / "audio" / "old.wav", "old audio");
    write(root / "audio" / "new.wav", "new audio bytes");
    write(root / "audio" / "still-used.wav", "still owned");
    write(root / "audio" / "unmanaged.wav", "unknown");
    fs::last_write_time(root / "audio" / "new.wav", fs::file_time_type::clock::now() - days{100});
    TestLedger authority(root);
    const auto old = authority.publish("audio/old.wav");
    const auto newer = authority.publish("audio/new.wav");
    const auto held = acquire(root, "audio/still-used.wav");
    const auto keep = [&](const OwnedMediaRetirement& source, const fs::path&) {
        return source.relativePath == held.source.relativePath ? MediaProtection::held : MediaProtection::clear;
    };
    check(moveToSongTrash(root, vault, held.source, held.revision, keep, start).status ==
          TrashMoveStatus::retained && fs::exists(root / held.source.relativePath),
          "latest reachability keeps a formerly owned source");
    check(moveToSongTrash(root, vault, old.source, old.revision, clear, start).status == TrashMoveStatus::moved &&
          !fs::exists(root / old.source.relativePath), "retirement moves known audio");
    check(moveToSongTrash(root, vault, newer.source, newer.revision, clear, start + days{24}).status ==
          TrashMoveStatus::moved, "a second managed file moves");
    authority.acknowledge(old);
    authority.acknowledge(newer);
    const auto listing = listSongTrash(authority.db, authority.ledger, root, vault);
    check(listing.error.empty() && listing.entries.size() == 2 && listing.totalBytes == 24,
          "trash totals the on-disk audio bytes and survives another command");
    if (listing.entries.size() == 2)
        check(blake3File(listing.entries.front().storedPath).hex == old.source.blake3,
              "trash retains the original file contents");
    check(purgeSongTrash(authority.db, authority.ledger, root, vault, clear, days{0}, start + days{30}).removedCount == 0 &&
          listSongTrash(authority.db, authority.ledger, root, vault).entries.size() == 2, "disabled age purge leaves files over a month");
    const auto expired = purgeSongTrash(authority.db, authority.ledger, root, vault, clear, days{10}, start + days{30});
    check(expired.removedCount == 1 && expired.removedBytes == 9 &&
          listSongTrash(authority.db, authority.ledger, root, vault).entries.size() == 1, "enabled purge removes only old moves");
    const auto protectedEmpty = emptySongTrash(authority.db, authority.ledger, root, vault,
        [&](const OwnedMediaRetirement& source, const fs::path& physicalPath) {
            check(source.relativePath == newer.source.relativePath && fs::exists(physicalPath),
                  "Empty rechecks the original reference and present trash name");
            return MediaProtection::held;
        });
    check(protectedEmpty.retainedCount == 1 && protectedEmpty.removedCount == 0,
          "Empty retains audio newly protected by a reference");
    check(!emptySongTrash(authority.db, authority.ledger, root, vault, {}).errors.empty() &&
              listSongTrash(authority.db, authority.ledger, root, vault).entries.size() == 1,
          "Empty cannot act without a known protection check");
    write(root / vault / "user-added.wav", "ordinary user file");
    const auto emptied = emptySongTrash(authority.db, authority.ledger, root, vault, clear);
    check(emptied.removedCount == 1 && emptied.removedBytes == 15 && listSongTrash(authority.db, authority.ledger, root, vault).entries.empty(),
          "explicit Empty removes the remaining managed audio");
    check(fs::exists(root / vault / "user-added.wav") && fs::exists(root / "audio" / "unmanaged.wav"),
          "foreign files are untouched in and outside the trash");
}

void unsafePathsKeepBytes() {
    Temp temp;
    const auto root = temp.path / "song";
    write(root / "audio" / "expected.wav", "expected");
    write(temp.path / "external.wav", "external");
    const auto expected = acquire(root, "audio/expected.wav");
    const auto external = acquire(temp.path, "external.wav");
    check(moveToSongTrash(root, vault, {"../external.wav", external.source.blake3}, external.revision, clear, start)
              .status == TrashMoveStatus::failed && fs::exists(temp.path / "external.wav"),
          "relative escape leaves external audio");
    check(moveToSongTrash(root, "../escape", expected.source, expected.revision, clear, start).status ==
          TrashMoveStatus::failed, "trash folder must be a single song-local component");
    check(moveToSongTrash(root, vault, expected.source, expected.revision, {}, start).status ==
          TrashMoveStatus::retained, "unknown reachability retains committed audio");
    const auto changeDuringCheck = [&](const OwnedMediaRetirement&, const fs::path& path) {
        write(path, "new bytes");
        return MediaProtection::clear;
    };
    check(moveToSongTrash(root, vault, expected.source, expected.revision, changeDuringCheck, start).status ==
          TrashMoveStatus::failed && fs::exists(root / expected.source.relativePath),
          "file changed during the last protection check is preserved");

    std::error_code linkError;
    fs::create_directory_symlink(temp.path, root / "shortcut", linkError);
    if (!linkError) {
        check(moveToSongTrash(root, vault, {"shortcut/external.wav", external.source.blake3}, external.revision,
                              clear, start).status == TrashMoveStatus::failed && fs::exists(temp.path / "external.wav"),
              "a symlink ancestor cannot qualify external media");
        const auto current = acquire(root, "audio/expected.wav");
        check(moveToSongTrash(root, "shortcut", current.source, current.revision, clear, start).status ==
              TrashMoveStatus::failed && fs::exists(root / current.source.relativePath),
              "a symlink cannot serve as the trash folder");
    }
}

void changedEntryIsKept() {
    Temp temp;
    write(temp.path / "a.wav", "initial");
    write(temp.path / "b.wav", "second");
    TestLedger authority(temp.path);
    const auto first = authority.publish("a.wav");
    const auto second = authority.publish("b.wav");
    check(moveToSongTrash(temp.path, vault, first.source, first.revision, clear, start).status ==
              TrashMoveStatus::moved &&
          moveToSongTrash(temp.path, vault, second.source, second.revision, clear, start).status ==
              TrashMoveStatus::moved, "change test moves both fixtures");
    authority.acknowledge(first);
    authority.acknowledge(second);
    const auto listing = detail::listSongTrashForRecovery(temp.path, vault);
    if (listing.entries.size() != 2) return;
    const auto protectedPath = listing.entries[0].storedPath;
    const auto replaceDuringCheck = [&](const OwnedMediaRetirement&, const fs::path& target) {
        if (target == protectedPath) write(target, "different");
        return MediaProtection::clear;
    };
    const auto result = emptySongTrash(authority.db, authority.ledger, temp.path, vault, replaceDuringCheck);
    check(result.removedCount == 1 && result.retainedCount == 1 && !result.errors.empty() &&
          fs::exists(protectedPath), "changed trash entry is retained, and unrelated valid work finishes");
}

void publicationRejectsAChangedRevision() {
    Temp temp;
    const auto source = temp.path / "old.wav";
    const auto destination = temp.path / "retired.wav";
    write(source, "first");
    const auto original = acquire(temp.path, "old.wav");
    write(source, "other");
    fs::last_write_time(source, fs::file_time_type::clock::now() + seconds{2});
    PublishHooks publication;
    publication.expectedSource = original.revision;
    const auto status = publishFile(source, destination, publication, PublishPolicy::AtomicOnly);
    check(status.status == PublishStatus::failed && fs::exists(source) && !fs::exists(destination),
          "publication under the native lease refuses an edited source with the same identity and size");
}

void destinationCollisionIsRetriable() {
    Temp temp;
    write(temp.path / "tone.wav", "owned audio");
    TestLedger authority(temp.path);
    const auto candidate = authority.publish("tone.wav");
    fs::path foreign;
    const auto createCollision = [&](const OwnedMediaRetirement&, const fs::path&) {
        const auto entry = *fs::directory_iterator(temp.path / vault);
        foreign = entry.path() / "audio";
        write(foreign, "our own folder content");
        write(entry.path() / "record.part", "an unrelated file");
        return MediaProtection::clear;
    };
    const auto denied = moveToSongTrash(temp.path, vault, candidate.source, candidate.revision,
                                        createCollision, start);
    check(denied.status == TrashMoveStatus::failed && blake3File(temp.path / "tone.wav").hex ==
              candidate.source.blake3 && fs::exists(foreign) &&
              fs::exists(foreign.parent_path() / "record.part") &&
              detail::listSongTrashForRecovery(temp.path, vault).entries.empty(),
          "the failed publication preserves the source and both foreign files");
    const auto retry = moveToSongTrash(temp.path, vault, candidate.source, candidate.revision, clear, start);
    check(retry.status == TrashMoveStatus::moved && detail::listSongTrashForRecovery(temp.path, vault).entries.size() == 1 &&
              fs::exists(foreign), "the same retired source can be retried at a new entry");
    authority.acknowledge(candidate);
    check(emptySongTrash(authority.db, authority.ledger, temp.path, vault, clear).removedCount == 1 && fs::exists(foreign),
          "Empty after a collision only removes the successfully moved file");
}

} // namespace

int main() {
    lifecycle();
    unsafePathsKeepBytes();
    changedEntryIsKept();
    publicationRejectsAChangedRevision();
    destinationCollisionIsRetriable();
    return failures ? 1 : 0;
}
