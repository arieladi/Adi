// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/applied_batches.hpp"
#include "adi/check.hpp"
#include "adi/clip_commands.hpp"
#include "adi/digest.hpp"
#include "adi/edit_rows.hpp"
#include "adi/engine/param_ops.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/history_compaction.hpp"
#include "adi/history_content.hpp"
#include "adi/history_roots.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include "older_minor_fixture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <miniz.h>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#if defined(_WIN32)
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif
namespace {
using namespace adi;
constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
int checks = 0, failures = 0;
void check(bool value, const std::string &message) {
    ++checks;
    if (!value) {
        ++failures;
        std::printf("FAIL: %s\n", message.c_str());
    }
}
void require(bool value, const std::string &message) {
    if (!value)
        throw std::runtime_error(message);
}
OpRequest request(const char *type, Payload payload) {
    OpRequest op;
    op.opType = type;
    op.payload = std::move(payload);
    return op;
}
struct Project {
    test::TempDirectory folder{"history_stored", "project"};
    std::unique_ptr<Store> store;
    Project() {
        StoreError error{};
        store = Store::create(folder.path() / "song.adi", error);
        require(store != nullptr, toString(error));
    }
    CommitResult commit(const char *type, Payload payload) {
        auto result = OpJournal(*store).commit(request(type, std::move(payload)));
        require(result.ok, result.error);
        return result;
    }
    void name(const std::string &value) { commit("project.setName", {{"name", value}}); }
    std::string name() { return store->db().execAndGet("SELECT name FROM project").getString(); }
    std::string digest() { return digestProject(*store).text; }
};
UndoRetentionPolicy budget(std::int64_t n) {
    UndoRetentionPolicy result;
    result.maxTransactions = n;
    return result;
}
std::int64_t rows(Store &store, const char *table) {
    return store.db().execAndGet("SELECT count(*) FROM " + std::string(table)).getInt64();
}
// A writer of `version` wrote no extension row whose reader is newer than it
// (1.30's org.adidaw.clip-warp/settings among them). A state built in this
// build's song still holds them, so a test that stands in for an older state
// removes them.
void dropLaterMarkers(Payload &state, int version) {
    for (auto &table : state.at("tables")) {
        if (table.at("name") != "extensions")
            continue;
        const auto names = table.at("columns").get<std::vector<std::string>>();
        const auto at = std::find(names.begin(), names.end(), "min_reader");
        require(at != names.end(), "extensions has a min_reader column");
        const auto column = static_cast<std::size_t>(at - names.begin());
        Payload kept = Payload::array();
        for (const auto &row : table.at("rows"))
            // A checkpoint cell is a tagged pair: ["int", value].
            if (row[column].at(0) != "int" || row[column].at(1).get<std::int64_t>() <= version)
                kept.push_back(row);
        table["rows"] = std::move(kept);
    }
}
// Installs `state` into the song as a stored state 1.`minor` saved: without
// the tables and markers that came later. Every restore path ends here.
void restoreAs(Store &store, Payload state, int minor) {
    state["schema_minor"] = minor;
    const auto later = tablesAddedAfter(minor);
    Payload known = Payload::array();
    for (const auto &table : state.at("tables"))
        if (std::find(later.begin(), later.end(), table.at("name").get<std::string>()) == later.end())
            known.push_back(table);
    state["tables"] = std::move(known);
    dropLaterMarkers(state, 1000 + minor);
    SQLite::Transaction transaction(store.db());
    history_detail::installCheckpoint(store, state, true);
    transaction.commit();
}
void restoreAs28(Store &store, Payload state) { restoreAs(store, std::move(state), 28); }
std::int64_t warpMarkers(Store &store) {
    return store.db().execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.clip-warp' "
                                 "AND key='settings' AND criticality='essential' AND min_reader=1030")
        .getInt64();
}
// 1.31's org.adidaw.track-routing/audio_io, under its id -1031.
std::int64_t routingMarkers(Store &store) {
    return store.db().execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.track-routing' "
                                 "AND key='audio_io' AND criticality='essential' AND min_reader=1031 "
                                 "AND id=" + std::to_string(kTrackRoutingMarkerId))
        .getInt64();
}
void savedPoints() {
    Project p;
    History history(*p.store);
    const auto empty = p.digest();
    const auto origin = history.takeSnapshot("Origin", 0, 0);
    require(origin.ok, origin.error);
    std::map<std::int64_t, std::string> states;
    states[origin.id] = empty;
    for (int i = 1; i <= 14; ++i) {
        p.name(i == 1 || i == 3 ? "Repeated" : std::to_string(i));
        const auto point = history.takeSnapshot("Named " + std::to_string(i), i, 0);
        require(point.ok, point.error);
        states[point.id] = p.digest();
    }
    const auto before = p.digest();
    const auto cap = history.setUndoRetentionPolicy(budget(3));
    check(cap.ok && !cap.protectedHistory && cap.transactions == 2,
          "many named states do not pin the active cap: " + cap.error);
    check(p.digest() == before && history.readTimeline().steps.size() == 2,
          "capture leaves live domain unchanged and hides saved metadata");
    auto points = history.listSnapshots();
    std::optional<std::string> first, third;
    for (const auto &point : points) {
        if (point.name == "Named 1")
            first = point.storedStateHash;
        if (point.name == "Named 3")
            third = point.storedStateHash;
    }
    check(first && third && first == third,
          "identical named states reuse the same manifest identity");
    const auto objectCount = rows(*p.store, "history_state_rows");
    check(objectCount > 0 && objectCount < rows(*p.store, "history_state_manifests") * 10,
          "unchanged project rows are shared across stored points");
    for (const auto &point : points) {
        const auto result = history.revertToSnapshot(point.id, 100, prepared);
        check(result.ok && p.digest() == states.at(point.id),
              "every original and named state reverts exactly: " + point.name + " " + result.error);
        check(history.readTimeline().error.empty(),
              "each restored line has a valid metadata timeline");
    }
    check(checkProject(*p.store).clean(), "all stored point content and graph pass integrity");
    const auto count = rows(*p.store, "history_state_rows");
    const auto compact = history.compactUndo();
    check(compact.ok && rows(*p.store, "history_state_rows") == count,
          "no-op compaction does not duplicate saved content");
    const auto path = p.store->path();
    p.store.reset();
    StoreError error{};
    p.store = Store::open(path, error, true);
    require(p.store != nullptr, toString(error));
    const auto changes = p.store->db().execAndGet("SELECT total_changes()").getInt64();
    const auto view = History(*p.store).readTimeline();
    Project opened;
    History::ReplayBaseResult loaded;
    {
        SQLite::Transaction read(p.store->db(), SQLite::TransactionBehavior::DEFERRED);
        loaded = History::restoreStoredSnapshot(*p.store, points[3].id, *opened.store);
        read.commit();
    }
    check(loaded.ok && loaded.retainedSeqs.empty() && opened.digest() == states.at(points[3].id),
          "a stored snapshot opens from a read-only source into an independent project");
    check(view.error.empty() && view.snapshots.size() == states.size() &&
              p.store->db().execAndGet("SELECT total_changes()").getInt64() == changes,
          "read-only reopen lists every saved point without writes");
}
void forestReplay() {
    Project p;
    History history(*p.store);
    const auto origin = history.takeSnapshot("Original", 0, 0);
    require(origin.ok, origin.error);
    for (int i = 1; i <= 8; ++i)
        p.name(std::to_string(i));
    require(history.undo().ok && history.undo().ok, "rewind old branch");
    p.name("B1");
    p.name("B2");
    const auto expected = p.digest();
    const auto cap = history.setUndoRetentionPolicy(budget(4));
    check(cap.ok && cap.transactions == 9 && cap.protectedHistory && cap.retention.protectedTransactions == 8,
          "forest retains the whole saved line above the soft cap");
    Project target;
    History::ReplayBaseResult restored;
    {
        SQLite::Transaction read(p.store->db());
        restored = History::restoreReplayBase(*p.store, *target.store);
        require(restored.ok, restored.error);
        const auto log = OpJournal(*p.store).recent(100);
        for (const auto seq : restored.retainedSeqs) {
            const auto op = std::find_if(log.begin(), log.end(),
                                         [&](const auto &entry) { return entry.seq == seq; });
            require(op != log.end(), "retained replay record");
            target.commit(op->opType.c_str(), op->payload);
        }
        read.commit();
    }
    check(restored.retainedSeqs == std::vector<std::int64_t>({10}) &&
              target.digest() == expected,
          "replay uses current ancestry and excludes the other retained branch");
    const auto view = history.readTimeline();
    check(view.error.empty() && view.steps.size() == 9 && view.snapshots.front().storedStateHash,
          "forest timeline hides synthetic origin and all baseline metadata");
    const auto internal =
        request("history.root", {{"state_hash", *view.snapshots.front().storedStateHash}});
    const auto head = history.head();
    const auto count = OpJournal(*p.store).count();
    check(!OpJournal(*p.store).commit(internal).ok && history.head() == head &&
              OpJournal(*p.store).count() == count,
          "callers cannot submit internal history metadata");
    std::int64_t old = 0;
    for (const auto &branch : history.branches())
        if (!branch.isCurrent)
            old = branch.id;
    require(old != 0, "old branch retained");
    check(history.switchToBranch(old, prepared).ok && p.name() == "8" && history.undo().ok &&
              p.name() == "7" && history.canUndo(),
          "the saved line reopens at its tip with its original Undo steps");
    check(history.switchToBranch(1, prepared).ok && p.name() == "B2" && p.digest() == expected,
          "return from old root reconstructs current branch exactly");
    check(history.revertToSnapshot(origin.id, 20, prepared).ok && !history.canUndo(),
          "later synthetic origin remains independently restorable");
    Project empty;
    const auto original = History::restoreReplayBase(*p.store, *empty.store);
    check(original.ok && original.retainedSeqs.empty() && original.baseSeq > 10 &&
              empty.digest() == p.digest(),
          "numeric-later origin restores without replaying earlier unrelated "
          "edit rows");
    check(checkProject(*p.store).clean(), "forest after repeated navigation passes integrity");
}
void redoGap() {
    Project p;
    History h(*p.store);
    for (int i = 1; i <= 8; ++i)
        p.name(std::to_string(i));
    for (int i = 0; i < 5; ++i)
        require(h.undo().ok, "rewind redo gap");
    const auto before = p.digest();
    const auto cap = h.setUndoRetentionPolicy(budget(2));
    check(cap.ok && !cap.protectedHistory && cap.transactions == 1 && p.digest() == before &&
              !h.canUndo(),
          "compaction at an undone head preserves its state while pruning old "
          "redo bridges");
    std::int64_t saved = 0;
    for (const auto &branch : h.branches())
        if (!branch.isCurrent)
            saved = branch.id;
    check(saved != 0 && h.switchToBranch(saved, prepared).ok && p.name() == "8" && h.undo().ok &&
              p.name() == "7",
          "an unheld redo tip is named before pruning and its retained tail "
          "stays openable");
}
struct Observer final : AppliedObserver {
    std::vector<std::shared_ptr<const AppliedBatch>> batches;
    void committed(std::shared_ptr<const AppliedBatch> batch) override {
        batches.push_back(std::move(batch));
    }
    void sourceInvalidated(const AppliedSource &, AppliedSourceInvalidation) override {}
};
struct Device final : device::DeviceInstance {
    device::DeviceIdentity id;
    std::vector<std::uint8_t> bytes;
    Device() {
        id.format = "vst3";
        id.uid = "history.state";
    }
    const device::DeviceIdentity &identity() const noexcept override { return id; }
    bool loaded() const noexcept override { return true; }
    void process(const engine::NodeIo &io) noexcept override { device::passThrough(io); }
    std::vector<std::string> stateRoles() const override { return {"chunk"}; }
    std::vector<std::uint8_t> saveState(const std::string &) const override { return bytes; }
    bool loadState(const std::string &role, const std::vector<std::uint8_t> &value) override {
        if (role != "chunk")
            return false;
        bytes = value;
        return true;
    }
};
std::string blob(Project &p, const std::vector<std::uint8_t> &bytes) {
    const auto hash = media::blake3Bytes(std::span<const std::byte>(
        reinterpret_cast<const std::byte *>(bytes.data()), bytes.size()));
    require(static_cast<bool>(hash), "hash state");
    SQLite::Statement insert(p.store->db(),
                             "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
    insert.bind(1, hash.hex);
    insert.bind(2, bytes.data(), static_cast<int>(bytes.size()));
    insert.bind(3, static_cast<std::int64_t>(bytes.size()));
    insert.exec();
    return hash.hex;
}
// SC-170: the project file does not grow for ever. A plug-in state the song no longer holds stays only
// while an Undo step names it: it counts toward the history's size cap, and it leaves the file with the
// last step that names it. The row's run at a test's size: a device's state changed sixty times under a
// cap of ten steps, then thirty times under a byte cap that the states alone exceed.
void pluginStatesLeaveWithTheirSteps() {
    const auto device = [](Project &p) {
        p.store->db().exec(
            "INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main'),(10,'audio','Device'); INSERT "
            "INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','history.state','State','effect'); "
            "INSERT INTO device_chains(id,track_id) VALUES(10,10); INSERT INTO "
            "devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,10,0,1,'State')");
    };
    const auto changePreset = [](Project &p, int preset, std::size_t size) {
        const std::vector<std::uint8_t> bytes(size, static_cast<std::uint8_t>(preset));
        p.commit("device.loadState", {{"dev", 1}, {"role", "chunk"}, {"hash", blob(p, bytes)}, {"hint", "preset"}});
    };
    const auto songState = [](Project &p) {
        return p.store->db().execAndGet("SELECT count(*) FROM plugin_state s JOIN state_blobs b "
                                        "ON b.hash_blake3=s.state_hash").getInt64() == 1;
    };
    {
        Project p;
        device(p);
        History h(*p.store);
        require(h.setUndoRetentionPolicy(budget(10)).ok, "SC-170: a cap of ten steps");
        for (int preset = 0; preset < 60; ++preset)
            changePreset(p, preset, 64);
        check(rows(*p.store, "state_blobs") <= 12,
              "SC-170: sixty preset changes under a ten-step cap keep only the states the kept steps name (" +
                  std::to_string(rows(*p.store, "state_blobs")) + " kept)");
        bool undone = songState(p);
        for (int step = 0; undone && step < 8; ++step)
            undone = h.undo().ok && songState(p);
        check(undone, "SC-170: every kept step still undoes to a state that is in the file");
    }
    {
        Project p;
        device(p);
        History h(*p.store);
        UndoRetentionPolicy policy;
        policy.maxBytes = 100000;
        require(h.setUndoRetentionPolicy(policy).ok, "SC-170: a byte cap of 100 kB");
        for (int preset = 0; preset < 30; ++preset)
            changePreset(p, preset, 10000);
        const auto stateBytes = p.store->db().execAndGet("SELECT SUM(length(data)) FROM state_blobs").getInt64();
        check(stateBytes <= 110000,
              "SC-170: the history's byte cap counts the plug-in states only the history holds (" +
                  std::to_string(stateBytes) + " bytes of states kept)");
        const auto status = h.readTimeline().retention;
        check(status.bytes >= 10000,
              "SC-170: the history's size names the plug-in states it holds");
        check(h.undo().ok && songState(p), "SC-170: the newest step still undoes after the states were collected");
    }
}
// SC-170 review, finding 1: a stored state (a baseline, a named snapshot, a kept Redo line) copied the
// whole plug-in state pool before the compaction collected it, and that copy was charged against the
// byte cap. (a) A pool as big as SQLite's longest value made the compaction fail and keep everything;
// (b) one Undo plus edits, or a named snapshot, left a single Undo step; (c) the deferred compaction
// (SC-171) was off for good after the first compaction of plug-in states.
void storedStatesHoldOnlyTheirOwnPluginStates() {
    const auto device = [](Project &p) {
        p.store->db().exec(
            "INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main'),(10,'audio','Device'); INSERT "
            "INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','history.state','State','effect'); "
            "INSERT INTO device_chains(id,track_id) VALUES(10,10); INSERT INTO "
            "devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,10,0,1,'State')");
    };
    const auto changePreset = [](Project &p, int preset, std::size_t size) {
        const std::vector<std::uint8_t> bytes(size, static_cast<std::uint8_t>(preset));
        p.commit("device.loadState", {{"dev", 1}, {"role", "chunk"}, {"hash", blob(p, bytes)}, {"hint", "preset"}});
    };
    const auto steps = [](Project &p) {
        return p.store->db().execAndGet("SELECT COUNT(DISTINCT txn_id) FROM ops WHERE tags<>'ephemeral' "
                                        "AND op_type<>'history.root'").getInt64();
    };
    UndoRetentionPolicy bytesCap;
    bytesCap.maxBytes = 100000;
    {
        // (a) The cap equals SQLite's longest value, as the defaults do (1 GB each), here at 100 kB.
        Project p;
        device(p);
        sqlite3_limit(p.store->db().getHandle(), SQLITE_LIMIT_LENGTH, 100000);
        History h(*p.store);
        require(h.setUndoRetentionPolicy(bytesCap).ok, "SC-170 (a): a 100 kB cap");
        for (int preset = 0; preset < 15; ++preset)
            changePreset(p, preset, 10000);
        const auto compacted = h.compactUndo();
        check(compacted.ok && rows(*p.store, "state_blobs") < 15 && steps(p) < 15,
              "SC-170 (a): with the cap at SQLite's longest value the compaction runs and collects (" +
                  compacted.error + ", " + std::to_string(rows(*p.store, "state_blobs")) + " states, " +
                  std::to_string(steps(p)) + " steps)");
    }
    {
        // (b) One Undo, then five small edits: all five stay undoable.
        Project p;
        device(p);
        History h(*p.store);
        require(h.setUndoRetentionPolicy(bytesCap).ok, "SC-170 (b): a 100 kB cap");
        for (int preset = 0; preset < 15; ++preset)
            changePreset(p, preset, 10000);
        require(h.undo().ok, "SC-170 (b): one Undo");
        for (int edit = 0; edit < 5; ++edit)
            p.name("AfterUndo_" + std::to_string(edit));
        bool back = true;
        for (int edit = 4; back && edit > 0; --edit)
            back = h.undo().ok && p.name() == "AfterUndo_" + std::to_string(edit - 1);
        check(back, "SC-170 (b): after an Undo, five small edits under a byte cap all stay undoable");
    }
    {
        // (b) A named snapshot at the first step, then 29 more states.
        Project p;
        device(p);
        History h(*p.store);
        require(h.setUndoRetentionPolicy(bytesCap).ok, "SC-170 (b): a 100 kB cap");
        changePreset(p, 0, 10000);
        require(h.takeSnapshot("Intro", 1, 0).ok, "SC-170 (b): the named snapshot");
        for (int preset = 1; preset < 30; ++preset)
            changePreset(p, preset, 10000);
        check(steps(p) >= 5 && rows(*p.store, "state_blobs") <= 12,
              "SC-170 (b): a named snapshot does not hold every state, and later steps stay undoable (" +
                  std::to_string(steps(p)) + " steps, " + std::to_string(rows(*p.store, "state_blobs")) +
                  " states)");
    }
    {
        Project p;
        device(p);
        History h(*p.store);
        auto policy = bytesCap;
        policy.maxTransactions = 15;
        require(h.setUndoRetentionPolicy(policy).ok, "SC-171: cap a large-state history");
        for (int preset = 0; preset < 3; ++preset)
            changePreset(p, preset, 55000);
        require(h.compactUndo().ok && steps(p) == 1, "SC-171: compact to the latest large state");
        p.store->deferHistoryCompaction(true);
        check(history_detail::undoDefinitelyWithinBudget(p.store->db(), policy),
              "SC-171: an unprotected baseline does not count the 55 kB state twice");
        for (int edit = 0; edit < 15; ++edit)
            p.name("Small_" + std::to_string(edit));
        check(steps(p) == 16 && p.store->historyCompactionDue(),
              "SC-171: the sixteenth step stays until quiet compaction after large states");
    }
    {
        Project p;
        device(p);
        History h(*p.store);
        auto policy = bytesCap;
        policy.maxTransactions = 15;
        require(h.setUndoRetentionPolicy(policy).ok, "SC-171: cap the forked history");
        for (int preset = 0; preset < 15; ++preset)
            changePreset(p, preset, 10000);
        require(h.undo().ok, "SC-171: one Undo before the fork");
        p.store->deferHistoryCompaction(true);
        for (int edit = 0; edit < 16 && steps(p) < 16; ++edit)
            p.name("Fork_" + std::to_string(edit));
        check(steps(p) == 16 && p.store->historyCompactionDue(),
              "SC-171: use exact headroom with a protected Redo line");
    }
    {
        Project p;
        device(p);
        History h(*p.store);
        for (int preset = 0; preset < 15; ++preset)
            changePreset(p, preset, 10000);
        require(h.undo().ok, "SC-170: keep the first line of presets");
        p.name("Second");
        require(h.undo().ok, "SC-170: keep a second branch");
        p.name("Third");
        const auto before = steps(p);
        const auto cap = h.setUndoRetentionPolicy(bytesCap);
        require(cap.ok && cap.retention.protectedOverBudget() && !cap.retention.byteLimit() &&
                    !cap.retention.stepLimit(), "SC-170: only the protected states exceed 100 kB");
        check(cap.protectedHistory && steps(p) == before,
              "SC-170: report protected plug-in states without pruning the current line");
        for (const bool deferred : {false, true}) {
            p.store->deferHistoryCompaction(deferred);
            const auto edit = p.commit("project.setName", {{"name", deferred ? "Deferred" : "Immediate"}});
            check(!edit.retentionWarning.empty() && !p.store->historyCompactionDue(),
                  "SC-170: the edit warns about protected states without scheduling pruning");
        }
        check(steps(p) == before + 2, "SC-170: protected-only byte excess keeps both new steps");
    }
    {
        // (c) After a compaction of plug-in states, edits within the headroom are deferred again.
        Project p;
        device(p);
        p.store->deferHistoryCompaction(true);
        History h(*p.store);
        UndoRetentionPolicy policy = bytesCap;
        policy.maxTransactions = 15;
        require(h.setUndoRetentionPolicy(policy).ok, "SC-170 (c): a 15-step, 100 kB cap");
        for (int preset = 0; preset < 11; ++preset)
            changePreset(p, preset, 10000);
        require(h.compactUndo().ok, "SC-170 (c): the quiet moment's compaction");
        const auto afterQuiet = steps(p);
        // The cause the review measured: the stored rows copied the whole pool (111,670 B here), so the
        // quick estimate (stored rows plus the states only the history holds) stayed over the headroom.
        const auto storedRows =
            p.store->db().execAndGet("SELECT COALESCE(SUM(length(data)),0) FROM history_state_rows").getInt64();
        check(storedRows < 30000,
              "SC-170 (c): after a compaction the stored rows hold only their own devices' states (" +
                  std::to_string(storedRows) + " B)");
        p.store->setHistoryCompactionDue(false);
        for (int edit = 0; edit < 20 && steps(p) < 16; ++edit)
            p.name("Quiet_" + std::to_string(edit));
        check(steps(p) == 16 && p.store->historyCompactionDue(),
              "SC-170 (c): after plug-in states were compacted, an edit within the headroom is still deferred (" +
                  std::to_string(afterQuiet) + " steps after the quiet compaction, " + std::to_string(steps(p)) +
                  " at the end)");
    }
}
struct ZipReader {
    std::ifstream in;
    mz_zip_archive zip{};
    bool ready = false;
    static size_t input(void *opaque, mz_uint64 offset, void *data, size_t n) {
        auto &stream = static_cast<ZipReader *>(opaque)->in;
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(offset));
        stream.read(static_cast<char *>(data), static_cast<std::streamsize>(n));
        return static_cast<size_t>(stream.gcount());
    }
    static size_t output(void *opaque, mz_uint64, const void *data, size_t n) {
        auto &out = *static_cast<std::ofstream *>(opaque);
        out.write(static_cast<const char *>(data), static_cast<std::streamsize>(n));
        return out ? n : 0;
    }
    explicit ZipReader(const std::filesystem::path &path)
        : in(path, std::ios::binary | std::ios::ate) {
        if (!in)
            return;
        const auto size = in.tellg();
        if (size < 0)
            return;
        zip.m_pIO_opaque = this;
        zip.m_pRead = input;
        ready = mz_zip_reader_init(&zip, static_cast<mz_uint64>(size), 0) != 0;
    }
    ~ZipReader() {
        if (ready)
            mz_zip_reader_end(&zip);
    }
    bool extract(const std::filesystem::path &dir) {
        if (!ready)
            return false;
        for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
            mz_zip_archive_file_stat stat{};
            if (!mz_zip_reader_file_stat(&zip, i, &stat) || stat.m_method != 0)
                return false;
            const auto path = dir / media::pathFromUtf8(stat.m_filename);
            std::filesystem::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary);
            if (!mz_zip_reader_extract_to_callback(&zip, i, output, &out, 0))
                return false;
        }
        return true;
    }
};

void runtimeRestore() {
    Project p;
    p.store->db().exec(
        "INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main'),(10,'audio','Device'); INSERT "
        "INTO plugin_refs(id,format,uid,name,subtype) "
        "VALUES(1,'vst3','history.state','State','effect'); INSERT INTO "
        "device_chains(id,track_id) VALUES(10,10); INSERT INTO "
        "devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,10,0,1,'State')");
    const std::vector<std::uint8_t> early{0, 255, 17}, late{4, 0, 128, 255};
    const auto first = blob(p, early);
    p.commit("device.loadState",
             {{"dev", 1}, {"role", "chunk"}, {"hash", first}, {"hint", "early"}});
    History h(*p.store);
    const auto point = h.takeSnapshot("Earlier plugin", 1, 0);
    require(point.ok, point.error);
    p.name("2");
    p.name("3");
    require(h.setUndoRetentionPolicy(budget(2)).ok, "first plugin cap");
    const auto second = blob(p, late);
    p.commit("device.loadState",
             {{"dev", 1}, {"role", "chunk"}, {"hash", second}, {"hint", "late"}});
    p.name("5");
    p.name("6");
    engine::DeviceLoader loader = [](const engine::DeviceRequest &,
                                     std::string &) -> std::unique_ptr<device::DeviceInstance> {
        return std::make_unique<Device>();
    };
    engine::Session old;
    require(old.load(*p.store, loader, {}), old.error());
    engine::ParamOps params;
    require(params.attachSession(old) == 1, "attach live stored-state receiver");
    const auto before = p.digest();
    const auto refused = h.revertToSnapshot(point.id, 2);
    check(!refused.ok && refused.sessionReloadRequired && p.digest() == before &&
              params.appliedDeliveryStatus().state != engine::AppliedDeliveryState::Invalidated,
          "default stored restore leaves live binding and SQL unchanged");
    const auto observer = std::make_shared<Observer>();
    auto subscription = appliedSource(*p.store).observe(observer);
    require(subscription.ok, subscription.error);
    const auto &batches = observer->batches;
    // No callback runs in this native owner-thread fixture. The caller has
    // fenced audio before opting in and constructs a fresh Session afterwards.
    const auto result = h.revertToSnapshot(point.id, 3, prepared);
    check(result.ok && result.sessionReloadRequired && rows(*p.store, "state_blobs") == 2,
          "stored restore retains immutable resources from both branches");
    check(params.appliedDeliveryStatus().state == engine::AppliedDeliveryState::Invalidated,
          "full-state reset invalidates old ParamOps delivery");
    check(batches.size() == 1 && batches.front()->kind() == AppliedBatchKind::ReplayBaseReset &&
              batches.front()->operations().empty(),
          "stored restore publishes one reset without fabricated edit records");
    engine::Session fresh;
    require(fresh.load(*p.store, loader, {}), fresh.error());
    const auto *entry = fresh.entryFor(1);
    check(entry && !entry->placeholder &&
              fresh.devices().deviceAt(entry->hostIndex).saveState("chunk") == early,
          "fresh Session rehydrates actual archived plugin bytes");
    std::int64_t newer = 0;
    for (const auto &branch : h.branches())
        if (!branch.isCurrent)
            newer = branch.id;
    require(newer != 0, "late branch preserved");
    check(h.switchToBranch(newer, prepared).ok && rows(*p.store, "state_blobs") == 2,
          "return to later branch keeps the shared resource pool");
    Project target;
    const auto base = History::restoreReplayBase(*p.store, *target.store);
    check(base.ok && rows(*target.store, "state_blobs") == 2,
          "replay baseline transfers resources needed by retained steps");
    SQLite::Statement corrupt(p.store->db(),
                              "UPDATE state_blobs SET data=X'FF',size_bytes=1 WHERE hash_blake3=?");
    corrupt.bind(1, first);
    corrupt.exec();
    const auto corrupted = p.digest();
    const auto currentHead = h.head();
    const auto refusedCollision = h.revertToSnapshot(point.id, 4, prepared);
    check(!refusedCollision.ok && p.digest() == corrupted && h.head() == currentHead,
          "an existing pool hash with different bytes refuses stored restore atomically");
}
void archivedMedia() {
    namespace fs = std::filesystem;
    Project p;
    History history(*p.store);
    fs::create_directories(p.folder.path() / "external");
    const auto source = p.folder.path() / "external/asset.bin";
    {
        std::ofstream output(source, std::ios::binary);
        output << "stored-only media bytes";
    }
    const auto imported = media::importMedia(*p.store, source, 10, 1);
    require(imported.ok, imported.error);
    const auto named = history.takeSnapshot("Media exists", 1, 0);
    require(named.ok, named.error);
    p.commit("media.unlink", {{"id", 10}});
    for (int i = 0; i < 6; ++i)
        p.name(std::to_string(i));
    require(history.setUndoRetentionPolicy(budget(2)).ok, "archived media compaction");
    check(rows(*p.store, "media_files") == 0 &&
              p.store->db()
                      .execAndGet("SELECT count(*) FROM ops WHERE op_type LIKE 'media.%'")
                      .getInt() == 0,
          "media fixture survives only in an archived state");
    const auto digest = p.digest();
    const auto hash = history.listSnapshots().front().storedStateHash;
    fs::create_directories(p.folder.path() / "copy/deep");
    const auto path = p.folder.path() / "copy/deep/Copy.adi";
    const auto copied = p.store->saveCopy(path, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo);
    require(copied.ok, copied.error);
    check(p.digest() == digest && history.listSnapshots().front().storedStateHash == hash,
          "Save Copy relocation leaves original stored roots unchanged");
    StoreError error{};
    auto copy = Store::open(path, error);
    require(copy != nullptr, toString(error));
    const auto resolves = [&](Store &store) {
        std::string why;
        const auto resolved =
            media::resolveMedia(media::projectFolder(store), media::mediaRow(store.db(), 10), why);
        return !resolved.empty() && fs::is_regular_file(resolved);
    };
    check(History(*copy).revertToSnapshot(named.id, 2, prepared).ok && resolves(*copy),
          "copy restores and resolves media absent from current rows and all "
          "retained ops");
    copy.reset();
    const auto zip = p.folder.path() / "Stored.zip";
    const auto exported = p.store->collectAndExport(zip, true);
    require(exported.ok, exported.error);
    const auto extracted = p.folder.path() / "extracted";
    {
        ZipReader archive(zip);
        require(archive.extract(extracted), "extract stored-only archive");
    }
    fs::path extractedProject;
    for (const auto &file : fs::recursive_directory_iterator(extracted))
        if (file.path().extension() == ".adi")
            extractedProject = file.path();
    require(!extractedProject.empty(), "exported project exists");
    auto exportedStore = Store::open(extractedProject, error);
    require(exportedStore != nullptr, toString(error));
    fs::remove(source);
    check(History(*exportedStore).revertToSnapshot(named.id, 3, prepared).ok &&
              resolves(*exportedStore),
          "export contains and resolves archived-only media after its original "
          "is removed");
    exportedStore.reset();
    // Collection needs the source again, and must make stored-only bytes local.
    {
        std::ofstream output(source, std::ios::binary);
        output << "stored-only media bytes";
    }
    const auto collected = p.store->collectAllAndSave();
    require(collected.ok, collected.error);
    fs::remove(source);
    check(history.revertToSnapshot(named.id, 4, prepared).ok && resolves(*p.store),
          "Collect All includes immutable saved roots and rebases their media");
    check(checkProject(*p.store).clean(),
          "relocated archived roots retain consistent hashes and metadata");
}
void incompleteAnchor() {
    Project p;
    const auto batch = OpJournal(*p.store).commit(
        std::vector<OpRequest>{request("project.setName", {{"name", "one"}}),
                               request("project.setName", {{"name", "two"}})});
    require(batch.ok, batch.error);
    History h(*p.store);
    const auto point = h.takeSnapshot("Whole batch", 1, 0);
    require(point.ok, point.error);
    Project target;
    const auto targetDigest = target.digest();
    check(!History::restoreStoredSnapshot(*p.store, point.id, *target.store).ok &&
              target.digest() == targetDigest,
          "a snapshot still in stepwise history is not mistaken for an archived baseline");
    SQLite::Statement split(p.store->db(), "UPDATE history_snapshots SET op_seq=? WHERE id=?");
    split.bind(1, batch.seqs.front());
    split.bind(2, point.id);
    split.exec();
    for (int i = 3; i <= 7; ++i)
        p.name(std::to_string(i));
    const auto before = p.digest();
    const auto count = OpJournal(*p.store).count();
    const auto result = h.setUndoRetentionPolicy(budget(2));
    check(!result.ok && p.digest() == before && OpJournal(*p.store).count() == count &&
              rows(*p.store, "history_roots") == 0,
          "a corrupt snapshot splitting a transaction refuses compaction before graph changes");
}

void legacyCheckpoint() {
    Project p;
    p.name("1");
    p.name("2");
    const auto snapshot = History(*p.store).takeSnapshot("Legacy base", 1, 0);
    require(snapshot.ok, snapshot.error);
    p.name("3");
    p.name("4");
    auto state = history_detail::checkpointAt(*p.store, 2);
    state["schema_minor"] = 20;
    // A 1.20 writer knew no table a later minor added, in its file or in its
    // checkpoint. Named by the migration table (tablesAddedAfter), never by a
    // literal list: a list of "the 1.21 tables" stops describing a 1.20 file
    // the day a later minor adds one, and the upgrade then meets a table that
    // already exists and refuses the file (1.22, routing_key_taps).
    const auto later = tablesAddedAfter(20);
    Payload known = Payload::array();
    for (const auto &table : state.at("tables"))
        if (std::find(later.begin(), later.end(), table.at("name").get<std::string>()) == later.end())
            known.push_back(table);
    state["tables"] = std::move(known);
    dropLaterMarkers(state, 1020);
    const auto bytes = encodePayload(state);
    {
        SQLite::Transaction transaction(p.store->db());
        p.store->db().exec("UPDATE ops SET parent_seq=NULL,inverse=NULL,sel_before=NULL WHERE "
                           "seq=2; DELETE FROM ops WHERE seq<2");
        SQLite::Statement insert(p.store->db(),
                                 "INSERT INTO history_checkpoint(id,base_seq,state) VALUES(1,2,?)");
        insert.bind(1, bytes.data(), static_cast<int>(bytes.size()));
        insert.exec();
        const auto hash = history_detail::storeCheckpointContent(p.store->db(), state);
        SQLite::Statement content(
            p.store->db(), "INSERT INTO history_checkpoint_content(id,state_hash) VALUES(1,?)");
        content.bind(1, hash);
        content.exec();
        transaction.commit();
    }
    const auto path = p.store->path();
    p.store.reset();
    {
        SQLite::Database db(path.string(), SQLite::OPEN_READWRITE);
        // Every object a later minor added, triggers on older tables included.
        test::dropObjectsAddedAfter(db, 20);
        db.exec("PRAGMA user_version=1020; UPDATE adi_meta SET value='20' WHERE key='schema_minor'");
    }
    StoreError error{};
    p.store = Store::open(path, error);
    require(p.store != nullptr, toString(error));
    check(p.store->schemaMinor() == kSchemaMinor && p.store->upgradedFromMinor() == 20 &&
              rows(*p.store, "history_roots") == 0,
          "real legacy checkpoint file upgrades additively without inventing archived states");
    for (int i = 5; i <= 9; ++i)
        p.name(std::to_string(i));
    History h(*p.store);
    const auto cap = h.setUndoRetentionPolicy(budget(2));
    check(cap.ok && !cap.protectedHistory && cap.baseSeq == 8 && cap.transactions == 1,
          "legacy checkpoint prefix converts to independent roots during the next cap");
    check(h.revertToSnapshot(snapshot.id, 2, prepared).ok && p.name() == "2" && !h.canUndo(),
          "legacy named base remains restorable after compaction passes it");
    check(warpMarkers(*p.store) == 1 && routingMarkers(*p.store) == 1 &&
              !p.store->essentialExtensionProblem(1028).empty() && !p.store->essentialExtensionProblem(1030).empty(),
          "a 1.31 song restored to a 1.20 state keeps the clip-warp and track-routing markers, so a 1.28 or "
          "1.30 reader still refuses it");
    const auto hash = h.listSnapshots().front().storedStateHash;
    require(hash.has_value(), "legacy point converted");
    const auto normalized = history_detail::readCheckpointContent(p.store->db(), *hash);
    check(normalized.at("schema_minor") == kSchemaMinor && checkProject(*p.store).clean(),
          "restored legacy image is normalized and versioned for the current schema's semantics");
}

// Every path that restores a stored state (a named version, a stored root,
// a kept Redo line, a replay base) ends in installCheckpoint. A state saved
// by 1.28 has no clip-warp marker; the 1.30 song keeps it all the same.
void olderStateKeepsWarpMarker() {
    Project p;
    p.name("before");
    require(warpMarkers(*p.store) == 1, "a new 1.30 song carries the clip-warp marker");
    auto state = history_detail::checkpointState(*p.store);
    restoreAs28(*p.store, state);
    check(p.name() == "before" && warpMarkers(*p.store) == 1 &&
              !p.store->essentialExtensionProblem(1028).empty() && checkProject(*p.store).clean(),
          "a 1.28 state restored into a 1.30 song leaves the clip-warp marker in place");
    check(routingMarkers(*p.store) == 1, "and the 1.31 song keeps its track-routing marker under -1031");
}

// A state saved by 1.30 has no track-routing marker; the 1.31 song keeps it.
void olderStateKeepsRoutingMarker() {
    Project p;
    p.name("before");
    require(routingMarkers(*p.store) == 1, "a new 1.31 song carries the track-routing marker under -1031");
    restoreAs(*p.store, history_detail::checkpointState(*p.store), 30);
    check(p.name() == "before" && routingMarkers(*p.store) == 1 && warpMarkers(*p.store) == 1 &&
              p.store->essentialExtensionProblem(1030).find("org.adidaw.track-routing/audio_io") != std::string::npos &&
              p.store->essentialExtensionProblem().empty() && checkProject(*p.store).clean(),
          "a 1.30 state restored into a 1.31 song leaves the track-routing marker in place, so a 1.30 reader "
          "still refuses it");
}

// The marker a restored older state gets back is written outside the op
// log. It must not take an id that the edits around that state put a row
// back under: here the Undo of a delete after a stored root is installed.
// A 1.28 state lacks both markers, a 1.30 state the track-routing marker.
void olderStateKeepsUndoIds(int minor) {
    Project p;
    auto &db = p.store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'midi','Keys');"
            "INSERT INTO mixer_strip(track_id) VALUES(11);"
            "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(21,11,'midi','A',0,960),"
            "(22,11,'midi','B',960,960);"
            "INSERT INTO extensions(ns,key,scope_kind,scope_id,mime,data) VALUES"
            "('org.adidaw.clip-scale','last-local-scale','clip',21,'application/json',"
            "CAST('{\"mask\":2741,\"root\":2,\"scale\":\"Major\"}' AS BLOB)),"
            "('org.adidaw.clip-scale','last-local-scale','clip',22,'application/json',"
            "CAST('{\"mask\":2741,\"root\":4,\"scale\":\"Major\"}' AS BLOB))");
    const auto freed = db.execAndGet("SELECT id FROM extensions WHERE scope_id=22").getInt64();
    check(freed == 2 && db.execAndGet("SELECT id FROM extensions WHERE scope_id=21").getInt64() == 1,
          "the two remembered scales get ids 1 and 2, as in a 1.28 song: the marker leaves max(id)+1 alone");
    p.commit("clip.delete", {{"id", 22}});
    // The stored root of the song after the delete, as 1.`minor` saved it.
    auto state = history_detail::checkpointState(*p.store);
    restoreAs(*p.store, state, minor);
    const auto at = "1." + std::to_string(minor) + ": ";
    check(warpMarkers(*p.store) == 1 && routingMarkers(*p.store) == 1 &&
              db.execAndGet("SELECT count(*) FROM extensions WHERE id=" + std::to_string(freed)).getInt() == 0,
          at + "the restored state gets its markers back, and not under the id the delete freed");
    History history(*p.store);
    const auto undone = history.undo();
    check(undone.ok && rows(*p.store, "clips") == 2 &&
              db.execAndGet("SELECT scope_id FROM extensions WHERE id=" + std::to_string(freed)).getInt64() == 22,
          at + "Undo of the delete puts clip B and its remembered scale back under their ids: " + undone.error);
    check(warpMarkers(*p.store) == 1 && routingMarkers(*p.store) == 1 && checkProject(*p.store).clean(),
          at + "the markers stay and the song checks clean");
}

// Redo of an edit recorded before the restore names the extension id the
// edit before it got from SQLite (max(id)+1). The marker the restore puts
// back must not change that id. Here a 1.28 song with no extension row sets
// the loop (id 1) and inserts silence (naming id 1); both are undone, the
// 1.28 state is restored into the 1.31 song, and both are redone. A 1.30
// song holds only its Warp marker at 0, so its loop row gets id 1 too.
void olderStateKeepsRedoIds(int minor) {
    Project p;
    auto &db = p.store->db();
    // A 1.28 song holds no marker, a 1.30 song only the clip-warp marker.
    db.exec(minor < 30 ? "DELETE FROM extensions" : "DELETE FROM extensions WHERE ns<>'org.adidaw.clip-warp'");
    const auto at = "1." + std::to_string(minor) + ": ";
    p.commit("arranger.setLoopRange", {{"start", 0}, {"end", 7680}});
    require(db.execAndGet("SELECT max(id) FROM extensions").getInt64() == 1, at + "the loop row gets id 1");
    const auto silence = clip_edit::prepareInsertSilence(*p.store, 0, 1920, 48000);
    require(silence.ok && clip_edit::commitPrepared(*p.store, silence).ok, "Insert Silence moves the loop");
    History history(*p.store);
    require(history.undo().ok && history.undo().ok && rows(*p.store, "extensions") == (minor < 30 ? 0 : 1),
            at + "both edits are undone, and the song has no extension row but its own marker");
    restoreAs(*p.store, history_detail::checkpointState(*p.store), minor);
    check(warpMarkers(*p.store) == 1 && routingMarkers(*p.store) == 1,
          at + "the restored state gets its markers back");
    const auto loop = history.redo();
    check(loop.ok && arranger_loop::loopRow(db) && arranger_loop::loopRow(db)->at("id") == 1,
          at + "Redo sets the loop again under id 1: " + loop.error);
    const auto again = history.redo();
    const auto moved = arranger_loop::loopRow(db);
    const auto region = moved ? arranger_loop::parseLoopData(*moved) : std::nullopt;
    check(again.ok && region && region->at("start") == 1920,
          at + "Redo of the Insert Silence finds the loop row it names: " + again.error);
    check(warpMarkers(*p.store) == 1 && routingMarkers(*p.store) == 1 && checkProject(*p.store).clean(),
          at + "the markers stay and the song checks clean");
}

void corruptionRollback() {
    Project p;
    History h(*p.store);
    p.name("saved");
    const auto snapshot = h.takeSnapshot("Saved", 1, 0);
    require(snapshot.ok, snapshot.error);
    for (int i = 0; i < 6; ++i)
        p.name(std::to_string(i));
    require(h.setUndoRetentionPolicy(budget(2)).ok, "corruption cap");
    const auto point = h.listSnapshots().front();
    require(point.storedStateHash.has_value(), "stored corruption point");
    Project empty;
    const auto emptyDigest = empty.digest();
    const auto absent = History::restoreStoredSnapshot(*p.store, 999999, *empty.store);
    check(!absent.ok && empty.digest() == emptyDigest && OpJournal(*empty.store).count() == 0,
          "missing snapshot cannot alter an open target");
    const auto before = p.digest();
    const auto head = h.head();
    const auto count = OpJournal(*p.store).count();
    p.store->db().exec("UPDATE history_state_manifests SET data=X'00' WHERE hash='" +
                       *point.storedStateHash + "'");
    const auto failed = h.revertToSnapshot(snapshot.id, 2, prepared);
    check(!failed.ok && p.digest() == before && h.head() == head &&
              OpJournal(*p.store).count() == count,
          "tampered stored content refuses restore with complete state/head "
          "rollback");
    check(!checkProject(*p.store).clean(),
          "integrity checking verifies stored state hashes beyond current "
          "baseline");
    Project failure;
    History owned(*failure.store);
    failure.name("named");
    const auto anchor = owned.takeSnapshot("Named", 1, 0);
    require(anchor.ok, anchor.error);
    failure.name("2");
    failure.name("3");
    failure.store->db().exec(
        "CREATE TRIGGER refuse_root BEFORE INSERT ON history_roots BEGIN SELECT "
        "RAISE(ABORT,'stored-root failure'); END");
    const auto changes = failure.digest();
    const auto rowsBefore = OpJournal(*failure.store).count();
    const auto cap = owned.setUndoRetentionPolicy(budget(2));
    check(!cap.ok && failure.digest() == changes &&
              OpJournal(*failure.store).count() == rowsBefore &&
              rows(*failure.store, "history_roots") == 0 &&
              rows(*failure.store, "history_state_rows") == 0,
          "failed stored-root publication rolls back capture objects, graph and "
          "pruning");
}

// A compaction that captures a point on another stored baseline moves there
// inside a rolled-back savepoint, and that move turns defer_foreign_keys on.
// The flag must not outlive the probe: the rest of the edit's commit
// (beforeCommit, freeze validation, applied delivery) keeps immediate FK
// checks. Found by an outside review; the scenario reaches it at edit 12.
void foreignKeysStayImmediate() {
    Project project;
    History history(*project.store);
    int edits = 0, deferredAt = 0, immediateRaised = 0;
    auto edit = [&] {
        CommitOptions options;
        options.beforeCommit = [&](SQLite::Database &db, std::int64_t, std::string &) {
            if (db.execAndGet("PRAGMA defer_foreign_keys").getInt() != 0 && !deferredAt)
                deferredAt = edits;
            db.exec("SAVEPOINT fk_probe");
            try {
                db.exec("UPDATE ops SET parent_seq=987654321 WHERE seq=(SELECT MAX(seq) FROM ops)");
            } catch (const SQLite::Exception &) {
                ++immediateRaised;
            }
            db.exec("ROLLBACK TO fk_probe");
            db.exec("RELEASE fk_probe");
            return true;
        };
        ++edits;
        auto op = request("project.setName", {{"name", "e" + std::to_string(edits)}});
        require(OpJournal(*project.store).commit({&op, 1}, options).ok, "edit commits");
    };
    for (int i = 0; i < 5; ++i)
        edit();
    for (int i = 0; i < 3; ++i)
        require(history.undo().ok, "undo to the branch point");
    for (int i = 0; i < 5; ++i)
        edit();
    require(history.setUndoRetentionPolicy(budget(8)).ok, "first compaction keeps two baselines");
    require(rows(*project.store, "history_roots") >= 2, "the dead line keeps its own baseline");
    for (int i = 0; i < 4; ++i)
        edit();
    check(deferredAt == 0, "no edit's commit runs with deferred foreign keys (first at edit " +
                               std::to_string(deferredAt) + ")");
    check(immediateRaised == edits, "an FK-violating statement is refused at once in every commit (" +
                                        std::to_string(immediateRaised) + " of " + std::to_string(edits) + ")");
}

// SC-170 (DF-E143): compacting the open project file reclaims freed pages on disk after
// plug-in state churn (200 preset changes) and after lowering the cap or running deferred
// History::compactUndo(), without failing or stalling when a concurrent reader is open.
void projectFileCompactsAfterPresetChurn() {
    const auto device = [](Project &p) {
        p.store->db().exec(
            "INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main'),(10,'audio','Sampler'); INSERT "
            "INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','history.sampler','Sampler','instrument'); "
            "INSERT INTO device_chains(id,track_id) VALUES(10,10); INSERT "
            "INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,10,0,1,'Sampler')");
    };
    const auto makeBlob = [](int preset, std::size_t size) {
        std::vector<std::uint8_t> bytes(size);
        std::uint64_t x = static_cast<std::uint64_t>(preset + 1) * std::uint64_t{0x9e3779b97f4a7c15ULL};
        for (auto &b : bytes) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            b = static_cast<std::uint8_t>((x * std::uint64_t{0x2545f4914f6cdd1dULL}) >> 56);
        }
        return bytes;
    };
    const auto changePreset = [&](Project &p, int preset, std::size_t size) {
        p.commit("device.loadState",
                 {{"dev", 1}, {"role", "chunk"}, {"hash", blob(p, makeBlob(preset, size))}, {"hint", "preset"}});
    };
    const auto diskFootprint = [](const std::filesystem::path &file) {
        std::error_code ec;
        std::uint64_t total = std::filesystem::file_size(file, ec);
        auto wal = file;
        wal += "-wal";
        if (std::filesystem::exists(wal, ec))
            total += std::filesystem::file_size(wal, ec);
        return total;
    };
    const auto songState = [](Project &p) {
        SQLite::Statement q(p.store->db(),
                            "SELECT COUNT(*) FROM plugin_state s JOIN state_blobs b ON b.hash_blake3=s.state_hash "
                            "WHERE s.device_id=1 AND s.stream_role='chunk'");
        return q.executeStep() && q.getColumn(0).getInt() == 1;
    };

    // (1) SC-170's 200 preset changes under a 200 kB cap: total file size on disk stays bounded.
    {
        Project p;
        device(p);
        History h(*p.store);
        UndoRetentionPolicy cap;
        cap.maxBytes = 200000;
        require(h.setUndoRetentionPolicy(cap).ok, "SC-170 file size: set 200 kB cap");
        for (int preset = 0; preset < 200; ++preset)
            changePreset(p, preset, 32768);
        const auto fileBytes = std::filesystem::file_size(p.store->path());
        const auto totalBytes = diskFootprint(p.store->path());
        const auto freelist = p.store->db().execAndGet("PRAGMA freelist_count").getInt64();
        check(fileBytes < 1000000 && totalBytes < 6000000,
              "SC-170: 200 preset changes of 32 kB keep the project file bounded on disk via page reuse (file=" +
                  std::to_string(fileBytes) + ", total=" + std::to_string(totalBytes) +
                  ", freelist=" + std::to_string(freelist) + ")");
        check(p.store->db().execAndGet("PRAGMA integrity_check").getString() == "ok" && songState(p) &&
                  h.undo().ok && songState(p),
              "SC-170: project stays intact and undoable after 200 preset changes");
    }

    // (2) Growing past 8 MB, then lowering the cap while stopped (>= 25% and >= 4 MiB free) shrinks the open file.
    {
        Project p;
        device(p);
        History h(*p.store);
        p.store->deferHistoryCompaction(true);
        UndoRetentionPolicy generous;
        generous.maxBytes = 20000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 shrink: generous cap");
        for (int preset = 0; preset < 18; ++preset)
            changePreset(p, preset, 512 * 1024);
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const auto beforeSize = std::filesystem::file_size(p.store->path());
        require(beforeSize > 8000000, "SC-170 shrink: file grew past 8 MB before compaction");

        UndoRetentionPolicy tight;
        tight.maxBytes = 100000;
        const auto lowered = h.setUndoRetentionPolicy(tight);
        const auto afterSize = std::filesystem::file_size(p.store->path());
        const auto afterWal = diskFootprint(p.store->path()) - afterSize;
        const auto freelist = p.store->db().execAndGet("PRAGMA freelist_count").getInt64();
        check(lowered.ok && afterSize < beforeSize / 2 && freelist == 0 && afterWal == 0,
              "SC-170: lowering the cap compacts the open project file on disk (before=" +
                  std::to_string(beforeSize) + ", after=" + std::to_string(afterSize) +
                  ", wal=" + std::to_string(afterWal) + ", freelist=" + std::to_string(freelist) + ")");
        check(sqlite3_limit(p.store->db().getHandle(), SQLITE_LIMIT_ATTACHED, -1) == 0,
              "SC-170: SQLITE_LIMIT_ATTACHED hardening stays 0 after compaction");
        check(p.store->db().execAndGet("PRAGMA integrity_check").getString() == "ok" && h.undo().ok && songState(p),
              "SC-170: compacted file passes integrity_check and keeps Undo working");
        // Verify the file reopens cleanly from disk.
        const auto path = p.store->path();
        p.store.reset();
        StoreError openErr{};
        auto reopened = Store::open(path, openErr);
        check(reopened != nullptr && reopened->db().execAndGet("PRAGMA integrity_check").getString() == "ok",
              "SC-170: compacted project reopens cleanly from disk");
    }

    // (3) Concurrent reader holding a WAL snapshot: lowering the cap still prunes without failing or stalling,
    // and closing the song (or re-applying the limit once the reader finishes) shrinks the file.
    {
        Project p;
        device(p);
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 20000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 reader: generous cap");
        for (int preset = 0; preset < 18; ++preset)
            changePreset(p, preset, 512 * 1024);
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const auto beforeSize = std::filesystem::file_size(p.store->path());
        require(beforeSize > 8000000, "SC-170 reader: file grew past 8 MB");

        SQLite::Database reader(p.store->path().string(), SQLite::OPEN_READONLY);
        reader.exec("BEGIN DEFERRED");
        (void)reader.execAndGet("SELECT COUNT(*) FROM project").getInt();

        UndoRetentionPolicy tight;
        tight.maxBytes = 100000;
        const auto whilePinned = h.setUndoRetentionPolicy(tight);
        check(whilePinned.ok && rows(*p.store, "state_blobs") <= 5,
              "SC-170: compaction still prunes and succeeds while a concurrent reader holds a snapshot");

        reader.exec("COMMIT");
        const auto afterRelease = h.setUndoRetentionPolicy(tight);
        const auto afterSize = std::filesystem::file_size(p.store->path());
        const auto freelist = p.store->db().execAndGet("PRAGMA freelist_count").getInt64();
        check(afterRelease.ok && afterSize < beforeSize / 2 && freelist == 0,
              "SC-170: re-applying limit once reader finishes reclaims freed pages (before=" +
                  std::to_string(beforeSize) + ", after=" + std::to_string(afterSize) +
                  ", freelist=" + std::to_string(freelist) + ")");
    }
}


// SC-170 power-loss / crash-kill proof: kill a child process with _Exit(99) strictly inside
// VACUUM (armed via sqlite3_trace_v2 when SQLite begins executing VACUUM) across multiple VM
// step offsets and in both WAL and DELETE journal modes, then verify Store::open, integrity,
// foreign keys, exact song digest, Undo, and a clean follow-up compaction.
int runCrashVacuumChild(const std::filesystem::path &path, int vmSteps, bool deleteJournal, bool killCheckpoint) {
    StoreError err{};
    auto store = Store::open(path, err);
    if (!store) return 2;
    auto &db = store->db();
    if (deleteJournal)
        db.exec("PRAGMA journal_mode = DELETE");
    auto *handle = db.getHandle();
    struct KillConfig {
        sqlite3 *dbHandle;
        int steps;
        bool onCheckpoint;
    } cfg{handle, vmSteps, killCheckpoint};
    sqlite3_trace_v2(
        handle, SQLITE_TRACE_STMT,
        [](unsigned, void *ctx, void *, void *x) -> int {
            const auto *c = static_cast<const KillConfig *>(ctx);
            const auto *sql = static_cast<const char *>(x);
            if (!sql) return 0;
            const bool match = c->onCheckpoint
                                   ? (std::strstr(sql, "wal_checkpoint") != nullptr)
                                   : (std::strcmp(sql, "VACUUM") == 0);
            if (match) {
                sqlite3_progress_handler(
                    c->dbHandle, c->steps,
                    [](void *) -> int { std::_Exit(99); },
                    nullptr);
            }
            return 0;
        },
        &cfg);
    UndoRetentionPolicy tight;
    tight.maxBytes = 100000;
    (void)History(*store).setUndoRetentionPolicy(tight);
    return 0;
}

int spawnCrashChild(const char *selfPath, const std::filesystem::path &dbPath, int vmSteps,
                    bool deleteJournal, bool killCheckpoint) {
    const std::string pathArg = dbPath.string();
    const std::string stepsArg = std::to_string(vmSteps);
    const std::string modeArg = deleteJournal ? "delete" : "wal";
    const std::string stageArg = killCheckpoint ? "checkpoint" : "vacuum";
#if defined(_WIN32)
    const char *args[] = {selfPath, "--sc170-crash-vacuum", pathArg.c_str(), stepsArg.c_str(),
                          modeArg.c_str(), stageArg.c_str(), nullptr};
    return static_cast<int>(_spawnv(_P_WAIT, selfPath, args));
#else
    std::fflush(nullptr);
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        char *args[] = {const_cast<char *>(selfPath), const_cast<char *>("--sc170-crash-vacuum"),
                        const_cast<char *>(pathArg.c_str()), const_cast<char *>(stepsArg.c_str()),
                        const_cast<char *>(modeArg.c_str()), const_cast<char *>(stageArg.c_str()), nullptr};
        execv(selfPath, args);
        std::_Exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
#endif
}


void projectFileCompactionPolicyAndReuse() {
    const auto device = [](Project &p) {
        p.store->db().exec(
            "INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main'),(10,'audio','Sampler'); INSERT "
            "INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','history.sampler','Sampler','instrument'); "
            "INSERT INTO device_chains(id,track_id) VALUES(10,10); INSERT "
            "INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,10,0,1,'Sampler')");
    };
    const auto makeBlob = [](int preset, std::size_t size) {
        std::vector<std::uint8_t> bytes(size);
        std::uint64_t x = static_cast<std::uint64_t>(preset + 1) * std::uint64_t{0x9e3779b97f4a7c15ULL};
        for (std::size_t i = 0; i < size; i += 8) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            const std::uint64_t v = x * std::uint64_t{0x2545f4914f6cdd1dULL};
            const std::size_t n = std::min<std::size_t>(8, size - i);
            std::memcpy(bytes.data() + i, &v, n);
        }
        return bytes;
    };
    const auto changePreset = [&](Project &p, int preset, std::size_t size) {
        p.commit("device.loadState",
                 {{"dev", 1}, {"role", "chunk"}, {"hash", blob(p, makeBlob(preset, size))}, {"hint", "preset"}});
    };
    const auto countVacuums = [](Store &store, int &counter) {
        sqlite3_trace_v2(
            store.db().getHandle(), SQLITE_TRACE_STMT,
            [](unsigned, void *ctx, void *, void *x) -> int {
                if (x && std::strcmp(static_cast<const char *>(x), "VACUUM") == 0)
                    ++(*static_cast<int *>(ctx));
                return 0;
            },
            &counter);
    };

    // Rule A1: >= 25% free but < 4 MiB free -> never rewrites the file (neither on cap change nor on close).
    {
        Project p;
        device(p);
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 10000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 rule A1: generous cap");
        for (int i = 0; i < 60; ++i)
            changePreset(p, i, 32768);
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        int vacuums = 0;
        countVacuums(*p.store, vacuums);
        UndoRetentionPolicy tight;
        tight.maxBytes = 100000;
        const auto r = h.setUndoRetentionPolicy(tight);
        const int vacuumsAfterCap = vacuums;
        p.store.reset();
        check(r.ok && vacuumsAfterCap == 0 && vacuums == 0,
              "SC-170 rule A1: >=25% free but <4 MiB free does not VACUUM on cap change or close (cap=" +
                  std::to_string(vacuumsAfterCap) + ", close=" + std::to_string(vacuums) + ")");
    }

    // Rule A2: >= 4 MiB free but < 25% of the file -> never rewrites the file (neither on cap change nor on close).
    {
        Project p;
        device(p);
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 50000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 rule A2: generous cap");
        for (int i = 0; i < 64; ++i)
            changePreset(p, 1000 + i, 512 * 1024);
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        int vacuums = 0;
        countVacuums(*p.store, vacuums);
        UndoRetentionPolicy slightlyLower;
        slightlyLower.maxBytes = 29000000; // 90% low-water = 26.1 MB -> frees ~7.4 MiB (>= 4 MiB) out of ~33.5 MiB (~22% < 25%)
        const auto r = h.setUndoRetentionPolicy(slightlyLower);
        const auto freelistBytes = p.store->db().execAndGet("PRAGMA freelist_count").getInt64() *
                                   p.store->db().execAndGet("PRAGMA page_size").getInt64();
        const auto totalBytes = p.store->db().execAndGet("PRAGMA page_count").getInt64() *
                                p.store->db().execAndGet("PRAGMA page_size").getInt64();
        const int vacuumsAfterCap = vacuums;
        p.store.reset();
        check(r.ok && freelistBytes >= 4 * 1024 * 1024 && freelistBytes * 4 < totalBytes &&
                  vacuumsAfterCap == 0 && vacuums == 0,
              "SC-170 rule A2: >=4 MiB free but <25% of file does not VACUUM (free=" +
                  std::to_string(freelistBytes) + ", total=" + std::to_string(totalBytes) +
                  ", cap=" + std::to_string(vacuumsAfterCap) + ", close=" + std::to_string(vacuums) + ")");
    }

    // Rule B1 & B2: never VACUUM inside an edit (OpJournal::commit) or quiet History::compactUndo(),
    // even when > 4 MiB and > 25% of the file are freed.
    {
        Project p;
        device(p);
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 20000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 rule B1: generous cap");
        for (int i = 0; i < 18; ++i)
            changePreset(p, 2000 + i, 512 * 1024);
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        // Lower stored cap directly so the next edit itself trims ~9 MiB (> 4 MiB & > 25%) inside commit().
        p.store->db().exec("UPDATE adi_meta SET value='200000' WHERE key='history.undo.max_bytes'");
        int vacuums = 0;
        countVacuums(*p.store, vacuums);
        changePreset(p, 2099, 512 * 1024);
        check(vacuums == 0 && rows(*p.store, "state_blobs") <= 5,
              "SC-170 rule B1: OpJournal::commit never runs VACUUM even when freeing >4 MiB and >25% (vacuums=" +
                  std::to_string(vacuums) + ")");
    }
    {
        Project p;
        device(p);
        p.store->deferHistoryCompaction(true);
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 20000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 rule B2: generous cap");
        for (int i = 0; i < 18; ++i)
            changePreset(p, 3000 + i, 512 * 1024);
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        p.store->db().exec("UPDATE adi_meta SET value='200000' WHERE key='history.undo.max_bytes'");
        int vacuums = 0;
        countVacuums(*p.store, vacuums);
        const auto qr = h.compactUndo();
        check(qr.ok && vacuums == 0 && rows(*p.store, "state_blobs") <= 5,
              "SC-170 rule B2: quiet History::compactUndo never runs VACUUM even when freeing >4 MiB and >25% (vacuums=" +
                  std::to_string(vacuums) + ")");
    }

    // Rule B3: 500 edits at the limit with 0 VACUUMs — SQLite page reuse keeps the file bounded.
    // Using a 3 MB cap with 32 KiB edits means each 10% low-water trim frees ~300 KiB (>= 256 KiB),
    // which used to trigger dozens of whole-file VACUUMs; with SQLite page reuse, 0 VACUUMs run
    // across 500 edits (~16 MB written) and the file size stays flat near the 3 MB cap.
    {
        Project p;
        device(p);
        p.store->deferHistoryCompaction(true);
        History h(*p.store);
        UndoRetentionPolicy cap;
        cap.maxBytes = 3000000;
        require(h.setUndoRetentionPolicy(cap).ok, "SC-170 rule B3: set 3 MB cap");
        int vacuums = 0;
        countVacuums(*p.store, vacuums);
        std::uint64_t sizeAt120 = 0;
        for (int i = 0; i < 500; ++i) {
            changePreset(p, 4000 + i, 32768);
            require(h.compactUndo().ok, "SC-170 rule B3: compactUndo");
            if (i == 119) {
                (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
                sizeAt120 = std::filesystem::file_size(p.store->path());
            }
        }
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const auto sizeAt500 = std::filesystem::file_size(p.store->path());
        check(vacuums == 0 && sizeAt500 < 5000000 && sizeAt500 <= sizeAt120 + 512 * 1024,
              "SC-170 rule B3: 500 edits at the limit run 0 VACUUMs and SQLite page reuse keeps file bounded (vacuums=" +
                  std::to_string(vacuums) + ", at120=" + std::to_string(sizeAt120) +
                  ", at500=" + std::to_string(sizeAt500) + ")");
        check(p.store->db().execAndGet("PRAGMA integrity_check").getString() == "ok" && h.undo().ok,
              "SC-170 rule B3: project remains intact and undoable after 500 edits at the limit");
    }

    // Rule C: closing the song (Store::close / ~Store) compacts when >= 25% and >= 4 MiB are free,
    // both in local WAL mode and in DELETE journal mode.
    for (const bool deleteMode : {false, true}) {
        Project p;
        device(p);
        if (deleteMode)
            p.store->db().exec("PRAGMA journal_mode = DELETE");
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 20000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 rule C: generous cap");
        for (int i = 0; i < 18; ++i)
            changePreset(p, (deleteMode ? 6000 : 5000) + i, 512 * 1024);
        if (!deleteMode)
            (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const auto beforeSize = std::filesystem::file_size(p.store->path());
        require(beforeSize > 8000000, "SC-170 rule C: song grew past 8 MB");
        // Prune rows via quiet compactUndo() (0 VACUUMs), leaving ~9 MiB of free pages waiting for close.
        p.store->db().exec("UPDATE adi_meta SET value='200000' WHERE key='history.undo.max_bytes'");
        int totalVacuums = 0;
        countVacuums(*p.store, totalVacuums);
        require(h.compactUndo().ok, "SC-170 rule C: quiet prune before close");
        const int openVacuums = totalVacuums;
        const auto beforeClose = std::filesystem::file_size(p.store->path());
        const auto dbPath = p.store->path();
        p.store.reset();
        const int closeVacuums = totalVacuums - openVacuums;
        const auto afterClose = std::filesystem::file_size(dbPath);
        StoreError openErr{};
        auto reopened = Store::open(dbPath, openErr);
        const auto freelist = reopened ? reopened->db().execAndGet("PRAGMA freelist_count").getInt64() : -1;
        check(reopened != nullptr && openVacuums == 0 && closeVacuums == 1 && beforeClose > 8000000 &&
                  afterClose < beforeSize / 2 && freelist == 0 &&
                  reopened->db().execAndGet("PRAGMA integrity_check").getString() == "ok" &&
                  History(*reopened).undo().ok,
              std::string("SC-170 rule C (") + (deleteMode ? "DELETE" : "WAL") +
                  "): closing song compacts >=25% & >=4 MiB free pages (openVac=" + std::to_string(openVacuums) +
                  ", closeVac=" + std::to_string(closeVacuums) +
                  ", beforeClose=" + std::to_string(beforeClose) +
                  ", afterClose=" + std::to_string(afterClose) + ", freelist=" + std::to_string(freelist) + ")");
    }

    // Rule D1: Store::setTransportActive(true) suppresses VACUUM on setUndoRetentionPolicy,
    // then clearing it and closing compacts the file cleanly.
    {
        Project p;
        device(p);
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 20000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 rule D1: generous cap");
        for (int i = 0; i < 18; ++i)
            changePreset(p, 7000 + i, 512 * 1024);
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const auto beforeSize = std::filesystem::file_size(p.store->path());
        int vacuums = 0;
        countVacuums(*p.store, vacuums);
        p.store->setTransportActive(true);
        UndoRetentionPolicy tight;
        tight.maxBytes = 200000;
        const auto whileActive = h.setUndoRetentionPolicy(tight);
        check(whileActive.ok && rows(*p.store, "state_blobs") <= 5 && vacuums == 0,
              "SC-170 rule D1: transportActive suppresses VACUUM during setUndoRetentionPolicy (vacuums=" +
                  std::to_string(vacuums) + ")");
        p.store->setTransportActive(false);
        const auto dbPath = p.store->path();
        p.store.reset();
        const auto afterClose = std::filesystem::file_size(dbPath);
        check(afterClose < beforeSize / 2,
              "SC-170 rule D1: clearing transportActive and closing compacts cleanly (before=" +
                  std::to_string(beforeSize) + ", after=" + std::to_string(afterClose) + ")");
    }
}

void projectFileSurvivesKillDuringCompaction(const char *selfPath) {
    const auto makeBlob = [](int preset, std::size_t size) {
        std::vector<std::uint8_t> bytes(size);
        std::uint64_t x = static_cast<std::uint64_t>(preset + 1) * std::uint64_t{0x9e3779b97f4a7c15ULL};
        for (auto &b : bytes) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            b = static_cast<std::uint8_t>((x * std::uint64_t{0x2545f4914f6cdd1dULL}) >> 56);
        }
        return bytes;
    };
    const auto songStateOk = [](Store &store) {
        SQLite::Statement q(store.db(),
                            "SELECT COUNT(*) FROM plugin_state s JOIN state_blobs b ON b.hash_blake3=s.state_hash "
                            "WHERE s.device_id=1 AND s.stream_role='chunk'");
        return q.executeStep() && q.getColumn(0).getInt() == 1;
    };
    const auto runCase = [&](bool deleteJournal, int vmSteps, bool killCheckpoint, const char *label) {
        Project p;
        p.store->db().exec(
            "INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main'),(10,'audio','Sampler'); INSERT "
            "INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','history.sampler','Sampler','instrument'); "
            "INSERT INTO device_chains(id,track_id) VALUES(10,10); INSERT "
            "INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,10,0,1,'Sampler')");
        History h(*p.store);
        UndoRetentionPolicy generous;
        generous.maxBytes = 20000000;
        require(h.setUndoRetentionPolicy(generous).ok, "SC-170 kill: generous cap");
        for (int preset = 0; preset < 16; ++preset)
            p.commit("device.loadState",
                     {{"dev", 1}, {"role", "chunk"}, {"hash", blob(p, makeBlob(preset, 512 * 1024))}, {"hint", "preset"}});
        (void)p.store->db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
        const auto beforeSize = std::filesystem::file_size(p.store->path());
        require(beforeSize > 7000000, "SC-170 kill: grew past 7 MB");

        const auto expectedHash =
            p.store->db().execAndGet("SELECT state_hash FROM plugin_state WHERE device_id=1 AND stream_role='chunk'").getString();
        const auto expectedBlobBytes =
            p.store->db().execAndGet("SELECT length(data) FROM state_blobs WHERE hash_blake3='" + expectedHash + "'").getInt64();
        const auto expectedHead = History(*p.store).head();
        const auto dbPath = p.store->path();
        if (deleteJournal)
            p.store->db().exec("PRAGMA journal_mode = DELETE");
        p.store.reset();

        const int exitCode = spawnCrashChild(selfPath, dbPath, vmSteps, deleteJournal, killCheckpoint);
        check(exitCode == 99, std::string("SC-170 kill (") + label + "): child terminated mid-packing (exit=" +
                                  std::to_string(exitCode) + ")");

        StoreError openErr{};
        auto reopened = Store::open(dbPath, openErr);
        check(reopened != nullptr, std::string("SC-170 kill (") + label + "): song reopens cleanly after mid-pack kill");
        if (!reopened) return;
        const auto integrity = reopened->db().execAndGet("PRAGMA integrity_check").getString();
        SQLite::Statement fk(reopened->db(), "PRAGMA foreign_key_check");
        const bool fkClean = !fk.executeStep();
        const auto actualHash =
            reopened->db().execAndGet("SELECT state_hash FROM plugin_state WHERE device_id=1 AND stream_role='chunk'").getString();
        const auto actualBlobBytes =
            reopened->db().execAndGet("SELECT length(data) FROM state_blobs WHERE hash_blake3='" + actualHash + "'").getInt64();
        const auto actualHead = History(*reopened).head();
        check(integrity == "ok" && fkClean && actualHash == expectedHash && actualBlobBytes == expectedBlobBytes &&
                  actualHead == expectedHead && songStateOk(*reopened),
              std::string("SC-170 kill (") + label + "): song integrity, foreign keys, head, and live state survive mid-pack kill");
        History rh(*reopened);
        check(rh.undo().ok && songStateOk(*reopened) && rh.redo().ok && songStateOk(*reopened),
              std::string("SC-170 kill (") + label + "): Undo and Redo still work after mid-pack kill");
        UndoRetentionPolicy tightFinish;
        tightFinish.maxBytes = 100000;
        const auto finish = rh.setUndoRetentionPolicy(tightFinish);
        const auto afterSize = std::filesystem::file_size(dbPath);
        const auto freelistAfter = reopened->db().execAndGet("PRAGMA freelist_count").getInt64();
        const auto syncAfter = reopened->db().execAndGet("PRAGMA synchronous").getInt();
        check(finish.ok && afterSize < beforeSize / 2 && freelistAfter == 0 &&
                  (deleteJournal || syncAfter == 1),
              std::string("SC-170 kill (") + label + "): follow-up compaction finishes cleanly (after=" +
                  std::to_string(afterSize) + ", freelist=" + std::to_string(freelistAfter) +
                  ", sync=" + std::to_string(syncAfter) + ")");
    };

    runCase(false, 10, false, "WAL early VACUUM");
    runCase(false, 250, false, "WAL mid VACUUM");
    runCase(false, 1000, false, "WAL late VACUUM");
    runCase(true, 10, false, "DELETE early VACUUM");
    runCase(true, 250, false, "DELETE mid VACUUM");
    runCase(true, 1000, false, "DELETE late VACUUM");
}
} // namespace
int main(int argc, char **argv) {
    if (argc == 6 && std::strcmp(argv[1], "--sc170-crash-vacuum") == 0) {
        try {
            return runCrashVacuumChild(argv[2], std::atoi(argv[3]), std::strcmp(argv[4], "delete") == 0,
                                       std::strcmp(argv[5], "checkpoint") == 0);
        } catch (...) {
            return 3;
        }
    }
    try {
        foreignKeysStayImmediate();
        savedPoints();
        forestReplay();
        redoGap();
        runtimeRestore();
        pluginStatesLeaveWithTheirSteps();
        storedStatesHoldOnlyTheirOwnPluginStates();
        projectFileCompactsAfterPresetChurn();
        projectFileCompactionPolicyAndReuse();
        projectFileSurvivesKillDuringCompaction(argc > 0 ? argv[0] : "");
        archivedMedia();
        incompleteAnchor();
        legacyCheckpoint();
        olderStateKeepsWarpMarker();
        olderStateKeepsRoutingMarker();
        for (const int minor : {28, 30}) {
            olderStateKeepsUndoIds(minor);
            olderStateKeepsRedoIds(minor);
        }
        corruptionRollback();
    } catch (const std::exception &error) {
        check(false, std::string("exception: ") + error.what());
    }
    std::printf("history stored: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
