// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace adi::render {
enum class HeavyJobPhase { preparing, loadingDevices, buildingGraph, rendering, finalizing };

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
    [[nodiscard]] std::stop_token stopToken() const noexcept { return stop_.get_token(); }
    void requestStop() noexcept { stop_.request_stop(); }
    [[nodiscard]] HeavyJobStatus status() const;
    void setStage(HeavyJobPhase, std::size_t completedDevices = 0,
                  std::size_t totalDevices = 0, std::string_view device = {});
    void setProgress(double fraction);

private:
    friend std::shared_ptr<HeavyJobLease> tryStartHeavyJob(std::string);
    explicit HeavyJobLease(std::string label);

    mutable std::mutex mutex_;
    HeavyJobStatus status_;
    std::stop_source stop_;
};

[[nodiscard]] std::shared_ptr<HeavyJobLease> tryStartHeavyJob(std::string label);
// Observers can cancel the job they displayed without retaining admission.
[[nodiscard]] std::weak_ptr<HeavyJobLease> currentHeavyJobLease();
[[nodiscard]] std::optional<HeavyJobStatus> currentHeavyJob();
} // namespace adi::render
