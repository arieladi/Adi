// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/render/heavy_job.hpp"

#include "track_render_wait.hpp"

#include <barrier>
#include <chrono>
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

    // A timed backup gives way to the user's own job (Freeze, Bounce, Export).
    {
        auto backup = tryStartYieldingHeavyJob("Project backup");
        check(backup && !backup->blocksPlayback() && !heavyJobBlocksPlayback() &&
                  currentHeavyJob() && currentHeavyJob()->label == "Project backup",
              "a timed backup takes a free slot without blocking playback");
        check(!tryStartYieldingHeavyJob("Second backup"), "a second backup waits for the first");
        auto freeze = tryStartHeavyJob("Freeze Track", HeavyJobPlayback::stoppedOnly);
        check(freeze && backup && backup->stopToken().stop_requested() && backup->gaveWay() &&
                  currentHeavyJobLease().lock() == freeze,
              "Freeze takes the slot from a running backup and asks the backup to stop");
        check(!tryStartYieldingHeavyJob("Project backup") && !tryStartHeavyJob("Bounce Track in Place"),
              "while Freeze runs, the backup waits and other jobs are still refused");
        backup.reset();
        check(currentHeavyJobLease().lock() == freeze && heavyJobBlocksPlayback(),
              "the stopped backup ending does not release Freeze's slot");
        freeze.reset();
        auto retried = tryStartYieldingHeavyJob("Project backup");
        check(retried && !retried->stopToken().stop_requested(), "the backup runs again once the slot is free");

        LivePlaybackReservation playing;
        check(playing.tryAcquire() && !tryStartHeavyJob("Freeze Track", HeavyJobPlayback::stoppedOnly) &&
                  retried && !retried->stopToken().stop_requested(),
              "a job refused for playback leaves the running backup alone");
        playing.release();
        if (retried) {
            retried->requestStop();
            check(!retried->gaveWay(), "a backup the user cancels is not taken for one that gave way");
        }
    }
    // The owner can finish the job inside tick, even on the last poll.
    // A zero guard models an owner waking up after its deadline.
    {
        using namespace std::chrono_literals;
        auto job = tryStartHeavyJob("Final publication");
        check(static_cast<bool>(job), "admit the last-tick render");
        if (job) {
            job->setStage(HeavyJobPhase::finalizing);
            const auto running = [&] { return static_cast<bool>(job); };
            const auto stuck = adi::test::waitWhileAdvancing(running, [] {}, 0ms, 30s);
            check(!stuck.finished && stuck.stalled, "an unfinished render still trips the stall guard");
            const auto completed = adi::test::waitWhileAdvancing(running, [&] { job.reset(); }, 0ms, 0ms);
            check(completed.finished && !completed.stalled,
                  "owner publication on the last tick wins over the hang guard");
        }
    }
    if (passed) std::puts("Heavy job stopped-transport admission passed, including 1100 races");
    return passed ? 0 : 1;
}
