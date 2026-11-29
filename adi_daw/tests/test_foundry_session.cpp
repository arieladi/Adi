// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/session.hpp"

#include "adi/render/background_budget.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <fstream>
#include <future>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using adi::control::JobBook;
using adi::control::JobOwnership;
using adi::control::JobState;
using adi::foundry::Session;
using adi::foundry::SessionOptions;
using adi::foundry::StartConsent;
using adi::foundry::Work;

void require(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

SessionOptions options(const fs::path& root) {
    return {root, "owner", "seed-project", {5s, 8 * 1024 * 1024}};
}

std::unique_ptr<Session> allow(JobBook& book, SessionOptions opts) {
    std::string error;
    auto session = Session::create(book, std::move(opts), [](const StartConsent&) { return true; }, error);
    if (!session) throw std::runtime_error("create session: " + error);
    return session;
}

void waitForStop(std::stop_token stop) {
    std::mutex mutex;
    std::condition_variable_any ready;
    std::unique_lock lock(mutex);
    (void)ready.wait_for(lock, stop, 2s, [] { return false; });
}

std::string contents(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void consentAndOwnedCopy() {
    adi::test::TempDirectory temp("foundry", "create");
    JobBook book;
    std::string error;
    unsigned questions = 0;
    const auto denied = Session::create(book, options(temp.path()), [&](const StartConsent& consent) {
        ++questions;
        require(!fs::exists(consent.directory), "confirmation must precede folder creation");
        return false;
    }, error);
    require(!denied && questions == 1 && fs::is_empty(temp.path()) && book.poll("owner").empty(),
            "declining consent writes nothing and does not queue work");

    const auto chosen = temp.path() / "chosen";
    const auto relocated = temp.path() / "relocated";
    require(fs::create_directory(chosen), "make an output root to rebind");
    const auto changed = Session::create(book, options(chosen), [&](const StartConsent&) {
        fs::rename(chosen, relocated);
        return fs::create_directory(chosen);
    }, error);
    require(!changed && fs::is_empty(chosen) && fs::is_empty(relocated),
            "replacing the chosen parent during consent cannot redirect the session");

    const auto seedPath = temp.path() / "seed.adi";
    adi::StoreError storeError{};
    auto seed = adi::Store::createEmpty(seedPath, storeError);
    require(static_cast<bool>(seed), "create the source project");
    const auto seedId = seed->projectUuid();
    require(!seedId.empty() && seed->close(), "write the source identity before the run");
    seed.reset();
    const auto original = contents(seedPath);
    require(!original.empty(), "the original seed has SQLite bytes");

    auto session = Session::create(book, options(temp.path()), [&](const StartConsent& consent) {
        ++questions;
        require(consent.directory.parent_path() == fs::canonical(temp.path()) &&
                !fs::exists(consent.directory) && consent.limits.wallTime == 5s &&
                consent.limits.diskBytes == 8 * 1024 * 1024, "name the exact folder and budgets first");
        return true;
    }, error);
    require(session && questions == 2 && fs::is_directory(session->directory()),
            "approval creates exactly one managed directory");
    const auto ready = session->status();
    require(ready && ready->state == JobState::Pending && ready->spec.ownership == JobOwnership::Foundry &&
            !book.get("other", session->jobId()), "the pending job belongs to the Foundry and its owner");
    require(session->start([&](Work& work, std::string& failure) {
        if (!adi::render::backgroundWorkerPriorityLowered() ||
            work.directory() != session->directory() || !work.reserveBytes(2 * 1024 * 1024)) return false;
        adi::StoreError openError{};
        const auto source = adi::Store::open(seedPath, openError, true);
        if (!source) return false;
        const auto copied = source->saveSessionCopy(work.directory() / "kit.adi");
        failure = copied.error;
        work.progress(0.5);
        return copied.ok;
    }, error), "launch work on its dedicated worker");
    session->wait();
    const auto completed = session->status();
    require(completed && completed->state == JobState::Completed && questions == 2,
            "work completes without asking a second time");
    require(contents(seedPath) == original, "the original project bytes are unchanged");
    const auto copy = adi::Store::open(session->directory() / "kit.adi", storeError, true);
    require(copy && !copy->projectUuid().empty() && copy->projectUuid() != seedId, "the copy has its own identity");
}

void admissionAndStop() {
    adi::test::TempDirectory temp("foundry", "stop");
    JobBook book;
    auto session = allow(book, options(temp.path()));
    auto other = allow(book, options(temp.path()));
    const auto ordinary = book.enqueue("owner", {"render", "project"});
    require(ordinary && session->directory() != other->directory(), "sessions have distinct claimed folders");
    std::string error;
    const auto idle = [](Work&, std::string&) { return true; };
    adi::render::LivePlaybackReservation transport;
    require(transport.tryAcquire() && !session->start(idle, error) &&
            session->status()->state == JobState::Pending, "active playback or recording defers admission");
    transport.release();

    std::promise<void> entered;
    auto started = entered.get_future();
    require(session->start([&](Work& work, std::string&) {
        entered.set_value();
        waitForStop(work.stopToken());
        return false;
    }, error), "start the Foundry after transport stops");
    require(started.wait_for(2s) == std::future_status::ready, "the worker entered its work body");
    require(!transport.tryAcquire() && !other->start(idle, error),
            "Foundry holds the one heavy-job lease through worker teardown");
    bool trashed = false;
    require(!session->discard([&](const fs::path&) { trashed = true; return true; }, error) && !trashed,
            "a live worker prevents Trash from running");
    require(book.stopAgentJobs() == 2, "Stop cancels both running and pending Foundry work");
    session->wait();
    require(session->status()->state == JobState::Cancelled && other->status()->state == JobState::Cancelled &&
            book.get("owner", ordinary->id)->state == JobState::Pending,
            "Stop reaches Foundry jobs without cancelling ordinary jobs");
    require(transport.tryAcquire(), "the finished Foundry worker released playback admission");
    transport.release();
    require(!other->start(idle, error), "a previously cancelled session cannot start");
    book.rearmAgentJobs();
    auto next = allow(book, options(temp.path()));
    std::promise<void> enteredAgain;
    auto restarted = enteredAgain.get_future();
    require(next->start([&](Work& work, std::string&) {
        enteredAgain.set_value();
        waitForStop(work.stopToken());
        return false;
    }, error), "re-arming allows a new session");
    require(restarted.wait_for(2s) == std::future_status::ready, "the second worker entered its work body");
    next->cancel();
    next->wait();
    require(next->status()->state == JobState::Cancelled, "owner cancellation reaches the same worker token");
}

void budgets() {
    adi::test::TempDirectory temp("foundry", "limits");
    JobBook book;
    auto opts = options(temp.path());
    opts.limits = {5s, 32};
    auto disk = allow(book, opts);
    std::string error;
    require(disk->start([](Work& work, std::string&) {
        if (!work.reserveBytes(32)) throw std::runtime_error("first reservation failed");
        if (work.reserveBytes(1)) throw std::runtime_error("budget did not stop the second reservation");
        return true;
    }, error), "start a disk-limited run");
    disk->wait();
    require(disk->status()->state == JobState::Failed &&
            disk->status()->error.find("disk budget") != std::string::npos && fs::is_empty(disk->directory()),
            "a refused reservation ends the job before output is written");
    auto output = allow(book, opts);
    require(output->start([](Work& work, std::string&) {
        std::ofstream file(work.directory() / "too big");
        file << std::string(33, 'x');
        return static_cast<bool>(file);
    }, error), "start a run that forgets the reservation");
    output->wait();
    require(output->status()->state == JobState::Failed &&
            output->status()->error.find("disk budget") != std::string::npos,
            "disk validation refuses an oversized output after a worker finishes");

    opts.limits = {60ms, 32};
    auto timed = allow(book, opts);
    require(timed->start([](Work& work, std::string&) {
        waitForStop(work.stopToken());
        return true;
    }, error), "start a wall-time-limited run");
    timed->wait();
    require(timed->status()->state == JobState::Failed &&
            timed->status()->error.find("wall-time budget") != std::string::npos,
            "a passed deadline requests cooperative stop and refuses completion");
}

void wholeFolderTrash() {
    adi::test::TempDirectory temp("foundry", "trash");
    JobBook book;
    auto session = allow(book, options(temp.path()));
    std::string error;
    require(session->start([](Work& work, std::string&) {
        if (!work.reserveBytes(64)) return false;
        fs::create_directory(work.directory() / "audio");
        std::ofstream(work.directory() / "audio" / "sample.wav") << "audio";
        std::ofstream(work.directory() / "recipe.json") << "recipe";
        return true;
    }, error), "prepare a session with audio and recipe output");
    session->wait();
    int attempts = 0;
    require(!session->discard([&](const fs::path& path) {
        ++attempts;
        return path != session->directory();
    }, error) && fs::exists(session->directory() / "audio" / "sample.wav"),
            "a failed system Trash operation retains the entire session");
    const auto bin = temp.path() / "fixture-bin";
    require(session->discard([&](const fs::path& path) {
        ++attempts;
        if (path != session->directory()) return false;
        std::error_code ec;
        fs::rename(path, bin, ec);
        return !ec;
    }, error) && attempts == 2 && !fs::exists(session->directory()) &&
            contents(bin / "audio" / "sample.wav") == "audio" && contents(bin / "recipe.json") == "recipe",
            "one Trash request takes the directory and all its contents");

    auto replaced = allow(book, options(temp.path()));
    const auto renamed = temp.path() / "renamed";
    fs::rename(replaced->directory(), renamed);
    require(fs::create_directory(replaced->directory()), "replace the now-empty pathname");
    require(!replaced->discard([&](const fs::path&) { ++attempts; return true; }, error) &&
            attempts == 2 && fs::is_directory(renamed) && fs::is_directory(replaced->directory()) &&
            !replaced->start([](Work&, std::string&) { return true; }, error),
            "a same-path replacement cannot be worked in or sent to Trash");

    auto replacedDuringWork = allow(book, options(temp.path()));
    const auto original = temp.path() / "original";
    require(replacedDuringWork->start([&](Work& work, std::string&) {
        fs::rename(work.directory(), original);
        if (!fs::create_directory(work.directory()) || !work.reserveBytes(64)) return false;
        std::ofstream(work.directory() / "unowned") << "not ours";
        return true;
    }, error), "start a worker to check its write reservation");
    replacedDuringWork->wait();
    require(replacedDuringWork->status()->state == JobState::Failed &&
            replacedDuringWork->status()->error.find("folder changed") != std::string::npos &&
            fs::is_empty(replacedDuringWork->directory()),
            "a worker cannot reserve a write after its session directory is replaced");
}

}  // namespace

int main() {
    try {
        consentAndOwnedCopy();
        admissionAndStop();
        budgets();
        wholeFolderTrash();
        std::puts("PASS -- Foundry consent, stopped-transport jobs, budgets and Trash");
        return 0;
    } catch (const std::exception& error) {
        std::printf("FAIL -- %s\n", error.what());
        return 1;
    }
}
