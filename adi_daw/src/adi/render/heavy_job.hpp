// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace adi::render {
enum class HeavyJobPhase { preparing, loadingDevices, buildingGraph, rendering, finalizing };
enum class HeavyJobPlayback { unrestricted, stoppedOnly, foregroundExport };
class LivePlaybackReservation;

struct HeavyJobStatus {
    std::string label;
    HeavyJobPhase phase = HeavyJobPhase::preparing;
    std::size_t completedDevices = 0, totalDevices = 0;
    std::string device;
    double fraction = -1.0; // Indeterminate until rendering reports work.
    bool cancelling = false;
};

// Retain this through worker teardown and any owner-side commit. The process
// admits one managed job at a time. A Cancel request does not release it.
class HeavyJobLease {
public:
    ~HeavyJobLease();
    [[nodiscard]] bool blocksPlayback() const noexcept { return stoppedOnly_; }
    [[nodiscard]] bool readyForRender() const noexcept;
    [[nodiscard]] std::stop_token stopToken() const noexcept { return stop_.get_token(); }
    void requestStop() noexcept { stop_.request_stop(); }
    // A yielding job stopped for another job (not cancelled by the user):
    // it should try again once the slot is free.
    void giveWay() noexcept {
        gaveWay_.store(true, std::memory_order_release);
        stop_.request_stop();
    }
    [[nodiscard]] bool gaveWay() const noexcept { return gaveWay_.load(std::memory_order_acquire); }
    [[nodiscard]] HeavyJobStatus status() const;
    void setStage(HeavyJobPhase, std::size_t completedDevices = 0,
                  std::size_t totalDevices = 0, std::string_view device = {});
    void setProgress(double fraction);

private:
    friend std::shared_ptr<HeavyJobLease> tryStartHeavyJob(std::string, HeavyJobPlayback,
                                                          const LivePlaybackReservation*);
    friend std::shared_ptr<HeavyJobLease> tryStartYieldingHeavyJob(std::string);
    explicit HeavyJobLease(std::string label);

    mutable std::mutex mutex_;
    HeavyJobStatus status_;
    std::stop_source stop_;
    std::atomic<bool> gaveWay_{false};
    bool stoppedOnly_ = false, yields_ = false;
};

// Foreground export can reserve stopped playback while its own driver is
// still rolling, then waits for readyForRender() after acknowledging Stop.
// A job admitted here takes the slot from a yielding job: that job is asked
// to stop (its stop token fires) and is no longer the current job.
[[nodiscard]] std::shared_ptr<HeavyJobLease> tryStartHeavyJob(
    std::string label, HeavyJobPlayback playback = HeavyJobPlayback::unrestricted,
    const LivePlaybackReservation* exportDriver = nullptr);
// Housekeeping (a timed backup) that waits for a free slot and gives it up to
// any other job: it must stop when its token fires and try again later. It
// never blocks playback.
[[nodiscard]] std::shared_ptr<HeavyJobLease> tryStartYieldingHeavyJob(std::string label);
[[nodiscard]] bool heavyJobBlocksPlayback() noexcept;

// Kept by a live document from Play/Count-In admission until Stop. Only the
// driver calls these methods while it runs. An owner can release or destroy it
// after its driver has stopped. Offline Sessions do not reserve playback.
class LivePlaybackReservation {
public:
    LivePlaybackReservation() = default;
    ~LivePlaybackReservation();
    LivePlaybackReservation(const LivePlaybackReservation&) = delete;
    LivePlaybackReservation& operator=(const LivePlaybackReservation&) = delete;

    [[nodiscard]] bool tryAcquire() noexcept;
    void release() noexcept;
    // Owner observation after new reservations have been blocked globally.
    [[nodiscard]] bool active() const noexcept { return active_.load(std::memory_order_acquire); }

private:
    std::atomic<bool> active_{false};
};
// Observers can cancel the job they displayed without retaining admission.
[[nodiscard]] std::weak_ptr<HeavyJobLease> currentHeavyJobLease();
[[nodiscard]] std::optional<HeavyJobStatus> currentHeavyJob();
} // namespace adi::render
