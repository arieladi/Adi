// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/render/heavy_job.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <thread>
#include <tuple>

namespace adi::test {

inline const char *heavyJobPhaseName(render::HeavyJobPhase phase) {
    switch (phase) {
    case render::HeavyJobPhase::preparing: return "preparing";
    case render::HeavyJobPhase::loadingDevices: return "loading devices";
    case render::HeavyJobPhase::buildingGraph: return "building the graph";
    case render::HeavyJobPhase::rendering: return "rendering";
    case render::HeavyJobPhase::finalizing: return "finalizing";
    }
    return "unknown";
}

// What the admitted heavy job is doing, for a failure message.
inline std::string heavyJobState() {
    const auto job = render::currentHeavyJob();
    if (!job)
        return "no heavy job admitted";
    return "job '" + job->label + "' " + heavyJobPhaseName(job->phase) + ", devices " +
           std::to_string(job->completedDevices) + "/" + std::to_string(job->totalDevices) + ", progress " +
           (job->fraction < 0 ? std::string("unknown") : std::to_string(job->fraction)) +
           (job->cancelling ? ", cancelling" : "");
}

struct TrackRenderWait {
    bool finished = false;
    bool stalled = false; // otherwise, when not finished, it passed the whole-wait cap
    double seconds = 0;
    std::string state;    // the heavy job when the wait gave up

    [[nodiscard]] std::string describe() const {
        const std::string waited = "waited " + std::to_string(seconds) + " s; " + state;
        if (finished)
            return "finished (" + waited + ")";
        return (stalled ? "stuck: its progress stood still (" : "still advancing at the cap (") + waited + ")";
    }
};

// Waits for a background track render as long as it keeps moving. Machines
// differ a great deal in speed (a shared virtual machine with the job at
// background priority can take minutes), so a fixed deadline measures the
// machine, not the render. The wait fails only when the job's phase, device
// count and progress all stand still for `stall`, or when the whole wait
// passes `cap`, which is meant to be generous.
template <class Running, class Tick>
TrackRenderWait waitWhileAdvancing(Running running, Tick tick, std::chrono::steady_clock::duration stall,
                                   std::chrono::steady_clock::duration cap,
                                   std::chrono::steady_clock::duration interval = std::chrono::milliseconds(1)) {
    using Clock = std::chrono::steady_clock;
    const auto began = Clock::now();
    auto advanced = began;
    const auto mark = [] {
        const auto job = render::currentHeavyJob();
        return job ? std::make_tuple(static_cast<int>(job->phase), job->completedDevices, job->fraction, job->cancelling)
                   : std::make_tuple(-1, std::size_t{0}, -1.0, false);
    };
    auto last = mark();
    TrackRenderWait result;
    while (running()) {
        tick();
        // The owner may have published completion inside this tick, even
        // when it resumed after the guard expired. Only a live job can stall.
        if (!running())
            break;
        const auto at = Clock::now();
        const auto current = mark();
        if (current != last) {
            last = current;
            advanced = at;
        }
        const bool still = at - advanced > stall;
        if (still || at - began > cap) {
            result.stalled = still;
            result.seconds = std::chrono::duration<double>(at - began).count();
            result.state = heavyJobState();
            return result;
        }
        std::this_thread::sleep_for(interval);
    }
    result.finished = true;
    result.seconds = std::chrono::duration<double>(Clock::now() - began).count();
    return result;
}

} // namespace adi::test
