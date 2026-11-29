// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/journal.hpp"
#include "adi/foundry/session.hpp"
#include "temp_directory.hpp"

#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <future>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace {
namespace fs = std::filesystem;
using namespace adi::foundry;
using namespace std::chrono_literals;
using adi::control::JobBook;
using adi::control::JobState;

void require(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

std::vector<Recipe> recipes() {
    constexpr std::uint64_t seed = 18'446'744'073'709'551'615ull;
    std::vector<Recipe> result;
    for (const auto& candidate : walkOneShot(seed, 4)) {
        Recipe recipe;
        recipe.seed = seed;
        recipe.candidate = candidate;
        recipe.engineBuild = "journal-fixture";
        recipe.sourceBlake3 = kBundledSampleBlake3;
        recipe.render = renderSpecForRate(48000);
        result.push_back(std::move(recipe));
    }
    return result;
}

std::unique_ptr<Session> session(JobBook& book, const fs::path& root, std::uint64_t budget = 8 * 1024 * 1024) {
    std::string error;
    auto foundry = Session::create(book, {root, "owner", {}, {5s, budget}},
                                   [](const StartConsent&) { return true; }, error);
    if (!foundry) throw std::runtime_error(error);
    return foundry;
}

std::string contents(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void put(const fs::path& file, std::string_view bytes, std::ios::openmode mode = std::ios::app) {
    std::ofstream output(file, std::ios::binary | mode);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    require(static_cast<bool>(output), "write fixture bytes");
}

void durableSequence(const fs::path& root, const std::vector<Recipe>& patch) {
    JobBook book;
    const auto foundry = session(book, root);
    const auto journal = foundry->directory() / kJournalFilename;
    const auto empty = readJournal(foundry->directory());
    require(empty && empty->tail == JournalTail::Clean && empty->records.empty(), "missing journal reads as empty");
    const JournalStart first{patch[0]}, second{patch[1]}, third{patch[2]};
    const JournalAttempt kept{patch[0], true, "kept", 312ms, "sound-01.wav", {}};
    const JournalAttempt duplicate{patch[1], false, "near_duplicate", 27ms, {}, 1};
    const JournalSummary summary{JournalOutcome::Stopped, "user cancelled during render", 3, 1};
    std::string error;
    require(foundry->start([&](Work& work, std::string& why) {
        if (appendJournal(work, kept, why) || !appendJournal(work, first, why)) return false;
        const auto afterStart = readJournal(work.directory());
        if (!afterStart || afterStart->records != std::vector<JournalRecord>{first}) return false;
        auto malformedReason = kept;
        malformedReason.reason.assign(1, static_cast<char>(0xff));
        auto wrong = kept;
        wrong.recipe.engineBuild = "different-patch-build";
        auto wrongCount = summary;
        wrongCount.attempts = 9;
        if (appendJournal(work, malformedReason, why) || appendJournal(work, wrong, why) ||
            !appendJournal(work, kept, why) ||
            !appendJournal(work, second, why) || !appendJournal(work, duplicate, why) ||
            !appendJournal(work, third, why) || appendJournal(work, wrongCount, why) ||
            !appendJournal(work, summary, why))
            return false;
        const auto before = contents(journal);
        return !appendJournal(work, JournalStart{patch[3]}, why) && before == contents(journal);
    }, error), "start journal fixture work");
    foundry->wait();
    require(foundry->status()->state == JobState::Completed, "journal rows are written and reopened per append");
    const auto data = readJournal(foundry->directory());
    require(data && data->tail == JournalTail::Clean &&
            data->records == std::vector<JournalRecord>{first, kept, second, duplicate, third, summary},
            "ordered records preserve complete recipes, outcomes, durations and duplicate links");
    const auto raw = contents(journal);
    require(!raw.empty() && raw.back() == '\n' && raw.find("18446744073709551615") != std::string::npos &&
            raw.find("sound-01.wav") != std::string::npos, "records are complete binary JSONL lines");
}

void badTail(const fs::path& root, const std::vector<Recipe>& patch) {
    JobBook book;
    const auto foundry = session(book, root);
    const auto journal = foundry->directory() / kJournalFilename;
    const JournalStart first{patch.front()};
    const JournalAttempt outcome{patch.front(), false, "silence", 55ms, {}, {}};
    const JournalSummary summary{JournalOutcome::Failed, "finished with no kept sound", 1, 0};
    std::string error;
    require(foundry->start([&](Work& work, std::string& why) {
        if (!appendJournal(work, first, why)) return false;
        const auto validPrefix = contents(journal);
        if (!work.reserveBytes(512)) return false; // Fixture writes corrupt data deliberately.
        put(journal, "{\"type\":\"summary\",");
        const auto partial = readJournal(work.directory());
        if (!partial || partial->tail != JournalTail::Truncated || partial->records != std::vector<JournalRecord>{first})
            return false;
        const auto damaged = contents(journal);
        if (appendJournal(work, outcome, why) || damaged != contents(journal)) return false;
        put(journal, validPrefix + "{}\n" + validPrefix, std::ios::trunc);
        const auto corrupt = readJournal(work.directory());
        if (!corrupt || corrupt->tail != JournalTail::Malformed || corrupt->records != std::vector<JournalRecord>{first})
            return false;
        const auto malformed = contents(journal);
        return !appendJournal(work, summary, why) && malformed == contents(journal);
    }, error), "start the malformed-tail fixture");
    foundry->wait();
    require(foundry->status()->state == JobState::Completed,
            "truncated and malformed tails preserve the durable prefix and refuse extension");
}

void budgetAndStop(const fs::path& root, const std::vector<Recipe>& patch) {
    JobBook book;
    const auto shortBudget = session(book, root, 1);
    const JournalStart first{patch.front()};
    std::string error;
    require(shortBudget->start([&](Work& work, std::string& why) {
        return appendJournal(work, first, why);
    }, error), "launch without sufficient disk budget");
    shortBudget->wait();
    require(shortBudget->status()->state == JobState::Failed && fs::is_empty(shortBudget->directory()),
            "reserve journal bytes before opening any writable file");

    const auto foundry = session(book, root);
    std::promise<bool> logged;
    auto started = logged.get_future();
    bool appendedAfterStop = false;
    require(foundry->start([&](Work& work, std::string& why) {
        const bool wrote = appendJournal(work, first, why);
        logged.set_value(wrote);
        if (!wrote) return false;
        std::mutex mutex;
        std::condition_variable_any changed;
        std::unique_lock lock(mutex);
        (void)changed.wait_for(lock, work.stopToken(), 2s, [] { return false; });
        appendedAfterStop = appendJournal(work, JournalSummary{JournalOutcome::Stopped, "cancelled", 1, 0}, why);
        return false;
    }, error), "start a candidate and wait to stop its render");
    require(started.wait_for(2s) == std::future_status::ready && started.get(), "the Started record is flushed first");
    foundry->cancel();
    foundry->wait();
    const auto afterStop = readJournal(foundry->directory());
    require(foundry->status()->state == JobState::Cancelled && !appendedAfterStop && afterStop &&
            afterStop->tail == JournalTail::Clean && afterStop->records == std::vector<JournalRecord>{first},
            "a cancelled job leaves the started recipe visible without further writes");
}

} // namespace

int main() {
    try {
        adi::test::TempDirectory temp("foundry", "journal");
        const auto patch = recipes();
        durableSequence(temp.path(), patch);
        badTail(temp.path(), patch);
        budgetAndStop(temp.path(), patch);
        std::puts("PASS -- Foundry durable attempt journal, tail recovery and cancellation");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL -- %s\n", error.what());
        return 1;
    }
}
