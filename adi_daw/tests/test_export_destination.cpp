// SPDX-License-Identifier: GPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/ui/export_destination.hpp"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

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
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path) {
        fs::rename(path, trash);
        return true;
    });
    check(!fs::exists(target) && contents(trash) == "previous complete export",
          "the former output goes to Trash before rendering");
    auto files = std::vector{staged(jobs.front(), "Song.wav", "private and cancelled")};
    std::stop_source stop;
    adi::media::PublishHooks hooks;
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

void successfulReplacement() {
    adi::test::TempDirectory tmp("export_destination", "commit");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "previous export");
    std::vector jobs{exactJob(target)};
    ExportDestinationTransaction delivery(tmp.path());
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path) {
        fs::rename(path, trash);
        return true;
    });
    auto files = std::vector{staged(jobs.front(), "Song.wav", "new complete export")};
    check(!fs::exists(target), "a finished render is private until delivery");
    (void)delivery.publish(files);
    check(contents(target) == "new complete export" && contents(trash) == "previous export" &&
              fs::equivalent(files.front().result.output, target) && !hasStage(tmp.path()),
          "success delivers the new output and leaves the former file in Trash");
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
            delivery.prepare(jobs, confirmation, [&](const fs::path&) {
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
    delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path) {
        fs::rename(path, trash);
        return true;
    });
    write(target, "external replacement");
    auto files = std::vector{staged(jobs.front(), "Song.wav", "rendered bytes")};
    check(refused([&] { (void)delivery.publish(files); }), "delivery refuses a path occupied during the render");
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

void trashFailure() {
    adi::test::TempDirectory tmp("export_destination", "trash-failure");
    const auto target = tmp.path() / "Song.wav";
    const auto trash = tmp.path() / "trash.wav";
    write(target, "previous export");
    for (const bool actuallyMoved : {false, true}) {
        ExportDestinationTransaction delivery(tmp.path());
        std::vector jobs{exactJob(target)};
        check(refused([&] {
            delivery.prepare(jobs, confirmExportDestination(target), [&](const fs::path& path) {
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
    if (target.filename() == "Stem (3).wav")
        return std::make_error_code(std::errc::permission_denied);
    std::error_code error;
    fs::rename(source, target, error);
    return error;
}

std::error_code replaceFirstAndRefuseSecond(const fs::path& source, const fs::path& target) {
    if (target.filename() == "Stem (3).wav") {
        const auto first = target.parent_path() / "Stem (2).wav";
        fs::remove(first);
        write(first, "another writer's first stem");
    }
    return refuseSecond(source, target);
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
            adi::media::PublishHooks hooks;
            hooks.rename = scenario == BatchCase::FailedDelivery ? refuseSecond : replaceFirstAndRefuseSecond;
            check(refused([&] { (void)delivery.publish(files, {}, hooks); }),
                  "the second publication deliberately fails after the first");
            if (scenario == BatchCase::ExternalReplacement) {
                const auto warning = delivery.rollback();
                const auto first = tmp.path() / "Stem (2).wav";
                check(contents(first) == "another writer's first stem" &&
                          warning.find("could not be cleared safely") != warning.npos && !hasStage(tmp.path()),
                      "partial batch rollback refuses to remove someone else's replacement");
                fs::remove(first);
                continue;
            }
            check(contents(tmp.path() / "Stem (2).wav") == "first render",
                  "the first deliverable committed before the second was refused");
        } else {
            (void)delivery.publish(files);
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
}

int main() {
    cancelledReplacement(false);
    cancelledReplacement(true);
    successfulReplacement();
    changedDestination();
    occupiedDuringRender();
    trashFailure();
    batch();
    std::printf("%d export destination checks, %d failures\n", checks, failures);
    return failures != 0;
}
