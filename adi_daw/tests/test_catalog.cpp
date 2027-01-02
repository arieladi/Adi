// SPDX-License-Identifier: GPL-3.0-or-later
//
// The op catalogue. OPS.md §9.
//
// Every op is checked the same way: apply it, assert the world changed, undo it,
// assert the world came back. That is a stronger check than inspecting the
// stored inverse, because it exercises the inverse the way undo actually will.
//
// The note ops get more attention than the rest: they are the first ops to touch
// a BLOB, so they are the first to exercise the ADR-0009 granularity bound
// through the op system rather than only in a unit test.

#include "temp_directory.hpp"

#include "adi/blob.hpp"
#include "adi/clip_commands.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/store_rows.hpp"
#include "adi/tuning_ops.hpp"
#include "adi/edit_plan.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <vector>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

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

struct Fixture {
    adi::test::TempDirectory temp; // destroyed after store/file members
    fs::path dir;
    std::unique_ptr<Store> store;
    explicit Fixture(const char* n)
        : temp("catalog", n), dir(temp.path()) {
        StoreError e = StoreError::Ok;
        store = Store::createEmpty(dir / "p.adi", e);
        if (store) store->db().exec("INSERT INTO project(id,name) VALUES (1,'Cat')");
    }
};

std::string scalarText(Store& s, const char* sql, std::int64_t id) {
    SQLite::Statement st(s.db(), sql);
    st.bind(1, id);
    return st.executeStep() ? st.getColumn(0).getString() : std::string("<none>");
}
double scalarReal(Store& s, const char* sql, std::int64_t id) {
    SQLite::Statement st(s.db(), sql);
    st.bind(1, id);
    return st.executeStep() ? st.getColumn(0).getDouble() : -999.0;
}
/// A count with no bound parameters. An earlier version of this file reused
/// scalarInt with "WHERE ?=?" and bound only one of the two placeholders, so
/// the condition was `1 = NULL` and every count came back zero -- a test helper
/// failing in a way that looks exactly like the code being wrong.
std::int64_t countRows(Store& s, const char* sql) {
    SQLite::Statement st(s.db(), sql);
    return st.executeStep() ? st.getColumn(0).getInt64() : -1;
}

std::int64_t scalarInt(Store& s, const char* sql, std::int64_t id) {
    SQLite::Statement st(s.db(), sql);
    st.bind(1, id);
    return st.executeStep() ? st.getColumn(0).getInt64() : -999;
}

bool run(OpJournal& j, const char* type, Payload p, std::string& err) {
    OpRequest r;
    r.opType = type;
    r.payload = std::move(p);
    r.label = type;
    const auto res = j.commit(r);
    err = res.error;
    return res.ok;
}

// --- registry shape -------------------------------------------------------------

void testSongScale() {
    Fixture f("song-scale");
    auto& store = *f.store;
    OpJournal journal(store);
    std::string error;
    const auto set = [&](bool on, int root, const char* name) {
        return run(journal, "project.setScaleMode", {{"enabled", on}, {"root", root}, {"scale", name}}, error);
    };
    check(!set(true, 3, "dorian"), "SC-362: scale defaults wait for the reserved project format");
    std::ifstream sql(fs::path(__FILE__).parent_path().parent_path() / "docs/format/pending/scale-mode-1.39.sql");
    if (sql)
        store.db().exec(std::string(std::istreambuf_iterator<char>(sql), {}));
    check(run(journal, "track.create", {{"id", 1}, {"kind", "midi"}, {"name", "Keys"}}, error), "scale track");
    const auto clip = [&](int id) {
        return run(journal, "clip.create", {{"id", id}, {"track", 1}, {"kind", "midi"},
                                           {"pos", id * 5765760}, {"length", 5765760}}, error);
    };
    const auto name = [&](int id) { return scalarText(store, "SELECT scale_id FROM clip_properties WHERE clip_id=?", id); };
    check(clip(1) && name(1) == "major" && scalarInt(store, "SELECT scale_root FROM clip_properties WHERE clip_id=?", 1) == 0,
          "SC-362: a new Set starts with C Major active for new MIDI clips");
    const std::array<std::int64_t, 2> selected{1, 2};
    const auto consolidate = [&] {
        return clip_edit::prepareMidiConsolidation(store, {{1}, {0, 5765760}, {0, 17297280}}, selected,
                                                   edit_plan::Options{48000, {}});
    };
    check(clip(2), "SC-362: create two ordinary MIDI clips with Scale Mode on");
    const auto combined = consolidate();
    check(combined.edit.ok && clip_edit::commitPrepared(store, combined.edit).ok &&
              scalarText(store, "SELECT scale_id FROM clip_properties WHERE clip_id=?", combined.clip) == "major" &&
              scalarInt(store, "SELECT scale_root FROM clip_properties WHERE clip_id=?", combined.clip) == 0 &&
              History(store).undo().ok && name(1) == "major" && name(2) == "major",
          "SC-362: Consolidate keeps C Major and Undo restores both clips. " + combined.edit.error);
    check(History(store).undo().ok, "SC-362: remove the second C Major clip");
    check(set(true, 3, "dorian") && clip(2) && name(2) == "dorian" && name(1) == "major" &&
              scalarInt(store, "SELECT scale_root FROM clip_properties WHERE clip_id=?", 2) == 3,
          "SC-362: a new MIDI clip takes the Set's D sharp Dorian, leaving unselected clips alone");
    check(!consolidate().edit.ok, "SC-362: Consolidate refuses different active scales");
    check(!set(true, 12, "major") && !set(true, 0, "unknown"), "SC-362: reject a bad root or unknown scale");
    check(set(false, 3, "dorian") && clip(3) && countRows(store,
              "SELECT count(*) FROM clip_properties WHERE clip_id=3 AND scale_id IS NOT NULL") == 0 &&
              countRows(store, "SELECT count(*) FROM extensions WHERE scope_kind='clip' AND scope_id=3") == 1,
          "SC-362: a new clip with Scale Mode off remembers the inactive choice");
    const auto consolidateOff = [&](bool shared) {
        const std::array<std::int64_t, 2> pair{3, 4};
        const auto joined = clip_edit::prepareMidiConsolidation(store, {{1}, {0, 3 * 5765760}, {0, 5 * 5765760}},
                                                                 pair, edit_plan::Options{48000, {}});
        if (!joined.edit.ok || !clip_edit::commitPrepared(store, joined.edit).ok)
            return false;
        const auto details = engine::readClipDetails(store, joined.clip, false).clip;
        const bool correct = details && !details->scale.local &&
            (shared ? details->rememberedScale && details->rememberedScale->root == 3 &&
                          details->rememberedScale->id == "dorian" : !details->rememberedScale);
        return History(store).undo().ok && correct;
    };
    check(clip(4) && consolidateOff(true),
          "SC-362 A: clips made with Scale off consolidate and remember the shared inactive scale");
    check(run(journal, "clip.setScale", {{"id", 4}, {"remember", {{"root", 0}, {"scale", "major"},
          {"mask", 2741}}}}, error) && consolidateOff(false),
          "SC-362 A: different inactive choices consolidate without inventing a common memory");
    check(History(store).undo().ok && History(store).undo().ok, "SC-362 A: restore the initial inactive clip");
    check(History(store).undo().ok && History(store).undo().ok && clip(4) && name(4) == "dorian",
          "SC-362: undoing the switch restores the active scale");
    engine::TuningDefinition tuning;
    tuning.id = 1;
    tuning.name = "Test tuning";
    tuning.source = "edo";
    for (int degree = 0; degree < 12; ++degree)
        tuning.degrees.push_back({degree, degree * 100., ""});
    check(run(journal, "tuning.create", {{"id", 1}, {"definition", tunings::definitionPayload(tuning)}}, error) &&
          run(journal, "project.insertKeyEvent", {{"id", 1}, {"pos", 6 * 5765760},
              {"scale", {{"root", 2}, {"scale", "minor"}, {"mask", 1453}, {"tuning", 1},
                         {"degrees", {0, 2, 3, 5, 7, 8, 10}}}}}, error) && clip(5) && clip(6),
          "SC-362 B: make MIDI clips before and at a tuned key change");
    const auto before = engine::readClipDetails(store, 5, false).clip;
    const auto atKey = engine::readClipDetails(store, 6, false).clip;
    check(before && before->scale.local && before->scale.id == "dorian" && before->scale.root == 3,
          "SC-362 B: a later key event leaves the Control Bar default in force");
    check(atKey && !atKey->scale.local && atKey->scale.root == 2 && atKey->scale.id == "minor" &&
          atKey->scale.tuningId == 1 && atKey->scale.degrees.size() == 7,
          "SC-362 B: a covering key event supplies the clip scale and tuning");
    f.store.reset();
    StoreError status{};
    f.store = Store::open(f.dir / "p.adi", status);
    check(f.store && countRows(*f.store,
              "SELECT count(*) FROM project_scale_mode WHERE enabled=1 AND root=3 AND scale_id='dorian'") == 1 &&
              scalarText(*f.store, "SELECT scale_id FROM clip_properties WHERE clip_id=?", 2) == "dorian" &&
              scalarInt(*f.store, "SELECT scale_root FROM clip_properties WHERE clip_id=?", 2) == 3,
          "SC-362: the Set and selected clip reopen in D sharp Dorian");
}

void testControlBarPaste() {
    Fixture staged("control-staged"), plain("control-plain");
    for (const auto* step : {"time-ruler-1.38.sql", "scale-mode-1.39.sql"}) {
        std::ifstream sql(fs::path(__FILE__).parent_path().parent_path() / "docs/format/pending" / step);
        if (sql)
            staged.store->db().exec(std::string(std::istreambuf_iterator<char>(sql), {}));
    }
    std::string error;
    OpJournal settings(*staged.store);
    check(run(settings, "project.setTimeRulerFormat", {{"format", 4}}, error) &&
              run(settings, "project.setScaleMode", {{"enabled", true}, {"root", 3}, {"scale", "dorian"}}, error),
          "SC-361/362: choose a non-default ruler and scale in the staged Set");
    for (auto* song : {staged.store.get(), plain.store.get()}) {
        OpJournal journal(*song);
        check(run(journal, "track.create", {{"id", 1}, {"kind", "midi"}, {"name", "Keys"}}, error) &&
                  run(journal, "clip.create", {{"id", 1}, {"track", 1}, {"kind", "midi"},
                                               {"pos", 0}, {"length", 5765760}}, error),
              "SC-362: create a MIDI clip in each Set");
    }
    const auto paste = [](Store& from, Store& to) {
        const auto copy = clip_edit::copyClip(from, 1, 48000);
        const auto edit = clip_edit::preparePaste(to, copy, 2, 1, {0, 5765760}, 48000);
        return edit.ok && clip_edit::commitPrepared(to, edit).ok &&
               countRows(to, "SELECT count(*) FROM clips WHERE id=2 AND kind='midi'") == 1;
    };
    check(paste(*staged.store, *plain.store) &&
              scalarText(*plain.store, "SELECT scale_id FROM clip_properties WHERE clip_id=?", 2) == "dorian" &&
              scalarInt(*plain.store, "SELECT scale_root FROM clip_properties WHERE clip_id=?", 2) == 3 &&
              !plain.store->db().tableExists("project_scale_mode") && !plain.store->db().tableExists("project_time_ruler"),
          "SC-362: paste the clip scale into a plain Set without adding project settings");
    check(paste(*plain.store, *staged.store) &&
              countRows(*staged.store, "SELECT count(*) FROM clip_properties WHERE clip_id=2 AND scale_id IS NOT NULL") == 0 &&
              countRows(*staged.store, "SELECT count(*) FROM project_scale_mode WHERE root=3 AND scale_id='dorian'") == 1 &&
              countRows(*staged.store, "SELECT count(*) FROM project_time_ruler WHERE format=4") == 1,
          "SC-361/362: a plain clip stays unscaled and leaves the destination scale and ruler alone");
}

void testTimeRulerFormat() {
    Fixture f("ruler");
    std::string error;
    const auto choose = [&](int format) {
        OpJournal journal(*f.store);
        return run(journal, "project.setTimeRulerFormat", {{"format", format}}, error);
    };
    check(!choose(1), "SC-361: no format write before the reserved schema step");
    std::ifstream sql(fs::path(__FILE__).parent_path().parent_path() / "docs/format/pending/time-ruler-1.38.sql");
    if (sql)
        f.store->db().exec(std::string(std::istreambuf_iterator<char>(sql), {}));
    check(choose(5), "SC-361: the Set accepts 29.97 Non-Drop after the format step");
    if (!f.store->db().tableExists("project_time_ruler"))
        return;
    const auto format = [&] { return countRows(*f.store, "SELECT coalesce(max(format),0) FROM project_time_ruler"); };
    check(format() == 5 && !choose(6) && !choose(-1), "SC-361: exactly six choices");
    check(History(*f.store).undo().ok && format() == 0 && History(*f.store).redo().ok && format() == 5,
          "SC-361: Undo returns to Time and Redo restores Non-Drop");
    f.store.reset();
    StoreError status{};
    f.store = Store::open(f.dir / "p.adi", status);
    check(f.store && format() == 5, "SC-361: the format survives closing and reopening this Set");
    Fixture other("ruler-other");
    check(!other.store->db().tableExists("project_time_ruler"), "SC-361: other Sets stay on the released schema");
}

void testRegistryGrew() {
    section("the catalogue");
    const auto& reg = OpRegistry::instance();
    check(reg.all().size() >= 50, "at least 50 ops registered, saw " +
                                      std::to_string(reg.all().size()));
    // A sample across every generation route: hand-written, scalar-generated,
    // blob-touching and ephemeral.
    for (const char* n : {"project.setName", "track.create", "track.setSolo",
                          "mixer.setVolume", "note.insert", "clip.resize",
                          "routing.connect", "transport.play",
                          "project.insertTempoEvent"})
        check(reg.find(n) != nullptr, std::string(n) + " is registered");

    const auto* play = reg.find("transport.play");
    check(play && play->ephemeral, "transport.play is ephemeral");
    check(play && play->scope == Scope::Transport, "and in transport scope");
    check(play && play->fields.empty(),
          "and has an EMPTY schema -- it takes no parameters, which is legal");
    check(play && play->buildInverse == nullptr, "and has no inverse");

    const auto* vol = reg.find("mixer.setVolume");
    check(vol && vol->coalescable, "mixer.setVolume coalesces (a fader drag)");
    check(vol && vol->inverseOp.empty(), "and is symmetric, as coalescing requires");
}

// --- scalar setters ---------------------------------------------------------------

void testScalarSetters() {
    section("scalar setters, apply and undo");
    Fixture f("scalar");
    if (!f.store) return;
    auto& s = *f.store;
    OpJournal j(s);
    History h(s);
    std::string err;

    check(run(j, "track.create", {{"id", 1}, {"kind", "midi"}, {"name", "T"}}, err),
          "track created: " + err);

    // name, solo, arm and monitor mode, each applied then undone.
    check(run(j, "track.setSolo", {{"id", 1}, {"soloed", true}}, err), "solo: " + err);
    check(scalarInt(s, "SELECT soloed FROM tracks WHERE id=?", 1) == 1, "track is soloed");
    check(h.undo().ok, "undo solo");
    check(scalarInt(s, "SELECT soloed FROM tracks WHERE id=?", 1) == 0, "solo undone");

    check(run(j, "track.setArm", {{"id", 1}, {"armed", true}}, err), "arm: " + err);
    check(scalarInt(s, "SELECT record_armed FROM tracks WHERE id=?", 1) == 1, "armed");
    check(h.undo().ok, "undo arm");
    check(scalarInt(s, "SELECT record_armed FROM tracks WHERE id=?", 1) == 0, "arm undone");

    check(run(j, "track.setInput", {{"id", 1}, {"input", "in:3"}}, err), "input: " + err);
    check(scalarText(s, "SELECT input_ref FROM tracks WHERE id=?", 1) == "in:3", "input set");
    check(h.undo().ok, "undo input");
    check(scalarText(s, "SELECT IFNULL(input_ref,'<null>') FROM tracks WHERE id=?", 1) ==
              "<null>",
          "input reverts to NULL, not to empty string -- the inverse kept the type");

    // mixer_strip keys on track_id, not id. The table-driven generator has to
    // get that right or it silently edits nothing.
    check(run(j, "mixer.setVolume", {{"id", 1}, {"db", -6.5}}, err), "volume: " + err);
    check(scalarReal(s, "SELECT volume_db FROM mixer_strip WHERE track_id=?", 1) == -6.5,
          "fader moved on the right row -- mixer_strip keys on track_id");
    check(h.undo().ok, "undo volume");
    check(scalarReal(s, "SELECT volume_db FROM mixer_strip WHERE track_id=?", 1) == 0.0,
          "fader restored");

    // A missing row must fail rather than silently updating nothing.
    check(!run(j, "track.setSolo", {{"id", 999}, {"soloed", true}}, err),
          "setting a field on a nonexistent row fails");
}

// --- clips ---------------------------------------------------------------------

void testClips() {
    section("clips");
    Fixture f("clips");
    if (!f.store) return;
    auto& s = *f.store;
    OpJournal j(s);
    History h(s);
    std::string err;

    check(run(j, "track.create", {{"id", 1}, {"kind", "midi"}, {"name", "T"}}, err), "track");
    check(run(j, "clip.create",
              {{"id", 5}, {"track", 1}, {"kind", "midi"}, {"name", "Riff"},
               {"pos", 0}, {"length", 23063040}}, err),
          "clip created: " + err);
    check(scalarInt(s, "SELECT COUNT(*) FROM clips WHERE id=?", 5) == 1, "clip exists");

    check(run(j, "clip.resize", {{"id", 5}, {"pos", 5765760}, {"length", 11531520}}, err),
          "resized: " + err);
    check(scalarInt(s, "SELECT pos_ticks FROM clips WHERE id=?", 5) == 5765760, "moved");
    check(scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 5) == 11531520, "shortened");
    check(h.undo().ok, "undo resize");
    check(scalarInt(s, "SELECT pos_ticks FROM clips WHERE id=?", 5) == 0, "pos restored");
    check(scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 5) == 23063040,
          "length restored");

    check(run(j, "clip.delete", {{"id", 5}}, err), "deleted: " + err);
    check(scalarInt(s, "SELECT COUNT(*) FROM clips WHERE id=?", 5) == 0, "gone");
    check(h.undo().ok, "undo delete");
    check(scalarText(s, "SELECT name FROM clips WHERE id=?", 5) == "Riff",
          "the capture brought the clip back with its name");
}

// --- notes: the first ops through the blob layer -----------------------------------

void testNotes() {
    section("notes (ADR-0009 blob granularity, via ops)");
    Fixture f("notes");
    if (!f.store) return;
    auto& s = *f.store;
    OpJournal j(s);
    History h(s);
    std::string err;

    check(run(j, "track.create", {{"id", 1}, {"kind", "midi"}, {"name", "T"}}, err), "track");
    check(run(j, "clip.create",
              {{"id", 5}, {"track", 1}, {"kind", "midi"}, {"pos", 0},
               {"length", 23063040}}, err), "clip");

    const auto noteCount = [&]() -> int {
        const auto blob = s.getEventStream(5, "notes");
        if (!blob) return 0;
        StreamReader<NoteRecord> r(*blob, FourCC::Notes);
        return r.ok() ? static_cast<int>(r.count()) : -1;
    };
    const auto findNote = [&](std::uint64_t id) -> std::optional<NoteRecord> {
        const auto blob = s.getEventStream(5, "notes");
        if (!blob) return std::nullopt;
        StreamReader<NoteRecord> r(*blob, FourCC::Notes);
        if (!r.ok()) return std::nullopt;
        for (std::uint32_t i = 0; i < r.count(); ++i)
            if (auto n = r.at(i); n && n->note_id == id) return n;
        return std::nullopt;
    };

    check(noteCount() == 0, "no notes yet");
    check(run(j, "note.insert",
              {{"clip", 5}, {"note", 1}, {"start", 0}, {"dur", 1441440},
               {"key", 60}, {"vel", 100}}, err), "inserted C4: " + err);
    check(noteCount() == 1, "one note");
    check(findNote(1) && findNote(1)->key == 60, "it is C4");

    // Inserted out of order; the writer keeps the stream sorted because the
    // header advertises SortedByTime and a reader may believe it.
    check(run(j, "note.insert",
              {{"clip", 5}, {"note", 3}, {"start", 2882880}, {"dur", 1441440},
               {"key", 67}}, err), "inserted a later note");
    check(run(j, "note.insert",
              {{"clip", 5}, {"note", 2}, {"start", 1441440}, {"dur", 1441440},
               {"key", 64}}, err), "inserted a middle note");
    check(noteCount() == 3, "three notes");
    {
        const auto blob = s.getEventStream(5, "notes");
        StreamReader<NoteRecord> r(*blob, FourCC::Notes);
        bool sorted = true;
        for (std::uint32_t i = 1; i < r.count(); ++i)
            if (r.at(i)->start_ticks < r.at(i - 1)->start_ticks) sorted = false;
        check(sorted, "the stream is kept sorted by time despite out-of-order inserts");
    }

    // A duplicate note id must be refused, not silently reassigned -- same rule
    // as object ids (ADR-0021 §7.3).
    check(!run(j, "note.insert",
               {{"clip", 5}, {"note", 1}, {"start", 0}, {"dur", 1}, {"key", 60}}, err),
          "a duplicate note id is refused");

    check(run(j, "note.setVelocity", {{"clip", 5}, {"note", 2}, {"vel", 30}}, err),
          "velocity set: " + err);
    check(findNote(2) && findNote(2)->vel_on == 30, "velocity is 30");
    check(h.undo().ok, "undo velocity");
    check(findNote(2) && findNote(2)->vel_on == 100,
          "velocity restored to the default the insert used");

    check(!run(j, "note.setVelocity", {{"clip", 5}, {"note", 2}, {"vel", 0}}, err),
          "velocity 0 is refused (SPEC 6.3.1 says 1..127)");
    check(!run(j, "note.setVelocity", {{"clip", 5}, {"note", 2}, {"vel", 200}}, err),
          "velocity 200 is refused");

    check(run(j, "note.move", {{"clip", 5}, {"note", 2}, {"start", 4324320}, {"key", 72}}, err),
          "moved: " + err);
    check(findNote(2) && findNote(2)->key == 72, "pitch changed");
    check(h.undo().ok, "undo move");
    check(findNote(2) && findNote(2)->key == 64 && findNote(2)->start_ticks == 1441440,
          "both pitch and time restored");

    check(!run(j, "note.resize", {{"clip", 5}, {"note", 2}, {"dur", 0}}, err),
          "a zero-length note is refused (SPEC 6.3.1 says dur > 0)");

    check(run(j, "note.delete", {{"clip", 5}, {"note", 2}}, err), "deleted: " + err);
    check(noteCount() == 2, "two notes left");
    check(h.undo().ok, "undo delete");
    check(noteCount() == 3, "three again");
    const auto back = findNote(2);
    check(back && back->key == 64 && back->vel_on == 100 && back->start_ticks == 1441440,
          "the captured note came back with every field intact");

    // ADR-0009: the blob for THIS clip changed and nothing else did.
    check(scalarInt(s, "SELECT COUNT(*) FROM event_streams WHERE clip_id=?", 5) == 1,
          "one notes blob for the clip, not one per note");
}

// --- tempo, signature, routing -------------------------------------------------

void testTempoAndRouting() {
    section("tempo, signature and routing");
    Fixture f("tempo");
    if (!f.store) return;
    auto& s = *f.store;
    OpJournal j(s);
    History h(s);
    std::string err;

    check(run(j, "project.insertTempoEvent", {{"pos", 0}, {"bpm", 120.0}}, err),
          "tempo at 0: " + err);
    check(run(j, "project.insertTempoEvent", {{"pos", 46126080}, {"bpm", 140.0}}, err),
          "tempo change");
    check(countRows(s, "SELECT COUNT(*) FROM tempo_map") == 2, "two tempo events");
    check(h.undo().ok, "undo the change");
    check(countRows(s, "SELECT COUNT(*) FROM tempo_map") == 1, "one left");

    check(run(j, "project.removeTempoEvent", {{"pos", 0}}, err), "removed: " + err);
    check(countRows(s, "SELECT COUNT(*) FROM tempo_map") == 0, "none left");
    check(h.undo().ok, "undo the removal");
    check(scalarReal(s, "SELECT bpm FROM tempo_map WHERE pos_ticks=?", 0) == 120.0,
          "the captured tempo came back at the right bpm");

    check(run(j, "project.insertTimeSignature", {{"pos", 0}, {"num", 7}, {"den", 8}}, err),
          "7/8: " + err);
    check(scalarInt(s, "SELECT numerator FROM time_signature_map WHERE pos_ticks=?", 0) == 7,
          "signature stored");

    check(run(j, "track.create", {{"id", 1}, {"kind", "midi"}, {"name", "A"}}, err), "track A");
    check(run(j, "track.create", {{"id", 2}, {"kind", "group"}, {"name", "B"}}, err), "track B");
    check(run(j, "routing.connect",
              {{"id", 1}, {"srcKind", "track"}, {"src", 1}, {"dstKind", "track"},
               {"dst", 2}, {"kind", "main"}}, err), "connected: " + err);
    check(scalarInt(s, "SELECT COUNT(*) FROM routing WHERE id=?", 1) == 1, "connection exists");

    // ADR-0029 removed 'bus'; the CHECK should still refuse it.
    check(!run(j, "routing.connect",
               {{"id", 2}, {"srcKind", "bus"}, {"src", 1}, {"dstKind", "track"},
                {"dst", 2}, {"kind", "main"}}, err),
          "a 'bus' endpoint kind is refused by the schema (ADR-0029)");

    check(run(j, "routing.disconnect", {{"id", 1}}, err), "disconnected: " + err);
    check(h.undo().ok, "undo disconnect");
    check(scalarInt(s, "SELECT src_id FROM routing WHERE id=?", 1) == 1,
          "the capture restored the connection's source");
    const auto beforeDuplicate = j.count();
    check(!run(j, "routing.connect",
               {{"id", 2}, {"srcKind", "track"}, {"src", 1}, {"dstKind", "track"},
                {"dst", 2}, {"kind", "main"}}, err) &&
              err.find("already has an enabled main output") != std::string::npos &&
              j.count() == beforeDuplicate,
          "connecting a second enabled main route refuses atomically");
    const Payload captured = {{"id", 3}, {"src_kind", "track"}, {"src_id", 1},
                              {"dst_kind", "track"}, {"dst_id", 2}, {"kind", "main"}};
    const auto beforeCaptured = j.count();
    check(!run(j, "routing.connect",
               {{"id", 3}, {"srcKind", "track"}, {"src", 1}, {"dstKind", "track"},
                {"dst", 2}, {"kind", "main"}, {"row", captured}}, err) &&
              err.find("already has an enabled main output") != std::string::npos &&
              j.count() == beforeCaptured,
          "a captured main row's default is also subject to duplicate protection");
    s.db().exec("DELETE FROM routing WHERE id=3; "
                "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,enabled) "
                "VALUES(2,'track',1,'track',2,'main',0) ON CONFLICT(id) DO UPDATE SET enabled=0");
    check(!run(j, "routing.setEnabled", {{"id", 2}, {"enabled", true}}, err) &&
              scalarInt(s, "SELECT enabled FROM routing WHERE id=?", 2) == 0,
          "enabling a disabled duplicate refuses");
    check(run(j, "routing.setEnabled", {{"id", 1}, {"enabled", false}}, err) &&
              run(j, "routing.setEnabled", {{"id", 2}, {"enabled", true}}, err),
          "an alternate route can be enabled after the old one is disabled");
    s.db().exec("UPDATE routing SET enabled=1 WHERE id=1");
    check(run(j, "routing.disconnect", {{"id", 2}}, err) && h.undo().ok &&
              scalarInt(s, "SELECT enabled FROM routing WHERE id=?", 2) == 1,
          "undo restores an already stored duplicate for deterministic legacy replay");
}

// --- ephemeral, for real this time ------------------------------------------------

void testEphemeralTransport() {
    section("transport ops are ephemeral for real now");
    Fixture f("transport");
    if (!f.store) return;
    auto& s = *f.store;
    OpJournal j(s);
    History h(s);
    std::string err;

    check(run(j, "track.create", {{"id", 1}, {"kind", "midi"}, {"name", "Real"}}, err),
          "a real edit");
    const auto headAfterEdit = h.head();

    check(run(j, "transport.play", Payload::object(), err), "play: " + err);
    check(run(j, "transport.seek", {{"pos", 5765760}}, err), "seek: " + err);
    check(run(j, "transport.stop", Payload::object(), err), "stop: " + err);

    check(h.head() == headAfterEdit,
          "three transport ops did not move the undo head");

    const auto step = h.nextUndo();
    check(step && step->label == "track.create",
          "Ctrl-Z still lands on the last real EDIT, not on stop");

    check(j.count() == 4, "but all four ops are in the log -- the audit trail keeps them");
    check(countRows(s, "SELECT COUNT(*) FROM ops WHERE tags='ephemeral'") == 3,
          "three of them tagged ephemeral");

    // Undoing still works, and undoes the edit rather than a transport op.
    check(h.undo().ok, "undo");
    check(countRows(s, "SELECT COUNT(*) FROM tracks") == 0,
          "the track is gone -- undo reached past the transport ops");

    // Their payloads are still validated: an empty schema is CLOSED, not absent.
    check(!run(j, "transport.play", {{"unexpected", 1}}, err),
          "transport.play rejects an unknown field -- empty means closed, not anything goes");
    check(!run(j, "transport.seek", Payload::object(), err),
          "transport.seek still requires its position");
}

void testUnwarpedTempoRampTensionAndLeadIn() {
    section("unwarped audio clip length follows tempo ramp tension and first-event lead-in");
    Fixture f("tempo_unwarped_tension");
    if (!f.store) return;
    auto& s = *f.store;
    OpJournal j(s);
    History h(s);
    std::string err;

    constexpr std::int64_t kBeat = 5765760;
    constexpr std::int64_t kRampEnd = 16 * kBeat;
    constexpr std::int64_t kInitialLength = 8 * kBeat;

    check(run(j, "track.create", {{"id", 1}, {"kind", "audio"}, {"name", "Vocals"}}, err), "audio track: " + err);
    s.db().exec("INSERT INTO media_files(id, hash_blake3) VALUES (1, 'aaa')");
    check(run(j, "project.insertTempoEvent", {{"id", 1}, {"pos", 0}, {"bpm", 120.0}, {"curve", 2}, {"tension", 0.0}}, err),
          "initial bezier tempo point: " + err);
    check(run(j, "project.insertTempoEvent", {{"id", 2}, {"pos", kRampEnd}, {"bpm", 180.0}, {"curve", 0}, {"tension", 0.0}}, err),
          "ramp target tempo point: " + err);
    check(run(j, "clip.create", {{"id", 10}, {"track", 1}, {"kind", "audio"}, {"pos", 0}, {"length", kInitialLength}}, err),
          "audio clip: " + err);
    check(run(j, "clip.attachAudio", {{"id", 10}, {"media", 1}, {"frames", 96000}}, err), "attach audio: " + err);

    const auto roundLength = [](const engine::TempoMap& map, double duration) {
        auto end = map.secondsToTicks(duration);
        if (end < std::numeric_limits<std::int64_t>::max() &&
            duration - map.ticksToSeconds(end) > map.ticksToSeconds(end + 1) - duration)
            ++end;
        return std::max<std::int64_t>(1, end);
    };
    const std::vector<rows::TempoEvent> straightRows = {
        {0, 120.0, 2, 0.0, std::nullopt},
        {kRampEnd, 180.0, 0, 0.0, std::nullopt},
    };
    const std::vector<rows::TempoEvent> bentRows = {
        {0, 120.0, 2, 0.8, std::nullopt},
        {kRampEnd, 180.0, 0, 0.0, std::nullopt},
    };
    const std::vector<rows::TempoEvent> leadInRows = {
        {kRampEnd, 180.0, 0, 0.0, std::nullopt},
    };
    const double originalDuration = engine::TempoMap::fromRows(straightRows).ticksToSeconds(kInitialLength);
    const auto expectedAfterLeadIn = roundLength(engine::TempoMap::fromRows(leadInRows), originalDuration);
    const auto expectedAfterBend = roundLength(engine::TempoMap::fromRows(bentRows),
        engine::TempoMap::fromRows(leadInRows).ticksToSeconds(expectedAfterLeadIn));

    check(run(j, "project.removeTempoEvent", {{"pos", 0}}, err), "remove tick-0 tempo: " + err);
    const auto lengthAfterRemove = scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 10);
    check(lengthAfterRemove == expectedAfterLeadIn,
          "removing tick-0 tempo uses first event's 180 BPM lead-in, not hardcoded 120 BPM");

    check(run(j, "project.insertTempoEvent",
              {{"id", 1}, {"pos", 0}, {"bpm", 120.0}, {"curve", 2}, {"tension", 0.8}}, err),
          "insert bent tempo ramp: " + err);
    const auto lengthAfterBend = scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 10);
    check(lengthAfterBend == expectedAfterBend && lengthAfterBend != kInitialLength,
          "bending a Bezier tempo ramp updates unwarped clip length using tension");

    check(h.undo().ok && scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 10) == lengthAfterRemove,
          "undo bent tempo restores lead-in length");
    check(h.undo().ok && scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 10) == kInitialLength,
          "undo tick-0 removal restores original length");
    check(h.redo().ok && h.redo().ok &&
          scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 10) == lengthAfterBend,
          "redo replays exact bent length");

    // Start with the bent map this time. Losing its tension while reading
    // the old clock changes the wall time even if the 180 BPM lead-in is right.
    const auto bentDuration = engine::TempoMap::fromRows(bentRows).ticksToSeconds(lengthAfterBend);
    check(run(j, "project.removeTempoEvent", {{"pos", 0}}, err), "remove the bent start: " + err);
    const auto constantTicks = scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 10);
    const double ticksAt180 = bentDuration * 3.0 * static_cast<double>(kBeat);
    check(std::abs(static_cast<double>(constantTicks) - ticksAt180) <= 0.501,
          "removing a bent first tempo keeps the unwarped duration at the new lead-in rate");
    check(h.undo().ok && scalarInt(s, "SELECT length_ticks FROM clips WHERE id=?", 10) == lengthAfterBend,
          "undo restores the bent clip length exactly");
}

}  // namespace

int main() {
    // Unbuffered, so the last line before a crash survives. On Windows a
    // crashing test binary loses its whole block-buffered stdout, and the
    // harness then prints a blank line where a failure should be -- which is
    // how adi_device_tests' 383 KB overrun looked like a harness glitch for
    // two runs before anyone ran the binary directly.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("adi_catalog_tests -- OPS.md 9\n\n");
    try {
        testTimeRulerFormat();
        testSongScale();
        testControlBarPaste();
        testRegistryGrew();
        testScalarSetters();
        testClips();
        testNotes();
        testTempoAndRouting();
        testUnwarpedTempoRampTensionAndLeadIn();
        testEphemeralTransport();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}
