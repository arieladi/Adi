// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Undo and Redo proved the way ADR-0269 says: the stored state compared before
// an edit, after Undo and after Redo; mixed sequences with the controls that
// make no Undo step clicked in between; a save and a reopen in the middle.
//
// Every history point the sequence reaches is remembered by its head, with the
// digest of every stored project row there. Any later visit to that head, by
// Undo, Redo, a move in the history list or after a reopen, must find exactly
// those rows. The step-free controls (loop switch, metronome and its options,
// count-in, punch, song start, play, stop, seek) must keep the values the user
// set, whatever history does.
//
// The digest leaves the session layer out on purpose (digest.cpp), so the
// controls are read from session_state directly.
//
// A second check watches the session layer itself: SQLite's authorizer records
// every table a statement names while an undoable edit, its Undo and its Redo
// run. ADR-0269 d10: no undoable operation reads a value outside the journal.
// The only operation that still does is arranger.splice (the time edits), which
// reads and writes the saved loop; its pending proof is in
// test_undo_declared_reads.cpp. Every access is checked during the original
// commit, its Undo and its Redo, with one exception made exactly: an Undo first
// captures its Redo tip (history_content.cpp capturePendingRedoTip ->
// history_detail::checkpointState), which reads the saved loop range from
// session_state on purpose, before any inverse runs. The authorizer sees
// tables, not keys, so the net excuses that many leading reads -- the count a
// direct checkpoint capture makes -- and records every read or write after them.

#include "session_layer_net.hpp"
#include "temp_directory.hpp"

#include "adi/audio/wav_file.hpp"
#include "adi/automation_edits.hpp"
#include "adi/check.hpp"
#include "adi/clip_commands.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/history_compaction.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/take_lane_ops.hpp"
#include "adi/transport_settings.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace adi;

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}

constexpr std::int64_t kBar = 5765760;

// --- the song ------------------------------------------------------------------

struct Song {
    test::TempDirectory temporary{"undo_sequences", "song"};
    std::unique_ptr<Store> store;
    std::filesystem::path path() const { return temporary.path() / "song.adi"; }

    Song() {
        StoreError error{};
        store = Store::create(path(), error);
        if (!store) throw std::runtime_error(toString(error));
        store->db().exec(
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(21,'audio','Audio',0),(22,'midi','Keys',1);"
            "INSERT INTO mixer_strip(track_id) VALUES(21),(22);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(8,21,'midi',0,1000),"
            "(9,21,'midi',23063040,5765760)");
    }

    /// Close and open the file the song is in now (after a Save As, the new one).
    void reopen() {
        const auto where = store->path();
        if (!store->close()) throw std::runtime_error("the song did not close");
        store.reset();
        StoreError error{};
        store = Store::open(where, error);
        if (!store) throw std::runtime_error(std::string("the song did not reopen: ") + toString(error));
    }
};

OpRequest request(const char* type, Payload payload, const char* label = "") {
    OpRequest r;
    r.opType = type;
    r.payload = std::move(payload);
    r.label = label;
    return r;
}

/// The values of the step-free controls, as stored.
std::map<std::string, std::string> controls(Store& store) {
    std::map<std::string, std::string> values;
    SQLite::Statement q(store.db(),
                        "SELECT key,value FROM session_state WHERE key IN ('transport.metronome',"
                        "'transport.metronomeOptions','transport.countIn','transport.punch',"
                        "'transport.songStart')");
    while (q.executeStep()) values[q.getColumn(0).getString()] = q.getColumn(1).getString();
    return values;
}

bool loopSwitch(Store& store) {
    return readTransportSettings(store).loopEnabled;
}

std::int64_t headKey(Store& store) { return History(store).head().value_or(-1); }

// --- the mixed sequence ---------------------------------------------------------

/// One run of the sequence. `reopenAt` is the step after which the song is closed
/// and opened again (-1 for never).
void mixedSequence(int reopenAt) {
    const std::string run = "reopen at " + std::to_string(reopenAt) + ": ";
    Song song;
    std::map<std::int64_t, std::string> rows;  // head -> every stored project row there
    std::vector<std::int64_t> heads;           // the heads of the edits, in order
    int step = 0;

    const auto remember = [&] {
        const auto head = headKey(*song.store);
        rows[head] = digestProject(*song.store).text;
        heads.push_back(head);
    };
    const auto reopenIfDue = [&] {
        if (step++ != reopenAt) return;
        const auto head = headKey(*song.store);
        const auto before = digestProject(*song.store).text;
        const auto set = controls(*song.store);
        const auto loop = loopSwitch(*song.store);
        song.reopen();
        check(headKey(*song.store) == head && digestProject(*song.store).text == before,
              run + "a reopen keeps the head and every stored project row");
        check(controls(*song.store) == set && loopSwitch(*song.store) == loop,
              run + "a reopen keeps the step-free controls as they were set");
    };
    const auto control = [&](const char* type, Payload payload) {
        const auto head = headKey(*song.store);
        const auto before = digestProject(*song.store).text;
        const auto done = OpJournal(*song.store).commit(request(type, std::move(payload)));
        check(done.ok, run + type + " goes through: " + done.error);
        check(headKey(*song.store) == head && digestProject(*song.store).text == before,
              run + type + " makes no Undo step and changes no project row");
    };
    const auto controlsFlip = [&](int round) {
        const bool odd = (round % 2) != 0;
        control("transport.setLoopEnabled", {{"on", odd}});
        control("transport.setMetronome", {{"on", odd}});
        control("transport.setMetronomeOptions", {{"eighthNotes", odd}});
        control("transport.setCountIn", {{"bars", odd ? 2 : 1}});
        control("transport.setPunch", {{"in", odd}, {"out", !odd}});
        control("transport.setSongStart", {{"on", true}, {"start", odd ? kBar : 2 * kBar}});
        control("transport.seek", {{"pos", odd ? 3 * kBar : kBar}});
        control("transport.play", Payload::object());
        control("transport.stop", Payload::object());
    };
    const auto editStep = [&](const char* what, const CommitResult& done) {
        check(done.ok, run + what + " commits: " + done.error);
        remember();
        reopenIfDue();
    };
    const auto commitOp = [&](const char* type, Payload payload) {
        return OpJournal(*song.store).commit(request(type, std::move(payload)));
    };
    const auto timeEdit = [&](const char* what, const clip_edit::PreparedEdit& prepared) {
        check(prepared.ok, run + what + " prepares: " + prepared.error);
        editStep(what, prepared.ok ? clip_edit::commitPrepared(*song.store, prepared) : CommitResult{});
    };

    // The song before anything: the root of history.
    control("transport.setLoop", {{"on", true}, {"start", kBar}, {"end", 2 * kBar}});
    remember();
    reopenIfDue();

    // Edits, with the controls clicked between them.
    timeEdit("Insert Silence before the loop", clip_edit::prepareInsertSilence(*song.store, 0, kBar, 48000));
    controlsFlip(1);
    editStep("clip gain", commitOp("clip.setGain", {{"id", 9}, {"gain", -6.0}}));
    editStep("a tempo change", commitOp("project.insertTempoEvent", {{"pos", 2 * kBar}, {"bpm", 90.0}}));
    controlsFlip(2);
    editStep("a locator", commitOp("marker.create", {{"id", 1}, {"pos", 3 * kBar}, {"name", "Verse"}}));
    editStep("mute", commitOp("track.setMute", {{"id", 22}, {"muted", true}}));
    editStep("volume", commitOp("mixer.setVolume", {{"id", 22}, {"db", -4.5}}));
    editStep("a MIDI clip", commitOp("clip.create", {{"id", 40}, {"track", 22}, {"kind", "midi"},
                                               {"name", "Riff"}, {"pos", 0}, {"length", kBar}}));
    editStep("a note", commitOp("note.insert", {{"clip", 40}, {"note", 1}, {"start", 0}, {"dur", 1441440},
                                          {"key", 60}, {"vel", 96}}));
    controlsFlip(3);
    editStep("a clip move", commitOp("clip.move", {{"id", 9}, {"to", 7 * kBar}, {"track", 21}}));
    timeEdit("Delete Time across the loop", clip_edit::prepareDeleteTime(*song.store, kBar, 2 * kBar, 48000));
    controlsFlip(4);

    // History moves, with the controls clicked between them. Every visit to a
    // head must find exactly what was stored there.
    const auto visitHead = [&](const char* what, const History::Result& moved) {
        check(moved.ok, run + what + " goes through: " + moved.error);
        const auto head = headKey(*song.store);
        const auto known = rows.find(head);
        check(known != rows.end(), run + what + " lands on a head the sequence made");
        check(known != rows.end() && known->second == digestProject(*song.store).text,
              run + what + " restores every stored project row of head " + std::to_string(head));
        reopenIfDue();
    };
    const auto keepsControls = [&](const char* what, const std::function<void()>& move) {
        const auto set = controls(*song.store);
        const auto loop = loopSwitch(*song.store);
        move();
        check(controls(*song.store) == set, run + what + " leaves the step-free controls as set");
        check(loopSwitch(*song.store) == loop, run + what + " leaves the Loop switch as set");
    };

    for (int i = 0; i < 4; ++i) {
        keepsControls("Undo", [&] { visitHead("Undo", History(*song.store).undo()); });
        controlsFlip(5 + i);
    }
    for (int i = 0; i < 2; ++i) {
        keepsControls("Redo", [&] { visitHead("Redo", History(*song.store).redo()); });
        controlsFlip(9 + i);
    }
    keepsControls("a move to the root", [&] { visitHead("a move to the root", History(*song.store).moveTo(std::nullopt)); });
    controlsFlip(11);
    keepsControls("a move to the last edit",
                  [&] { visitHead("a move to the last edit", History(*song.store).moveTo(heads.back())); });
    controlsFlip(12);
    while (History(*song.store).canUndo()) {
        const auto previous = headKey(*song.store);
        keepsControls("Undo to the start", [&] { visitHead("Undo to the start", History(*song.store).undo()); });
        if (headKey(*song.store) == previous) {
            check(false, run + "Undo to the start did not advance");
            return;
        }
    }
    check(headKey(*song.store) == heads.front() && rows[heads.front()] == digestProject(*song.store).text,
          run + "Undo all the way restores the song before the first edit");
    controlsFlip(13);
    while (History(*song.store).canRedo()) {
        const auto previous = headKey(*song.store);
        keepsControls("Redo to the end", [&] { visitHead("Redo to the end", History(*song.store).redo()); });
        if (headKey(*song.store) == previous) {
            check(false, run + "Redo to the end did not advance");
            return;
        }
    }
    check(headKey(*song.store) == heads.back() && rows[heads.back()] == digestProject(*song.store).text,
          run + "Redo all the way repeats every edit");

    // A fork: two Undos, then a new edit. The old line is not Redo any more,
    // and Undo of the new edit lands where the fork began.
    visitHead("Undo before the fork", History(*song.store).undo());
    visitHead("Undo before the fork", History(*song.store).undo());
    const auto forkHead = headKey(*song.store);
    controlsFlip(14);
    editStep("an edit after Undo", commitOp("track.rename", {{"id", 21}, {"name", "Forked"}}));
    check(!History(*song.store).canRedo(), run + "a new edit after Undo ends the Redo line");
    keepsControls("Undo of the fork", [&] { visitHead("Undo of the fork", History(*song.store).undo()); });
    check(headKey(*song.store) == forkHead, run + "Undo of the fork lands where it began");
}

// --- the session-layer net over every edit of the sequence ----------------------

void sessionLayerStaysOutside() {
    Song song;
    test::SessionLayerNet net(*song.store);
    check(OpJournal(*song.store)
              .commit(request("transport.setLoop", {{"on", true}, {"start", 4 * kBar}, {"end", 5 * kBar}}))
              .ok,
          "the loop is set before the watched edits");
    // What the Redo-tip capture reads of the session layer: the saved loop range.
    net.arm("the Redo checkpoint", test::SessionLayerNet::Access::writesOnly);
    (void)history_detail::checkpointState(*song.store);
    net.disarm();
    const int checkpointReads = net.reads();
    check(checkpointReads > 0, "the net sees the Redo checkpoint read the saved loop range");
    const auto guarded = [&](const std::string& what, const std::function<bool()>& action) {
        net.arm(what);
        const bool ok = action();
        net.disarm();
        check(ok, what + " goes through");
        net.arm("Undo of " + what, test::SessionLayerNet::Access::readsAndWrites, checkpointReads);
        const auto undone = History(*song.store).undo();
        net.disarm();
        check(undone.ok, "Undo of " + what + ": " + undone.error);
        check(net.reads() >= checkpointReads, "Undo of " + what + " captured its Redo checkpoint first");
        net.arm("Redo of " + what);
        const auto redone = History(*song.store).redo();
        net.disarm();
        check(redone.ok, "Redo of " + what + ": " + redone.error);
    };
    const auto op = [&](const char* type, Payload payload) {
        guarded(type, [&, type, payload] {
            return OpJournal(*song.store).commit(request(type, payload)).ok;
        });
    };
    op("clip.setGain", {{"id", 9}, {"gain", -6.0}});
    op("clip.setName", {{"id", 9}, {"name", "Named"}});
    op("project.insertTempoEvent", {{"pos", 2 * kBar}, {"bpm", 90.0}});
    op("project.insertTimeSignature", {{"pos", 3 * kBar}, {"num", 3}, {"den", 4}});
    op("marker.create", {{"id", 1}, {"pos", 3 * kBar}, {"name", "Verse"}});
    op("track.setMute", {{"id", 22}, {"muted", true}});
    op("track.setSolo", {{"id", 22}, {"soloed", true}});
    op("track.setArm", {{"id", 22}, {"armed", true}});
    op("track.rename", {{"id", 21}, {"name", "Renamed"}});
    op("mixer.setVolume", {{"id", 22}, {"db", -4.5}});
    op("mixer.setPan", {{"id", 22}, {"pan", 0.25}});
    op("clip.create", {{"id", 40}, {"track", 22}, {"kind", "midi"}, {"name", "Riff"}, {"pos", 0}, {"length", kBar}});
    op("note.insert", {{"clip", 40}, {"note", 1}, {"start", 0}, {"dur", 1441440}, {"key", 60}, {"vel", 96}});
    op("clip.move", {{"id", 9}, {"to", 6 * kBar}, {"track", 21}});
    op("clip.resize", {{"id", 9}, {"pos", 6 * kBar}, {"length", 2 * kBar}});
    op("track.create", {{"id", 30}, {"kind", "midi"}, {"name", "New"}});
    op("track.delete", {{"id", 30}});
    op("clip.delete", {{"id", 40}});
    // Preparation is not an operation; only the commit is watched.
    const auto split = clip_edit::prepareSplit(*song.store, 9, 90, clip_edit::TimePoint{0, 6 * kBar + kBar / 2}, 48000);
    check(split.ok, "Split prepares: " + split.error);
    guarded("Split", [&] { return split.ok && clip_edit::commitPrepared(*song.store, split).ok; });
    auto unexpected = net.touched();
    // Deleting a track discards its ephemeral manual Arm override. The same
    // cleanup runs when a track creation is undone or a deletion is redone.
    // Excuse those three phases only for that statement, not for the table:
    // any other read or write they make is still checked.
    const char* const armCleanup[] = {"Undo of track.create", "track.delete", "Redo of track.delete"};
    for (const auto* phase : armCleanup) {
        unexpected.erase(std::string(phase) + " -> session_state");
        auto touches = net.touches(phase);
        touches.erase("delete session_state");
        touches.erase("read session_state key");
        check(touches.empty(), std::string(phase) + " touches the session layer only with the Arm cleanup");
        for (const auto& what : touches) std::printf("        %s: %s\n", phase, what.c_str());
    }
    check(unexpected.empty(), "the watched edits avoid session state apart from deleted tracks' Arm cleanup");
    for (const auto& who : unexpected) std::printf("        touched: %s\n", who.c_str());
}

// --- does the net see a cascade? ------------------------------------------------
//
// The declared-reads inventory's open question 2: does SQLite call the
// authorizer for the child rows a foreign-key cascade deletes? Its W7 (the
// authorizer net in the journal) relies on it for track.delete and clip.delete,
// whose children go by ON DELETE CASCADE. Settled here on a bare database, so
// that the answer does not depend on ADI's schema.
void cascadeSeenByTheAuthorizer() {
    sqlite3* db = nullptr;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        check(false, "an in-memory database opens");
        sqlite3_close(db);
        return;
    }
    const auto run = [&](const char* sql) { return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK; };
    check(run("PRAGMA foreign_keys=ON;"
              "CREATE TABLE parent(id INTEGER PRIMARY KEY);"
              "CREATE TABLE child(id INTEGER PRIMARY KEY, parent INTEGER REFERENCES parent(id) ON DELETE CASCADE);"
              "INSERT INTO parent VALUES(1); INSERT INTO child VALUES(7,1);"),
          "the cascade fixture is built");
    std::set<std::string> seen;
    sqlite3_set_authorizer(
        db,
        [](void* out, int action, const char* first, const char*, const char*, const char*) {
            if (first && (action == SQLITE_DELETE || action == SQLITE_READ))
                static_cast<std::set<std::string>*>(out)->insert(std::string(action == SQLITE_DELETE ? "delete " : "read ") + first);
            return SQLITE_OK;
        },
        &seen);
    check(run("DELETE FROM parent WHERE id=1"), "the parent row is deleted");
    sqlite3_set_authorizer(db, nullptr, nullptr);
    sqlite3_stmt* count = nullptr;
    int children = -1;
    if (sqlite3_prepare_v2(db, "SELECT count(*) FROM child", -1, &count, nullptr) == SQLITE_OK &&
        sqlite3_step(count) == SQLITE_ROW)
        children = sqlite3_column_int(count, 0);
    sqlite3_finalize(count);
    sqlite3_close(db);
    check(children == 0, "the cascade removed the child row");
    check(seen.count("delete parent") == 1, "the authorizer sees the statement's own table");
    check(seen.count("delete child") == 1,
          "the authorizer sees the table a foreign-key cascade deletes from (W7 may rely on it)");
    if (seen.count("delete child") == 0)
        for (const auto& touch : seen) std::printf("        the authorizer saw: %s\n", touch.c_str());
}

// --- a seeded walk (the declared-reads inventory's W9) ---------------------------
//
// The same oracle as the mixed sequence, on random input: edits, step-free
// controls, history moves (Undo, Redo, a move to any point the history list
// still holds, on any branch) and reopens, drawn from a fixed seed. Every head
// the walk makes is remembered with its rows; every later visit must find them;
// no history move may refuse; the controls must stay as set. An edit that
// refuses (a tempo change or a locator where one already is, a clip or device
// that is not there in this branch) is allowed, but it must change nothing.
// On the first failure the walk prints its last ten actions and stops.
//
// Round 3 widened it: audio clips (a real file in the song's folder), a device
// with stored parameters and state, automation writes on a device lane and a
// track lane, take lanes and Copy Take to Main Lane, Split, every tenth reopen a
// Save As first, and walks with an Undo budget small enough that the history is
// compacted again and again. A song that passes the project check before the
// walk must pass it after every edit and every history move (the first finding
// is printed, and the walk goes on).

struct Random {
    std::uint64_t state;
    std::uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    bool coin() { return (next() & 1u) != 0; }
};

std::vector<std::int64_t> rowIds(Store& store, const char* sql) {
    std::vector<std::int64_t> out;
    SQLite::Statement q(store.db(), sql);
    while (q.executeStep()) out.push_back(q.getColumn(0).getInt64());
    return out;
}

constexpr const char* kStateA = "b3aaaa0000000000000000000000aaaa";
constexpr const char* kStateB = "b3bbbb0000000000000000000000bbbb";
constexpr std::int64_t kMedia = 70;
constexpr std::int64_t kChain = 60;
constexpr std::int64_t kDevice = 61;
constexpr std::int64_t kDeviceLane = 71;
constexpr std::int64_t kTrackLane = 72;
constexpr std::int64_t kDeviceData = 81;
constexpr std::int64_t kTrackData = 82;

/// What a recorded file and a plug-in's saved state leave in a song before the
/// walk: content, not edits (media and state blobs are content, ADR-0038). The
/// file is real and lies in the song's own folder, as an imported file does.
void walkContent(Song& song) {
    std::filesystem::create_directories(song.temporary.path() / "audio");
    {
        std::vector<float> silence(96000, 0.0f);
        audio::WavWriter wave(song.temporary.path() / "audio" / "take.wav", 48000, 1, audio::WavFormat::Float32);
        wave.write(silence.data(), static_cast<std::uint32_t>(silence.size()));
        wave.close();
    }
    song.store->db().exec(
        "INSERT INTO media_files(id,hash_blake3,orig_name,rel_path,sample_rate,channels,frames,format) VALUES"
        "(70,'0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef','take.wav','audio/take.wav',"
        "48000,1,96000,'wav')");
    for (const char* hash : {kStateA, kStateB}) {
        SQLite::Statement blob(song.store->db(), "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
        const std::string bytes = std::string("chunk-") + hash;
        blob.bind(1, hash);
        blob.bind(2, bytes.data(), static_cast<int>(bytes.size()));
        blob.bind(3, static_cast<std::int64_t>(bytes.size()));
        blob.exec();
    }
}

OpRequest laneRequest(std::int64_t id, const char* ownerKind, std::int64_t owner, const char* param) {
    return request("automation.createLane",
                   {{"id", id},
                    {"row", {{"id", id}, {"owner_kind", ownerKind}, {"owner_id", owner}, {"param_ref", param},
                             {"param_name", param}, {"time_base", 0}, {"value_domain", "normalized"}, {"unit", ""},
                             {"default_value", 0.5}, {"min_value", nullptr}, {"max_value", nullptr}, {"enabled", 1},
                             {"visible", 0}, {"height", 0}}}});
}

Payload automationPoint(std::uint64_t id, std::int64_t time, double value) {
    return {{"id", id}, {"time", time}, {"value", value}, {"curve", 1}, {"tension", 0.0}};
}

/// One audio clip with the walk's file attached, as one transaction.
std::vector<OpRequest> audioClip(std::int64_t id, std::int64_t track, std::int64_t pos, std::int64_t length) {
    return {request("clip.create", {{"id", id}, {"track", track}, {"kind", "audio"}, {"name", "Audio"},
                                    {"pos", pos}, {"length", length}}),
            request("clip.attachAudio", {{"id", id}, {"media", kMedia}, {"frames", 48000}})};
}

/// `budget` is the Undo budget in steps; zero keeps the project's default.
void seededWalk(std::uint64_t seed, int steps, std::int64_t budget) {
    Song song;
    walkContent(song);
    Random dice{seed * 0x9E3779B97F4A7C15ull + 1};
    std::map<std::int64_t, std::string> rows;  // head -> every stored project row there
    std::vector<std::string> recent;
    bool failed = false;
    bool unclean = false;
    int step = 0;
    std::int64_t nextId = 100;
    int edits = 0, refused = 0, moves = 0, reopens = 0, saves = 0;
    const std::string name = "seed " + std::to_string(seed) + (budget > 0 ? " (budget " + std::to_string(budget) + ")" : "");
    const auto verify = [&](bool ok, const std::string& what) {
        check(ok, name + " step " + std::to_string(step) + ": " + what);
        if (ok || failed) return;
        failed = true;
        std::printf("        the last actions:\n");
        const auto from = recent.size() > 10 ? recent.size() - 10 : std::size_t{0};
        for (auto i = from; i < recent.size(); ++i) std::printf("          %s\n", recent[i].c_str());
    };
    const auto logStep = [&](const std::string& what) { recent.push_back(std::to_string(step) + " " + what); };
    // A song that passes the project check before the walk must pass it after
    // each edit and each history move. Reported once; the walk goes on.
    const bool cleanAtStart = checkProject(*song.store).clean();
    check(cleanAtStart, name + ": the walk's song passes the project check before the walk");
    double checkSeconds = 0;
    const auto walkStarted = std::chrono::steady_clock::now();
    const auto stillClean = [&](const std::string& what) {
        if (!cleanAtStart || unclean) return;
        const auto checkStarted = std::chrono::steady_clock::now();
        const auto report = checkProject(*song.store);
        checkSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - checkStarted).count();
        if (report.clean()) return;
        unclean = true;
        check(false, name + " step " + std::to_string(step) + ": the song passes the project check after " + what);
        for (const auto& finding : report.findings)
            if (finding.severity == Severity::Error)
                std::printf("        %s at %s: %s\n", finding.code.c_str(), finding.where.c_str(), finding.detail.c_str());
        std::printf("        the last actions:\n");
        const auto from = recent.size() > 10 ? recent.size() - 10 : std::size_t{0};
        for (auto i = from; i < recent.size(); ++i) std::printf("          %s\n", recent[i].c_str());
    };
    auto expected = controls(*song.store);
    auto expectedLoop = loopSwitch(*song.store);
    const auto settled = [&](const std::string& what) {
        verify(controls(*song.store) == expected, what + " leaves the step-free controls as set");
        verify(loopSwitch(*song.store) == expectedLoop, what + " leaves the Loop switch as set");
    };
    const auto atKnownHead = [&](const std::string& what) {
        const auto found = rows.find(headKey(*song.store));
        verify(found != rows.end(), what + " lands on a head the walk made");
        verify(found != rows.end() && found->second == digestProject(*song.store).text,
               what + " finds every stored project row of that head");
    };
    const auto position = [&] { return static_cast<std::int64_t>(1 + dice.below(6)) * kBar; };
    const auto commitOp = [&](const char* type, Payload payload) {
        return OpJournal(*song.store).commit(request(type, std::move(payload)));
    };
    const auto commitAll = [&](const std::vector<OpRequest>& requests) { return OpJournal(*song.store).commit(requests); };
    const auto pick = [&](const std::vector<std::int64_t>& from) {
        return from[static_cast<std::size_t>(dice.below(static_cast<int>(from.size())))];
    };
    const auto prepared = [&](const clip_edit::PreparedEdit& edit) {
        return edit.ok ? clip_edit::commitPrepared(*song.store, edit) : CommitResult{};
    };

    if (budget > 0) {
        UndoRetentionPolicy policy;
        policy.maxTransactions = budget;
        check(History(*song.store).setUndoRetentionPolicy(policy).ok, name + ": the Undo budget is set");
    }
    check(commitOp("transport.setLoop", {{"on", true}, {"start", kBar}, {"end", 3 * kBar}}).ok, name + ": the walk's loop");
    expected = controls(*song.store);
    expectedLoop = loopSwitch(*song.store);
    rows[headKey(*song.store)] = digestProject(*song.store).text;

    // The song the walk starts from, built by edits, so that Undo can go below
    // it too: a device with a parameter, a state and an automation lane; a track
    // lane; an audio clip; an audio take lane and a MIDI take lane.
    const auto setup = [&](const char* what, const std::vector<OpRequest>& requests) {
        const auto done = commitAll(requests);
        check(done.ok, name + ": the walk's song: " + what + ": " + done.error);
        rows[headKey(*song.store)] = digestProject(*song.store).text;
    };
    setup("a device chain", {request("chain.create", {{"id", kChain}, {"track", 21}, {"name", "FX"}})});
    setup("a device", {request("device.insert", {{"id", kDevice}, {"chain", kChain}, {"ord", 0}, {"name", "Drive"}})});
    setup("a parameter", {request("device.setParam", {{"dev", kDevice}, {"param", "7"}, {"norm", 0.25}})});
    setup("a state", {request("device.loadState", {{"dev", kDevice}, {"role", "component"}, {"hash", kStateA}})});
    setup("a device lane", {laneRequest(kDeviceLane, "device", kDevice, "7")});
    setup("a track lane", {laneRequest(kTrackLane, "track", 22, "pan")});
    setup("device automation",
          {automation::writePoints(kDeviceData, kDeviceLane, nullptr,
                                   Payload::array({automationPoint(1, kBar, 0.25), automationPoint(2, 3 * kBar, 0.75)}))});
    setup("an audio clip", audioClip(10, 21, 4 * kBar, kBar));
    {
        auto take = audioClip(11, 21, kBar, 2 * kBar);
        take.insert(take.begin(), createTakeLane(*song.store, 302, 21, "Take 1"));
        take.push_back(request("clip.setLane", {{"id", 11}, {"lane", 302}}));
        setup("an audio take", take);
    }
    setup("a MIDI take",
          {createTakeLane(*song.store, 303, 22, "Take 2"),
           request("clip.create", {{"id", 12}, {"track", 22}, {"kind", "midi"}, {"name", "Take"}, {"pos", 0}, {"length", 3 * kBar}}),
           request("note.insert", {{"clip", 12}, {"note", 1}, {"start", 0}, {"dur", 1441440}, {"key", 64}, {"vel", 90}}),
           request("clip.setLane", {{"id", 12}, {"lane", 303}})});
    stillClean("the walk's song is built");

    for (step = 0; step < steps && !failed; ++step) {
        const int kind = dice.below(10);
        if (kind < 4) {
            // An edit.
            const auto head = headKey(*song.store);
            const auto before = digestProject(*song.store).text;
            const auto clips = rowIds(*song.store, "SELECT id FROM clips ORDER BY id");
            const std::int64_t track = dice.coin() ? 21 : 22;
            const int which = dice.below(27);
            std::string what;
            CommitResult done;
            if (which == 0) {
                what = "mute";
                done = commitOp("track.setMute", {{"id", track}, {"muted", dice.coin()}});
            } else if (which == 1) {
                what = "volume";
                done = commitOp("mixer.setVolume", {{"id", track}, {"db", -static_cast<double>(dice.below(24))}});
            } else if (which == 2) {
                what = "pan";
                done = commitOp("mixer.setPan", {{"id", track}, {"pan", static_cast<double>(dice.below(9) - 4) / 4.0}});
            } else if (which == 3) {
                what = "rename";
                done = commitOp("track.rename", {{"id", track}, {"name", "Name " + std::to_string(step)}});
            } else if (which == 4) {
                what = "a tempo change";
                done = commitOp("project.insertTempoEvent",
                                {{"pos", position()}, {"bpm", static_cast<double>(60 + dice.below(100))}});
            } else if (which == 5) {
                what = "a locator";
                done = commitOp("marker.create", {{"id", nextId++}, {"pos", position()}, {"name", "Mark"}});
            } else if (which == 6) {
                what = "a MIDI clip";
                done = commitOp("clip.create", {{"id", nextId++}, {"track", 22}, {"kind", "midi"}, {"name", "Riff"},
                                                {"pos", position()}, {"length", kBar}});
            } else if (which == 7 && !clips.empty()) {
                what = "clip gain";
                done = commitOp("clip.setGain", {{"id", pick(clips)}, {"gain", -static_cast<double>(dice.below(12))}});
            } else if (which == 8) {
                what = "Insert Silence";
                done = prepared(clip_edit::prepareInsertSilence(*song.store, position(), kBar, 48000));
            } else if (which == 9) {
                what = "Delete Time";
                const auto start = position();
                // The initial edit deliberately switches off a completely
                // removed loop. The dedicated Arrangement time-loop test
                // covers that exception to this walk's step-free oracle.
                SQLite::Statement loop(song.store->db(), "SELECT value FROM session_state WHERE key='transport.loop'");
                if (loop.executeStep()) {
                    const auto value = Payload::parse(loop.getColumn(0).getString());
                    if (value.at("start").get<std::int64_t>() >= start &&
                        value.at("end").get<std::int64_t>() <= start + kBar) {
                        logStep("(Delete Time over the whole loop left out)");
                        continue;
                    }
                }
                done = prepared(clip_edit::prepareDeleteTime(*song.store, start, start + kBar, 48000));
            } else if (which == 10 && !clips.empty()) {
                what = "Delete Clip";
                done = commitOp("clip.delete", {{"id", pick(clips)}});
            } else if (which == 11) {
                what = "an audio clip";
                done = commitAll(audioClip(nextId++, 21, position(), kBar));
            } else if (which == 12) {
                what = "a device parameter";
                const char* params[] = {"7", "8", "9"};
                done = commitOp("device.setParam", {{"dev", kDevice},
                                                    {"param", params[static_cast<std::size_t>(dice.below(3))]},
                                                    {"norm", static_cast<double>(dice.below(9)) / 8.0}});
            } else if (which == 13) {
                what = "the device's state";
                done = commitOp("device.loadState",
                                {{"dev", kDevice}, {"role", "component"}, {"hash", dice.coin() ? kStateA : kStateB}});
            } else if (which == 14) {
                what = "the device on or off";
                done = commitOp("device.setEnabled", {{"id", kDevice}, {"enabled", dice.coin()}});
            } else if (which == 15) {
                what = "remove the device";
                done = commitOp("device.remove", {{"id", kDevice}});
            } else if (which == 16) {
                const bool onDevice = dice.coin();
                what = onDevice ? "write device automation" : "write track automation";
                const auto id = static_cast<std::uint64_t>(1 + dice.below(6));
                const auto at = position();
                const auto value = static_cast<double>(dice.below(9)) / 8.0;
                done = OpJournal(*song.store).commit(automation::writePoints(
                    onDevice ? kDeviceData : kTrackData, onDevice ? kDeviceLane : kTrackLane, nullptr,
                    Payload::array({automationPoint(id, at, value)})));
            } else if (which == 17) {
                what = "delete automation points";
                const auto id = static_cast<std::uint64_t>(1 + dice.below(6));
                done = OpJournal(*song.store).commit(
                    automation::deletePoints(kDeviceData, kDeviceLane, nullptr, Payload::array({id})));
            } else if (which == 18) {
                const auto lanes = rowIds(*song.store, "SELECT id FROM lanes WHERE kind='take' ORDER BY id");
                if (lanes.empty()) {
                    logStep("(no take lane)");
                    continue;
                }
                what = "Copy Take to Main Lane";
                const auto lane = pick(lanes);
                const auto owner = song.store->db().execAndGet("SELECT track_id FROM lanes WHERE id=" + std::to_string(lane)).getInt64();
                const auto begin = static_cast<std::int64_t>(dice.below(3)) * kBar;
                done = prepared(clip_edit::prepareTakeToMain(*song.store, owner, lane, clip_edit::TimePoint{0, begin},
                                                             clip_edit::TimePoint{0, begin + kBar}, 48000));
            } else if (which == 19) {
                what = "a take lane";
                const auto lane = nextId++;
                const auto clip = nextId++;
                done = commitAll({createTakeLane(*song.store, lane, 22, "Take"),
                                  request("clip.create", {{"id", clip}, {"track", 22}, {"kind", "midi"}, {"name", "Take"},
                                                          {"pos", position()}, {"length", kBar}}),
                                  request("clip.setLane", {{"id", clip}, {"lane", lane}})});
            } else if (which == 20 && !clips.empty()) {
                what = "Split";
                const auto clip = pick(clips);
                std::int64_t cut = 0;
                {
                    SQLite::Statement extent(song.store->db(), "SELECT pos_ticks,length_ticks FROM clips WHERE id=?");
                    extent.bind(1, clip);
                    if (extent.executeStep()) cut = extent.getColumn(0).getInt64() + extent.getColumn(1).getInt64() / 2;
                }
                done = prepared(clip_edit::prepareSplit(*song.store, clip, nextId++, clip_edit::TimePoint{0, cut}, 48000));
            } else if (which == 21) {
                what = "a new track";
                done = commitOp("track.create", {{"id", nextId++}, {"kind", dice.coin() ? "audio" : "midi"}, {"name", "New"}});
            } else if (which == 22) {
                // Any track but the Main track: the walk's own two take the
                // device, its lanes, the takes and the clips with them.
                const auto tracks = rowIds(*song.store, "SELECT id FROM tracks WHERE kind<>'master' ORDER BY id");
                if (tracks.empty()) {
                    logStep("(no track to delete)");
                    continue;
                }
                what = "Delete Track";
                done = commitOp("track.delete", {{"id", pick(tracks)}});
            } else if (which == 23 && !clips.empty()) {
                what = "a clip move";
                done = commitOp("clip.move", {{"id", pick(clips)}, {"to", position()}, {"track", track}});
            } else if (which == 24 && !clips.empty()) {
                what = "a clip resize";
                const auto at = position();
                done = commitOp("clip.resize", {{"id", pick(clips)}, {"pos", at},
                                                {"length", static_cast<std::int64_t>(1 + dice.below(3)) * kBar / 2}});
            } else if (which == 25) {
                what = "Duplicate Time";
                const auto start = position();
                done = prepared(clip_edit::prepareDuplicateTime(*song.store, start, start + kBar, 48000));
            } else if (which == 26) {
                const auto audio = rowIds(*song.store, "SELECT id FROM clips WHERE kind='audio' ORDER BY id");
                if (audio.empty()) {
                    logStep("(no audio clip to reverse)");
                    continue;
                }
                what = "Reverse";
                const std::vector<std::int64_t> picked{pick(audio)};
                done = prepared(clip_edit::prepareReverse(*song.store, picked, std::nullopt, 48000));
            } else {
                logStep("(no clip to edit)");
                continue;
            }
            logStep(what + (done.ok ? "" : " (refused)"));
            if (done.ok) {
                ++edits;
                const auto now = headKey(*song.store);
                if (now == head)
                    verify(digestProject(*song.store).text == before, what + " with no step changes no row");
                rows[now] = digestProject(*song.store).text;
                verify(loopSwitch(*song.store) == expectedLoop, what + " leaves the Loop switch as set");
                expected = controls(*song.store);
                stillClean(what);
            } else {
                ++refused;
                verify(headKey(*song.store) == head && digestProject(*song.store).text == before,
                       "a refused " + what + " changes nothing");
            }
        } else if (kind < 7) {
            // A control with no step.
            const auto head = headKey(*song.store);
            const auto before = digestProject(*song.store).text;
            const bool on = dice.coin();
            const int which = dice.below(8);
            const char* type = "";
            Payload payload;
            if (which == 0) { type = "transport.setLoopEnabled"; payload = {{"on", on}}; }
            else if (which == 1) {
                // A legacy caller can still move the brace outside Undo.
                type = "transport.setLoop";
                const auto start = position();
                payload = {{"on", on}, {"start", start}, {"end", start + kBar}};
            }
            else if (which == 2) { type = "transport.setMetronome"; payload = {{"on", on}}; }
            else if (which == 3) { type = "transport.setMetronomeOptions"; payload = {{"eighthNotes", on}}; }
            else if (which == 4) { type = "transport.setCountIn"; payload = {{"bars", on ? 2 : 1}}; }
            else if (which == 5) { type = "transport.setPunch"; payload = {{"in", on}, {"out", dice.coin()}}; }
            else if (which == 6) { type = "transport.setSongStart"; payload = {{"on", true}, {"start", position()}}; }
            else { type = "transport.seek"; payload = {{"pos", position()}}; }
            logStep(type + std::string(" ") + payload.dump());
            const auto done = commitOp(type, payload);
            verify(done.ok, std::string(type) + " goes through: " + done.error);
            verify(headKey(*song.store) == head && digestProject(*song.store).text == before,
                   std::string(type) + " makes no Undo step and changes no project row");
            expected = controls(*song.store);
            expectedLoop = loopSwitch(*song.store);
        } else if (kind < 9) {
            // A history move.
            const int which = dice.below(3);
            History::Result moved;
            std::string what;
            if (which == 0) {
                if (!History(*song.store).canUndo()) { logStep("(nothing to undo)"); continue; }
                what = "Undo";
                moved = History(*song.store).undo();
            } else if (which == 1) {
                if (!History(*song.store).canRedo()) { logStep("(nothing to redo)"); continue; }
                what = "Redo";
                moved = History(*song.store).redo();
            } else {
                // A point the history list still offers: every step on every
                // branch, and the song before any edit while history has not
                // been compacted (after that, Undo reaches the retained root).
                const auto timeline = History(*song.store).readTimeline();
                verify(timeline.error.empty(), "the history list reads: " + timeline.error);
                std::vector<std::int64_t> targets;
                for (const auto& point : timeline.steps) targets.push_back(point.step.lastSeq);
                if (timeline.baseSeq == 0) targets.push_back(-1);
                if (targets.empty()) { logStep("(no point to move to)"); continue; }
                const auto target = pick(targets);
                what = "a move to " + std::to_string(target);
                const auto seq = target < 0 ? std::nullopt : std::optional<std::int64_t>(target);
                // A move across a compacted baseline restores a stored point,
                // which the caller must be ready to reload for (history.hpp,
                // moveTo). Asked without that readiness it must refuse and change
                // nothing; the walk has no player or window, so it is that ready
                // caller and asks again, as test_history_retention_fuzz.cpp does.
                const auto head = headKey(*song.store);
                const auto before = digestProject(*song.store).text;
                moved = History(*song.store).moveTo(seq);
                if (!moved.ok && moved.error.find("prepared document reload") != std::string::npos) {
                    verify(headKey(*song.store) == head && digestProject(*song.store).text == before,
                           what + " refused for want of a reload changes nothing");
                    what += " (a stored point)";
                    moved = History(*song.store).moveTo(seq, 0, History::StoredRestore::SessionReloadPrepared);
                }
            }
            logStep(what);
            ++moves;
            verify(moved.ok, what + " goes through: " + moved.error);
            atKnownHead(what);
            settled(what);
            stillClean(what);
        } else {
            // Close and open the song; every tenth time, Save As first.
            ++reopens;
            const auto head = headKey(*song.store);
            const auto before = digestProject(*song.store).text;
            if (reopens % 10 == 1) {
                ++saves;
                const auto target = song.temporary.path() / ("saved-" + std::to_string(saves) + ".adi");
                logStep("Save As " + target.filename().string() + ", then reopen");
                const auto saved = song.store->saveAs(target);
                verify(saved.ok, "Save As goes through: " + saved.error);
                verify(song.store->path().filename() == target.filename(), "after Save As the song is the new file");
                verify(headKey(*song.store) == head && digestProject(*song.store).text == before,
                       "Save As keeps the head and every stored project row");
                settled("Save As");
            } else {
                logStep("reopen");
            }
            song.reopen();
            verify(headKey(*song.store) == head && digestProject(*song.store).text == before,
                   "a reopen keeps the head and every stored project row");
            settled("a reopen");
        }
    }
    stillClean("the walk's last step");
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - walkStarted).count();
    std::printf("  %s: %d steps, %d edits, %d refused, %d history moves, %d reopens (%d after Save As); "
                "%.1f s, %.1f s of it the project check\n",
                name.c_str(), step, edits, refused, moves, reopens, saves, seconds, checkSeconds);
}

}  // namespace

// With no argument, everything. CMake runs it in three parts so that the walks
// run side by side: "sequences" (the mixed sequence, the net and walks 1 to 4),
// "walks" (5 to 8) and "budget" (9 to 12, with a small Undo budget).
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string part = argc > 1 ? argv[1] : "";
    const bool all = part.empty();
    if (!all && part != "sequences" && part != "walks" && part != "budget") {
        std::printf("FAILED -- unknown part '%s' (sequences, walks or budget)\n", part.c_str());
        return 2;
    }
    try {
        std::printf("adi_undo_sequence_tests %s -- ADR-0269: before, Undo, Redo, step-free controls, reopen\n",
                    all ? "(all)" : part.c_str());
        if (all || part == "sequences") {
            for (const int reopenAt : {-1, 0, 3, 7, 12, 20}) mixedSequence(reopenAt);
            sessionLayerStaysOutside();
            cascadeSeenByTheAuthorizer();
            for (std::uint64_t seed = 1; seed <= 4; ++seed) seededWalk(seed, 150, 0);
        }
        if (all || part == "walks")
            for (std::uint64_t seed = 5; seed <= 8; ++seed) seededWalk(seed, 150, 0);
        // A small Undo budget: the history is compacted under the walk.
        if (all || part == "budget")
            for (std::uint64_t seed = 9; seed <= 12; ++seed) seededWalk(seed, 150, 6);
    } catch (const std::exception& e) {
        std::printf("FAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
    std::printf("%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
