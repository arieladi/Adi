// SPDX-License-Identifier: GPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/scan_process.hpp"
#include "adi/ui/export_destination.hpp"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/xattr.h>
#endif
#if !defined(_WIN32)
#include <algorithm>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
using adi::render::Collision;
using adi::render::Entry;
using adi::render::Job;
using adi::render::JobState;
using adi::ui::confirmExportDestination;
using adi::ui::ExportDestinationTransaction;
namespace fs = std::filesystem;
int checks = 0, failures = 0;

void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

void write(const fs::path& file, const char* bytes) {
    std::ofstream out(file, std::ios::binary);
    out << bytes;
    if (!out)
        throw std::runtime_error("write export destination fixture");
}

std::string contents(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

bool hasStage(const fs::path& root) {
    for (const auto& file : fs::directory_iterator(root))
        if (file.path().filename().string().starts_with(".adi-export-files-"))
            return true;
    return false;
}

Job exactJob(const fs::path& target) {
    Job job;
    job.directory = target.parent_path();
    job.exactPcmFilename = target.filename().string();
    return job;
}

Entry staged(Job job, const char* filename, const char* bytes) {
    Entry entry;
    entry.job = std::move(job);
    entry.result.output = entry.job.directory / filename;
    entry.result.state = JobState::Completed;
    write(entry.result.output, bytes);
    return entry;
}

template <typename F> bool refused(F action) {
    try {
        action();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

std::stop_source* cancelOnDirectorySync = nullptr;

std::error_code cancelAtDelivery(const fs::path&) {
    cancelOnDirectorySync->request_stop();
    return {};
}

void cancelledReplacement(bool duringDelivery) {
    adi::test::TempDirectory tmp("export_destination", "cancel");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "previous complete export");
    const auto mtime = fs::last_write_time(target);
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
        fs::rename(path, trash);
        return true;
    });
    check(!fs::exists(target) && contents(trash) == "previous complete export",
          "the former output goes to Trash before rendering");
    auto files = std::vector{staged(jobs.front(), "Song.wav", "private and cancelled")};
    std::stop_source stop;
    adi::media::PublicationReceiptHooks hooks;
    if (duringDelivery) {
        cancelOnDirectorySync = &stop;
        hooks.syncDirectory = cancelAtDelivery;
    } else {
        stop.request_stop();
    }
    check(refused([&] { (void)delivery.publish(files, stop.get_token(), hooks); }),
          duringDelivery ? "cancel during the last delivery rolls back before completion"
                         : "a cancelled render cannot publish a staged result");
    cancelOnDirectorySync = nullptr;
    const auto warning = delivery.rollback();
    check(warning.find("could not be restored") == warning.npos && !hasStage(tmp.path()),
          "cancellation removes private partial output");
    check(contents(target) == "previous complete export",
          "cancelling restores the former output at its original path");
    check(fs::last_write_time(target) == mtime, "the recovered output retains its former modification time");
}

#if !defined(_WIN32)
std::error_code cancelWithInaccessibleDestination(const fs::path& directory) {
    std::error_code error;
    fs::permissions(directory, fs::perms::none, fs::perm_options::replace, error);
    if (!error)
        cancelOnDirectorySync->request_stop();
    return error;
}

void failedObservationAfterRename() {
    // An elevated process bypasses the directory access change in the hook.
    if (::geteuid() == 0) {
        std::printf("SKIP: after-rename pathname failure requires an unprivileged user\n");
        return;
    }
    adi::test::TempDirectory tmp("export_destination", "no-path-after-rename");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "former export");
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
        fs::rename(path, trash);
        return true;
    });
    auto files = std::vector{staged(jobs.front(), "Song.wav", "new export")};
    std::stop_source stop;
    cancelOnDirectorySync = &stop;
    adi::media::PublicationReceiptHooks hooks;
    hooks.syncDirectory = cancelWithInaccessibleDestination;
    // The hook runs after rename, just before the transaction tries to observe
    // the newly public name. Restore access before calling its explicit rollback.
    const bool aborted = refused([&] { (void)delivery.publish(files, stop.get_token(), hooks); });
    cancelOnDirectorySync = nullptr;
    fs::permissions(tmp.path(), fs::perms::owner_all, fs::perm_options::replace);
    check(aborted && stop.stop_requested() && contents(target) == "new export",
          "the final rename happened before the cancelled delivery failed");
    const auto warning = delivery.rollback();
    check(contents(target) == "former export" && !hasStage(tmp.path()) &&
              warning.find("could not be restored") == warning.npos,
          "a throw after final rename still rolls back the owned file and restores the former export");
}
#endif

void successfulReplacement() {
    adi::test::TempDirectory tmp("export_destination", "commit");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "previous export");
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
        fs::rename(path, trash);
        return true;
    });
    auto files = std::vector{staged(jobs.front(), "Song.wav", "new complete export")};
    check(!fs::exists(target), "a finished render is private until delivery");
    (void)delivery.publish(files);
    check(delivery.commit(), "a prepared successful completion settles the delivery");
    check(contents(target) == "new complete export" && contents(trash) == "previous export" &&
              fs::equivalent(files.front().result.output, target) && !hasStage(tmp.path()),
          "success delivers the new output and leaves the former file in Trash");
}

#if defined(__linux__) || defined(__APPLE__)
constexpr char recoveryAttribute[] = "user.adi.export-recovery";
constexpr std::string_view attributeValue = "export metadata";

bool putRecoveryAttribute(const fs::path& path) {
#if defined(__APPLE__)
    return ::setxattr(path.c_str(), recoveryAttribute, attributeValue.data(), attributeValue.size(), 0, 0) == 0;
#else
    return ::setxattr(path.c_str(), recoveryAttribute, attributeValue.data(), attributeValue.size(), 0) == 0;
#endif
}

bool hasRecoveryAttribute(const fs::path& path) {
    std::array<char, 32> bytes{};
#if defined(__APPLE__)
    const auto size = ::getxattr(path.c_str(), recoveryAttribute, bytes.data(), bytes.size(), 0, 0);
#else
    const auto size = ::getxattr(path.c_str(), recoveryAttribute, bytes.data(), bytes.size());
#endif
    return size >= 0 && static_cast<std::size_t>(size) == attributeValue.size() &&
           std::string_view(bytes.data(), attributeValue.size()) == attributeValue;
}
#endif

void cancelledReplacementPreservesIdentity() {
    adi::test::TempDirectory tmp("export_destination", "restore-identity");
    const auto target = tmp.path() / "Song.wav";
    const auto alias = tmp.path() / "Previous take.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "former export");
    fs::create_hard_link(target, alias);
#if !defined(_WIN32)
    fs::permissions(target, fs::perms::owner_all | fs::perms::group_read, fs::perm_options::replace);
#endif
    fs::last_write_time(target, fs::file_time_type::clock::now() - std::chrono::hours(3));
    const auto permissions = fs::status(target).permissions();
    const auto mtime = fs::last_write_time(target);
#if defined(__linux__) || defined(__APPLE__)
    const bool wroteAttribute = putRecoveryAttribute(target);
#endif
    const auto approved = confirmExportDestination(target);
    check(approved.existing.has_value(), "the approved export has a native file identity");
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, approved, [&](const fs::path& path, const adi::media::FileRevision& linked) {
        std::error_code error;
        check(approved.existing && linked.identity == approved.existing->identity &&
                  adi::media::readFileRevision(path, error) == linked,
              "Trash receives the exact current revision of the same confirmed file");
        fs::rename(path, trash);
        return true;
    });
    std::stop_source stop;
    stop.request_stop();
    auto files = std::vector{staged(jobs.front(), "Song.wav", "cancelled output")};
    check(refused([&] { (void)delivery.publish(files, stop.get_token()); }),
          "the replacement render is cancelled after the Trash operation");
    const auto warning = delivery.rollback();
    check(warning.find("could not be restored") == warning.npos && contents(target) == "former export" &&
              !hasStage(tmp.path()), "cancellation restores the former export and removes private rendering data");
    std::error_code error;
    const auto restored = adi::media::readFileIdentity(target, error);
    check(approved.existing && restored == approved.existing->identity && fs::equivalent(target, alias, error),
          "cancelled replacement restores the original file identity and hard link");
    check(fs::status(target).permissions() == permissions && fs::last_write_time(target) == mtime,
          "cancelled replacement preserves the former permissions and modification time");
#if defined(__linux__) || defined(__APPLE__)
    if (wroteAttribute)
        check(hasRecoveryAttribute(target), "cancelled replacement preserves the former extended attribute");
    else
        std::printf("SKIP: temporary volume does not admit an export extended attribute\n");
#endif
}

void rollbackWithoutExclusiveRename() {
    adi::test::TempDirectory tmp("export_destination", "restore-no-exclusive-rename");
    const auto probe = tmp.path() / "probe";
    const auto missing = tmp.path() / "probe-winner";
    write(probe, "probe");
    const auto unavailable = adi::media::publishFile(probe, missing, {}, adi::media::PublishPolicy::AtomicOnly);
    const bool blocked = unavailable.status == adi::media::PublishStatus::failed && fs::exists(probe) && !fs::exists(missing);
    check(blocked, "fault injection refuses the native exclusive rename without moving the probe");
    if (!blocked)
        return;
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "former export");
    const auto approved = confirmExportDestination(target);
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, approved, [&](const fs::path& path, const adi::media::FileRevision&) {
        fs::rename(path, trash);
        return true;
    });
    check(!fs::exists(target) && contents(trash) == "former export", "the Trash adapter removed the approved name");
    const auto warning = delivery.rollback();
    check(contents(target) == "former export" && warning.find("could not be restored") == warning.npos &&
              !hasStage(tmp.path()), "rollback restores the former export even when exclusive rename is unsupported");
}

std::error_code refuseHardLink(const fs::path&, const fs::path&) {
    return std::make_error_code(std::errc::operation_not_supported);
}

std::error_code refuseExclusiveRename(const fs::path&, const fs::path&) {
    return std::make_error_code(std::errc::operation_not_supported);
}

std::error_code arriveThenRefuseExclusiveRename(const fs::path&, const fs::path& destination) {
    write(destination, "someone else's file");
    return std::make_error_code(std::errc::invalid_argument);
}

void restoreWithoutExclusiveRename(bool arrival) {
    // The same volumes often refuse RENAME_NOREPLACE / RENAME_EXCL as well
    // (EOPNOTSUPP or EINVAL). Cancel still restores the former export, never
    // over a file someone else saved at that name, and says how it restored.
    adi::ui::ExportDestinationHooks hooks;
    hooks.createRecoveryLink = refuseHardLink;
    hooks.restoreRename = arrival ? arriveThenRefuseExclusiveRename : refuseExclusiveRename;
    adi::test::TempDirectory tmp("export_destination", arrival ? "no-rename-arrival" : "no-rename-cancel");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "former export");
    fs::last_write_time(target, fs::file_time_type::clock::now() - std::chrono::hours(3));
    const auto mtime = fs::last_write_time(target);
    const auto approved = confirmExportDestination(target);
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path(), hooks);
    const bool prepared = !refused([&] {
        delivery.prepare(jobs, approved, [&](const fs::path& path, const adi::media::FileRevision&) {
            fs::rename(path, trash);
            return true;
        });
    });
    check(prepared && !fs::exists(target), "without hard links or exclusive rename the former export goes to Trash");
    if (!prepared)
        return;
    auto files = std::vector{staged(jobs.front(), "Song.wav", "new export")};
    std::stop_source stop;
    stop.request_stop();
    check(refused([&] { (void)delivery.publish(files, stop.get_token()); }),
          "without exclusive rename a cancelled export publishes nothing");
    const auto warning = delivery.rollback();
    if (arrival) {
        check(contents(target) == "someone else's file" && warning.find("could not be restored") != warning.npos &&
                  hasStage(tmp.path()),
              "the checked restore never overwrites a file saved at the name, and keeps the recovery copy");
    } else {
        check(contents(target) == "former export" && fs::last_write_time(target) == mtime &&
                  warning.find("could not be restored") == warning.npos && !hasStage(tmp.path()),
              "without exclusive rename Cancel restores the former export from its private copy");
        check(warning.find("plain rename") != warning.npos,
              "the restore reports that it used the non-atomic rename");
    }
}

struct InjectedSyncFaults {
    explicit InjectedSyncFaults(adi::media::SyncFaults faults) { adi::media::injectSyncFaultsForTest(faults); }
    ~InjectedSyncFaults() { adi::media::injectSyncFaultsForTest({}); }
    InjectedSyncFaults(const InjectedSyncFaults&) = delete;
    InjectedSyncFaults& operator=(const InjectedSyncFaults&) = delete;
};

// macOS refuses F_FULLFSYNC on SMB, NFS, FUSE and many FAT32/exFAT volumes,
// the volumes without hard links. The flush falls back to fsync; a volume
// that cannot flush at all still exports, with a warning; a failed flush
// still refuses the replacement.
void flushOnVolumesWithoutFullSync() {
    const auto unsupported = std::make_error_code(std::errc::not_supported);
    {
        adi::test::TempDirectory tmp("export_destination", "flush-publish");
        const auto source = tmp.path() / "staged";
        write(source, "bytes");
        InjectedSyncFaults faults({unsupported, unsupported});
        const auto published = adi::media::publishFile(source, tmp.path() / "out", {}, adi::media::PublishPolicy::AtomicOnly);
        check(published.status == adi::media::PublishStatus::published && !published.durabilityConfirmed &&
                  published.warning.find("cannot flush") != std::string::npos && contents(tmp.path() / "out") == "bytes",
              "a volume that cannot flush still publishes, and the result says so");
    }
    adi::ui::ExportDestinationHooks noLinks;
    noLinks.createRecoveryLink = refuseHardLink;
    struct Case {
        const char* name;
        adi::media::SyncFaults faults;
        bool refuses, warns, cancel;
    };
    const Case cases[] = {
        {"flush-fallback", {unsupported, {}}, false, false, false},
        {"flush-none", {unsupported, unsupported}, false, true, false},
        {"flush-none-cancel", {unsupported, unsupported}, false, false, true},
        {"flush-failed", {std::make_error_code(std::errc::io_error), {}}, true, false, false},
    };
    for (const auto& c : cases) {
        adi::test::TempDirectory tmp("export_destination", c.name);
        const auto target = tmp.path() / "Song.wav";
        const auto trash = tmp.path() / "trash.wav";
        write(target, "former export");
        const auto approved = confirmExportDestination(target);
        std::vector jobs{exactJob(target)};
        InjectedSyncFaults faults(c.faults);
        ExportDestinationTransaction delivery(tmp.path(), noLinks);
        const bool refusedReplacement = refused([&] {
            delivery.prepare(jobs, approved, [&](const fs::path& path, const adi::media::FileRevision&) {
                fs::rename(path, trash);
                return true;
            });
        });
        if (c.refuses) {
            check(refusedReplacement && contents(target) == "former export" && !fs::exists(trash),
                  "a flush that fails on a write error still refuses the replacement before the Trash");
            continue;
        }
        check(!refusedReplacement && !fs::exists(target),
              "a volume without F_FULLFSYNC still takes the replacement to the Trash");
        if (refusedReplacement)
            continue;
        if (c.cancel) {
            (void)delivery.rollback();
            check(contents(target) == "former export" && !hasStage(tmp.path()),
                  "on a volume that cannot flush, Cancel restores the former export");
            continue;
        }
        auto files = std::vector{staged(jobs.front(), "Song.wav", "new export")};
        const auto warning = delivery.publish(files);
        check(delivery.commit() && contents(target) == "new export" && contents(trash) == "former export",
              "on a volume without F_FULLFSYNC the export replaces the former file");
        check((warning.find("cannot flush") != std::string::npos) == c.warns,
              c.warns ? "a volume that cannot flush at all is reported" : "the fsync fallback needs no warning");
    }
}

void replacementWithoutHardLinks() {
    // exFAT, FAT32 and many SMB shares refuse hard links. Replacing an export
    // there still works, and a cancelled export still brings the old one back.
    restoreWithoutExclusiveRename(false);
    restoreWithoutExclusiveRename(true);
    adi::ui::ExportDestinationHooks noLinks;
    noLinks.createRecoveryLink = refuseHardLink;
    for (const bool cancel : {true, false}) {
        adi::test::TempDirectory tmp("export_destination", cancel ? "no-links-cancel" : "no-links-commit");
        const auto target = tmp.path() / "Song.wav";
        const auto trash = tmp.path() / "trash.wav";
        write(target, "former export");
        fs::last_write_time(target, fs::file_time_type::clock::now() - std::chrono::hours(3));
        const auto mtime = fs::last_write_time(target);
        const auto approved = confirmExportDestination(target);
        std::vector jobs{exactJob(target)};
        ExportDestinationTransaction delivery(tmp.path(), noLinks);
        bool trashedConfirmed = false;
        const bool prepared = !refused([&] {
            delivery.prepare(jobs, approved, [&](const fs::path& path, const adi::media::FileRevision& revision) {
                trashedConfirmed = approved.existing && revision == *approved.existing;
                fs::rename(path, trash);
                return true;
            });
        });
        check(prepared && trashedConfirmed && !fs::exists(target) && contents(trash) == "former export",
              "without hard links the former export still goes to Trash before rendering");
        if (!prepared)
            continue;
        auto files = std::vector{staged(jobs.front(), "Song.wav", "new export")};
        if (cancel) {
            std::stop_source stop;
            stop.request_stop();
            check(refused([&] { (void)delivery.publish(files, stop.get_token()); }),
                  "without hard links a cancelled export publishes nothing");
            const auto warning = delivery.rollback();
            check(warning.find("could not be restored") == warning.npos && contents(target) == "former export" &&
                      !hasStage(tmp.path()),
                  "without hard links Cancel restores the former export from its private copy");
            check(fs::last_write_time(target) == mtime,
                  "without hard links the restored export keeps its former modification time");
        } else {
            (void)delivery.publish(files);
            check(delivery.commit() && contents(target) == "new export" && contents(trash) == "former export" &&
                      !hasStage(tmp.path()),
                  "without hard links a finished export replaces the former file");
        }
    }
}

void completionFormattingFailure() {
    adi::test::TempDirectory tmp("export_destination", "completion-failure");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "former export");
    bool preparingCompletion = false;
    check(refused([&] {
        ExportDestinationTransaction delivery(tmp.path());
        std::vector jobs{exactJob(target)};
        delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
            fs::rename(path, trash);
            return true;
        });
        auto files = std::vector{staged(jobs.front(), "Song.wav", "new export")};
        (void)delivery.publish(files);
        preparingCompletion = files.front().result.output == fs::canonical(tmp.path()) / target.filename();
        throw std::runtime_error("simulate a completion formatting failure");
    }) && preparingCompletion && contents(target) == "former export" && !hasStage(tmp.path()),
          "a completion formatting failure after rename restores the former output");
}

void completionBeforeCommit() {
    adi::test::TempDirectory tmp("export_destination", "completion");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "former export");
    check(refused([&] {
        ExportDestinationTransaction delivery(tmp.path());
        std::vector jobs{exactJob(target)};
        delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
            fs::rename(path, trash);
            return true;
        });
        auto files = std::vector{staged(jobs.front(), "Song.wav", "new export")};
        (void)delivery.publish(files);
        check(files.front().result.output == fs::canonical(tmp.path()) / target.filename(),
              "completion preparation sees the selected output path");
        std::stop_source stop;
        stop.request_stop();
        check(!delivery.commit(stop.get_token()), "a stop arriving before final commit leaves delivery reversible");
        throw std::runtime_error("simulate failure to assemble the completion after rename");
    }) && contents(target) == "former export" && !hasStage(tmp.path()),
          "unwinding before the owner commits restores the former output");
}

void refuseSymlinkReplacement() {
    adi::test::TempDirectory tmp("export_destination", "symlink");
    const auto original = tmp.path() / "original.wav";
    const auto link = tmp.path() / "link.wav";
    write(original, "unrelated audio");
    std::error_code error;
    fs::create_symlink(original.filename(), link, error);
#if defined(_WIN32)
    if (error) {
        std::printf("SKIP: this Windows runner cannot create a symlink\n");
        return;
    }
#endif
    check(!error && refused([&] { (void)confirmExportDestination(link); }) &&
              fs::is_symlink(link) && contents(original) == "unrelated audio",
          "the export chooser refuses a symlink without touching its target");
}

void changedDestination() {
    adi::test::TempDirectory tmp("export_destination", "changed");
    const auto target = tmp.path() / "Song.wav";
    const auto arrived = [&](bool existed) {
        if (existed)
            write(target, "before confirmation");
        const auto confirmation = confirmExportDestination(target);
        // A changed size makes the in-place revision check independent of filesystem timestamps.
        write(target, "another writer changed the destination");
        ExportDestinationTransaction delivery(tmp.path());
        std::vector jobs{exactJob(target)};
        int trashCalls = 0;
        check(refused([&] {
            delivery.prepare(jobs, confirmation, [&](const fs::path&, const adi::media::FileRevision&) {
                ++trashCalls;
                return true;
            });
        }) && trashCalls == 0 && contents(target) == "another writer changed the destination",
              "an unconfirmed file is never sent to Trash");
        check(delivery.rollback().empty() && !hasStage(tmp.path()), "a refused replacement leaves no stage");
        fs::remove(target);
    };
    arrived(true);
    arrived(false);
}

void occupiedDuringRender() {
    adi::test::TempDirectory tmp("export_destination", "occupied");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "previous export");
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
        fs::rename(path, trash);
        return true;
    });
    write(target, "external replacement");
    auto files = std::vector{staged(jobs.front(), "Song.wav", "rendered bytes")};
    std::string why;
    try {
        (void)delivery.publish(files);
    } catch (const std::exception& error) {
        why = error.what();
    }
    check(why == "The export destination already exists: Song.wav.",
          "delivery refuses a path occupied during the render, and names the file in the way");
    const auto warning = delivery.rollback();
    check(contents(target) == "external replacement" && warning.find("recovery copy") != warning.npos,
          "rollback keeps an external replacement and names the recoverable former file");
    int recoveryFiles = 0;
    for (const auto& entry : fs::recursive_directory_iterator(tmp.path()))
        if (entry.is_regular_file() && entry.path().parent_path().filename() == "recovery" &&
            entry.path().filename() == target.filename() &&
            contents(entry.path()) == "previous export")
            ++recoveryFiles;
    check(recoveryFiles == 1 && !fs::exists(files.front().result.output),
          "the recovery contains the former bytes and no cancelled render");
}

void recoveryKeepsOnlyFormerOutput() {
    adi::test::TempDirectory tmp("export_destination", "recovery-payload");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "former export");
    ExportDestinationTransaction delivery(tmp.path());
    std::vector jobs{exactJob(target)};
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
        fs::rename(path, trash);
        return true;
    });
    const auto recovery = jobs.front().directory.parent_path() / "recovery" / target.filename();
    auto files = std::vector{staged(jobs.front(), "Song.wav", "new export to roll back")};
    (void)delivery.publish(files);

    std::error_code error;
    const auto held = adi::media::ProjectFileLease::openShared(recovery, error);
    check(bool(held), "a reader holds the former output's private recovery copy");
    const auto warning = delivery.rollback();
    check(!fs::exists(target) && contents(recovery) == "former export" &&
              warning.find("recovery copy") != warning.npos,
          "a locked old recovery copy stays available without retaining the new public output");
    std::size_t remaining = 0;
    for (const auto& entry : fs::directory_iterator(recovery.parent_path())) {
        (void)entry;
        ++remaining;
    }
    check(remaining == 1 && !fs::exists(jobs.front().directory),
          "keeping the former export discards every other private output of the transaction");
}

void trashFailure() {
    adi::test::TempDirectory tmp("export_destination", "trash-failure");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "previous export");
    for (const bool actuallyMoved : {false, true}) {
        ExportDestinationTransaction delivery(tmp.path());
        std::vector jobs{exactJob(target)};
        check(refused([&] {
            delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path, const adi::media::FileRevision&) {
                if (actuallyMoved)
                    fs::rename(path, trash);
                return false;
            });
        }), "a Trash refusal prevents rendering");
        const auto warning = delivery.rollback();
        check(warning.find("could not be restored") == warning.npos && contents(target) == "previous export" &&
                  !hasStage(tmp.path()),
              "a Trash refusal keeps or restores the original output and clears the stage");
    }
}

std::error_code refuseSecond(const fs::path& source, const fs::path& target) {
    (void)source;
    if (target.filename() == "Stem (3).wav")
        return std::make_error_code(std::errc::permission_denied);
    return {};
}

std::error_code replaceFirstAndRefuseSecond(const fs::path& source, const fs::path& target) {
    if (target.filename() == "Stem (3).wav") {
        const auto first = target.parent_path() / "Stem (2).wav";
        std::error_code error;
        if (fs::remove(first, error))
            write(first, "another writer's first stem");
    }
    return refuseSecond(source, target);
}

struct ReaderDuringDelivery {
    std::shared_ptr<adi::media::ProjectFileLease> lease;
#if defined(_WIN32)
    HANDLE nativeInput = INVALID_HANDLE_VALUE;
    ~ReaderDuringDelivery() {
        if (nativeInput != INVALID_HANDLE_VALUE)
            (void)CloseHandle(nativeInput);
    }
#else
    std::ifstream input;
#endif
    bool attempted = false;
};
ReaderDuringDelivery* deliveredReader = nullptr;

std::error_code openReaderAndRefuseSecond(const fs::path& source, const fs::path& target) {
    if (target.filename() == "Stem (3).wav") {
        const auto first = target.parent_path() / "Stem (2).wav";
        deliveredReader->attempted = true;
        std::error_code error;
        deliveredReader->lease = adi::media::ProjectFileLease::openShared(first, error);
#if defined(_WIN32)
        deliveredReader->nativeInput = CreateFileW(first.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        if (deliveredReader->lease)
            deliveredReader->input.open(first, std::ios::binary);
#endif
    }
    return refuseSecond(source, target);
}

void failedBatchWithReader() {
    adi::test::TempDirectory tmp("export_destination", "reader");
    const auto existing = tmp.path() / "Stem.wav";
    const auto first = tmp.path() / "Stem (2).wav";
    write(existing, "existing export");
    Job base;
    base.directory = tmp.path();
    base.collision = Collision::Increment;
    std::vector jobs{base, base};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, {}, {});
    auto files = std::vector{staged(jobs[0], "Stem.wav", "first rendered stem"),
                             staged(jobs[1], "Stem.wav", "second rendered stem")};
    ReaderDuringDelivery reader;
    deliveredReader = &reader;
    adi::media::PublicationReceiptHooks hooks;
    hooks.beforeRename = openReaderAndRefuseSecond;
    const bool aborted = refused([&] { (void)delivery.publish(files, {}, hooks); });
    deliveredReader = nullptr;
    check(aborted && reader.attempted,
          "the second rename is refused after a reader tries the first delivery");
#if defined(_WIN32)
    check(!reader.lease && reader.nativeInput != INVALID_HANDLE_VALUE,
          "the Win receipt denies an incompatible reader and admits a reader that shares delete");
#else
    check(reader.lease && reader.input.is_open(), "the cooperating POSIX reader holds the first file");
#endif
    const auto warning = delivery.rollback();
    check(contents(existing) == "existing export" && !fs::exists(first) &&
              !fs::exists(tmp.path() / "Stem (3).wav") &&
              warning.find("could not be cleared safely") == warning.npos,
          "a reader cannot strand the first file of a failed export batch");
#if defined(_WIN32)
    if (reader.nativeInput != INVALID_HANDLE_VALUE) {
        char bytes[64]{};
        DWORD read = 0;
        check(ReadFile(reader.nativeInput, bytes, static_cast<DWORD>(sizeof(bytes)), &read, nullptr) &&
                  std::string_view(bytes, static_cast<std::size_t>(read)) == "first rendered stem",
              "the Win reader can still read the original bytes by handle after rollback");
        (void)CloseHandle(reader.nativeInput);
        reader.nativeInput = INVALID_HANDLE_VALUE;
    }
    if (hasStage(tmp.path())) {
        ExportDestinationTransaction sweep(tmp.path());
    }
#else
    if (reader.input.is_open()) {
        const std::string bytes{std::istreambuf_iterator<char>(reader.input), std::istreambuf_iterator<char>()};
        check(bytes == "first rendered stem", "the reader's open file keeps the bytes it acquired");
    }
#endif
    check(!hasStage(tmp.path()), "private render paths are gone after closing the reader and allowing a sweep");
}

void batch() {
    adi::test::TempDirectory tmp("export_destination", "batch");
    const auto target = tmp.path() / "Stem.wav";
    write(target, "already existed");
    enum class BatchCase { FailedRender, FailedDelivery, ExternalReplacement, Success };
    for (const auto scenario : {BatchCase::FailedRender, BatchCase::FailedDelivery,
                                BatchCase::ExternalReplacement, BatchCase::Success}) {
        Job base;
        base.directory = tmp.path();
        base.collision = Collision::Increment;
        std::vector jobs{base, base};
        ExportDestinationTransaction delivery(tmp.path());
        delivery.prepare(jobs, {}, {});
        auto files = std::vector{staged(jobs[0], "Stem.wav", "first render"),
                                 staged(jobs[1], "Stem.wav", "second render")};
        if (scenario == BatchCase::FailedRender) {
            files.back().result.state = JobState::Failed;
            check(refused([&] { (void)delivery.publish(files); }), "a failed render refuses the whole batch");
        } else if (scenario == BatchCase::FailedDelivery || scenario == BatchCase::ExternalReplacement) {
            adi::media::PublicationReceiptHooks hooks;
            hooks.beforeRename = scenario == BatchCase::FailedDelivery ? refuseSecond : replaceFirstAndRefuseSecond;
            check(refused([&] { (void)delivery.publish(files, {}, hooks); }),
                  "the second publication deliberately fails after the first");
            if (scenario == BatchCase::ExternalReplacement) {
                const auto warning = delivery.rollback();
                const auto first = tmp.path() / "Stem (2).wav";
#if defined(_WIN32)
                check(!fs::exists(first) && warning.find("could not be cleared safely") == warning.npos &&
                          !hasStage(tmp.path()),
                      "the native receipt denies replacement until it has rolled back");
#else
                check(contents(first) == "another writer's first stem" &&
                          warning.find("could not be cleared safely") != warning.npos && !hasStage(tmp.path()),
                      "partial batch rollback refuses to remove someone else's replacement");
                fs::remove(first);
#endif
                continue;
            }
#if !defined(_WIN32)
            check(contents(tmp.path() / "Stem (2).wav") == "first render",
                  "the first deliverable committed before the second was refused");
#endif
        } else {
            (void)delivery.publish(files);
            check(delivery.commit(), "successful batch settles after its completion is prepared");
            check(contents(tmp.path() / "Stem (2).wav") == "first render" &&
                      contents(tmp.path() / "Stem (3).wav") == "second render" && !hasStage(tmp.path()),
                  "successful batch uses consecutive free names and leaves no private renders");
            break;
        }
        check(delivery.rollback().empty() && contents(target) == "already existed" &&
                  !fs::exists(tmp.path() / "Stem (2).wav") && !fs::exists(tmp.path() / "Stem (3).wav") &&
                  !hasStage(tmp.path()),
              "batch failure removes only its renders and keeps the prior output");
    }
}

// The child exits without destructors, leaving one ordinary stage and one
// replacement stage whose recovery file must outlive its abandoned render.
[[noreturn]] void leaveAbandonedStages(const fs::path& directory) {
    ExportDestinationTransaction first(directory);
    const auto ordinary = directory / "Orphan.wav";
    std::vector ordinaryJobs{exactJob(ordinary)};
    first.prepare(ordinaryJobs, confirmExportDestination(ordinary), {});
    (void)staged(ordinaryJobs.front(), "Orphan.wav", "abandoned ordinary render");

    ExportDestinationTransaction second(directory);
    const auto previous = directory / "Previous.wav";
    const auto trash = directory / "trashed-previous.wav";
    write(previous, "only recovery inside the stage");
    std::vector replacementJobs{exactJob(previous)};
    second.prepare(replacementJobs, confirmExportDestination(previous), [&](const fs::path& path, const adi::media::FileRevision&) {
        fs::rename(path, trash);
        return true;
    });
    (void)staged(replacementJobs.front(), "Previous.wav", "abandoned replacement render");
    const auto firstName = ordinaryJobs.front().directory.parent_path().filename().string();
    const auto secondName = replacementJobs.front().directory.parent_path().filename().string();
    std::printf("%s\n%s\n", firstName.c_str(), secondName.c_str());
    std::_Exit(std::fflush(stdout) == 0 ? 0 : 97);
}

void sweepAbandonedStages(const fs::path& executable) {
    adi::test::TempDirectory tmp("export_destination", "orphans");
    const auto directory = tmp.path() / fs::path(u8"Exports \u00e9");
    fs::create_directory(directory);
    const auto liveTarget = directory / "Live.wav";
    ExportDestinationTransaction live(directory);
    std::vector liveJobs{exactJob(liveTarget)};
    live.prepare(liveJobs, confirmExportDestination(liveTarget), {});
    const auto liveFile = staged(liveJobs.front(), "Live.wav", "live render").result.output;

    const auto child = adi::scan::runProcess(executable, {"--leave-abandoned-stages", adi::media::pathUtf8(directory)});
    std::istringstream lines(child.output);
    const auto readStageName = [&] {
        std::string name;
        std::getline(lines, name);
        if (!name.empty() && name.back() == '\r')
            name.pop_back();
        return name;
    };
    const auto ordinaryName = readStageName();
    const auto replacementName = readStageName();
    const auto stageName = [](const std::string& name) {
        return name.starts_with(".adi-export-files-") && fs::path(name).filename() == fs::path(name);
    };
    const bool leftStages = child.succeeded() && stageName(ordinaryName) && stageName(replacementName) &&
                            ordinaryName != replacementName;
    check(leftStages, "the child leaves two real export stages without running their destructors");
    if (!leftStages)
        return;
    const auto ordinaryStage = directory / ordinaryName;
    const auto recoveryStage = directory / replacementName;
    const auto recovery = recoveryStage / "recovery" / "Previous.wav";
    const auto previous = directory / "Previous.wav";
    check(fs::exists(ordinaryStage) && contents(recovery) == "only recovery inside the stage",
          "an abandoned ordinary stage and a recovery-bearing stage both exist before the sweep");
    const auto foreign = directory / ".adi-export-files-0-0";
    fs::create_directory(foreign);
    write(foreign / "keep.txt", "not an ADI stage");

    ExportDestinationTransaction next(directory);
    const auto nextTarget = directory / "Next.wav";
    std::vector nextJobs{exactJob(nextTarget)};
    next.prepare(nextJobs, confirmExportDestination(nextTarget), {});
    check(!fs::exists(ordinaryStage), "a later export sweeps the confirmed abandoned ordinary stage");
    check(contents(liveFile) == "live render" && contents(foreign / "keep.txt") == "not an ADI stage",
          "the sweep preserves a live transaction and an unowned folder with a similar name");
    check(contents(recovery) == "only recovery inside the stage" || contents(previous) == "only recovery inside the stage",
          "the sweep preserves recoverable former export bytes");
    check(!fs::exists(recoveryStage / "0" / "Previous.wav"),
          "a recovery-bearing stage does not keep its abandoned rendered file");
}

#if !defined(_WIN32)
int runBatchUnderLowDescriptorLimit(const fs::path& directory) {
    struct rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) != 0)
        return 2;
    int openFds = 0, highestFd = 0;
    for (int fd = 0; fd < 4096; ++fd) {
        if (::fcntl(fd, F_GETFD) != -1) {
            ++openFds;
            highestFd = fd;
        }
    }
    const auto desired = static_cast<rlim_t>(std::max(highestFd + 1, openFds) + 48);
    if (limit.rlim_max != RLIM_INFINITY && desired > limit.rlim_max)
        return 3;
    const struct rlimit tight{desired, limit.rlim_max};
    if (::setrlimit(RLIMIT_NOFILE, &tight) != 0)
        return 4;

    const std::size_t fileCount = static_cast<std::size_t>(desired) + 32;
    Job base;
    base.directory = directory;
    base.collision = Collision::Fail;
    std::vector<Job> jobs(fileCount, base);
    ExportDestinationTransaction delivery(directory);
    delivery.prepare(jobs, {}, {});
    std::vector<Entry> files;
    files.reserve(fileCount);
    for (std::size_t i = 0; i < fileCount; ++i) {
        const auto name = "Batch-" + std::to_string(i) + ".wav";
        const auto payload = "stem-bytes-" + std::to_string(i);
        files.push_back(staged(jobs[i], name.c_str(), payload.c_str()));
    }
    (void)delivery.publish(files);
    if (!delivery.commit() || hasStage(directory))
        return 5;
    for (std::size_t i = 0; i < fileCount; ++i) {
        const auto name = "Batch-" + std::to_string(i) + ".wav";
        const auto payload = "stem-bytes-" + std::to_string(i);
        if (contents(directory / name) != payload)
            return 6;
    }
    return 0;
}
#endif

void batchDoesNotExhaustDescriptors(const fs::path& executable) {
    adi::test::TempDirectory tmp("export_destination", "batch-fd-limit");
#if !defined(_WIN32)
    const auto child = adi::scan::runProcess(executable, {"--batch-fd-limit", adi::media::pathUtf8(tmp.path())});
    check(child.succeeded(),
          "publishing more batch files than RLIMIT_NOFILE succeeds without holding one descriptor per file");
#else
    (void)executable;
    constexpr std::size_t fileCount = 260;
    Job base;
    base.directory = tmp.path();
    base.collision = Collision::Fail;
    std::vector<Job> jobs(fileCount, base);
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, {}, {});
    std::vector<Entry> files;
    files.reserve(fileCount);
    for (std::size_t i = 0; i < fileCount; ++i) {
        const auto name = "Batch-" + std::to_string(i) + ".wav";
        const auto payload = "stem-bytes-" + std::to_string(i);
        files.push_back(staged(jobs[i], name.c_str(), payload.c_str()));
    }
    (void)delivery.publish(files);
    check(delivery.commit() && !hasStage(tmp.path()) &&
              contents(tmp.path() / "Batch-0.wav") == "stem-bytes-0" &&
              contents(tmp.path() / "Batch-259.wav") == "stem-bytes-259",
          "large batch export publishes and commits all files cleanly");
#endif
}
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc == 2 && fs::path(argv[1]) == "--restore-without-exclusive-rename") {
        rollbackWithoutExclusiveRename();
        std::printf("%d export destination checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 3 && fs::path(argv[1]) == "--leave-abandoned-stages")
        leaveAbandonedStages(fs::path(argv[2]));
#if !defined(_WIN32)
    if (argc == 3 && fs::path(argv[1]) == "--batch-fd-limit")
        return runBatchUnderLowDescriptorLimit(fs::path(argv[2]));
#endif
    cancelledReplacement(false);
    cancelledReplacement(true);
#if !defined(_WIN32)
    failedObservationAfterRename();
#endif
    successfulReplacement();
    cancelledReplacementPreservesIdentity();
    replacementWithoutHardLinks();
    flushOnVolumesWithoutFullSync();
    completionFormattingFailure();
    completionBeforeCommit();
    refuseSymlinkReplacement();
    changedDestination();
    occupiedDuringRender();
    recoveryKeepsOnlyFormerOutput();
    trashFailure();
    batch();
    failedBatchWithReader();
    sweepAbandonedStages(fs::absolute(fs::path(argv[0])));
    batchDoesNotExhaustDescriptors(fs::absolute(fs::path(argv[0])));
    std::printf("%d export destination checks, %d failures\n", checks, failures);
    return failures != 0;
}
