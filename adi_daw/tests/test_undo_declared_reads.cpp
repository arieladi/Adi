// SPDX-License-Identifier: AGPL-3.0-or-later
//
// ADR-0269 d10: no undoable operation reads a value that is outside the
// journal, "and a test fails when an operation reads something it did not
// state". These are the failing tests for the operations the declared-reads
// inventory of 28 November marks faulty. Each FAILS today, on purpose, and is
// made to pass by fixing its cause, never by loosening it:
//
//   1. arranger.splice (Insert Silence, Delete Time and the other time edits)
//      reads and writes the saved loop in session_state. The review chain's F1
//      fix lets Undo and Redo through after the Loop switch, but the operation
//      still reads the loop. The cause goes with ADR-0269 d9: the loop's
//      positions become a journaled row the time edit changes like any other.
//   2. track.setFreeze and group.setFreezeScope compare the arm switch with the
//      one recorded. While arm is an Undo step that can never differ. ADR-0269
//      d13 takes arm out of Undo; then "Freeze, Undo, Arm, Redo" refuses for
//      good, as F1 did. The arm change here is written straight to the row,
//      standing for an Arm click that makes no Undo step.
//   3. A drag's edit (any gesture commit) is refused when the Loop switch, the
//      metronome or punch was clicked during the drag: its guard image holds
//      those session keys (the inventory's item 6, its work W4).
//   4. A captured edit cannot guard a row in a note stream, a take lane, a
//      locator, a media row or an audio attachment: the guard table list leaves
//      them out (the inventory's item 7, its work W3). Fixed on the review
//      chain (op_transaction_resources.cpp); its checks pass now and stay as
//      the proof.
//
// Fixing 1 needs a schema minor and an op change (Reserve, in the review log);
// fixing 2 waits on the director's choice A of the inventory and on SC-280;
// fixing 3 is W4: compare the guard without the session keys, keep them in the
// image the preview shows; fixing 4 is W3: take the guard tables from the
// schema itself, not from a list.

#include "adi/applied_batches.hpp"
#include "adi/clip_commands.hpp"
#include "adi/digest.hpp"
#include "adi/engine/gesture_preview.hpp"
#include "adi/op_transaction_resources.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/freeze_state.hpp"
#include "adi/history.hpp"
#include "freeze_fixture.hpp"
#include "session_layer_net.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void expect(bool ok, const std::string& what) { check(ok, what.c_str()); }

constexpr std::int64_t kBar = 5765760;

struct TimeSong {
    test::TempDirectory temporary{"undo_declared_reads", "song"};
    std::unique_ptr<Store> store;
    explicit TimeSong(const char* loop) {
        StoreError error{};
        store = Store::create(temporary.path() / "song.adi", error);
        if (!store) throw std::runtime_error(toString(error));
        store->db().exec(
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(21,'audio','Audio',0);"
            "INSERT INTO mixer_strip(track_id) VALUES(21);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(8,21,'midi',0,1000),"
            "(9,21,'midi',23063040,5765760)");
        SQLite::Statement set(store->db(),
                              "INSERT INTO session_state(key,value) VALUES('transport.loop',?)");
        set.bind(1, loop);
        set.exec();
    }
};

std::string loopValue(bool on, std::int64_t start, std::int64_t end) {
    return Payload({{"on", on}, {"start", start}, {"end", end}}).dump();
}

// 1a. The time edits and their Undo and Redo, watched by the net.
void timeEditsStayOutOfTheSessionLayer() {
    for (const bool insert : {true, false}) {
        const std::string name = insert ? "Insert Silence" : "Delete Time";
        TimeSong song(loopValue(true, 2 * kBar, 3 * kBar).c_str());
        test::SessionLayerNet net(*song.store);
        net.arm("Preparing " + name);
        const auto prepared = insert ? clip_edit::prepareInsertSilence(*song.store, 0, kBar, 48000)
                                     : clip_edit::prepareDeleteTime(*song.store, 0, kBar, 48000);
        net.disarm();
        expect(prepared.ok, name + " prepares: " + prepared.error);
        if (!prepared.ok) continue;
        net.arm(name);
        const auto committed = clip_edit::commitPrepared(*song.store, prepared);
        net.disarm();
        expect(committed.ok, name + " commits: " + committed.error);
        net.arm("Undo of " + name);
        const auto undone = History(*song.store).undo();
        net.disarm();
        expect(undone.ok, "Undo of " + name + ": " + undone.error);
        net.arm("Redo of " + name);
        const auto redone = History(*song.store).redo();
        net.disarm();
        expect(redone.ok, "Redo of " + name + ": " + redone.error);
        // The FAILING check. Preparation may read the session layer (it is not
        // an operation); the commit, the Undo and the Redo may not.
        std::vector<std::string> journaled;
        for (const auto& touch : net.touched())
            if (touch.rfind("Preparing ", 0) != 0) journaled.push_back(touch);
        expect(journaled.empty(),
               "ADR-0269 d10: " + name + ", its Undo and its Redo read nothing outside the journal");
        for (const auto& touch : journaled) std::printf("        touched: %s\n", touch.c_str());
    }
}

// 1b. ADR-0021 7.4 with the loop varied: the same logged time edit, applied to
// two songs that differ only in their session layer, must leave the same rows.
void timeEditReplaysUnderAnotherLoop() {
    for (const bool insert : {true, false}) {
        const std::string name = insert ? "Insert Silence" : "Delete Time";
        TimeSong a(loopValue(true, 2 * kBar, 3 * kBar).c_str());
        // Only the Loop switch differs: once ADR-0269 d9 makes the positions
        // journaled, this stays a difference of the session layer alone.
        TimeSong b(loopValue(false, 2 * kBar, 3 * kBar).c_str());
        expect(digestProject(*a.store).text == digestProject(*b.store).text,
               name + ": the two songs differ only in their session layer");
        const auto prepared = insert ? clip_edit::prepareInsertSilence(*a.store, 0, kBar, 48000)
                                     : clip_edit::prepareDeleteTime(*a.store, 0, kBar, 48000);
        expect(prepared.ok && clip_edit::commitPrepared(*a.store, prepared).ok, name + " commits in the first song");
        if (!prepared.ok) continue;
        const auto replayed = OpJournal(*b.store).commit(std::span<const OpRequest>(prepared.requests));
        // The FAILING checks: today the second song refuses with "loop changed
        // after edit preparation", because the operation reads its loop.
        expect(replayed.ok, name + ": the logged edit applies to a song with another loop: " + replayed.error);
        expect(replayed.ok && digestProject(*a.store).text == digestProject(*b.store).text,
               name + ": and leaves exactly the same project rows");
    }
}

// 2. Freeze and the arm switch once arm makes no Undo step.
render::FreezeAudioCapture capture(Project& p, Counts& counts) {
    auto spec = p.spec();
    spec.endSample = 3000;
    return render::captureFreezeAudio(*p.store, spec, p.loader(counts));
}

void freezeHistoryAfterArm() {
    Project p;
    Counts counts;
    p.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
    auto captured = capture(p, counts);
    expect(captured.ready(), "the freeze is captured");
    if (!captured.ready()) return;
    auto prepared = freeze::prepareFreeze(*p.store, captured, 0, 100);
    expect(prepared.ready(), "the freeze is prepared: " + prepared.error());
    if (!prepared.ready()) return;
    const auto committed = freeze::commitFreeze(*p.store, prepared, 0);
    expect(committed.ok, "the armed track is frozen: " + committed.error);
    if (!committed.ok) return;
    const auto frozen = digestProject(*p.store).text;
    expect(History(*p.store).undo().ok && freeze::state(p.store->db(), 1).at("armed") == 1,
           "Undo of Freeze brings the arm switch back");
    p.store->db().exec("UPDATE tracks SET record_armed=0 WHERE id=1"); // an Arm click with no Undo step
    const auto redone = History(*p.store).redo();
    // The FAILING check: "captured freeze state is stale".
    expect(redone.ok, "Redo of Freeze goes through after the arm switch changed: " + redone.error);
    expect(redone.ok && digestProject(*p.store).text == frozen, "and freezes exactly as before");
    if (!redone.ok) {
        // Put the switch back so the Unfreeze half below still runs.
        p.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
        const auto again = History(*p.store).redo();
        expect(again.ok, "Redo of Freeze goes through with the arm switch as recorded: " + again.error);
        if (!again.ok) return;
    }

    const std::array<std::int64_t, 2> ids{1, 2};
    const auto thawed = freeze::unfreeze(*p.store, ids);
    expect(thawed.ok && freeze::state(p.store->db(), 1).at("armed") == 1,
           "Unfreeze brings back the arm switch the track had");
    p.store->db().exec("UPDATE tracks SET record_armed=0 WHERE id=1"); // a disarm with no Undo step
    const auto undone = History(*p.store).undo();
    // The FAILING check, the other way round.
    expect(undone.ok, "Undo of Unfreeze goes through after the arm switch changed: " + undone.error);
    expect(undone.ok && digestProject(*p.store).text == frozen, "and freezes exactly as before");
}

void groupFreezeHistoryAfterArm() {
    Project p;
    Counts counts;
    p.store->db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(10,'group','Bus',3);"
        "UPDATE tracks SET parent_id=10 WHERE id IN(1,2);UPDATE tracks SET record_armed=1 WHERE id=1;"
        "INSERT INTO mixer_strip(track_id) VALUES(10)");
    auto spec = p.spec();
    spec.tracks = {10};
    spec.wholeGroups = true;
    spec.endSample = 3000;
    auto captured = render::captureFreezeAudio(*p.store, spec, p.loader(counts));
    expect(captured.ready(), "the group freeze is captured: " + captured.error());
    if (!captured.ready()) return;
    auto prepared = freeze::prepareFreeze(*p.store, captured, 0, 100);
    expect(prepared.ready(), "the group freeze is prepared: " + prepared.error());
    if (!prepared.ready()) return;
    const auto committed = freeze::commitFreeze(*p.store, prepared, 0);
    expect(committed.ok, "the group with an armed member is frozen: " + committed.error);
    if (!committed.ok) return;
    const auto frozen = digestProject(*p.store).text;
    expect(History(*p.store).undo().ok && freeze::state(p.store->db(), 1).at("armed") == 1,
           "Undo of the group freeze brings the member's arm switch back");
    p.store->db().exec("UPDATE tracks SET record_armed=0 WHERE id=1"); // an Arm click with no Undo step
    const auto redone = History(*p.store).redo();
    // The FAILING check.
    expect(redone.ok, "Redo of the group freeze goes through after a member's arm switch changed: " +
                          redone.error);
    expect(redone.ok && digestProject(*p.store).text == frozen, "and freezes the group exactly as before");
}

// 3. A Loop, metronome or punch click during a drag (the inventory's item 6,
// its work W4). A gesture's commit is guarded by the image of what its preview
// showed (validateOpPresentationImage), and that image holds the session
// layer's loop, metronome and cue keys and the transport's punch. Each of these
// switches makes no Undo step, yet a click on one between the start of a drag
// and its release refuses the drag's edit ("stale presentation material or
// schema"). ADR-0269 d10 keeps undoable edits apart from the session layer: the
// edit must go through. The source and the head are taken again after the
// click, so only the image can refuse. The first case (no click) passes today
// and shows the setup is sound.
void dragCommitAfterAStepFreeClick() {
    struct Click { const char* name; const char* op; Payload payload; };
    const std::array<Click, 4> clicks{{
        {"no click", "", Payload::object()},
        {"the Loop switch", "transport.setLoop", Payload{{"on", false}}},
        {"the metronome", "transport.setMetronome", Payload{{"on", true}}},
        {"punch in", "transport.setPunch", Payload{{"in", true}, {"out", false}}},
    }};
    for (const auto& click : clicks) {
        TimeSong song(loopValue(true, 2 * kBar, 3 * kBar).c_str());
        auto& store = *song.store;
        OpTransactionInputs inputs;
        inputs.presentationImage = OpPresentationImageGuard{engine::capturePresentationImage(store)};
        if (click.op[0] != '\0') {
            OpRequest request;
            request.opType = click.op;
            request.payload = click.payload;
            const auto clicked = OpJournal(store).commit(request);
            expect(clicked.ok, std::string("a click on ") + click.name + ": " + clicked.error);
        }
        CommitOptions options;
        options.expectHead.emplace(OpJournal(store).headSeq());
        OpRequest mute;
        mute.opType = "track.setMute";
        mute.payload = {{"id", 21}, {"muted", true}};
        const std::vector<OpRequest> edits{mute};
        const auto committed = OpJournal(store).commitCaptured(edits, appliedSource(store), options, inputs);
        // The FAILING check, for every click but the first.
        expect(committed.ok, std::string("ADR-0269 d10: a drag's edit commits after ") + click.name +
                                 " during the drag: " + committed.error);
    }
}

// 4. The guard table list (the inventory's item 7, its work W3). A captured edit
// may guard the rows its preparation read, but only in a fixed list of tables
// (op_transaction_resources.cpp, shape()). The list names eleven tables that do
// not exist and leaves out real ones an edit reads: a note stream, a take lane,
// a locator, a media row, an audio clip's attachment. A guard on any of them is
// refused ("unsupported transaction guard table"), so a gesture on notes or a
// take lane cannot be guarded at all. The FAILING checks: each guard is
// admitted when its row is unchanged, and refuses (for that reason, not for the
// table) when its row changed.
Payload typedRow(Store& store, const std::string& sql) {
    SQLite::Statement query(store.db(), sql);
    if (!query.executeStep()) throw std::runtime_error("no row for: " + sql);
    Payload row = Payload::object();
    for (int i = 0; i < query.getColumnCount(); ++i) {
        const auto cell = query.getColumn(i);
        Payload value;
        switch (cell.getType()) {
            case SQLITE_INTEGER: value = cell.getInt64(); break;
            case SQLITE_FLOAT: value = cell.getDouble(); break;
            case SQLITE_TEXT: value = cell.getString(); break;
            case SQLITE_NULL: value = nullptr; break;
            default: {
                std::vector<std::uint8_t> bytes;
                if (cell.getBytes() > 0) {
                    const auto* begin = static_cast<const std::uint8_t*>(cell.getBlob());
                    bytes.assign(begin, begin + cell.getBytes());
                }
                value = Payload::binary(std::move(bytes));
            }
        }
        row[query.getColumnName(i)] = value;
    }
    return row;
}

void guardsOnTheTablesEditsRead() {
    TimeSong song(loopValue(false, 2 * kBar, 3 * kBar).c_str());
    auto& store = *song.store;
    store.db().exec(
        "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'010203');"
        "INSERT INTO lanes(id,track_id,ord,name,kind) VALUES(301,21,0,'Take 1','take');"
        "INSERT INTO media_files(id,hash_blake3,orig_name,frames,format) VALUES"
        "(70,'0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef','take.wav',64000,'wav')");
    const auto setup = [&](const char* type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        const auto done = OpJournal(store).commit(request);
        expect(done.ok, std::string("the guard song: ") + type + ": " + done.error);
    };
    setup("marker.create", {{"id", 1}, {"pos", 3 * kBar}, {"name", "Verse"}});
    setup("clip.create", {{"id", 30}, {"track", 21}, {"kind", "audio"}, {"name", "Audio"}, {"pos", 0}, {"length", kBar}});
    setup("clip.attachAudio", {{"id", 30}, {"media", 70}, {"frames", 64}});
    struct Guarded { const char* table; const char* key; std::int64_t id; const char* change; };
    const std::array<Guarded, 5> guarded{{
        {"event_streams", "id", 61, "UPDATE event_streams SET data=X'0102' WHERE id=61"},
        {"lanes", "id", 301, "UPDATE lanes SET name='Take 2' WHERE id=301"},
        {"markers", "id", 1, "UPDATE markers SET name='Chorus' WHERE id=1"},
        {"media_files", "id", 70, "UPDATE media_files SET orig_name='other.wav' WHERE id=70"},
        {"audio_clips", "clip_id", 30, "UPDATE audio_clips SET transpose_semis=2.0 WHERE clip_id=30"},
    }};
    for (const auto& guard : guarded) {
        const std::string table = guard.table;
        OpTransactionInputs inputs;
        inputs.rowGuards.push_back({table, Payload{{guard.key, guard.id}},
                                    typedRow(store, "SELECT * FROM " + table + " WHERE " + guard.key + "=" +
                                                        std::to_string(guard.id))});
        OpRequest mute;
        mute.opType = "track.setMute";
        mute.payload = {{"id", 21}, {"muted", true}};
        const std::vector<OpRequest> edits{mute};
        CommitOptions options;
        options.expectHead.emplace(OpJournal(store).headSeq());
        const auto admitted = OpJournal(store).commitCaptured(edits, appliedSource(store), options, inputs);
        // The FAILING check.
        expect(admitted.ok, "W3: an edit guarded by an unchanged " + table + " row commits: " + admitted.error);
        if (admitted.ok) {
            const auto undone = History(store).undo();
            expect(undone.ok, "Undo of the guarded edit: " + undone.error);
        }
        store.db().exec(guard.change);
        options.expectHead.emplace(OpJournal(store).headSeq());
        const auto stale = OpJournal(store).commitCaptured(edits, appliedSource(store), options, inputs);
        expect(!stale.ok && stale.error.find("unsupported transaction guard table") == std::string::npos,
               "W3: the guard on a changed " + table + " row refuses because the row changed: " + stale.error);
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("adi_undo_declared_reads_tests -- ADR-0269 d10; these fail until their causes are fixed\n");
    try {
        timeEditsStayOutOfTheSessionLayer();
        timeEditReplaysUnderAnotherLoop();
        freezeHistoryAfterArm();
        groupFreezeHistoryAfterArm();
        dragCommitAfterAStepFreeClick();
        guardsOnTheTablesEditsRead();
    } catch (const std::exception& e) {
        check(false, e.what());
    }
    std::printf("undo declared reads: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
