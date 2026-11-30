// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/render/heavy_job.hpp"

#include <barrier>
#include <cstdio>
#include <thread>

int main() {
    using namespace adi::render;
    bool passed = true;
    const auto check = [&](bool condition, const char* name) {
        if (condition) return;
        std::fprintf(stderr, "FAIL %s\n", name);
        passed = false;
    };

    LivePlaybackReservation first, second;
    check(first.tryAcquire() && first.tryAcquire() && second.tryAcquire(), "two independent playing documents reserve playback");
    check(!tryStartHeavyJob("Stopped-only job", HeavyJobPlayback::stoppedOnly), "playing documents refuse a stopped-only job");
    check(!tryStartHeavyJob("Foreground export", HeavyJobPlayback::foregroundExport, &first) &&
              first.active() && second.active() && !heavyJobBlocksPlayback(),
          "foreground admission refuses another live driver and returns its tentative block");
    second.release();
    check(!tryStartHeavyJob("Stopped-only job", HeavyJobPlayback::stoppedOnly), "stopping one document keeps the other reservation");
    auto foreground = tryStartHeavyJob("Foreground export", HeavyJobPlayback::foregroundExport, &first);
    check(foreground && foreground->blocksPlayback() && !foreground->readyForRender() &&
              heavyJobBlocksPlayback() && !second.tryAcquire(),
          "foreground preparation blocks other starts while the primary driver stops");
    first.release();
    check(foreground && foreground->readyForRender() && !second.tryAcquire(),
          "the foreground worker becomes ready after its primary Stop without releasing its block");
    foreground.reset();

    auto stopped = tryStartHeavyJob("Stopped-only job", HeavyJobPlayback::stoppedOnly);
    check(stopped && stopped->blocksPlayback() && heavyJobBlocksPlayback(), "a stopped-only job reserves stopped transport");
    check(!first.tryAcquire() && !second.tryAcquire(), "new playback is refused while the job owns transport");
    if (stopped) {
        auto worker = stopped;
        stopped->requestStop();
        stopped.reset();
        check(worker->stopToken().stop_requested() && heavyJobBlocksPlayback() && !first.tryAcquire(),
              "cancel keeps the block until the last holder finishes cleanup");
        worker.reset();
    }
    check(!heavyJobBlocksPlayback() && first.tryAcquire(), "playback resumes admission only after cleanup releases the lease");
    first.release();

    constexpr int stopRaces = 1000;
    bool primaryStarted = true;
    bool foreignExcludedExport = second.tryAcquire();
    {
        std::barrier start(2), finished(2);
        std::jthread driver([&] {
            for (int attempt = 0; attempt < stopRaces; ++attempt) {
                primaryStarted &= first.tryAcquire();
                start.arrive_and_wait();
                first.release();
                finished.arrive_and_wait();
            }
        });
        for (int attempt = 0; attempt < stopRaces; ++attempt) {
            start.arrive_and_wait();
            auto job = tryStartHeavyJob("Racing export", HeavyJobPlayback::foregroundExport, &first);
            foreignExcludedExport &= !job;
            job.reset();
            finished.arrive_and_wait();
        }
    }
    check(primaryStarted && foreignExcludedExport && second.active() && !heavyJobBlocksPlayback(),
          "a primary Stop racing Export admission never counts the remaining foreign driver as its own");
    second.release();

    bool exclusive = true;
    for (int attempt = 0; attempt < 100; ++attempt) {
        std::barrier start(2), acquired(2);
        bool driverWon = false;
        std::jthread driver([&] {
            LivePlaybackReservation playback;
            start.arrive_and_wait();
            driverWon = playback.tryAcquire();
            acquired.arrive_and_wait();
        });
        start.arrive_and_wait();
        auto job = tryStartHeavyJob("Racing render", HeavyJobPlayback::stoppedOnly);
        acquired.arrive_and_wait();
        exclusive = exclusive && (static_cast<bool>(job) != driverWon);
    }
    check(exclusive, "one side wins simultaneous playback and job admission");
    if (passed) std::puts("Heavy job stopped-transport admission passed, including 1100 races");
    return passed ? 0 : 1;
}
