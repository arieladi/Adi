// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/session.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/control/session_discovery.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/render/heavy_job.hpp"

#include <condition_variable>
#include <limits>
#include <mutex>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace adi::foundry {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

bool plainDirectory(const fs::path& path, std::error_code& error) {
    const auto type = fs::symlink_status(path, error);
    if (error || !fs::is_directory(type)) return false;
#if defined(_WIN32)
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
#else
    return true;
#endif
}

bool withinDiskBudget(const fs::path& directory, std::uint64_t remaining, std::stop_token stop) {
    std::error_code error;
    const fs::recursive_directory_iterator end;
    for (fs::recursive_directory_iterator entry(directory, error); !error && entry != end; entry.increment(error)) {
        if (stop.stop_requested()) return false;
        const auto type = entry->symlink_status(error);
        if (error) return false;
        if (fs::is_directory(type)) {
            if (!plainDirectory(entry->path(), error)) return false;
            continue;
        }
        if (!fs::is_regular_file(type)) return false;
#if defined(_WIN32)
        const auto attributes = GetFileAttributesW(entry->path().c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return false;
#endif
        const auto size = entry->file_size(error);
        if (error || size > remaining) return false;
        remaining -= static_cast<std::uint64_t>(size);
    }
    return !error;
}

Clock::time_point deadlineAfter(std::chrono::milliseconds limit) {
    const auto now = Clock::now();
    const auto room = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now);
    return limit < room ? now + limit : Clock::time_point::max();
}

}  // namespace

// The retained handle keeps a replaced directory's native identity from
// being reused. It shares delete on Windows so the platform can recycle it.
struct Session::OwnedDirectory {
#if defined(_WIN32)
    HANDLE handle = INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION identity{};

    explicit OwnedDirectory(const fs::path& path) {
        handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (valid() && (!GetFileInformationByHandle(handle, &identity) ||
            (identity.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
                 FILE_ATTRIBUTE_DIRECTORY)) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }
    ~OwnedDirectory() { if (valid()) CloseHandle(handle); }
    bool valid() const noexcept { return handle != INVALID_HANDLE_VALUE; }
    bool matches(const fs::path& path) const {
        const OwnedDirectory current(path);
        return current.valid() && identity.dwVolumeSerialNumber == current.identity.dwVolumeSerialNumber &&
               identity.nFileIndexHigh == current.identity.nFileIndexHigh &&
               identity.nFileIndexLow == current.identity.nFileIndexLow;
    }
#else
    int handle = -1;
    struct stat identity{};

    explicit OwnedDirectory(const fs::path& path) {
        handle = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (valid() && (::fstat(handle, &identity) != 0 || !S_ISDIR(identity.st_mode))) {
            ::close(handle);
            handle = -1;
        }
    }
    ~OwnedDirectory() { if (valid()) ::close(handle); }
    bool valid() const noexcept { return handle >= 0; }
    bool matches(const fs::path& path) const {
        struct stat current{};
        return ::lstat(path.c_str(), &current) == 0 && S_ISDIR(current.st_mode) &&
               identity.st_dev == current.st_dev && identity.st_ino == current.st_ino;
    }
#endif
};

Work::Work(const Session& session, std::uint64_t diskBytes, std::stop_source& stop,
           control::JobBook& jobs, const std::string& id, render::HeavyJobLease& heavyJob)
    : session_(session), remainingBytes_(diskBytes), stop_(stop), jobs_(jobs), jobId_(id),
      heavyJob_(heavyJob) {}

const fs::path& Work::directory() const noexcept { return session_.directory(); }

bool Work::reserveBytes(std::uint64_t bytes) {
    if (stop_.stop_requested()) return false;
    if (!session_.owned_->matches(directory())) {
        folderChanged_ = true;
        stop_.request_stop();
        return false;
    }
    std::error_code error;
    const auto space = fs::space(directory(), error);
    if (error || space.available == std::numeric_limits<std::uintmax_t>::max() ||
        bytes > remainingBytes_ || bytes > space.available) {
        diskRefused_ = true;
        stop_.request_stop();
        return false;
    }
    remainingBytes_ -= bytes;
    return true;
}

void Work::progress(double fraction) {
    if (!stop_.stop_requested() && jobs_.progress(jobId_, fraction)) heavyJob_.setProgress(fraction);
}

Session::Session(control::JobBook& jobs, SessionOptions options, fs::path directory)
    : jobs_(jobs), options_(std::move(options)), directory_(std::move(directory)) {}

Session::~Session() {
    if (!jobId_.empty()) {
        try { cancel(); }
        catch (...) {} // The worker still has its own shutdown signal.
    }
    worker_.request_stop();
}

std::unique_ptr<Session> Session::create(control::JobBook& jobs, SessionOptions options,
                                         const Confirm& confirm, std::string& error) {
    error.clear();
    if (audio::onAudioThread || options.owner.empty() || !confirm ||
        options.limits.wallTime.count() <= 0 || options.limits.diskBytes == 0) {
        error = "Foundry needs an owner, a confirmation, and positive wall-time and disk budgets";
        return nullptr;
    }
    std::error_code pathError;
    if (!plainDirectory(options.outputRoot, pathError)) {
        error = "choose an existing Foundry output folder";
        return nullptr;
    }
    const auto root = fs::canonical(options.outputRoot, pathError);
    const auto token = control::makeSessionToken();
    if (pathError || token.empty()) {
        error = "could not identify the Foundry output folder";
        return nullptr;
    }
    const OwnedDirectory parent(root);
    if (!parent.valid()) {
        error = "could not identify the Foundry output folder";
        return nullptr;
    }
    auto session = std::unique_ptr<Session>(new Session(jobs, std::move(options), root / ("foundry-" + token)));
    try {
        if (!confirm({session->directory_, session->options_.limits})) {
            error = "Foundry session consent was declined";
            return nullptr;
        }
        if (!parent.matches(root)) {
            error = "the Foundry output folder changed before creation";
            return nullptr;
        }
        const auto job = jobs.enqueue(session->options_.owner,
            {"foundry", session->options_.projectUuid, control::JobRevisionPolicy::CheckAtStartOnly,
             control::JobOwnership::Foundry});
        if (!job) {
            error = "Foundry is stopped or the job queue is full";
            return nullptr;
        }
        session->jobId_ = job->id;
        if (!fs::create_directory(session->directory_, pathError)) {
            error = "could not create an exclusive Foundry session folder";
        } else {
            session->owned_ = std::make_unique<OwnedDirectory>(session->directory_);
            if (session->owned_->valid() && session->owned_->matches(session->directory_)) return session;
            error = "could not verify the Foundry session folder";
        }
    } catch (...) {
        error = "could not prepare the Foundry session";
    }
    if (!session->jobId_.empty()) (void)jobs.fail(session->jobId_, error);
    return nullptr;
}

std::optional<control::JobInfo> Session::status() const {
    return jobs_.get(options_.owner, jobId_);
}

void Session::cancel() const {
    (void)jobs_.cancel(options_.owner, jobId_);
}

bool Session::start(Worker work, std::string& error) {
    error.clear();
    if (audio::onAudioThread || !work || started_ || discarding_ || discarded_) {
        error = "Foundry session cannot be started";
        return false;
    }
    if (!owned_->matches(directory_)) {
        error = "the Foundry session folder changed";
        return false;
    }
    auto heavyJob = render::tryStartHeavyJob("Foundry", render::HeavyJobPlayback::stoppedOnly);
    if (!heavyJob) {
        const auto active = render::currentHeavyJob();
        error = active ? active->label + " is already running" : "stop playback and recording before running Foundry";
        return false;
    }
    const auto jobStop = jobs_.start(jobId_);
    if (!jobStop) {
        error = "the Foundry session has already stopped";
        return false;
    }
    started_ = true;
    running_.store(true);
    const auto deadline = deadlineAfter(options_.limits.wallTime);
    try {
        worker_ = std::jthread([this, work = std::move(work), heavyJob = std::move(heavyJob),
                                jobStop = *jobStop, deadline](std::stop_token workerStop) mutable {
            try {
                run(work, workerStop, jobStop, *heavyJob, deadline);
            } catch (...) {
                try { (void)jobs_.fail(jobId_, "the Foundry worker could not finish"); }
                catch (...) {}
            }
            work = {};
            heavyJob.reset();
            running_.store(false);
        });
    } catch (...) {
        running_.store(false);
        error = "could not launch the Foundry worker";
        (void)jobs_.fail(jobId_, error);
        return false;
    }
    return true;
}

void Session::run(Worker& worker, std::stop_token workerStop, std::stop_token jobStop,
                  render::HeavyJobLease& heavyJob, Clock::time_point deadline) {
    if (!render::lowerCurrentWorkerPriority()) {
        (void)jobs_.fail(jobId_, "could not lower Foundry worker priority");
        return;
    }
    std::stop_source stop;
    const auto forwardStop = [&stop] { stop.request_stop(); };
    const std::stop_callback fromShutdown(workerStop, forwardStop);
    const std::stop_callback fromBook(jobStop, forwardStop);
    const std::stop_callback fromLease(heavyJob.stopToken(), forwardStop);
    std::mutex watchMutex;
    std::condition_variable_any watch;
    std::jthread timeout([&](std::stop_token finished) {
        std::unique_lock lock(watchMutex);
        (void)watch.wait_until(lock, finished, deadline, [] { return false; });
        if (!finished.stop_requested()) stop.request_stop();
    });

    Work work(*this, options_.limits.diskBytes, stop, jobs_, jobId_, heavyJob);
    std::string error;
    bool worked = false;
    if (!stop.stop_requested() && Clock::now() < deadline && owned_->matches(directory_)) {
        heavyJob.setStage(render::HeavyJobPhase::rendering);
        worked = worker(work, error);
    }
    if (worked && !stop.stop_requested()) {
        heavyJob.setStage(render::HeavyJobPhase::finalizing);
        worked = owned_->matches(directory_) && withinDiskBudget(directory_, options_.limits.diskBytes,
                                                                 stop.get_token());
        if (!worked) error = "the Foundry output could not be verified within its disk budget";
    }
    timeout.request_stop();
    timeout.join();

    if (jobStop.stop_requested() || workerStop.stop_requested() || heavyJob.stopToken().stop_requested())
        (void)jobs_.workerFinished(jobId_, control::JobState::Cancelled);
    else if (work.folderChanged_)
        (void)jobs_.fail(jobId_, "the Foundry session folder changed");
    else if (work.diskRefused_)
        (void)jobs_.fail(jobId_, "the Foundry disk budget was exceeded");
    else if (Clock::now() >= deadline)
        (void)jobs_.fail(jobId_, "the Foundry wall-time budget was exceeded");
    else if (!worked)
        (void)jobs_.fail(jobId_, error.empty() ? "the Foundry work did not finish" : std::move(error));
    else
        (void)jobs_.complete(jobId_);
}

void Session::wait() {
    if (worker_.joinable()) worker_.join();
}

bool Session::discard(const Trash& trash, std::string& error) {
    error.clear();
    if (audio::onAudioThread || !trash || discarded_ || discarding_ || running_.load()) {
        error = "stop the Foundry worker before discarding its session";
        return false;
    }
    wait();
    if (!owned_->matches(directory_)) {
        error = "the Foundry session folder changed";
        return false;
    }
    cancel();
    discarding_ = true;
    bool moved = false;
    try { moved = trash(directory_); }
    catch (...) {} // A platform Trash failure leaves the session available to retry.
    discarding_ = false;
    if (!moved || owned_->matches(directory_)) {
        error = "could not move the Foundry session to Trash";
        return false;
    }
    discarded_ = true;
    owned_.reset();
    return true;
}

}  // namespace adi::foundry
