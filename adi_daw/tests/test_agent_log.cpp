// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/agent_log.hpp"
#include "adi/control/consent_file.hpp"
#include "adi/scan_process.hpp"
#include "temp_directory.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <future>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace {

using namespace adi::control;
namespace fs = std::filesystem;
constexpr std::string_view kProject = "shared-project-id";
int checks = 0;
int failures = 0;

void check(bool condition, std::string_view detail) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("  FAIL  %.*s\n", static_cast<int>(detail.size()), detail.data());
    }
}

std::string pathUtf8(const fs::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

void testTimeline() {
    std::puts("[timeline order, persistence, and project isolation]");
    adi::test::TempDirectory temp("agent_log", "timeline");
    const auto path = temp.path() / "agent-log";
    AgentLog writer(path);
    const auto missing = writer.read(kProject);
    check(missing && missing->empty() && !fs::exists(path), "a missing timeline creates no file");

    const std::array events{
        AgentLogEvent{AgentLogKind::Request, "job-one", "Make this phrase quieter\nthen show me."},
        AgentLogEvent{AgentLogKind::Answer, "job-one", "I found the phrase."},
        AgentLogEvent{AgentLogKind::Proposal, "change-one", "Lower clip gain", "awaiting_review"},
        AgentLogEvent{AgentLogKind::ProposalOutcome, "change-one", {}, "applied", "user"},
        AgentLogEvent{AgentLogKind::ViewChange, "job-one", "show Vox"},
        AgentLogEvent{AgentLogKind::StopPress, {}, "Rejected one proposal", {}, "user", "keyboard"},
    };
    for (const auto& event : events) check(writer.append(kProject, event), "append a timeline event");
    check(writer.append("../different/project", {AgentLogKind::Request, "private", "Another project"}),
          "an identity with path syntax is treated only as a key");

    AgentLog reopened(path);
    const auto rows = reopened.read(kProject);
    check(rows && rows->size() == events.size(), "reopening reads only this project's history");
    if (rows && rows->size() == events.size()) {
        std::int64_t previous = 0;
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto& row = (*rows)[i];
            const auto& event = events[i];
            check(row.sequence > previous && row.utcMicros > 0 && row.event.kind == event.kind &&
                      row.event.id == event.id && row.event.text == event.text && row.event.state == event.state &&
                      row.event.actor == event.actor && row.event.source == event.source,
                  "the event fields survive in order");
            previous = row.sequence;
        }
        const auto page = reopened.read(kProject, (*rows)[1].sequence, 2);
        check(page && page->size() == 2 && (*page)[0].event.kind == AgentLogKind::Proposal &&
                  (*page)[1].event.kind == AgentLogKind::ProposalOutcome,
              "pagination resumes strictly after the supplied sequence");
    }
    const auto other = reopened.read("../different/project");
    check(other && other->size() == 1 && other->front().event.id == "private",
          "the other project's log is independent");
    check(!writer.append({}, {AgentLogKind::Request}) &&
              !writer.append(kProject, {AgentLogKind::Answer, {}, std::string(1024 * 1024 + 1, 'x')}),
          "an empty project identity and oversized event are refused");

    std::size_t databases = 0;
    for (const auto& entry : fs::directory_iterator(path))
        if (entry.path().extension() == ".sqlite") ++databases;
    check(databases == 2 && !fs::exists(temp.path() / "different"),
          "each project has exactly one database with a safe filename");
}

// A child reports a failed append on its standard output, which the parent
// prints: which append failed, after how long, and the log's own reason.
int appendAsChild(const fs::path& directory, std::string_view child) {
    const auto start = std::chrono::steady_clock::now();
    AgentLog log(directory);
    for (int number = 0; number < 8; ++number) {
        const auto id = std::string(child) + "-" + std::to_string(number);
        std::string why;
        if (!log.append(kProject, {AgentLogKind::Request, id, "concurrent write"}, &why)) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start);
            std::printf("append %d of 8 failed after %lld ms: %s\n", number + 1,
                        static_cast<long long>(elapsed.count()), why.c_str());
            std::fflush(stdout);
            return 3;
        }
    }
    return 0;
}

// A child that creates one stable lock file at an agreed moment, alongside
// siblings doing the same. Busy is fine: a sibling holds the lock. Anything
// else means the lock could not even be opened.
int createLockAsChild(const fs::path& directory, std::string_view startMicros) {
    using namespace std::chrono;
    const auto start = system_clock::time_point(microseconds(std::stoll(std::string(startMicros))));
    while (system_clock::now() < start) {
    }
    const auto attempt = adi::control::detail::lockPrivateFile(directory / "contended.sqlite", true);
    if (attempt.lock || attempt.busy) return 0;
    std::printf("the lock could not be opened: %s error %d (%s)\n", attempt.error.category().name(),
                attempt.error.value(), attempt.error.message().c_str());
    std::fflush(stdout);
    return 3;
}

const char* statusName(adi::scan::ProcessStatus status) {
    using adi::scan::ProcessStatus;
    switch (status) {
    case ProcessStatus::Invalid: return "invalid";
    case ProcessStatus::CallbackRefused: return "refused";
    case ProcessStatus::LaunchFailed: return "launch failed";
    case ProcessStatus::Exited: return "exited";
    case ProcessStatus::Crashed: return "ended by a signal";
    case ProcessStatus::TimedOut: return "timed out";
    case ProcessStatus::Cancelled: return "cancelled";
    case ProcessStatus::OutputLimit: return "output limit";
    case ProcessStatus::IoFailed: return "wait or read failed";
    }
    return "unknown";
}

// Say why a child writer failed: how it ended and what it printed.
void describeChild(std::string_view name, const adi::scan::ProcessResult& result) {
    if (result.succeeded()) return;
    std::printf("    child %.*s: %s, exit code %lld, signal %d, system error %u\n",
                static_cast<int>(name.size()), name.data(), statusName(result.status),
                static_cast<long long>(result.exitCode), result.signal, static_cast<unsigned>(result.osError));
    if (!result.output.empty())
        std::printf("    child %.*s said: %s", static_cast<int>(name.size()), name.data(), result.output.c_str());
    if (!result.output.empty() && result.output.back() != '\n') std::puts("");
}

void testConcurrentProcesses(const fs::path& executable) {
    std::puts("[separate processes share one ordered timeline]");
    adi::test::TempDirectory temp("agent_log", "concurrent");
    const auto directory = temp.path() / "agent-log";
    const auto worker = [&](std::string id) {
        return adi::scan::runProcess(executable, {"--append-log", pathUtf8(directory), std::move(id)});
    };
    auto first = std::async(std::launch::async, worker, "first");
    auto second = std::async(std::launch::async, worker, "second");
    auto third = std::async(std::launch::async, worker, "third");
    const auto a = first.get();
    const auto b = second.get();
    const auto c = third.get();
    check(a.succeeded() && b.succeeded() && c.succeeded(), "all three child writers append successfully");
    describeChild("first", a);
    describeChild("second", b);
    describeChild("third", c);
    const auto rows = AgentLog(directory).read(kProject);
    check(rows && rows->size() == 24, "competing processes lose no entries");
    if (rows && rows->size() != 24) {
        constexpr std::array<std::string_view, 3> prefixes{"first-", "second-", "third-"};
        std::array<int, 3> counts{};
        for (const auto& row : *rows)
            for (std::size_t i = 0; i < prefixes.size(); ++i)
                if (row.event.id.starts_with(prefixes[i])) ++counts[i];
        std::printf("    %zu entries: %d from first, %d from second, %d from third\n", rows->size(),
                    counts[0], counts[1], counts[2]);
    }
    if (!rows) return;
    std::set<std::string> ids;
    std::int64_t last = 0;
    bool increasing = true;
    for (const auto& row : *rows) {
        ids.insert(row.event.id);
        increasing = increasing && row.sequence > last;
        last = row.sequence;
    }
    check(ids.size() == 24 && increasing, "every appended entry has a distinct chronological position");
}

void testPrivateFiles() {
    std::puts("[owner-only storage refuses unsafe files]");
    adi::test::TempDirectory temp("agent_log", "privacy");
    const auto directory = temp.path() / "agent-log";
    AgentLog log(directory);
    const auto event = AgentLogEvent{AgentLogKind::Request, "job", "private project text"};
    const bool seeded = log.append(kProject, event);
    check(seeded, "write the log in a new private directory");
    if (!seeded) return;
    fs::path database;
    for (const auto& entry : fs::directory_iterator(directory))
        if (entry.path().extension() == ".sqlite") database = entry.path();
    check(!database.empty(), "find the single log database");
    if (database.empty()) return;

    const auto missingLock = directory / "missing.sqlite";
    const auto missing = detail::lockPrivateFile(missingLock, false);
    check(!missing.lock && !missing.busy && missing.error == std::errc::no_such_file_or_directory,
          "a missing sibling lock returns its native open error");
#if defined(_WIN32)
    const auto waiting = detail::waitForPrivateFileLock(missingLock, false, std::chrono::seconds(1));
    check(!waiting.lock && !waiting.busy && waiting.error == missing.error &&
              waiting.error.category() == std::system_category(),
          "the Windows lock wait preserves the same native open error");
#endif

#if !defined(_WIN32)
    const auto privateMode = [](const fs::path& path) {
        constexpr auto other = fs::perms::group_all | fs::perms::others_all;
        return (fs::status(path).permissions() & other) == fs::perms::none;
    };
    check(privateMode(directory) && privateMode(database), "the data directory and log have owner-only modes");
    fs::permissions(database, fs::perms::group_read, fs::perm_options::add);
    check(!log.read(kProject) && !log.append(kProject, event), "an insecure existing log is never read or written");
    fs::permissions(database, fs::perms::group_read, fs::perm_options::remove);
#endif

    const auto backup = directory / "retained.sqlite";
    fs::rename(database, backup);
    std::error_code error;
    fs::create_hard_link(backup, database, error);
    if (error) {
        fs::create_directory(database);
    }
    const auto length = fs::file_size(backup);
    check(!log.read(kProject) && !log.append(kProject, event) && fs::file_size(backup) == length,
          "a hard link or directory in place of the log cannot redirect it");
}

void testLinkedDirectory() {
    std::puts("[a log folder reached through a symbolic link]");
    adi::test::TempDirectory temp("agent_log", "linked");
    const auto real = temp.path() / "real";
    const auto linked = temp.path() / "linked";
    fs::create_directory(real);
    std::error_code error;
    fs::create_directory_symlink(real, linked, error);
    if (error) {
        std::puts("  skipped: this system cannot make a directory symbolic link here");
        return;
    }
    const auto directory = linked / "agent-log";
    const auto event = AgentLogEvent{AgentLogKind::Request, "job", "through a linked folder"};
    check(AgentLog(directory).append(kProject, event), "append through a linked parent folder");
    const auto rows = AgentLog(directory).read(kProject);
    check(rows && rows->size() == 1 && rows->front().event.id == "job",
          "read back through a linked parent folder");

    fs::path database;
    for (const auto& entry : fs::directory_iterator(real / "agent-log"))
        if (entry.path().extension() == ".sqlite") database = entry.path();
    check(!database.empty(), "the log lives in the folder the link points to");
    if (database.empty()) return;
    const auto moved = real / "moved.sqlite";
    fs::rename(database, moved);
    fs::create_symlink(moved, database, error);
    if (error) return;
    check(!AgentLog(directory).read(kProject) && !AgentLog(directory).append(kProject, event),
          "a symbolic link in place of the log file itself is still refused");
}

// macOS can fail an open(O_CREAT) of a name that a sibling process is
// creating at the same instant with ENOENT, although the folder exists. The
// first append of each concurrent writer used to hit that (agent_log on a Mac
// failed about one run in six). Many rounds of four children racing to create
// one lock file reproduce it reliably without the fix.
void testConcurrentLockCreation(const fs::path& executable) {
    std::puts("[processes creating one lock file at the same instant]");
    adi::test::TempDirectory temp("agent_log", "lock-create");
    constexpr int kRounds = 50;
    constexpr int kChildren = 4;
    int failedOpens = 0;
    std::string firstReason;
    for (int round = 0; round < kRounds; ++round) {
        const auto directory = temp.path() / ("round-" + std::to_string(round));
        fs::create_directories(directory);
        fs::permissions(directory, fs::perms::owner_all, fs::perm_options::replace);
        using namespace std::chrono;
        const auto start = duration_cast<microseconds>((system_clock::now() + 60ms).time_since_epoch()).count();
        std::vector<std::future<adi::scan::ProcessResult>> children;
        for (int child = 0; child < kChildren; ++child)
            children.push_back(std::async(std::launch::async, [&] {
                return adi::scan::runProcess(executable,
                                             {"--create-lock", pathUtf8(directory), std::to_string(start)});
            }));
        for (auto& child : children) {
            const auto result = child.get();
            if (result.succeeded()) continue;
            ++failedOpens;
            if (firstReason.empty()) firstReason = std::to_string(result.exitCode) + ": " + result.output;
        }
    }
    check(failedOpens == 0, "every child that races to create the lock either takes it or finds it busy");
    if (failedOpens != 0)
        std::printf("    %d of %d children could not open the lock; first: exit %s", failedOpens,
                    kRounds * kChildren, firstReason.c_str());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "--append-log")
        return appendAsChild(fs::path(reinterpret_cast<const char8_t*>(argv[2])), argv[3]);
    if (argc == 4 && std::string_view(argv[1]) == "--create-lock")
        return createLockAsChild(fs::path(reinterpret_cast<const char8_t*>(argv[2])), argv[3]);
    try {
        const auto executable = fs::absolute(argv[0]);
        testTimeline();
        testConcurrentProcesses(executable);
#if !defined(_WIN32)
        // The race is in POSIX open(O_CREAT); Windows takes the agent log's
        // lock through the queued native wait, which the section above covers.
        testConcurrentLockCreation(executable);
#endif
        testPrivateFiles();
        testLinkedDirectory();
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
