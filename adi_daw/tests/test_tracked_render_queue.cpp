// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/render_jobs.hpp"
#include "adi/digest.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace adi;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void run() {
    test::TempDirectory temp("tracked_render", "owner");
    StoreError error{};
    auto store = Store::createEmpty(temp.path() / "project.adi", error);
    require(static_cast<bool>(store), "open the render fixture");
    store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Old',48000);"
                     "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(9,'master','Main',0);");
    const auto output = temp.path() / "out";
    std::filesystem::create_directory(output);
    const auto job = [&](const char* name) {
        render::Job value;
        value.project = store->path();
        value.directory = output;
        value.nameTemplate = name;
        value.endSample = 1024;
        value.session = {2, 48000, 64};
        return value;
    };

    control::JobBook book;
    control::TrackedRenderQueue queue(book);
    const auto project = store->projectUuid();
    const auto pending = queue.enqueue("alice", project, job("pending"));
    const auto running = queue.enqueue("alice", project, job("running"));
    const auto previousOutput = output / "existing.wav";
    {
        std::ofstream previous(previousOutput);
        previous << "previous preview";
        previous.close();
        require(static_cast<bool>(previous), "write the existing preview fixture");
    }
    auto replacement = job("{project}-stale");
    replacement.collision = render::Collision::Replace;
    replacement.exactWavFilename = "existing.wav";
    const auto other = queue.enqueue("bob", project, std::move(replacement), control::JobOwnership::Agent);
    require(pending && running && other, "the renderer registers jobs before run");
    require(!book.cancel("bob", pending->id), "another client cannot cancel the pending job");
    require(book.cancel("alice", pending->id).has_value(), "the owner cancels while pending");

    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "At start"}};
    const auto moved = OpJournal(*store).commit(rename);
    require(moved.ok && !moved.seqs.empty(), "move the project past its enqueue revision");
    const auto runningId = queue.snapshot().at(1).id;
    bool sawRunning = false;
    bool cancelled = false;
    bool paused = false;
    std::promise<void> workerStarted;
    std::promise<void> resumeWorker;
    auto started = workerStarted.get_future();
    auto resume = resumeWorker.get_future();
    render::Control renderControl;
    renderControl.onHost = [&](std::function<void()> action) {
        if (!paused) {
            paused = true;
            workerStarted.set_value();
            resume.wait();
        }
        action();
    };
    renderControl.progress = [&](render::JobId id, std::uint64_t written, std::uint64_t) {
        if (id != runningId || cancelled || written == 0) return;
        const auto current = book.get("alice", running->id);
        sawRunning = current && current->state == control::JobState::Running && current->progress > 0.0;
        cancelled = book.cancel("alice", running->id).has_value();
    };
    auto worker = std::async(std::launch::async, [&] {
        if (!render::lowerCurrentWorkerPriority())
            throw std::runtime_error("could not give the dedicated render worker background priority");
        queue.run({}, std::move(renderControl));
    });
    // The worker is released however this thread leaves, so the worker's future never waits forever.
    class Release {
      public:
        explicit Release(std::promise<void>& promise) : promise_(promise) {}
        Release(const Release&) = delete;
        Release& operator=(const Release&) = delete;
        ~Release() { (*this)(); }
        void operator()() {
            if (done_) return;
            done_ = true;
            promise_.set_value();
        }

      private:
        std::promise<void>& promise_;
        bool done_ = false;
    } release(resumeWorker);
    // No deadline on reaching the load. The worker runs at background priority, which a busy
    // machine may starve for many seconds (macOS, 14 and 20 December: past a ten-second wait).
    // Wait until it pauses there or ends without pausing; ctest's own timeout catches a hang.
    bool reachedStart = false;
    while (!reachedStart && worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        reachedStart = started.wait_for(std::chrono::milliseconds(50)) == std::future_status::ready;
    std::size_t copies = 0;
    bool changedWhilePaused = false;
    if (reachedStart) {
        for (const auto& entry : std::filesystem::directory_iterator(temp.path()))
            if (entry.path().filename().string().starts_with(".adi-export-") && entry.path().extension() == ".adi")
                ++copies;
        rename.payload = {{"name", "After start"}};
        changedWhilePaused = OpJournal(*store).commit(rename).ok;
    }
    release();
    worker.get();
    require(reachedStart && changedWhilePaused, "the live edit commits while the render worker waits to load");
    require(copies == 1, "the tracked batch owns one pinned snapshot before initialization starts");
    require(sawRunning && cancelled, "running jobs expose progress and accept owner cancellation");
    const auto first = book.get("alice", pending->id);
    const auto second = book.get("alice", running->id);
    const auto third = book.get("bob", other->id);
    require(first && first->state == control::JobState::Cancelled &&
            second && second->state == control::JobState::Cancelled, "both cancellations reach terminal state");
    require(third && third->state == control::JobState::Failed && third->conflict &&
            third->error == "the project changed during the render", "the stale worker receipt reports a conflict");
    const auto& report = queue.lastRun();
    require(report.plannedCount == 3 && report.members.at(0).removedBeforeStart,
            "run membership was fixed before skipping the cancelled job");
    const auto& rendered = report.members.at(2).result;
    require(rendered && rendered->snapshot && rendered->snapshot->journalHead == moved.seqs.back() &&
            rendered->snapshot->names.project == "At start" && rendered->framesWritten == 1024 &&
            rendered->projectStale && !rendered->publication,
            "the completed render used the captured revision and refused delivery when it became stale");
    require(report.members.at(2).job && report.members.at(2).job->project == store->path(),
            "the run report retains the original project path");
    {
        std::ifstream previous(previousOutput);
        std::string text;
        std::getline(previous, text);
        require(text == "previous preview" && !std::filesystem::exists(output / "pending.wav") &&
                !std::filesystem::exists(output / "running.wav"),
                "cancelled or stale jobs leave the chosen directory and previous preview intact");
    }

    const auto fresh = queue.enqueue("bob", project, job("{project}-fresh"), control::JobOwnership::Agent);
    require(fresh.has_value(), "a new preview can be queued after a stale result");
    std::async(std::launch::async, [&] {
        if (!render::lowerCurrentWorkerPriority())
            throw std::runtime_error("could not give the dedicated render worker background priority");
        queue.run();
    }).get();
    const auto freshStatus = book.get("bob", fresh->id);
    const auto& freshResult = queue.lastRun().members.at(0).result;
    require(freshStatus && freshStatus->state == control::JobState::Completed && !freshStatus->conflict &&
            freshResult && freshResult->snapshot && freshResult->snapshot->names.project == "After start" &&
            std::filesystem::exists(output / "After start-fresh.wav"), "a fresh worker delivers the new revision");

    const auto earlier = queue.enqueue("alice", project, job("before-batch-cancel"));
    const auto interrupted = queue.enqueue("alice", project, job("during-batch-cancel"));
    require(earlier && interrupted, "enqueue two members of a globally cancelled run");
    const auto interruptedId = queue.snapshot().back().id;
    std::stop_source stopBatch;
    render::Control batchControl;
    batchControl.stop = stopBatch.get_token();
    bool stoppedAtSecond = false;
    batchControl.progress = [&](render::JobId id, std::uint64_t written, std::uint64_t) {
        if (id == interruptedId && written > 0 && !stoppedAtSecond) {
            stoppedAtSecond = true;
            stopBatch.request_stop();
        }
    };
    std::async(std::launch::async, [&] {
        require(render::lowerCurrentWorkerPriority(), "lower priority for the tracked batch cancellation fixture");
        queue.run({}, std::move(batchControl));
    }).get();
    const auto retained = book.get("alice", earlier->id);
    const auto cancelledMember = book.get("alice", interrupted->id);
    require(stoppedAtSecond && cancelledMember && cancelledMember->state == control::JobState::Cancelled &&
            queue.lastRun().members.at(0).result && queue.lastRun().members.at(0).result->framesWritten == 1024,
            "tracked cancellation reaches the second member after the first rendered");
    require(!std::filesystem::exists(output / "before-batch-cancel.wav") &&
            !std::filesystem::exists(output / "during-batch-cancel.wav") &&
            std::filesystem::exists(output / "After start-fresh.wav"),
            "a tracked run-wide cancellation clears its batch and keeps earlier runs");
    require(retained && retained->state == control::JobState::Cancelled,
            "JobBook does not report a cancelled batch member as delivered");

    store->db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.room','Tape Room','effect');"
                     "INSERT INTO device_chains(id,track_id) VALUES(1,9);"
                     "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'');");
    const auto unavailable = queue.enqueue("bob", project, job("unavailable"), control::JobOwnership::Agent);
    require(unavailable.has_value(), "queue a render with an unavailable effect on Main");
    const auto privatePath = (temp.path() / "Private Plugins" / "Tape Room.vst3").string();
    std::async(std::launch::async, [&] {
        require(render::lowerCurrentWorkerPriority(), "lower priority for the named refusal fixture");
        queue.run([&](const engine::DeviceRequest&, std::string& why) -> std::unique_ptr<device::DeviceInstance> {
            why = "Could not load " + privatePath;
            return {};
        });
    }).get();
    const auto refused = book.get("bob", unavailable->id);
    const auto& diagnostic = queue.lastRun().members.at(0).result;
    require(refused && refused->state == control::JobState::Failed && !refused->conflict &&
            refused->error.find("Tape Room") != std::string::npos && refused->error.find(privatePath) == std::string::npos &&
            diagnostic && diagnostic->error.find(privatePath) != std::string::npos &&
            !std::filesystem::exists(output / "unavailable.wav"),
            "the tracked refusal names the unavailable plugin and keeps the loader path private");

    const auto proposal = queue.enqueue("bob", project, job("stopped-proposal"));
    const auto foundry = queue.enqueue("bob", project, job("stopped-foundry"), control::JobOwnership::Foundry);
    const auto ordinary = queue.enqueue("alice", project, job("ordinary"), control::JobOwnership::Ordinary);
    require(proposal && foundry && ordinary, "queue default, Foundry and explicitly ordinary renders");
    require(book.stopAgentJobs() == 2, "Stop Agent includes a tracked render with default ownership");
    const auto proposalStopped = book.get("bob", proposal->id);
    const auto foundryStopped = book.get("bob", foundry->id);
    const auto ordinaryPending = book.get("alice", ordinary->id);
    require(proposalStopped && proposalStopped->state == control::JobState::Cancelled &&
            foundryStopped && foundryStopped->state == control::JobState::Cancelled &&
            ordinaryPending && ordinaryPending->state == control::JobState::Pending &&
            !queue.enqueue("bob", project, job("while-stopped")),
            "Stop Agent cancels the background proposals, refuses fresh ones and preserves ordinary work");

    for (const auto& entry : std::filesystem::directory_iterator(temp.path()))
        require(!entry.path().filename().string().starts_with(".adi-export-"), "the worker releases the batch snapshot");
}

void rawSqlFreshness(bool atNativeSync = false) {
    test::TempDirectory temp("tracked_render", "raw_sql");
    const auto path = temp.path() / "project.adi";
    StoreError error{};
    auto store = Store::createEmpty(path, error);
    require(store && error == StoreError::Ok, "open the raw SQL freshness fixture");
    store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Old',48000);"
                     "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(9,'master','Main',0);");
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "At capture"}};
    const auto start = OpJournal(*store).commit(rename);
    require(start.ok && !start.seqs.empty(), "establish the starting journal head");

    const auto output = temp.path() / "out";
    std::filesystem::create_directory(output);
    control::JobBook book;
    control::TrackedRenderQueue queue(book);
    for (const bool rewrite : {false, true}) {
        render::Job job;
        job.project = path;
        job.directory = output;
        job.nameTemplate = rewrite ? "raw-change" : "unchanged";
        job.endSample = 1024;
        job.session = {2, 48000, 64};
        const auto destination = output / (job.nameTemplate + ".wav");
        const auto receipt = queue.enqueue("owner", store->projectUuid(), std::move(job));
        require(receipt.has_value(), "queue a preview from the same journal head");

        bool changed = false;
        render::Control renderControl;
        const auto rewriteProject = [&] {
            if (changed) return;
            SQLite::Database writer(media::pathUtf8(path), SQLite::OPEN_READWRITE);
            SQLite::Transaction edit(writer);
            writer.exec("UPDATE project SET name='After raw SQL' WHERE id=1;"
                        "UPDATE tempo_map SET bpm=96 WHERE id=1;");
            edit.commit();
            changed = true;
        };
        std::async(std::launch::async, [&] {
            require(render::lowerCurrentWorkerPriority(), "lower priority for the raw SQL fixture");
            static thread_local decltype(rewriteProject)* editAtSync = nullptr;
            if (rewrite && atNativeSync) {
                editAtSync = &rewriteProject;
                renderControl.publicationHooks.syncFile = [](const std::filesystem::path&) {
                    (*editAtSync)();
                    return std::error_code{};
                };
            } else {
                renderControl.progress = [&](render::JobId, std::uint64_t written, std::uint64_t) {
                    if (rewrite && written != 0) rewriteProject();
                };
            }
            queue.run({}, std::move(renderControl));
            editAtSync = nullptr;
        }).get();

        const auto completed = book.get("owner", receipt->id);
        const auto& result = queue.lastRun().members.at(0).result;
        require(changed == rewrite && OpJournal(*store).headSeq() == start.seqs.back() &&
                store->db().execAndGet("SELECT bpm FROM tempo_map WHERE id=1").getInt() == (rewrite ? 96 : 120),
                "the external raw SQL edit changes a render input without advancing the journal");
        require(completed && result && result->snapshot && result->snapshot->journalHead == start.seqs.back() &&
                result->snapshot->names.project == "At capture" && result->framesWritten == 1024,
                "the worker staged the complete preview from the pinned start revision");
        if (rewrite) {
            require(completed->state == control::JobState::Failed && completed->conflict && result->projectStale &&
                    !result->publication && !std::filesystem::exists(destination),
                    atNativeSync ? "a raw SQL edit during native file sync marks the tracked preview stale before rename"
                                 : "an external raw SQL edit marks the tracked preview stale and prevents publication");
        } else {
            require(completed->state == control::JobState::Completed && !completed->conflict && !result->projectStale &&
                    result->publication && std::filesystem::exists(destination),
                    "the same preview publishes when the running project is unchanged");
        }
    }
}

// The window writes view state (the selection, the scroll) on every click.
// That changes SQLite's data_version but not the song: a render that an
// agent asked for still publishes.
void viewStateKeepsRenderFresh() {
    test::TempDirectory temp("tracked_render", "view_state");
    const auto path = temp.path() / "project.adi";
    StoreError error{};
    auto store = Store::createEmpty(path, error);
    require(store && error == StoreError::Ok, "open the view-state fixture");
    store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Song',48000);"
                     "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(9,'master','Main',0);");
    const auto output = temp.path() / "out";
    std::filesystem::create_directory(output);
    control::JobBook book;
    control::TrackedRenderQueue queue(book);
    for (const bool atNativeSync : {false, true}) {
        render::Job job;
        job.project = path;
        job.directory = output;
        job.nameTemplate = atNativeSync ? "selected-at-sync" : "selected-while-rendering";
        job.endSample = 1024;
        job.session = {2, 48000, 64};
        const auto destination = output / (job.nameTemplate + ".wav");
        const auto receipt = queue.enqueue("owner", store->projectUuid(), std::move(job));
        require(receipt.has_value(), "queue a preview for the view-state check");

        int clicks = 0;
        const auto click = [&] {
            // The window's own connection, as a click on a clip writes it.
            SQLite::Statement write(store->db(), "INSERT INTO session_state(key,value) VALUES('ui.selection',?) "
                                                 "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
            write.bind(1, "{\"clips\":[" + std::to_string(++clicks) + "]}");
            write.exec();
        };
        render::Control renderControl;
        std::async(std::launch::async, [&] {
            require(render::lowerCurrentWorkerPriority(), "lower priority for the view-state fixture");
            static thread_local decltype(click)* clickAtSync = nullptr;
            if (atNativeSync) {
                clickAtSync = &click;
                renderControl.publicationHooks.syncFile = [](const std::filesystem::path&) {
                    (*clickAtSync)();
                    return std::error_code{};
                };
            } else {
                renderControl.progress = [&](render::JobId, std::uint64_t written, std::uint64_t) {
                    if (written != 0) click();
                };
            }
            queue.run({}, std::move(renderControl));
            clickAtSync = nullptr;
        }).get();

        const auto completed = book.get("owner", receipt->id);
        const auto& result = queue.lastRun().members.at(0).result;
        require(clicks > 0, "the window wrote its selection while the render ran");
        require(completed && completed->state == control::JobState::Completed && !completed->conflict && result &&
                    !result->projectStale && result->publication && std::filesystem::exists(destination),
                atNativeSync ? "a selection written during the file sync does not refuse the render"
                             : "a selection written while rendering does not refuse the render");
    }
}

// After one click the first check digests the song, finds it unchanged and
// takes the new data_version as current: later checks compare the version
// alone instead of digesting the whole song again.
void oneClickDigestsOnce() {
    test::TempDirectory temp("tracked_render", "one_click");
    const auto path = temp.path() / "project.adi";
    StoreError error{};
    auto store = Store::createEmpty(path, error);
    require(store && error == StoreError::Ok, "open the one-click fixture");
    store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Song',48000);"
                     "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(9,'master','Main',0);");
    const auto output = temp.path() / "out";
    std::filesystem::create_directory(output);
    control::JobBook book;
    control::TrackedRenderQueue queue(book);
    render::Job job;
    job.project = path;
    job.directory = output;
    job.nameTemplate = "one-click";
    job.endSample = 1024;
    job.session = {2, 48000, 64};
    const auto receipt = queue.enqueue("owner", store->projectUuid(), std::move(job));
    require(receipt.has_value(), "queue a preview for the one-click check");
    bool clicked = false;
    const auto before = projectSnapshotDigestsTaken();
    render::Control renderControl;
    renderControl.progress = [&](render::JobId, std::uint64_t written, std::uint64_t) {
        if (written == 0 || clicked) return;
        clicked = true;
        store->db().exec("INSERT INTO session_state(key,value) VALUES('ui.selection','{\"clips\":[1]}') "
                         "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    };
    std::async(std::launch::async, [&] {
        require(render::lowerCurrentWorkerPriority(), "lower priority for the one-click fixture");
        queue.run({}, std::move(renderControl));
    }).get();
    const auto digests = projectSnapshotDigestsTaken() - before;
    const auto completed = book.get("owner", receipt->id);
    require(clicked && completed && completed->state == control::JobState::Completed,
            "a render with one click in the window completes");
    require(digests == 2, "one click costs one digest after the capture's: the checks after it compare the version");
}

// A digest that cannot read the song throws rather than leaving tables out,
// so the freshness check counts it as a change.
void unreadableSnapshotThrows() {
    test::TempDirectory temp("tracked_render", "unreadable");
    const auto path = temp.path() / "project.adi";
    StoreError error{};
    auto writer = Store::createEmpty(path, error);
    require(writer && error == StoreError::Ok, "open the unreadable-digest fixture");
    writer->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Song',48000)");
    // A rollback journal, so a writer's exclusive lock keeps every reader out.
    require(writer->db().execAndGet("PRAGMA journal_mode=DELETE").getString() == "delete",
            "the unreadable-digest fixture leaves WAL mode");
    auto reader = Store::open(path, error, true);
    require(reader && error == StoreError::Ok, "open a reader on the fixture");
    const auto readable = digestProjectSnapshot(*reader);
    require(readable.digest.tableCount > 0 && readable.digest.text == digestProject(*reader).text,
            "the snapshot digest matches the oracle's digest");
    reader->db().setBusyTimeout(0);
    writer->db().exec("BEGIN EXCLUSIVE");
    bool threw = false;
    try {
        (void)digestProjectSnapshot(*reader);
    } catch (const std::exception&) {
        threw = true;
    }
    writer->db().exec("COMMIT");
    require(threw, "a snapshot digest that cannot read the song throws instead of returning a partial digest");
    reader->db().setBusyTimeout(5000);
    require(digestProjectSnapshot(*reader).digest.text == readable.digest.text,
            "the snapshot digest reads again once the song is readable");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string_view argument = argc == 2 ? argv[1] : "";
        if (argument != "--raw-sql-freshness-only" && argument != "--raw-sql-native-sync-only") run();
        if (argument != "--raw-sql-native-sync-only") rawSqlFreshness();
        if (argument != "--raw-sql-freshness-only") rawSqlFreshness(true);
        if (argument.empty()) viewStateKeepsRenderFresh();
        if (argument.empty()) oneClickDigestsOnce();
        if (argument.empty()) unreadableSnapshotThrows();
        std::puts("PASS -- tracked render ownership, cancellation, start revision and stale refusal");
        return 0;
    } catch (const std::exception& exception) {
        std::printf("FAIL -- %s\n", exception.what());
        return 1;
    }
}
