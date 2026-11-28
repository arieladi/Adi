// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/render/heavy_job.hpp"
#include <utility>

namespace adi::render {
namespace {
struct HeavyJobRegistry {
    std::mutex mutex;
    std::weak_ptr<HeavyJobLease> active;
};
HeavyJobRegistry& registry() {
    static HeavyJobRegistry jobs;
    return jobs;
}
} // namespace

HeavyJobLease::HeavyJobLease(std::string label) { status_.label = std::move(label); }

HeavyJobStatus HeavyJobLease::status() const {
    const std::lock_guard lock(mutex_);
    auto current = status_;
    current.cancelling = stop_.stop_requested();
    return current;
}

void HeavyJobLease::setStage(HeavyJobPhase phase, std::size_t completedDevices,
                             std::size_t totalDevices, std::string_view name) {
    std::string device(name);
    const std::lock_guard lock(mutex_);
    status_.phase = phase;
    status_.completedDevices = completedDevices;
    status_.totalDevices = totalDevices;
    status_.device = std::move(device);
    status_.fraction = -1.0;
}

void HeavyJobLease::setProgress(double fraction) {
    const std::lock_guard lock(mutex_);
    status_.fraction = fraction;
}

std::shared_ptr<HeavyJobLease> tryStartHeavyJob(std::string label) {
    auto& jobs = registry();
    const std::lock_guard lock(jobs.mutex);
    if (!jobs.active.expired()) return {};
    auto admitted = std::shared_ptr<HeavyJobLease>(new HeavyJobLease(std::move(label)));
    jobs.active = admitted;
    return admitted;
}

std::weak_ptr<HeavyJobLease> currentHeavyJobLease() {
    auto& jobs = registry();
    const std::lock_guard lock(jobs.mutex);
    return jobs.active;
}

std::optional<HeavyJobStatus> currentHeavyJob() {
    const auto active = currentHeavyJobLease().lock();
    return active ? std::optional{active->status()} : std::nullopt;
}
} // namespace adi::render
