// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/render/heavy_job.hpp"
#include <atomic>
#include <cstdint>
#include <utility>

namespace adi::render {
namespace {
// No registry mutex or ownership operations on the audio driver. The upper
// bit belongs to a stopped-only job. The remaining bits count live drivers.
constexpr std::uint32_t stoppedJob = std::uint32_t{1} << 31;
constinit std::atomic<std::uint32_t> playbackState{0};
static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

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

std::shared_ptr<HeavyJobLease> tryStartHeavyJob(std::string label, HeavyJobPlayback playback) {
    auto& jobs = registry();
    const std::lock_guard lock(jobs.mutex);
    if (!jobs.active.expired()) return {};
    auto admitted = std::shared_ptr<HeavyJobLease>(new HeavyJobLease(std::move(label)));
    if (playback == HeavyJobPlayback::stoppedOnly) {
        std::uint32_t stopped = 0;
        if (!playbackState.compare_exchange_strong(stopped, stoppedJob, std::memory_order_acq_rel)) return {};
        admitted->stoppedOnly_ = true;
    }
    jobs.active = admitted;
    return admitted;
}

HeavyJobLease::~HeavyJobLease() {
    if (stoppedOnly_) playbackState.fetch_and(~stoppedJob, std::memory_order_release);
}

bool heavyJobBlocksPlayback() noexcept {
    return (playbackState.load(std::memory_order_acquire) & stoppedJob) != 0;
}

LivePlaybackReservation::~LivePlaybackReservation() { release(); }

bool LivePlaybackReservation::tryAcquire() noexcept {
    if (active_) return true;
    if ((playbackState.fetch_add(1, std::memory_order_acq_rel) & stoppedJob) != 0) {
        // This driver never starts. Roll back our bit-count contribution even
        // if the worker already released its own bit in the meantime.
        playbackState.fetch_sub(1, std::memory_order_release);
        return false;
    }
    active_ = true;
    return true;
}

void LivePlaybackReservation::release() noexcept {
    if (std::exchange(active_, false)) playbackState.fetch_sub(1, std::memory_order_release);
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
