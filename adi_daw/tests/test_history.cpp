// SPDX-License-Identifier: GPL-3.0-or-later
//
// Undo, redo, and the branching tree. SPEC §8.2, ADR-0003, ADR-0021, ADR-0030.
//
// The three that justify putting the log in the file at all:
//   * undo SURVIVES A RESTART -- the thing an in-memory UndoManager cannot do
//   * a transaction undoes AS ONE, however many ops it made
//   * undoing then doing something new FORKS rather than destroying

#include "temp_directory.hpp"

#include "adi/applied_batches.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/take_lane_ops.hpp"
#include "adi/track_recording.hpp"
#include "adi/transport_settings.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace adi;

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
void section(const char* s) { std::printf("[%s]\n", s); }

struct Scratch {
    adi::test::TempDirectory temp; // destroyed after store/file members
    fs::path dir;
    explicit Scratch(const char* n)
        : temp("history", n), dir(temp.path()) {
    }
    fs::path operator/(const char* l) const { return dir / l; }
};

std::unique_ptr<Store> project(const fs::path& p) {
    StoreError e = StoreError::Ok;
    auto st = Store::createEmpty(p, e);
    if (st) st->db().exec("INSERT INTO project(id,name) VALUES (1,'Untitled')");
    return st;
}

OpRequest mkTrack(std::int64_t id, const char* name) {
    OpRequest r;
    r.opType = "track.create";
    r.payload = {{"id", id}, {"kind", "midi"}, {"name", name}};
    r.label = std::string("Create ") + name;
    return r;
}

std::string trackName(Store& s, std::int64_t id) {
    SQLite::Statement st(s.db(), "SELECT name FROM tracks WHERE id = ?");
    st.bind(1, id);
    return st.executeStep() ? st.getColumn(0).getString() : std::string("<gone>");
}

int trackCount(Store& s) {
    return s.db().execAndGet("SELECT COUNT(*) FROM tracks").getInt();
}

// --- the basics ---------------------------------------------------------------

void testUndoRedoRoundTrip() {
    section("undo / redo");
    Scratch sc("basic");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    check(!h.canUndo(), "a fresh project has nothing to undo");
    check(!h.canRedo(), "and nothing to redo");

    check(j.commit(mkTrack(1, "Keys")).ok, "created a track");
    check(h.canUndo(), "now there is something to undo");
    check(!h.canRedo(), "but still nothing to redo");

    const auto step = h.nextUndo();
    check(step && step->label == "Create Keys",
          "the undo menu shows the label the caller gave");

    auto r = h.undo();
    check(r.ok, "undo succeeds: " + r.error);
    check(trackCount(*s) == 0, "the track is gone");
    check(!h.canUndo(), "back at the root, nothing left to undo");
    check(h.canRedo(), "and redo is now available");

    r = h.redo();
    check(r.ok, "redo succeeds: " + r.error);
    check(trackCount(*s) == 1, "the track is back");
    check(trackName(*s, 1) == "Keys", "with the same name");
    check(h.canUndo() && !h.canRedo(), "and we are at the tip again");
}

void testTransactionUndoesAsOne() {
    section("a transaction undoes as one (OPS.md 6.4)");
    Scratch sc("txn");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    OpRequest a = mkTrack(1, "A"), b = mkTrack(2, "B"), c = mkTrack(3, "C");
    a.label = "Add three tracks";
    const OpRequest batch[] = {a, b, c};
    check(j.commit(batch).ok, "batch of three committed");
    check(trackCount(*s) == 3, "three tracks exist");

    const auto step = h.nextUndo();
    check(step && step->opCount == 3, "the undo step covers all three ops");
    check(step && step->label == "Add three tracks",
          "and is labelled by the transaction, not the last op");

    const auto r = h.undo();
    check(r.ok, "one undo: " + r.error);
    check(r.opsApplied == 3, "applied three inverses");
    check(trackCount(*s) == 0,
          "all three are gone from ONE undo -- an agent's forty edits are one Ctrl-Z");

    check(h.redo().ok, "one redo brings them all back");
    check(trackCount(*s) == 3, "three again");
}

void testKeptRedoRestoresRecordedState() {
    section("ADR-0269 d11: restore the recorded state of a kept Redo line");
    Scratch sc("kept_redo");
    const auto path = sc / "p.adi";
    auto s = project(path);
    if (!s) return;
    const auto request = [](std::string type, Payload payload) {
        OpRequest op;
        op.opType = std::move(type);
        op.payload = std::move(payload);
        return op;
    };
    const auto sample = sc / "kept.wav";
    {
        std::array<float, 64> silence{};
        audio::WavWriter writer(sample, 48000, 1, audio::WavFormat::Float32);
        writer.write(silence.data(), static_cast<std::uint32_t>(silence.size()));
        writer.close();
    }
    OpJournal journal(*s);
    History history(*s);
    check(journal.commit(mkTrack(1, "Base")).ok, "the common ancestor commits");
    OpRequest mediaRequest;
    if (!media::prepareImport(*s, sample, 7, 0, mediaRequest).ok) {
        check(false, "the future Redo line references a collected WAV");
        return;
    }
    auto audioTrack = mkTrack(2, "Original audio track");
    audioTrack.payload["kind"] = "audio";
    const std::array recorded{audioTrack, std::move(mediaRequest),
        request("clip.create", {{"id", 8}, {"track", 2}, {"kind", "audio"}, {"name", "Recorded"},
                                 {"pos", 0}, {"length", 960}}),
        request("clip.attachAudio", {{"id", 8}, {"media", 7}, {"frames", 64}})};
    const auto oldLine = journal.commit(recorded);
    check(oldLine.ok, "the future Redo line and its media commit together: " + oldLine.error);
    if (!oldLine.ok) return;
    const auto original = digestProject(*s).text;
    const auto oldTip = history.head();
    check(history.undo().ok && history.canRedo(), "Undo leaves the original line available as Redo");
    s->db().exec("UPDATE project SET notes='An ambient change while undone'");
    const auto forkPoint = history.head();
    const auto refusedEdit = mkTrack(2, "Refused fork");
    CommitOptions refuse;
    refuse.beforeCommit = [](SQLite::Database&, std::int64_t, std::string&) { return false; };
    const auto rejected = journal.commit({&refusedEdit, 1}, refuse);
    check(!rejected.ok && !rejected.keptRedoBranch && history.head() == forkPoint &&
          history.branches().size() == 1 && history.canRedo(),
          "failed edit rolls back its kept-line metadata and cannot divert Redo");
    const auto fork = journal.commit(mkTrack(2, "Different track with the same ID"));
    check(fork.ok && fork.keptRedoBranch && !history.canRedo(),
          "a divergent edit returns the lasting kept line: " + fork.error);
    if (!fork.ok || !fork.keptRedoBranch) return;
    check(journal.commit(request("track.rename", {{"id", 1}, {"name", "Later name"}})).ok,
          "a later edit changes the shared ancestor's track");
    check(journal.commit(request("transport.setMetronome", {{"on", true}})).ok,
          "an outside-Undo setting changes after the fork");
    const auto diverged = digestProject(*s).text;
    const auto divergedHead = history.head();
    const auto active = journal.currentBranchId();
    const auto reopen = [&] {
        s.reset();
        StoreError error;
        s = Store::open(path, error);
        check(s != nullptr, "the project reopens");
        return s != nullptr;
    };
    if (!reopen()) return;

    const auto branchId = *fork.keptRedoBranch;
    const auto branches = History(*s).branches();
    const auto kept = std::find_if(branches.begin(), branches.end(), [&](const auto& branch) {
        return branch.id == branchId;
    });
    check(kept != branches.end() && kept->headSeq == oldTip && kept->keptRedoStateHash && !kept->isCurrent,
          "the inactive line and its immutable state survive reopening");
    const auto timeline = History(*s).readTimeline();
    check(timeline.error.empty() && std::any_of(timeline.branches.begin(), timeline.branches.end(),
          [branchId](const auto &branch) { return branch.id == branchId && branch.keptRedoStateHash.has_value(); }),
          "the reopened Undo History list contains the kept Redo state");
    const auto unprepared = History(*s).restoreKeptRedo(branchId);
    check(!unprepared.ok && unprepared.sessionReloadRequired && History(*s).head() == divergedHead &&
          digestProject(*s).text == diverged, "restore preflight refuses before any project or head change");
    struct Recorder final : AppliedObserver {
        bool reset = false;
        void committed(std::shared_ptr<const AppliedBatch> batch) override {
            reset = batch->kind() == AppliedBatchKind::ReplayBaseReset && batch->operations().empty();
        }
        void sourceInvalidated(const AppliedSource&, AppliedSourceInvalidation) override {}
    };
    const auto observer = std::make_shared<Recorder>();
    const auto subscription = appliedSource(*s).observe(observer);
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    const auto restored = History(*s).restoreKeptRedo(branchId, prepared);
    const auto step = History(*s).nextUndo();
    const auto restoreHead = History(*s).head();
    check(restored.ok && restored.opsApplied == 1 && restored.sessionReloadRequired &&
          step && step->opCount == 1 && step->sessionReloadRequired &&
          step->label.starts_with("Restore Redo Line") && OpJournal(*s).currentBranchId() == active &&
          OpJournal(*s).recent(1).front().parentSeq == divergedHead,
          "restore appends one named step on the current branch: " + restored.error);
    check(subscription.ok && observer->reset, "the committed restore publishes one whole-runtime reset");
    check(digestProject(*s).text == original && readTransportSettings(*s).metronome,
          "restore takes the recorded project including clip and media, and keeps the metronome switch");
    if (!restored.ok || !reopen()) return;
    const auto refusedUndo = History(*s).undo();
    const auto refusedMove = History(*s).moveTo(divergedHead);
    check(!refusedUndo.ok && refusedUndo.sessionReloadRequired && !refusedMove.ok &&
          refusedMove.sessionReloadRequired && History(*s).head() == restoreHead,
          "Undo and a history-list move both fence the restore step before mutating");
    const auto undone = History(*s).undo(prepared);
    check(undone.ok && undone.sessionReloadRequired && undone.opsApplied == 1 && History(*s).head() == divergedHead &&
          digestProject(*s).text == diverged && readTransportSettings(*s).metronome,
          "one Undo after reopening restores the divergent project exactly: " + undone.error);
    if (!reopen()) return;
    const auto refusedRedo = History(*s).redo();
    check(!refusedRedo.ok && refusedRedo.sessionReloadRequired && History(*s).head() == divergedHead,
          "Redo also requires a prepared reload before changing the project");
    const auto redone = History(*s).redo(prepared);
    check(redone.ok && redone.sessionReloadRequired && redone.opsApplied == 1 && History(*s).head() == restoreHead &&
          digestProject(*s).text == original && readTransportSettings(*s).metronome,
          "one Redo after reopening restores the recorded state exactly: " + redone.error);

    auto replay = project(sc / "replay.adi");
    if (!replay) return;
    const auto base = [&] {
        SQLite::Transaction sourceRead(s->db());
        const auto result = History::restoreReplayBase(*s, *replay);
        sourceRead.commit();
        return result;
    }();
    const auto logs = OpJournal(*s).recent();
    CommitOptions replayOptions;
    replayOptions.storedHistoryReloadPrepared = true;
    bool replayed = base.ok && !base.retainedSeqs.empty();
    for (const auto seq : base.retainedSeqs) {
        const auto op = std::find_if(logs.begin(), logs.end(), [&](const auto& row) { return row.seq == seq; });
        if (op == logs.end()) { replayed = false; break; }
        const auto edit = request(op->opType, op->payload);
        if (!OpJournal(*replay).commit({&edit, 1}, replayOptions).ok) { replayed = false; break; }
    }
    check(replayed && digestProject(*replay).text == original,
          "replay copies the immutable state required by the recorded restore step");
}

void testPendingRedoCaptureAndLegacyFallback() {
    section("a fork never needs to replay a stale Redo line");
    for (const bool legacy : {false, true}) {
        Scratch sc(legacy ? "redo_legacy_stale" : "redo_history_move");
        auto s = project(sc / "p.adi");
        if (!s) return;
        OpJournal journal(*s);
        History history(*s);
        check(journal.commit(mkTrack(1, "Base")).ok, "commit the base track");
        const auto before = history.head();
        check(journal.commit(mkTrack(2, "Recorded")).ok, "commit a later track creation");
        const auto tip = history.head();
        const auto recorded = digestProject(*s).text;
        if (legacy)
            s->db().exec("CREATE TRIGGER refuse_capture BEFORE INSERT ON history_state_rows "
                         "BEGIN SELECT RAISE(ABORT,'no space for checkpoint'); END");
        const auto opened = legacy ? history.undo() : history.moveTo(before);
        if (legacy) s->db().exec("DROP TRIGGER refuse_capture");
        check(opened.ok && history.canRedo() && history.head() == before,
              "Undo works without capture and a same-line history move exposes Redo");
        if (!opened.ok) return;
        s->db().exec("INSERT INTO tracks(id,kind,name) VALUES(2,'midi','Ambient replacement');"
                     "INSERT INTO mixer_strip(track_id) VALUES(2);");
        const auto fork = journal.commit(mkTrack(3, "New edit"));
        check(fork.ok && fork.keptRedoBranch && trackName(*s, 3) == "New edit",
              "a new edit commits even though replay would collide with an ambient ID: " + fork.error);
        if (!fork.ok || !fork.keptRedoBranch) return;
        const auto branches = history.branches();
        const auto kept = std::find_if(branches.begin(), branches.end(), [&](const auto& branch) {
            return branch.id == *fork.keptRedoBranch;
        });
        check(kept != branches.end() && kept->headSeq == tip && kept->keptRedoStateHash.has_value() != legacy,
              "the old line is still named and only a trustworthy checkpoint is offered for restore");
        if (legacy) {
            check(!history.restoreKeptRedo(*fork.keptRedoBranch).ok && trackName(*s, 2) == "Ambient replacement",
                  "an unrecoverable legacy state cannot overwrite the new line");
        } else {
            constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
            check(history.restoreKeptRedo(*fork.keptRedoBranch, prepared).ok && digestProject(*s).text == recorded,
                  "the history move captured the actual tip before reverting it");
        }
    }
}

void testLegacyRedoDepartingForSnapshot() {
    section("a legacy Redo tail is recoverable before reverting to a different snapshot");
    Scratch sc("redo_legacy_departure");
    const auto path = sc / "p.adi";
    auto s = project(path);
    if (!s) return;
    const auto request = [](std::string type, Payload payload) {
        OpRequest op;
        op.opType = std::move(type);
        op.payload = std::move(payload);
        return op;
    };
    std::int64_t snapshotId = 0;
    std::optional<std::int64_t> pendingTip;
    std::string recorded;
    {
        OpJournal journal(*s);
        History history(*s);
        // Simulate the old build's ordinary Undo and branch pointers without
        // d11's stored state for either fork.
        s->db().exec("CREATE TRIGGER legacy_no_checkpoint BEFORE INSERT ON history_state_rows "
                     "BEGIN SELECT RAISE(ABORT,'legacy history has no pending checkpoint'); END");
        const auto rename = [&](const char* name) {
            return journal.commit(request("project.setName", {{"name", name}})).ok;
        };
        const bool started = journal.commit(mkTrack(1, "MIDI")).ok && rename("Common") && rename("Snapshot Version");
        const auto snapshot = history.takeSnapshot("Other line", 1, 0);
        snapshotId = snapshot.id;
        const std::array tail{request("project.setName", {{"name", "Recover Me"}}),
                              request("arranger.setLoopRange", {{"start", 480}, {"end", 960}})};
        const bool legacyLines = started && snapshot.ok && history.undo().ok && rename("Current Line") &&
                                 journal.commit(tail).ok;
        check(legacyLines, "create two legacy lines, with a named snapshot on the other one");
        if (!legacyLines) return;
        pendingTip = history.head();
        recorded = digestProject(*s).text;
        const bool undone = history.undo().ok;
        s->db().exec("DROP TRIGGER legacy_no_checkpoint");
        const auto branches = history.branches();
        check(undone && history.canRedo() && std::none_of(branches.begin(), branches.end(), [&](const auto &branch) {
                  return branch.headSeq == pendingTip || branch.keptRedoStateHash.has_value();
              }), "the saved legacy file is undone with neither a branch row nor a checkpoint for its pending tip");
        if (!undone) return;
    }
    s.reset();
    StoreError openError{};
    s = Store::open(path, openError);
    check(s != nullptr, "reopen the legacy project while it is undone");
    if (!s) return;
    OpJournal journal(*s);
    History history(*s);
    const auto projectName = [&] { return s->db().execAndGet("SELECT name FROM project").getString(); };
    check(journal.commit(request("session.setTrackArm", {{"id", 1}, {"armed", true}})).ok &&
              journal.commit(request("transport.setLoopEnabled", {{"on", true}})).ok &&
              journal.commit(request("transport.setPunch", {{"in", false}, {"out", true}})).ok,
          "manual Arm, Loop and Punch can change while the legacy project is undone");
    const auto moved = history.revertToSnapshot(snapshotId, 2);
    const auto afterMove = readTransportSettings(*s);
    check(moved.ok && projectName() == "Snapshot Version" && afterMove.loopStartTicks == 0 &&
              afterMove.loopEnabled && afterMove.punchOut && resolveTrackArm(readManualTrackArms(s->db()), 1, false),
          "the isolated Redo probe leaves its Loop range and manual overrides out of the selected snapshot");
    const auto branches = history.branches();
    const auto kept = std::find_if(branches.begin(), branches.end(), [&](const auto &branch) {
        return branch.headSeq == pendingTip;
    });
    check(kept != branches.end() && kept->keptRedoStateHash && !kept->isCurrent,
          "leaving the safely recoverable legacy Redo tail records an actionable branch");
    if (!moved.ok || kept == branches.end() || !kept->keptRedoStateHash) return;
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    const auto restored = history.restoreKeptRedo(kept->id, prepared);
    const auto transport = readTransportSettings(*s);
    const auto step = history.nextUndo();
    check(restored.ok && restored.opsApplied == 1 && step && step->label.starts_with("Restore Redo Line") &&
              digestProject(*s).text == recorded && transport.loopStartTicks == 480 && transport.loopEndTicks == 960 &&
              transport.loopEnabled && transport.punchOut && readManualTrackArms(s->db()).empty(),
          "one named restore recovers the authored legacy tip, keeps transport switches, and clears old runtime Arm");
}

void testLoopPassUndoGroups() {
    section("CT-02 loop passes share one commit and undo separately");
    Scratch sc("loop_pass_groups");
    const auto path = sc / "p.adi";
    auto s = project(path);
    if (!s) return;
    OpJournal j(*s);
    History h(*s);
    auto request = [](const char* type, Payload payload) {
        OpRequest op;
        op.opType = type;
        op.payload = std::move(payload);
        return op;
    };
    const auto clip = [&](int id, const char* name) {
        return request("clip.create", {{"id",id},{"track",1},{"kind","audio"},{"name",name},{"pos",0},{"length",960}});
    };
    auto track = mkTrack(1,"Recorded");
    track.payload["kind"] = "audio";
    const std::array initial{track, clip(1,"Before recording")};
    check(j.commit(initial).ok, "the track and its original main clip commit");
    const auto baseline = h.head();
    const auto baselineCount = j.count();
    const auto laneCount = [&] { return s->db().execAndGet("SELECT COUNT(*) FROM lanes").getInt(); };
    const auto mediaCount = [&] { return s->db().execAndGet("SELECT COUNT(*) FROM media_files").getInt(); };
    const auto mainName = [&] { return s->db().execAndGet("SELECT name FROM clips WHERE id=1").getString(); };

    const auto audioPath = sc / "capture.wav";
    {
        std::array<float,64> silence{};
        audio::WavWriter wave(audioPath,48000,1,audio::WavFormat::Float32);
        wave.write(silence.data(),static_cast<std::uint32_t>(silence.size()));
        wave.close();
    }
    OpRequest mediaRequest;
    const auto imported = media::prepareImport(*s,audioPath,7,0,mediaRequest);
    check(imported.ok && !imported.existing, "prepare one recorded media row for all four takes");
    if (!imported.ok) return;
    std::vector<OpRequest> passes;
    std::array<std::size_t,4> ends{};
    for (int pass = 1; pass <= 4; ++pass) {
        const auto name = "Pass " + std::to_string(pass);
        if (pass == 1) {
            mediaRequest.label = "Record " + name;
            mediaRequest.selBefore = Payload{{"clips", {pass}}};
            passes.push_back(std::move(mediaRequest));
        }
        auto lane = createTakeLane(*s, pass+10, 1, name);
        lane.label = "Record " + name;
        lane.selBefore = Payload{{"clips", {pass}}};
        passes.push_back(std::move(lane));
        passes.push_back(clip(pass+20, name.c_str()));
        passes.push_back(request("clip.attachAudio", {{"id",pass+20},{"media",imported.mediaId},{"frames",64}}));
        passes.push_back(request("clip.setLane", {{"id",pass+20},{"lane",pass+10}}));
        passes.push_back(request("clip.setName", {{"id",1},{"name",name}}));
        ends[static_cast<std::size_t>(pass-1)] = passes.size();
    }

    struct Recorder final : AppliedObserver {
        std::vector<std::shared_ptr<const AppliedBatch>> batches;
        void committed(std::shared_ptr<const AppliedBatch> batch) override { batches.push_back(std::move(batch)); }
        void sourceInvalidated(const AppliedSource&, AppliedSourceInvalidation) override {}
    };
    auto recorder = std::make_shared<Recorder>();
    const auto subscription = appliedSource(*s).observe(recorder);
    check(subscription.ok, "observe durable applied batches");
    SQLite::Database outside(path.string(), SQLite::OPEN_READONLY);
    check(!j.commitGrouped(passes, {}).ok &&
          !j.commitGrouped(passes, std::array<std::size_t,2>{passes.size(),passes.size()}).ok &&
          !j.commitGrouped(passes, std::array<std::size_t,1>{passes.size()-1}).ok &&
          h.head() == baseline && recorder->batches.empty(),
          "empty, repeated or incomplete group ends cannot change the project");

    s->db().exec("CREATE TRIGGER refuse_last_pass BEFORE UPDATE OF name ON clips "
                 "WHEN NEW.name='Pass 4' BEGIN SELECT RAISE(ABORT,'last pass refused'); END;");
    const auto late = j.commitGrouped(passes, ends);
    check(!late.ok && late.seqs.empty() && late.groupTxnIds.empty() && late.txnId == 0 &&
          laneCount() == 0 && mediaCount() == 0 && mainName() == "Before recording" && h.head() == baseline &&
          j.count() == baselineCount && recorder->batches.empty(),
          "a handler failure in the last pass rolls back every preceding pass and publishes nothing");
    s->db().exec("DROP TRIGGER refuse_last_pass");
    CommitOptions refusal;
    refusal.beforeCommit = [](SQLite::Database& db, std::int64_t, std::string& error) {
        db.exec("UPDATE project SET name='Uncommitted recorder metadata'");
        error = "publication refused";
        return false;
    };
    check(!j.commitGrouped(passes, ends, refusal).ok && laneCount() == 0 && mediaCount() == 0 &&
          s->db().execAndGet("SELECT name FROM project").getString() == "Untitled" &&
          recorder->batches.empty(), "a refused publication rolls back its metadata and all pass operations");

    int hooks = 0;
    std::int64_t firstHookTxn = 0;
    CommitOptions options;
    options.expectHead = baseline;
    options.beforeCommit = [&](SQLite::Database& db, std::int64_t txnId, std::string&) {
        ++hooks;
        firstHookTxn = txnId;
        return db.execAndGet("SELECT COUNT(*) FROM lanes").getInt() == 4 &&
               db.execAndGet("SELECT COUNT(*) FROM media_files").getInt() == 1 &&
               db.execAndGet("SELECT COUNT(DISTINCT txn_id) FROM ops").getInt() == 5 &&
               outside.execAndGet("SELECT COUNT(*) FROM lanes").getInt() == 0 &&
               outside.execAndGet("SELECT COUNT(*) FROM media_files").getInt() == 0;
    };
    const auto result = j.commitGrouped(passes, ends, options);
    check(result.ok && hooks == 1 && result.txnId == firstHookTxn && result.groupTxnIds.size() == ends.size() &&
          result.seqs.size() == passes.size() && outside.execAndGet("SELECT COUNT(*) FROM lanes").getInt() == 4,
          "one SQL commit publishes all pass groups together to an independent reader");
    if (!result.ok || result.groupTxnIds.size() != ends.size()) return;
    const auto batch = recorder->batches.empty() ? nullptr : recorder->batches.front();
    bool notice = recorder->batches.size() == 1 && batch && batch->beforeHead() == baseline &&
                  batch->afterHead() == h.head() && batch->operations().size() == passes.size();
    if (notice) {
        std::size_t index = 0;
        for (std::size_t group = 0; group < ends.size(); ++group)
            for (; index < ends[group]; ++index)
                notice = notice && batch->operations()[index].txnId == result.groupTxnIds[group];
    }
    check(notice, "one applied-batch notice carries each operation's actual Undo ID");

    for (int pass = 4; pass > 0; --pass) {
        const auto step = h.nextUndo();
        check(step && step->txnId == result.groupTxnIds[static_cast<std::size_t>(pass-1)] &&
              step->opCount == (pass == 1 ? 6 : 5) && step->label == "Record Pass " + std::to_string(pass),
              "Undo names the last completed pass and its operations");
        const auto undone = h.undo();
        check(undone.ok && undone.selBefore == Payload{{"clips",{pass}}} && laneCount() == pass-1 &&
              mediaCount() == (pass == 1 ? 0 : 1) &&
              mainName() == (pass == 1 ? "Before recording" : "Pass " + std::to_string(pass-1)),
              "one Undo removes just its take and restores the preceding main clip");
    }
    check(h.head() == baseline, "all passes undo back to the original head");
    for (int pass = 1; pass <= 4; ++pass)
        check(h.redo().ok && laneCount() == pass && mediaCount() == 1 &&
              mainName() == "Pass " + std::to_string(pass),
              "redo restores one take and its main clip at a time");
    check(h.head() == result.seqs.back() && j.count() == baselineCount + static_cast<std::int64_t>(passes.size()),
          "Undo and Redo preserve the durable pass journal");
}

void testSurvivesRestart() {
    section("undo survives a restart -- the whole point (RATIONALE 5.3)");
    Scratch sc("restart");
    const auto p = sc / "p.adi";
    {
        auto s = project(p);
        if (!s) return;
        OpJournal j(*s);
        check(j.commit(mkTrack(1, "Yesterday")).ok, "committed");
        check(s->close(), "closed cleanly");
    }
    StoreError e = StoreError::Ok;
    auto s = Store::open(p, e);
    check(s != nullptr, "reopened");
    if (!s) return;
    History h(*s);

    check(h.canUndo(), "the undo is still available after a full close and reopen");
    const auto step = h.nextUndo();
    check(step && step->label == "Create Yesterday", "with its label intact");
    check(h.undo().ok, "and it applies");
    check(trackCount(*s) == 0,
          "an edit from a previous session was undone -- a QUndoStack cannot do this");
}

// --- the tree -------------------------------------------------------------------

void testForkPreservesTheAbandonedLine() {
    section("SPEC 8.2: undo then do something new FORKS");
    Scratch sc("fork");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    check(j.commit(mkTrack(1, "First")).ok, "first");
    check(j.commit(mkTrack(2, "Second")).ok, "second");
    check(trackCount(*s) == 2, "two tracks");

    check(h.undo().ok, "undo the second");
    check(trackCount(*s) == 1, "one track");
    check(h.canRedo(), "the second is redoable");

    const auto before = h.branches().size();

    // Committing from here diverges from the line that held "Second".
    check(j.commit(mkTrack(3, "Instead")).ok, "commit something else instead");
    check(trackCount(*s) == 2, "two tracks again, but a different second");
    check(trackName(*s, 3) == "Instead", "the new work is present");
    check(trackName(*s, 2) == "<gone>", "and the abandoned work is not");

    const auto after = h.branches();
    check(after.size() == before + 1,
          "the abandoned line was saved as a branch rather than destroyed");

    // The abandoned ops are still in the log -- nothing was deleted.
    const auto stillThere = s->db()
        .execAndGet("SELECT COUNT(*) FROM ops WHERE op_type='track.create'").getInt();
    check(stillThere == 3, "all three creates are still in the log, saw " +
                               std::to_string(stillThere));

    // Redo follows the NEW line, not the abandoned one.
    check(h.undo().ok, "undo the new work");
    const auto redoStep = h.nextRedo();
    check(redoStep.has_value(), "there is something to redo");
    check(h.redo().ok, "redo");
    check(trackName(*s, 3) == "Instead",
          "redo followed the most recent line, not the abandoned one");
}

void testUndoRedoStack() {
    section("multi-step undo and redo");
    Scratch sc("stack");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    for (int i = 1; i <= 4; ++i)
        check(j.commit(mkTrack(i, ("T" + std::to_string(i)).c_str())).ok,
              "created T" + std::to_string(i));
    check(trackCount(*s) == 4, "four tracks");

    for (int i = 0; i < 4; ++i) check(h.undo().ok, "undo " + std::to_string(i + 1));
    check(trackCount(*s) == 0, "all undone");
    check(!h.canUndo(), "at the root");

    for (int i = 0; i < 4; ++i) check(h.redo().ok, "redo " + std::to_string(i + 1));
    check(trackCount(*s) == 4, "all redone");
    check(!h.canRedo(), "at the tip");
    check(trackName(*s, 4) == "T4", "and in the right order");
}

void testBranchSwitchPreservesRedoTip() {
    section("switching branches preserves the departing redo tip through compaction");
    Scratch sc("branch-redo-tip");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    const auto original = j.currentBranchId();
    check(j.commit(mkTrack(1, "Common")).ok && j.commit(mkTrack(2, "Old")).ok &&
              h.undo().ok && j.commit(mkTrack(3, "New")).ok, "made two diverging lines");
    const auto departingHead = h.head();
    const auto branches = h.branches();
    const auto old = std::find_if(branches.begin(), branches.end(),
                                  [](const auto& branch) { return !branch.isCurrent; });
    if (old == branches.end()) {
        check(false, "the fork created a branch");
        return;
    }

    check(j.commit(mkTrack(4, "New tail")).ok, "extended the departing line");
    const auto tip = h.head();
    check(h.undo().ok && h.head() == departingHead && h.switchToBranch(old->id).ok &&
              trackName(*s, 2) == "Old" && trackName(*s, 4) == "<gone>",
          "switching from an undone head opens the other line");
    const auto saved = h.branches();
    const auto kept = std::find_if(saved.begin(), saved.end(), [&](const auto& branch) {
        return !branch.isCurrent && branch.headSeq == tip;
    });
    check(kept != saved.end(), "the unheld departing tip has a system branch immediately");
    check(h.switchToBranch(original).ok && h.head() == departingHead &&
              h.switchToBranch(old->id).ok && h.branches().size() == saved.size(),
          "the named head remains at its undone point and repeat switches do not duplicate the tip");

    UndoRetentionPolicy policy;
    policy.maxTransactions = 2;
    const auto compacted = h.setUndoRetentionPolicy(policy);
    check(compacted.ok && compacted.baseSeq == h.head() && !h.canRedo(),
          "compaction stores the current old line below the cut");
    check(kept != saved.end() &&
              h.switchToBranch(kept->id, History::StoredRestore::SessionReloadPrepared).ok &&
              h.head() == tip && trackName(*s, 4) == "New tail" && trackName(*s, 2) == "<gone>",
          "the same saved tip remains reachable after compaction discards its old bridge");
}

void testNavigationRefusesRedoCycle() {
    section("navigation rejects a damaged redo cycle");
    Scratch sc("redo-cycle");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);
    check(j.commit(mkTrack(1, "First")).ok, "first edit");
    const auto target = h.head();
    const auto snap = h.takeSnapshot("Before cycle", 1, 0);
    check(snap.ok && j.commit(mkTrack(2, "Second")).ok, "snapshot and second edit");
    const auto head = h.head();
    s->db().exec("UPDATE ops SET parent_seq=seq WHERE seq=(SELECT MAX(seq) FROM ops)");
    const auto move = h.moveTo(target);
    const auto revert = h.revertToSnapshot(snap.id, 2);
    check(!move.ok && move.error.find("redo chain loops") != std::string::npos &&
              !revert.ok && revert.error.find("redo chain loops") != std::string::npos &&
              h.head() == head && h.branches().size() == 1 && trackCount(*s) == 2,
          "move and snapshot revert return a cycle error without mutation");
}

// --- the properties that are easy to get wrong ------------------------------------

void testUndoDoesNotGrowTheLog() {
    section("ADR-0030: undo moves the head, it does not append");
    Scratch sc("nogrow");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    check(j.commit(mkTrack(1, "One")).ok, "committed");
    const auto after = j.count();

    for (int i = 0; i < 5; ++i) {
        check(h.undo().ok, "undo");
        check(h.redo().ok, "redo");
    }
    check(j.count() == after,
          "five undo/redo cycles added no log rows -- otherwise toggling Ctrl-Z "
          "would grow the file without bound, saw " + std::to_string(j.count()));
}

void testTransientLeafProtection() {
    section("SC-1265: a transient edit can only take back its own unreferenced leaf");
    Scratch sc("transient");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal journal(*s);
    History history(*s);
    check(journal.commit(mkTrack(1, "First")).ok, "make a persistent step");
    const auto first = history.nextUndo();
    const auto parent = history.head();
    check(journal.commit(mkTrack(2, "Temporary")).ok, "make a temporary step");
    const auto temporary = history.nextUndo();
    const auto tip = history.head();
    if (!first || !temporary || !tip) {
        check(false, "both steps exist");
        return;
    }
    check(!history.takeBackStep(first->txnId).ok && history.head() == tip,
          "settling a newer edit blocks a stale request");
    const auto pinned = history.takeSnapshot("Keep", 1, 0);
    check(pinned.ok && !history.takeBackStep(temporary->txnId).ok && history.head() == tip,
          "a named snapshot protects the temporary edit");
    check(history.removeSnapshot(pinned.id).ok && history.undo().ok && history.head() == parent,
          "unpin the edit and leave it on Redo");
    check(!history.takeBackStep(first->txnId).ok && history.head() == parent && history.nextRedo(),
          "a Redo child protects its parent");
    check(history.redo().ok && history.takeBackStep(temporary->txnId).ok && history.head() == parent &&
              !history.nextRedo(),
          "take back the unpinned leaf without leaving a Redo step");
    check(history.undo().ok && history.redo().ok && history.head() == parent && !history.nextRedo(),
          "ordinary Undo and Redo still follow the surviving line");
}

void testEphemeralSkipped() {
    section("OPS.md 10: ephemeral ops stay outside the tree while undone");
    Scratch sc("ephemeral");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    check(j.commit(mkTrack(1, "Real")).ok, "a real edit");
    check(j.commit(mkTrack(2, "Original")).ok, "a second edit to leave in the redo tail");
    const auto originalTip = h.head();
    check(h.undo().ok, "undo the second edit");
    const auto fork = h.head();
    const auto before = h.branches().size();

    OpRequest play, stop;
    play.opType = "transport.play";
    stop.opType = "transport.stop";
    play.payload = Payload::object();
    stop.payload = Payload::object();
    for (const auto& op : {play, stop, play, stop})
        check(j.commit(op).ok, "Play or Stop commits to the audit log while undone");
    const std::array transport{play, stop};
    check(j.commit(transport).ok, "a whole batch of Play and Stop commits");
    check(h.branches().size() == before, "Play and Stop while undone create no history branches");
    check(h.head() == fork, "an ephemeral batch does not move the head");
    const auto step = h.nextUndo();
    check(step && step->label == "Create Real",
          "Undo still lands on the last real edit");
    const auto redo = h.nextRedo();
    check(redo && redo->label == "Create Original", "the existing redo tail survives performance");
    check(j.count() == 8, "the audit trail keeps two edits and six performance ops");
    const auto audited = s->db()
        .execAndGet("SELECT COUNT(*) FROM ops WHERE tags='ephemeral' AND parent_seq IS NULL AND inverse IS NULL")
        .getInt();
    check(audited == 6, "ephemeral audit rows have no parent or inverse");
    if (!originalTip) return;

    const auto beforeMixed = h.branches().size();
    const std::array mixed{play, mkTrack(3, "Mixed")};
    check(j.commit(mixed).ok && trackCount(*s) == 2, "mixed Play and edit applies a real edit");
    check(h.branches().size() == beforeMixed + 1, "a mixed batch preserves the branch it diverges from");
    SQLite::Statement original(s->db(), "SELECT 1 FROM op_branches WHERE is_current=0 AND head_seq=?");
    original.bind(1, *originalTip);
    check(original.executeStep(), "the preserved branch points to the original redo tip");
    original.reset();

    const auto mixedTip = h.head();
    check(h.undo().ok && h.head() == fork && trackName(*s, 3) == "<gone>",
          "Undo of the mixed batch reverts its durable edit");
    if (!mixedTip) return;
    SQLite::Statement pin(s->db(),
        "INSERT INTO op_branches(name,head_seq,created_utc,is_current,created_by) VALUES('Kept mix',?,0,0,'user')");
    pin.bind(1, *mixedTip);
    pin.exec();
    const auto beforePinned = h.branches().size();
    check(j.commit(mkTrack(4, "Alternate")).ok, "a subsequent edit diverges from the pinned tip");
    check(h.branches().size() == beforePinned, "a fork preserves an existing named tip without a duplicate branch");
    check(h.undo().ok && h.redo().ok && trackName(*s, 4) == "Alternate",
          "redo follows the latest durable line");
}

void testSelBeforeIsCarried() {
    section("ADR-0021 7.5: the selection hint");
    Scratch sc("sel");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    OpRequest r = mkTrack(1, "Sel");
    Payload sel;
    sel["clips"] = {92, 93};
    r.selBefore = sel;
    check(j.commit(r).ok, "committed with a selection hint");

    const auto u = h.undo();
    check(u.ok, "undo: " + u.error);
    check(u.selBefore.has_value(), "undo returns what was selected beforehand");
    check(u.selBefore && (*u.selBefore)["clips"][1] == 93,
          "and it survived CBOR intact");

    // It is ADVISORY. It must never have reached a handler.
    check(trackCount(*s) == 0, "the undo itself did the right thing regardless");
}

void testUndoIsAtomic() {
    section("an undo that cannot complete changes nothing");
    Scratch sc("atomic");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);

    OpRequest a = mkTrack(1, "A"), b = mkTrack(2, "B");
    const OpRequest batch[] = {a, b};
    check(j.commit(batch).ok, "batch committed");
    check(trackCount(*s) == 2, "two tracks");

    // Corrupt one inverse so undoing the transaction must fail partway. The
    // other op's inverse has already been applied by then, and it must be
    // rolled back with it.
    s->db().exec("UPDATE ops SET inverse = NULL WHERE seq = 1");

    const auto headBefore = h.head();
    const auto r = h.undo();
    check(!r.ok && r.opsApplied == 0, "the rolled-back undo reports zero applied ops");
    check(r.error.find("no stored inverse") != std::string::npos,
          "and says why: " + r.error);
    check(trackCount(*s) == 2,
          "BOTH tracks are still there -- the partial undo rolled back, saw " +
              std::to_string(trackCount(*s)));
    check(h.head() == headBefore, "and the head did not move");
}

void testReplayRollbackCount() {
    section("undo and redo report only committed operations");
    Scratch sc("rolled-back-count");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);
    const OpRequest batch[] = {mkTrack(1, "A"), mkTrack(2, "B")};
    check(j.commit(batch).ok, "batch committed");
    const auto savedHead = h.head();
    const auto blockHead =
        "CREATE TEMP TRIGGER block_head BEFORE UPDATE OF head_seq ON op_branches "
        "BEGIN SELECT RAISE(IGNORE); END";
    s->db().exec(blockHead);
    const auto undo = h.undo();
    check(!undo.ok && undo.opsApplied == 0 && undo.error == "could not move the undo head" &&
              h.head() == savedHead && trackCount(*s) == 2, "Undo rolls back when the head cannot move");
    s->db().exec("DROP TRIGGER block_head");
    check(h.undo().ok && !h.head() && trackCount(*s) == 0, "undo succeeds once the head can move");

    s->db().exec(blockHead);
    const auto redo = h.redo();
    check(!redo.ok && redo.opsApplied == 0 && redo.error == "could not move the undo head" &&
              !h.head() && trackCount(*s) == 0, "Redo rolls back when the head cannot move");
    s->db().exec("DROP TRIGGER block_head");
    s->db().exec("UPDATE ops SET payload=x'00' WHERE seq=2");
    const auto malformed = h.redo();
    check(!malformed.ok && malformed.opsApplied == 0 &&
              malformed.error.find("redoing track.create") != std::string::npos &&
              !h.head() && trackCount(*s) == 0, "the bad second Redo payload rolls back the first");
}

void testUndoPastForkOnOlderBranchKeepsRedoLine() {
    section("SC-1261 Undo and Redo follow the line that was just edited");
    Scratch sc("fork-older-branch");
    auto s = project(sc / "p.adi");
    if (!s) return;
    OpJournal j(*s);
    History h(*s);
    const auto r1 = j.commit(mkTrack(1, "Edit 1"));
    const auto r2 = j.commit(mkTrack(2, "Edit 2"));
    check(r1.ok && r2.ok && h.undo().ok, "commit edits 1 and 2 then undo to 1");
    const auto r3 = j.commit(mkTrack(3, "Edit 3"));
    check(r3.ok && h.moveTo(r2.seqs.back()).ok, "fork edit 3 then return to older branch at edit 2");
    const auto r4 = j.commit(mkTrack(4, "Edit 4"));
    check(r4.ok && h.head() == r4.seqs.back(), "extend older branch with edit 4");
    check(h.undo().ok && h.undo().ok && h.head() == r1.seqs.back(), "undo twice past the fork point back to edit 1");
    StoreError error = StoreError::Ok;
    {
        auto reader = Store::open(sc / "p.adi", error, true);
        const auto saved = reader ? History(*reader).nextRedo() : std::nullopt;
        check(saved && saved->txnId == r2.txnId, "a reopened reader sees the same pending Redo path");
    }
    const auto next = h.nextRedo();
    check(next && next->txnId == r2.txnId, "nextRedo() stays on edit 2 instead of jumping to unrelated edit 3");
    const auto tl = h.readTimeline();
    bool step2OnLine = false, step4OnLine = false, step3OnLine = false;
    for (const auto& step : tl.steps) {
        if (step.step.txnId == r2.txnId) step2OnLine = step.onCurrentLine;
        if (step.step.txnId == r4.txnId) step4OnLine = step.onCurrentLine;
        if (step.step.txnId == r3.txnId) step3OnLine = step.onCurrentLine;
    }
    check(step2OnLine && step4OnLine && !step3OnLine,
          "readTimeline() keeps edits 2 and 4 on the current Redo line rather than edit 3");
    check(h.redo().ok && h.head() == r2.seqs.back() && h.redo().ok && h.head() == r4.seqs.back(),
          "two Redos return cleanly to edit 2 and edit 4");
    check(h.moveTo(r1.seqs.back()).ok && h.nextRedo() && h.nextRedo()->txnId == r2.txnId,
          "moving directly back across the fork via moveTo() also preserves the active Redo line");
    const auto r5 = j.commit(mkTrack(5, "Edit 5"));
    check(r5.ok, "commit edit 5 from edit 1");
    bool preserved4 = false;
    for (const auto& b : h.branches())
        if (!b.isCurrent && b.headSeq == r4.seqs.back() && b.keptRedoStateHash && !b.keptRedoStateHash->empty())
            preserved4 = true;
    const int leakedPending = s->db().execAndGet(
        "SELECT COUNT(*) FROM adi_meta WHERE key='history.pending_redo." + std::to_string(r4.seqs.back()) + "'").getInt();
    check(preserved4 && leakedPending == 0,
          "forking at edit 1 preserves departing tip edit 4 in op_branches/kept_redo without leaking pending_redo");

    // Compaction can detach the end of the line onto a branch even though the last op survives.
    auto s2 = project(sc / "p-compact.adi");
    if (!s2) return;
    OpJournal j2(*s2);
    History h2(*s2);
    const auto c1 = j2.commit(mkTrack(11, "Fork 1"));
    const auto c2 = j2.commit(mkTrack(12, "Older 2"));
    check(c1.ok && c2.ok && h2.undo().ok, "compact redo-tip: build fork base");
    const auto c3 = j2.commit(mkTrack(13, "Sibling 3"));
    check(c3.ok && h2.moveTo(c2.seqs.back()).ok, "compact redo-tip: return to older branch c2");
    const auto c4 = j2.commit(mkTrack(14, "Older 4"));
    const auto c5 = j2.commit(mkTrack(15, "Older 5"));
    const auto c6 = j2.commit(mkTrack(16, "Older 6"));
    check(c4.ok && c5.ok && c6.ok && h2.undo().ok && h2.undo().ok && h2.undo().ok && h2.undo().ok &&
              h2.head() == c1.seqs.back(),
          "compact redo-tip: undo four times to fork point c1 with activeRedoTip=c6");
    check(h2.nextRedo() && h2.nextRedo()->txnId == c2.txnId,
          "compact redo-tip: activeRedoTip keeps c2 ahead of c3 before compaction");
    UndoRetentionPolicy detachPolicy;
    detachPolicy.maxTransactions = 1;
    const auto compDetach = h2.setUndoRetentionPolicy(detachPolicy);
    const int tipStillInOps = s2->db().execAndGet(
        "SELECT COUNT(*) FROM ops WHERE seq=" + std::to_string(c6.seqs.back())).getInt();
    bool held = false;
    for (const auto& branch : h2.branches())
        if (!branch.isCurrent && branch.headSeq == c6.seqs.back() && branch.keptRedoStateHash) held = true;
    const int staleTip = s2->db().execAndGet(
        "SELECT count(*) FROM adi_meta WHERE key='history.pending_redo." + std::to_string(c6.seqs.back()) + "'").getInt();
    check(compDetach.ok && compDetach.removedOps > 0 && tipStillInOps == 1 && staleTip == 0 && held,
          "compaction moves the detached tip and its before-image from pending Redo to the kept branch");

    // Returning to a non-leaf step on an older branch and stepping back past the fork keeps that branch's Redo line.
    auto s3 = project(sc / "p-nonleaf-older.adi");
    if (!s3) return;
    OpJournal j3(*s3);
    History h3(*s3);
    const auto n1 = j3.commit(mkTrack(21, "Base 1"));
    const auto n2 = j3.commit(mkTrack(22, "Older Mid 2"));
    const auto snapMid = h3.takeSnapshot("Older Mid", 100, 0);
    const auto n3 = j3.commit(mkTrack(23, "Older Tip 3"));
    check(n1.ok && n2.ok && snapMid.ok && n3.ok && h3.undo().ok && h3.undo().ok && h3.head() == n1.seqs.back(),
          "non-leaf older branch: build 1 -> 2 -> 3 and undo back to 1");
    const auto n4 = j3.commit(mkTrack(24, "Newer Sibling 4"));
    check(n4.ok && h3.moveTo(n2.seqs.back()).ok && h3.head() == n2.seqs.back(),
          "non-leaf older branch: fork 4 then jump to non-leaf step 2 on older branch");
    check(h3.undo().ok && h3.head() == n1.seqs.back(),
          "non-leaf older branch: undo from non-leaf step 2 past fork point back to step 1");
    const auto nextFromNonLeaf = h3.nextRedo();
    check(nextFromNonLeaf && nextFromNonLeaf->txnId == n2.txnId,
          "non-leaf older branch: nextRedo() stays on step 2 rather than jumping to unrelated sibling 4");
    const auto tlNonLeaf = h3.readTimeline();
    bool midOnLine = false, tipOnLine = false, sibOnLine = false;
    for (const auto& step : tlNonLeaf.steps) {
        if (step.step.txnId == n2.txnId) midOnLine = step.onCurrentLine;
        if (step.step.txnId == n3.txnId) tipOnLine = step.onCurrentLine;
        if (step.step.txnId == n4.txnId) sibOnLine = step.onCurrentLine;
    }
    check(midOnLine && tipOnLine && !sibOnLine,
          "non-leaf older branch: readTimeline() keeps steps 2 and 3 on the active Redo line");
    check(h3.redo().ok && h3.head() == n2.seqs.back() && h3.redo().ok && h3.head() == n3.seqs.back(),
          "non-leaf older branch: Redo walks cleanly back through step 2 to tip 3");
    const int residualPending = s3->db().execAndGet(
        "SELECT COUNT(*) FROM adi_meta WHERE key GLOB 'history.pending_redo.*'").getInt();
    check(residualPending == 0, "non-leaf older branch: reaching tip 3 clears pending_redo");
    check(h3.moveTo(n4.seqs.back()).ok && h3.revertToSnapshot(snapMid.id, 200).ok &&
              h3.moveTo(n1.seqs.back()).ok && h3.nextRedo() && h3.nextRedo()->txnId == n2.txnId,
          "non-leaf older branch: revertToSnapshot to non-leaf step 2 then moveTo(1) preserves Redo line 2 -> 3");
    check(h3.redo().ok && h3.redo().ok && h3.head() == n3.seqs.back(),
          "non-leaf older branch: Redo after snapshot revert and moveTo(1) returns to tip 3");
}

void testReadOnlyRefuses() {
    section("a read-only project refuses to undo");
    Scratch sc("ro");
    const auto p = sc / "p.adi";
    {
        auto s = project(p);
        if (!s) return;
        OpJournal j(*s);
        j.commit(mkTrack(1, "X"));
        s->close();
    }
    StoreError e = StoreError::Ok;
    auto s = Store::open(p, e, /*readOnly=*/true);
    check(s != nullptr && s->readOnly(), "opened read-only");
    if (!s) return;
    History h(*s);
    check(h.canUndo(), "it can still SEE that an undo exists");
    const auto r = h.undo();
    check(!r.ok, "but refuses to perform it");
}

void testNavigationReadsInsideWriteTransaction() {
    section("history write operations read atomically inside IMMEDIATE write transactions");
    Scratch sc("atomic-nav");
    const auto p = sc / "p.adi";
    auto a = project(p);
    if (!a) return;
    StoreError err = StoreError::Ok;
    auto b = Store::open(p, err);
    check(b != nullptr, "open second writer handle");
    if (!b) return;

    // 1. Concurrent writer commits during Redo's pre-transaction read window.
    OpJournal ja(*a), jb(*b);
    History ha(*a);
    check(ja.commit(mkTrack(1, "One")).ok && ja.commit(mkTrack(2, "Two")).ok, "seed two tracks");
    check(ha.undo().ok, "undo second track so Redo is available");

    struct Probe {
        sqlite3* handle = nullptr;
        OpJournal* other = nullptr;
        const char* triggerNeedle = nullptr;
        std::int64_t nextTrackId = 90;
        int unlockedReads = 0;
        bool triggered = false;
    };
    const auto installProbe = [](Probe& probe) {
        sqlite3_trace_v2(probe.handle, SQLITE_TRACE_PROFILE,
            [](unsigned, void* ctx, void* stmt, void*) -> int {
                auto& state = *static_cast<Probe*>(ctx);
                const auto* rawSql = sqlite3_sql(static_cast<sqlite3_stmt*>(stmt));
                if (!rawSql || sqlite3_get_autocommit(state.handle) == 0) return 0;
                const std::string_view sql(rawSql);
                if (sql.find("FROM ops") == std::string_view::npos &&
                    sql.find("FROM op_branches") == std::string_view::npos &&
                    sql.find("FROM history_snapshots") == std::string_view::npos)
                    return 0;
                ++state.unlockedReads;
                if (!state.triggered && state.other && state.triggerNeedle &&
                    sql.find(state.triggerNeedle) != std::string_view::npos) {
                    state.triggered = true;
                    (void)state.other->commit(mkTrack(state.nextTrackId++, "Concurrent"));
                }
                return 0;
            }, &probe);
    };

    {
        Probe probe{a->db().getHandle(), &jb, "FROM ops", 90, 0, false};
        installProbe(probe);
        const auto redo = ha.redo();
        sqlite3_trace_v2(a->db().getHandle(), 0, nullptr, nullptr);
        check(probe.unlockedReads == 0 && redo.ok && trackCount(*a) == 2 && trackName(*a, 90) == "<gone>",
              "Redo performs no unlocked reads and cannot be raced by a concurrent commit");
    }

    // 2. Concurrent writer commits during revertToSnapshot's pre-transaction read window.
    const auto snap = ha.takeSnapshot("AtTwo", 100, 0);
    check(snap.ok, "take snapshot at current head");
    {
        Probe probe{a->db().getHandle(), &jb, "is_current = 1", 91, 0, false};
        installProbe(probe);
        const auto rev = ha.revertToSnapshot(snap.id, 200);
        sqlite3_trace_v2(a->db().getHandle(), 0, nullptr, nullptr);
        check(probe.unlockedReads == 0 && rev.ok && trackCount(*a) == 2 && trackName(*a, 91) == "<gone>",
              "revertToSnapshot performs no unlocked reads and never skips a concurrent commit");
    }

    // 3. Concurrent writer commits during switchToBranch's pre-transaction read window.
    check(ha.undo().ok && ja.commit(mkTrack(3, "Fork")).ok, "fork a second branch");
    const auto branches = ha.branches();
    std::int64_t otherBranch = 0;
    for (const auto& br : branches)
        if (!br.isCurrent) { otherBranch = br.id; break; }
    check(otherBranch != 0, "found non-current branch");
    if (otherBranch != 0) {
        Probe probe{a->db().getHandle(), &jb, "is_current = 1", 92, 0, false};
        installProbe(probe);
        const auto sw = ha.switchToBranch(otherBranch);
        sqlite3_trace_v2(a->db().getHandle(), 0, nullptr, nullptr);
        check(probe.unlockedReads == 0 && sw.ok && trackName(*a, 92) == "<gone>" &&
                  trackName(*a, 2) == "Two" && trackName(*a, 3) == "<gone>",
              "switchToBranch performs no unlocked reads and keeps live state aligned with the branch");
    }

    // 4. All remaining history write transactions use BEGIN IMMEDIATE rather than DEFERRED.
    struct TxnProbe {
        int immediate = 0;
        int deferred = 0;
    };
    const auto traceTxns = [](SQLite::Database& db, auto&& fn) {
        TxnProbe counts;
        sqlite3_trace_v2(db.getHandle(), SQLITE_TRACE_STMT,
            [](unsigned, void* ctx, void* stmt, void*) -> int {
                const auto* raw = sqlite3_sql(static_cast<sqlite3_stmt*>(stmt));
                if (!raw) return 0;
                const std::string_view sql(raw);
                auto& c = *static_cast<TxnProbe*>(ctx);
                if (sql.starts_with("BEGIN IMMEDIATE")) ++c.immediate;
                else if (sql.starts_with("BEGIN")) ++c.deferred;
                return 0;
            }, &counts);
        fn();
        sqlite3_trace_v2(db.getHandle(), 0, nullptr, nullptr);
        return counts;
    };

    History::SnapshotResult extraSnap;
    const auto snapTxns = traceTxns(a->db(), [&] { extraSnap = ha.takeSnapshot("", 300, 0); });
    check(extraSnap.ok && snapTxns.immediate > 0 && snapTxns.deferred == 0,
          "takeSnapshot uses an IMMEDIATE transaction");
    const auto removeTxns = traceTxns(a->db(), [&] { check(ha.removeSnapshot(extraSnap.id).ok, "remove snapshot"); });
    check(removeTxns.immediate > 0 && removeTxns.deferred == 0,
          "removeSnapshot uses an IMMEDIATE transaction");

    std::int64_t dropId = 0;
    for (const auto& br : ha.branches())
        if (!br.isCurrent) { dropId = br.id; break; }
    check(dropId != 0, "found non-current branch to drop");
    if (dropId != 0) {
        const auto dropTxns = traceTxns(a->db(), [&] { check(ha.dropBranch(dropId).ok, "drop saved branch"); });
        check(dropTxns.immediate > 0 && dropTxns.deferred == 0,
              "dropBranch uses an IMMEDIATE transaction");
    }

    UndoRetentionPolicy policy;
    policy.maxTransactions = 50;
    const auto policyTxns = traceTxns(a->db(), [&] { check(ha.setUndoRetentionPolicy(policy).ok, "set retention policy"); });
    check(policyTxns.immediate > 0 && policyTxns.deferred == 0,
          "setUndoRetentionPolicy uses an IMMEDIATE transaction");
    const auto compactTxns = traceTxns(a->db(), [&] { check(ha.compactUndo().ok, "compact undo"); });
    check(compactTxns.immediate > 0 && compactTxns.deferred == 0,
          "compactUndo uses an IMMEDIATE transaction");

    auto replayTarget = project(sc / "replay-target.adi");
    if (replayTarget) {
        const auto replayTxns = traceTxns(replayTarget->db(), [&] {
            check(History::restoreReplayBase(*a, *replayTarget).ok, "restore replay base");
        });
        check(replayTxns.immediate > 0 && replayTxns.deferred == 0,
              "restoreReplayBase uses an IMMEDIATE transaction");
    }
}

}  // namespace

int runAll() {
    std::printf("adi_history_tests -- SPEC 8.2, ADR-0003/0021/0030\n\n");
    testUndoRedoRoundTrip();
    testTransactionUndoesAsOne();
    testKeptRedoRestoresRecordedState();
    testPendingRedoCaptureAndLegacyFallback();
    testLegacyRedoDepartingForSnapshot();
    testLoopPassUndoGroups();
    testSurvivesRestart();
    testForkPreservesTheAbandonedLine();
    testBranchSwitchPreservesRedoTip();
    testNavigationRefusesRedoCycle();
    testUndoRedoStack();
    testUndoDoesNotGrowTheLog();
    testTransientLeafProtection();
    testEphemeralSkipped();
    testSelBeforeIsCarried();
    testUndoIsAtomic();
    testReplayRollbackCount();
    testReadOnlyRefuses();
    testUndoPastForkOnOlderBranchKeepsRedoLine();
    testNavigationReadsInsideWriteTransaction();
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}

int main() {
    // Unbuffered, so the last line before a crash survives. On Windows a
    // crashing test binary loses its whole block-buffered stdout, and the
    // harness then prints a blank line where a failure should be -- which is
    // how adi_device_tests' 383 KB overrun looked like a harness glitch for
    // two runs before anyone ran the binary directly.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // OpRegistry::instance() throws if the catalogue is malformed (OPS.md 3).
    // Uncaught, that is abort() -- on Windows a modal dialog that blocks the
    // run rather than reporting it. Catch it and say what is wrong.
    try {
        return runAll();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
