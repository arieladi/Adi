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
// reads and writes the saved loop; its failing test is in
// test_undo_declared_reads.cpp. Here the net proves that no OTHER operation in
// the sequence touches the session layer, so a new one cannot slip in.

#include "session_layer_net.hpp"
#include "temp_directory.hpp"

#include "adi/clip_commands.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <cstddef>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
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

    void reopen() {
        if (!store->close()) throw std::runtime_error("the song did not close");
        store.reset();
        StoreError error{};
        store = Store::open(path(), error);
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

std::optional<bool> loopSwitch(Store& store) {
    SQLite::Statement q(store.db(), "SELECT value FROM session_state WHERE key='transport.loop'");
    if (!q.executeStep()) return std::nullopt;
    const auto value = Payload::parse(q.getColumn(0).getString());
    return value.at("on").get<bool>();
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
        control("transport.setLoop", {{"on", odd}});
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
    while (History(*song.store).canUndo())
        keepsControls("Undo to the start", [&] { visitHead("Undo to the start", History(*song.store).undo()); });
    check(headKey(*song.store) == heads.front() && rows[heads.front()] == digestProject(*song.store).text,
          run + "Undo all the way restores the song before the first edit");
    controlsFlip(13);
    while (History(*song.store).canRedo())
        keepsControls("Redo to the end", [&] { visitHead("Redo to the end", History(*song.store).redo()); });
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
    const auto guarded = [&](const std::string& what, const std::function<bool()>& action) {
        net.arm(what);
        const bool ok = action();
        net.disarm();
        check(ok, what + " goes through");
        net.arm("Undo of " + what);
        const auto undone = History(*song.store).undo();
        net.disarm();
        check(undone.ok, "Undo of " + what + ": " + undone.error);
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
    check(net.touched().empty(), "no undoable edit but the time edits reads or writes the session layer");
    for (const auto& who : net.touched()) std::printf("        touched: %s\n", who.c_str());
}

// --- a seeded walk (the declared-reads inventory's W9, a first cut) --------------
//
// The same oracle as the mixed sequence, on random input: edits, step-free
// controls, history moves (Undo, Redo, a move to any point the walk made, on
// any branch) and reopens, drawn from a fixed seed. Every head the walk makes
// is remembered with its rows; every later visit must find them; no history
// move may refuse; the controls must stay as set. An edit that refuses (a
// tempo change or a locator where one already is, a clip that is not there in
// this branch) is allowed, but it must change nothing. On the first failure the
// walk prints its last ten actions and stops.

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

void seededWalk(std::uint64_t seed, int steps) {
    Song song;
    Random dice{seed * 0x9E3779B97F4A7C15ull + 1};
    std::map<std::int64_t, std::string> rows;  // head -> every stored project row there
    std::vector<std::string> recent;
    bool failed = false;
    int step = 0;
    std::int64_t nextId = 100;
    int edits = 0, refused = 0, moves = 0, reopens = 0;
    const auto verify = [&](bool ok, const std::string& what) {
        check(ok, "seed " + std::to_string(seed) + " step " + std::to_string(step) + ": " + what);
        if (ok || failed) return;
        failed = true;
        std::printf("        the last actions:\n");
        const auto from = recent.size() > 10 ? recent.size() - 10 : std::size_t{0};
        for (auto i = from; i < recent.size(); ++i) std::printf("          %s\n", recent[i].c_str());
    };
    const auto logStep = [&](const std::string& what) { recent.push_back(std::to_string(step) + " " + what); };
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
    const auto pick = [&](const std::vector<std::int64_t>& from) {
        return from[static_cast<std::size_t>(dice.below(static_cast<int>(from.size())))];
    };

    check(commitOp("transport.setLoop", {{"on", true}, {"start", kBar}, {"end", 3 * kBar}}).ok, "the walk's loop");
    expected = controls(*song.store);
    expectedLoop = loopSwitch(*song.store);
    rows[headKey(*song.store)] = digestProject(*song.store).text;

    for (step = 0; step < steps && !failed; ++step) {
        const int kind = dice.below(10);
        if (kind < 4) {
            // An edit.
            const auto head = headKey(*song.store);
            const auto before = digestProject(*song.store).text;
            const auto clips = rowIds(*song.store, "SELECT id FROM clips ORDER BY id");
            const std::int64_t track = dice.coin() ? 21 : 22;
            const int which = dice.below(11);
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
                const auto prepared = clip_edit::prepareInsertSilence(*song.store, position(), kBar, 48000);
                if (prepared.ok) done = clip_edit::commitPrepared(*song.store, prepared);
            } else if (which == 9) {
                what = "Delete Time";
                const auto start = position();
                // Delete Time over the whole loop turns the Loop switch off
                // (clip_commands.cpp, "until measured against Live"), and its
                // Undo turns it on again: a time edit writing the session layer,
                // the cause test_undo_declared_reads.cpp already fails on
                // (ADR-0269 d9, d10). The walk leaves that case out so that it
                // proves everything else; the review log asks for Live's reading.
                SQLite::Statement loop(song.store->db(), "SELECT value FROM session_state WHERE key='transport.loop'");
                if (loop.executeStep()) {
                    const auto value = Payload::parse(loop.getColumn(0).getString());
                    if (value.at("start").get<std::int64_t>() >= start &&
                        value.at("end").get<std::int64_t>() <= start + kBar) {
                        logStep("(Delete Time over the whole loop left out)");
                        continue;
                    }
                }
                const auto prepared = clip_edit::prepareDeleteTime(*song.store, start, start + kBar, 48000);
                if (prepared.ok) done = clip_edit::commitPrepared(*song.store, prepared);
            } else if (!clips.empty()) {
                what = "Delete Clip";
                done = commitOp("clip.delete", {{"id", pick(clips)}});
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
            if (which == 0) { type = "transport.setLoop"; payload = {{"on", on}}; }
            else if (which == 1) {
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
                auto target = rows.begin();
                std::advance(target, dice.below(static_cast<int>(rows.size())));
                what = "a move to " + std::to_string(target->first);
                moved = History(*song.store).moveTo(target->first < 0 ? std::nullopt
                                                                      : std::optional<std::int64_t>(target->first));
            }
            logStep(what);
            ++moves;
            verify(moved.ok, what + " goes through: " + moved.error);
            atKnownHead(what);
            settled(what);
        } else {
            // Close and open the song.
            logStep("reopen");
            ++reopens;
            const auto head = headKey(*song.store);
            const auto before = digestProject(*song.store).text;
            song.reopen();
            verify(headKey(*song.store) == head && digestProject(*song.store).text == before,
                   "a reopen keeps the head and every stored project row");
            settled("a reopen");
        }
    }
    std::printf("  seed %llu: %d steps, %d edits, %d refused, %d history moves, %d reopens\n",
                static_cast<unsigned long long>(seed), step, edits, refused, moves, reopens);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        std::printf("adi_undo_sequence_tests -- ADR-0269: before, Undo, Redo, step-free controls, reopen\n");
        for (const int reopenAt : {-1, 0, 3, 7, 12, 20}) mixedSequence(reopenAt);
        sessionLayerStaysOutside();
        for (std::uint64_t seed = 1; seed <= 8; ++seed) seededWalk(seed, 150);
    } catch (const std::exception& e) {
        std::printf("FAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
    std::printf("%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
