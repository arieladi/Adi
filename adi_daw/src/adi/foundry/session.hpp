// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/control/jobs.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <thread>

namespace adi::render { class HeavyJobLease; }

namespace adi::foundry {

struct Limits {
    std::chrono::milliseconds wallTime{0};
    std::uint64_t diskBytes = 0;
};

struct StartConsent {
    std::filesystem::path directory;
    Limits limits;
};

struct SessionOptions {
    std::filesystem::path outputRoot;
    std::string owner;
    std::string projectUuid;
    Limits limits;
};

class Session;

class Work {
public:
    Work(const Work&) = delete;
    Work& operator=(const Work&) = delete;
    [[nodiscard]] const std::filesystem::path& directory() const noexcept;
    [[nodiscard]] std::stop_token stopToken() const noexcept { return stop_.get_token(); }
    /// Reserve the worst-case additional bytes before opening each output,
    /// including temporary files and SQLite side files. A refusal stops the run.
    [[nodiscard]] bool reserveBytes(std::uint64_t);
    void progress(double fraction);

private:
    friend class Session;
    Work(const Session&, std::uint64_t, std::stop_source&,
         control::JobBook&, const std::string&, render::HeavyJobLease&);

    const Session& session_;
    std::uint64_t remainingBytes_;
    std::stop_source& stop_;
    control::JobBook& jobs_;
    const std::string& jobId_;
    render::HeavyJobLease& heavyJob_;
    bool diskRefused_ = false, folderChanged_ = false;
};

/// The coordinator and its JobBook belong to the host. Call lifecycle methods
/// on one owner thread. Status and cancel may also be called by its observers.
class Session final {
public:
    using Confirm = std::function<bool(const StartConsent&)>;
    /// Run on the dedicated worker. Keep all output in Work::directory, honor
    /// its stop token and close every file and Store before returning.
    using Worker = std::function<bool(Work&, std::string& error)>;
    /// Moves the directory as a unit into the platform Trash. Failure leaves
    /// it in place. The host supplies the platform's recycle-only operation.
    using Trash = std::function<bool(const std::filesystem::path&)>;

    [[nodiscard]] static std::unique_ptr<Session> create(
        control::JobBook&, SessionOptions, const Confirm&, std::string& error);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    [[nodiscard]] const std::filesystem::path& directory() const noexcept { return directory_; }
    [[nodiscard]] const std::string& jobId() const noexcept { return jobId_; }
    [[nodiscard]] std::optional<control::JobInfo> status() const;
    void cancel() const;

    /// Refuses while another heavy job, playback or recording is active.
    /// A refusal to admit leaves a pending session available to retry.
    [[nodiscard]] bool start(Worker, std::string& error);
    void wait();
    [[nodiscard]] bool discard(const Trash&, std::string& error);

private:
    friend class Work;
    struct OwnedDirectory;
    Session(control::JobBook&, SessionOptions, std::filesystem::path);
    void run(Worker&, std::stop_token, std::stop_token, render::HeavyJobLease&,
             std::chrono::steady_clock::time_point);

    control::JobBook& jobs_;
    SessionOptions options_;
    std::filesystem::path directory_;
    std::string jobId_;
    std::unique_ptr<OwnedDirectory> owned_;
    bool started_ = false;
    bool discarding_ = false;
    bool discarded_ = false;
    std::atomic<bool> running_{false};
    std::jthread worker_;
};

}  // namespace adi::foundry
