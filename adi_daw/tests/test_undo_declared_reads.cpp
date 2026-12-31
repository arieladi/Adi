// SPDX-License-Identifier: AGPL-3.0-or-later
//
// ADR-0269 d10 / ADR-0272 d5. Each formerly pending probe is registered as a
// normal passing CTest case that fails if the defect regresses.

#include "adi/applied_batches.hpp"
#include "adi/clip_commands.hpp"
#include "adi/digest.hpp"
#include "adi/engine/gesture_preview.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/freeze_state.hpp"
#include "adi/history.hpp"
#include "adi/op_transaction_resources.hpp"
#include "adi/row_capture.hpp"
#include "adi/track_recording.hpp"
#include "adi/transport_settings.hpp"
#include "freeze_fixture.hpp"
#include "session_layer_net.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::int64_t kBar = 5765760;

void require(bool ok, const std::string& message) {
    check(ok, message.c_str());
    if (!ok) throw std::runtime_error(message);
}

OpRequest request(const char* type, Payload payload) {
    OpRequest result;
    result.opType = type;
    result.payload = std::move(payload);
    return result;
}

struct TimeSong {
    test::TempDirectory temporary{"undo_declared_reads", "song"};
    std::unique_ptr<Store> store;
    explicit TimeSong(bool legacyLoopOn = true) {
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
        set.bind(1, Payload{{"on", legacyLoopOn}, {"start", 2*kBar}, {"end", 3*kBar}}.dump());
        set.exec();
    }
};

clip_edit::PreparedEdit prepareTimeEdit(Store& store, bool insert) {
    return insert ? clip_edit::prepareInsertSilence(store, 0, kBar, 48000)
                  : clip_edit::prepareDeleteTime(store, 0, kBar, 48000);
}

bool timeEditTouchesSessionLayer(bool insert) {
    TimeSong song;
    auto& store = *song.store;
    // Include a legacy Song Start after the cut. The edit must capture its
    // move before the session-layer access check is armed.
    store.db().exec("INSERT INTO session_state(key,value) VALUES('transport.songStart','23063040')");
    const auto before = digestProject(store).text;
    const auto prepared = prepareTimeEdit(store, insert);
    require(prepared.ok && !prepared.requests.empty(), "time edit did not prepare: " + prepared.error);
    require(prepared.requests.back().opType == "transport.editSongStart", "missing captured song start edit");

    test::SessionLayerNet net(store);
    net.arm("Commit");
    const auto committed = clip_edit::commitPrepared(store, prepared);
    net.disarm();
    require(committed.ok && !committed.seqs.empty(), "time edit did not commit: " + committed.error);
    const auto after = digestProject(store).text;
    require(after != before, "the time edit moved no project material");

    // Undo may read the loop while capturing a checkpoint for its Redo tip.
    // Observe writes there, so checkpoint bookkeeping cannot witness this bug.
    net.arm("Undo", test::SessionLayerNet::Access::writesOnly);
    const auto undone = History(store).undo();
    net.disarm();
    require(undone.ok && digestProject(store).text == before, "time edit Undo did not restore material: " + undone.error);
    net.arm("Redo");
    const auto redone = History(store).redo();
    net.disarm();
    require(redone.ok && digestProject(store).text == after, "time edit Redo did not restore material: " + redone.error);

    const auto& touched = net.touched();
    for (const auto& stage : touched) {
        require(stage == "Commit -> session_state" || stage == "Undo -> session_state" ||
                stage == "Redo -> session_state", "unexpected access: " + stage);
        std::printf("touched: %s\n", stage.c_str());
    }
    return !touched.empty();
}

bool timeEditRefusesAnotherLegacyLoop(bool insert) {
    // Same brace, different legacy inline switch. Current manual Loop uses
    // a separate key, but opening a saved project with this old row is valid.
    TimeSong first(true), second(false);
    const auto before = digestProject(*second.store).text;
    require(digestProject(*first.store).text == before, "time edit fixtures differ in project material");
    const auto prepared = prepareTimeEdit(*first.store, insert);
    require(prepared.ok && !prepared.requests.empty(), "time edit did not prepare: " + prepared.error);
    const auto original = clip_edit::commitPrepared(*first.store, prepared);
    require(original.ok && !original.seqs.empty(), "time edit did not commit: " + original.error);
    const auto after = digestProject(*first.store).text;
    require(after != before, "the time edit moved no project material");

    OpJournal journal(*second.store);
    const auto head = journal.headSeq();
    const auto replayed = journal.commit(std::span<const OpRequest>(prepared.requests));
    if (replayed.ok) {
        require(digestProject(*second.store).text == after, "time edit accepted another loop but wrote different material");
        return false;
    }
    require(replayed.error.find("loop changed after edit preparation") != std::string::npos,
            "unexpected replay refusal: " + replayed.error);
    require(journal.headSeq() == head && digestProject(*second.store).text == before,
            "refused time edit changed the second project");
    std::printf("witnessed refusal: %s\n", replayed.error.c_str());
    return true;
}

enum class Click { none, loop, metronome, punch };

bool dragRefusesAfterStepFreeClick(Click click) {
    TimeSong song;
    auto& store = *song.store;
    OpJournal journal(store);
    OpTransactionInputs inputs;
    inputs.presentationImage = OpPresentationImageGuard{engine::capturePresentationImage(store)};
    const auto before = digestProject(store).text;
    const auto initialHead = journal.headSeq();
    OpRequest toggle;
    switch (click) {
        case Click::none: break;
        case Click::loop: toggle = request("transport.setLoopEnabled", {{"on", false}}); break;
        case Click::metronome: toggle = request("transport.setMetronome", {{"on", true}}); break;
        case Click::punch: toggle = request("transport.setPunch", {{"in", true}, {"out", false}}); break;
    }
    if (click != Click::none) {
        const auto clicked = journal.commit(toggle);
        require(clicked.ok && journal.headSeq() == initialHead && digestProject(store).text == before,
                "the step-free click failed or changed project material: " + clicked.error);
        const auto controls = readTransportSettings(store);
        require(click == Click::loop ? !controls.loopEnabled :
                click == Click::metronome ? controls.metronome : controls.punchIn,
                "the click did not change the step-free control");
    }
    CommitOptions options;
    options.expectHead.emplace(initialHead);
    const std::array edits{request("track.setMute", {{"id", 21}, {"muted", true}})};
    const auto committed = journal.commitCaptured(edits, appliedSource(store), options, inputs);
    if (committed.ok) {
        require(journal.headSeq() != initialHead &&
                store.db().execAndGet("SELECT muted FROM tracks WHERE id=21").getInt() == 1,
                "the accepted captured edit did not mute the track");
        return false;
    }
    require(click != Click::none && committed.error.find("stale presentation material or schema") != std::string::npos,
            "unexpected captured-edit refusal: " + committed.error);
    require(journal.headSeq() == initialHead && digestProject(store).text == before,
            "refused captured edit changed the project");
    std::printf("witnessed refusal: %s\n", committed.error.c_str());
    return true;
}

void setManualArm(Store& store, bool armed) {
    OpJournal journal(store);
    const auto before = digestProject(store).text;
    const auto head = journal.headSeq();
    const auto result = journal.commit(request("session.setTrackArm", {{"id", 1}, {"armed", armed}}));
    const bool authored = freeze::state(store.db(), 1).at("armed") == 1;
    require(result.ok && journal.headSeq() == head && digestProject(store).text == before &&
                resolveTrackArm(readManualTrackArms(store.db()), 1, authored) == armed,
            "the manual Arm click did not change only session state: " + result.error);
}

void freezeHistoryAfterManualArm(bool group) {
    Project song;
    auto& store = *song.store;
    store.db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
    Counts counts;
    auto spec = song.spec();
    spec.endSample = 3000;
    if (group) {
        store.db().exec(
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(10,'group','Bus',3);"
            "UPDATE tracks SET parent_id=10 WHERE id IN(1,2);"
            "INSERT INTO mixer_strip(track_id) VALUES(10)");
        spec.tracks = {10};
        spec.wholeGroups = true;
    }
    auto captured = render::captureFreezeAudio(store, spec, song.loader(counts));
    require(captured.ready(), "the freeze could not capture: " + captured.error());
    auto prepared = freeze::prepareFreeze(store, captured, 0, 100);
    require(prepared.ready(), "the freeze did not prepare: " + prepared.error());
    const auto frozen = freeze::commitFreeze(store, prepared, 0);
    require(frozen.ok, "the freeze did not commit: " + frozen.error);
    const auto frozenRows = digestProject(store).text;

    auto moved = History(store).undo();
    require(moved.ok && freeze::state(store.db(), 1).at("armed") == 1,
            "Undo of Freeze did not restore the recorded Arm row: " + moved.error);
    setManualArm(store, false);
    moved = History(store).redo();
    require(moved.ok && digestProject(store).text == frozenRows,
            "Redo of Freeze after the manual Arm click did not restore exact rows: " + moved.error);
    if (group) return;

    const std::array<std::int64_t, 2> tracks{1, 2};
    const auto thawed = freeze::unfreeze(store, tracks);
    require(thawed.ok && freeze::state(store.db(), 1).at("armed") == 1,
            "Unfreeze did not restore the recorded Arm row: " + thawed.error);
    setManualArm(store, true);
    setManualArm(store, false);
    moved = History(store).undo();
    require(moved.ok && digestProject(store).text == frozenRows,
            "Undo of Unfreeze after the manual Arm click did not restore exact rows: " + moved.error);
}

void guardsOnTheTablesEditsRead() {
    TimeSong song;
    auto& store = *song.store;
    store.db().exec(
        "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'010203');"
        "INSERT INTO lanes(id,track_id,ord,name,kind) VALUES(301,21,0,'Take 1','take');"
        "INSERT INTO media_files(id,hash_blake3,orig_name,frames,format) VALUES"
        "(70,'0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef','take.wav',64000,'wav')");
    OpJournal journal(store);
    const std::array fixture{
        request("marker.create", {{"id", 1}, {"pos", 3*kBar}, {"name", "Verse"}}),
        request("clip.create", {{"id", 30}, {"track", 21}, {"kind", "audio"}, {"name", "Audio"}, {"pos", 0}, {"length", kBar}}),
        request("clip.attachAudio", {{"id", 30}, {"media", 70}, {"frames", 64}}),
    };
    const auto setup = journal.commit(fixture);
    require(setup.ok, "the guard fixture did not commit: " + setup.error);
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
        const auto row = detail::captureRow(store.db(), table, guard.key, guard.id);
        require(row.has_value(), "could not read the guard row: " + table);
        inputs.rowGuards.push_back({table, Payload{{guard.key, guard.id}}, row});
        const std::array edits{request("track.setMute", {{"id", 21}, {"muted", true}})};
        CommitOptions options;
        const auto head = journal.headSeq();
        options.expectHead.emplace(head);
        const auto admitted = journal.commitCaptured(edits, appliedSource(store), options, inputs);
        require(admitted.ok, "the guard on an unchanged " + table + " row refused: " + admitted.error);
        const auto undone = History(store).undo();
        require(undone.ok && journal.headSeq() == head, "Undo of the guarded edit failed: " + undone.error);

        store.db().exec(guard.change);
        const auto before = digestProject(store).text;
        const auto stale = journal.commitCaptured(edits, appliedSource(store), options, inputs);
        require(!stale.ok && stale.error.find("stale target row: " + table) != std::string::npos &&
                    journal.headSeq() == head && digestProject(store).text == before,
                "the guard on a changed " + table + " row did not refuse cleanly: " + stale.error);
    }
}

bool defectReproduced(std::string_view name) {
    if (name == "insert-session-access") return timeEditTouchesSessionLayer(true);
    if (name == "delete-session-access") return timeEditTouchesSessionLayer(false);
    if (name == "insert-legacy-loop-replay") return timeEditRefusesAnotherLegacyLoop(true);
    if (name == "delete-legacy-loop-replay") return timeEditRefusesAnotherLegacyLoop(false);
    if (name == "drag-loop") return dragRefusesAfterStepFreeClick(Click::loop);
    if (name == "drag-metronome") return dragRefusesAfterStepFreeClick(Click::metronome);
    if (name == "drag-punch") return dragRefusesAfterStepFreeClick(Click::punch);
    throw std::runtime_error("unknown declared-reads case: " + std::string(name));
}
} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        if (argc >= 2 && std::string_view(argv[1]) == "--case") {
            require(argc == 3, "specify exactly one declared-reads case");
            require(!defectReproduced(argv[2]), std::string("declared-reads regression: ") + argv[2]);
            std::printf("Passed declared-reads case %s (%d checks).\n", argv[2], checks);
            return EXIT_SUCCESS;
        }
        require(argc == 1, "unexpected declared-reads test argument");
        require(!dragRefusesAfterStepFreeClick(Click::none), "the control drag unexpectedly failed");
        freezeHistoryAfterManualArm(false);
        freezeHistoryAfterManualArm(true);
        guardsOnTheTablesEditsRead();
        std::printf("Passed %d declared-reads control, manual Arm and row guard checks.\n", checks);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Proof failure: %s\n", error.what());
        return EXIT_FAILURE;
    }
}
