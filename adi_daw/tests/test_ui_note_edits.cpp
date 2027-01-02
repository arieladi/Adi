// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Note Editor's edits and Insert Empty MIDI Clip(s), without a window (STEP-7-PLAN 7.7 step 3):
// what each gesture's batch holds, its label, what it selects, and what it refuses.

#include "adi/ui/clip_edits.hpp"
#include "adi/ui/lane_shapes.hpp"
#include "adi/ui/note_edits.hpp"
#include "adi/ui/note_filters.hpp"
#include "adi/blob.hpp"
#include "adi/store.hpp"
#include "adi/ui/op_submitter.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace adi;
using namespace adi::ui;
using engine::ClipDetails;
using engine::ClipNote;

int g_checks = 0, g_failures = 0;
void check(bool cond, const std::string &what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
const auto beat = textproj::kPPQ;

ClipDetails clip() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration, int velocity) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = static_cast<std::uint8_t>(velocity);
        return n;
    };
    c.notes = {note(3, 60, 0, beat, 100), note(9, 64, beat, 2 * beat, 120), note(4, 126, 0, kShortestNote, 5)};
    return c;
}

void adding() {
    const auto c = clip();
    check(freeNoteId(c) == 10 && freeNoteId(ClipDetails{}) == 1, "a free id is one past the highest, never zero");
    const auto e = addNote(c, 3 * beat, beat, 67);
    check(e.refusal.empty() && e.ops.size() == 1 && e.ops[0].opType == "note.insert" && e.ops[0].label == "Add Note" &&
              e.ops[0].payload ==
                  Payload({{"clip", 7}, {"note", std::uint64_t{10}}, {"start", 3 * beat}, {"dur", beat}, {"key", 67}, {"vel", 100}}) &&
              e.select == std::vector<std::uint64_t>{10},
          "a new note: one note.insert with a free id, selected");
    check(addNote(c, 0, 1, 60).ops[0].payload.at("dur") == kShortestNote, "a new note is never shorter than the shortest");
    check(addNote(c, 0, beat, 60, 500).ops[0].payload.at("vel") == 127 && addNote(c, 0, beat, 60, 0).ops[0].payload.at("vel") == 1,
          "its velocity stays within 1 to 127");
    check(!addNote(c, 0, beat, 128).refusal.empty() && !addNote(c, 0, beat, -1).refusal.empty(), "there is no key past the ends");
}

void deleting() {
    const auto c = clip();
    const auto one = deleteNotes(c, {9});
    check(one.ops.size() == 1 && one.ops[0].opType == "note.delete" && one.ops[0].label == "Delete Note" &&
              one.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{9}}}) && one.select.empty(),
          "one note deleted: one note.delete, nothing selected after");
    const auto two = deleteNotes(c, {3, 9, 555});
    check(two.ops.size() == 2 && two.ops[0].label == "Delete Notes", "several: one op each, a note the clip does not hold is left out");
    check(deleteNotes(c, {}).ops.empty() && deleteNotes(c, {}).refusal.empty(), "none selected: nothing to do");
    auto wide = c;
    constexpr std::uint64_t highId = (std::uint64_t{1} << 63) + 7;
    wide.notes.front().id = highId;
    const auto ordered = deleteNotes(wide, {9, highId, 9, 555});
    check(ordered.ops.size() == 2 && ordered.ops[0].payload.at("note") == highId &&
              ordered.ops[1].payload.at("note") == std::uint64_t{9},
          "indexed selection keeps clip order and full note IDs, ignoring duplicates and unknown IDs");
}

void moving() {
    const auto c = clip();
    const auto e = moveNotes(c, {3, 9}, beat, 2);
    check(e.ops.size() == 2 && e.ops[0].opType == "note.move" && e.ops[0].label == "Move Notes" &&
              e.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{3}}, {"start", beat}, {"key", 62}}) &&
              e.ops[1].payload == Payload({{"clip", 7}, {"note", std::uint64_t{9}}, {"start", 2 * beat}, {"key", 66}}) &&
              e.select == std::vector<std::uint64_t>({3, 9}),
          "two notes moved together: a note.move each, with start and key, still selected");
    check(moveNotes(c, {3}, 0, 0).ops.empty() && moveNotes(c, {3}, 0, 0).refusal.empty(), "a drag that ends where it began writes nothing");
    check(moveNotes(c, {3}, -beat, 0).ops[0].payload.at("start") == -beat, "a note may start before the clip's start");
    // The chord keeps its shape at the ruler's ends.
    const auto up = moveNotes(c, {3, 4}, 0, 12);
    check(up.ops.size() == 2 && up.ops[0].payload.at("key") == 61 && up.ops[1].payload.at("key") == 127,
          "an octave up with a note one key from the top moves both one key");
    const auto down = moveNotes(c, {3, 9}, 0, -100);
    check(down.ops[0].payload.at("key") == 0 && down.ops[1].payload.at("key") == 4, "and down, both stop when the lowest reaches key 0");
    check(moveNotes(c, {3}, beat, 0).ops[0].label == "Move Note", "one note is named in the singular");
}

struct NoteWrites {
    sqlite3 *db;
    unsigned count = 0;
    explicit NoteWrites(Store &store) : db(store.db().getHandle()) {
        sqlite3_update_hook(db, [](void *context, int, const char *, const char *table, sqlite3_int64) {
            if (std::strcmp(table, "event_streams") == 0)
                ++static_cast<NoteWrites *>(context)->count;
        }, this);
    }
    ~NoteWrites() { sqlite3_update_hook(db, nullptr, nullptr); }
};

void longNoteGesture() {
    constexpr std::size_t count = 2000;
    constexpr std::int64_t clipId = 11;
    test::TempDirectory folder("ui_note_edits", "long-gesture");
    StoreError error{};
    auto store = Store::createNewProject(folder.path() / "notes.adi", error);
    check(store != nullptr, "long gesture: create project");
    if (!store)
        return;
    store->db().exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(11,2,'midi',0,5765760000)");
    std::vector<NoteRecord> notes(count);
    std::vector<std::uint64_t> selection;
    selection.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto &note = notes[i];
        note.start_ticks = static_cast<std::int64_t>(i) * beat / 4;
        note.dur_ticks = beat / 8;
        note.note_id = i + 1;
        note.key = 60;
        note.vel_on = 100;
        note.probability = 10000;
        selection.push_back(note.note_id);
    }
    const auto original = writeStream<NoteRecord>(FourCC::Notes, notes, 1, StreamFlags::SortedByTime);
    check(store->putEventStream(clipId, "notes", original), "long gesture: seed 2,000 native notes");
    const auto details = engine::readClipDetails(*store, clipId);
    check(details.clip && details.clip->notes.size() == count, "long gesture: read the original notes in the editor");
    if (!details.clip)
        return;
    auto &db = store->db();
    engine::ProjectView view;
    view.refresh(*store);
    OpSubmitter submitter(*store, view);
    const Payload selectionBefore{{"selection", {{"clip", clipId}}}};
    NoteWrites writes(*store);
    const auto start = std::chrono::steady_clock::now();
    auto edit = withOverlaps(*details.clip, moveNotes(*details.clip, selection, 0, 1));
    if (!edit.refusal.empty() || edit.ops.empty()) {
        check(false, "long gesture: transpose the selected notes");
        return;
    }
    edit.ops.front().selBefore = selectionBefore;
    const auto result = submitter.submit(std::move(edit.ops));
    const auto commitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const auto step = submitter.nextUndo();
    const auto bytes = db.execAndGet("SELECT COALESCE(SUM(length(payload)+COALESCE(length(inverse),0)),0) FROM ops").getInt64();
    std::printf("2,000-note transpose: %.2f ms, %u stream writes, %zu journal rows, %lld journal bytes\n",
                commitMs, writes.count, result.seqs.size(), static_cast<long long>(bytes));
    check(result.ok && writes.count == 1 && result.seqs.size() == 1,
          "long gesture: one canonical note-stream write and one journal row");
    check(step && step->label == "Move Notes" && step->opCount == 1,
          "long gesture: one named Undo step");
    check(bytes < static_cast<std::int64_t>(count) * 512, "long gesture: linear journal payload budget");
    const auto changed = engine::readClipDetails(*store, clipId);
    check(changed.clip && changed.clip->notes.size() == count &&
              std::all_of(changed.clip->notes.begin(), changed.clip->notes.end(), [](const auto &note) { return note.key == 61; }),
          "long gesture: the transpose reached every note");
    if (!result)
        return;
    writes.count = 0;
    const auto undoStart = std::chrono::steady_clock::now();
    const auto undone = submitter.undo();
    const auto undoMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - undoStart).count();
    std::printf("2,000-note Undo: %.2f ms, %u stream writes\n", undoMs, writes.count);
    check(undone.ok && undone.selBefore == selectionBefore && store->getEventStream(clipId, "notes") == original,
          "long gesture: Undo restores the exact original stream and selection");
    check(writes.count == 1, "long gesture: Undo restores the stream once");
}

void multiClipNoteGesture() {
    test::TempDirectory folder("ui_note_edits", "multiple-clips");
    StoreError error{};
    auto store = Store::createNewProject(folder.path() / "notes.adi", error);
    check(store != nullptr, "multi-clip gesture: create project");
    if (!store)
        return;
    auto &db = store->db();
    db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(11,2,'midi',0,5765760),(12,3,'midi',0,5765760)");
    const auto edit = [] {
        std::vector<OpRequest> requests;
        for (const int id : {1, 2})
            for (const int clipId : {11, 12})
                requests.push_back(note_edits_detail::op("note.insert",
                    {{"clip", clipId}, {"note", id}, {"start", (id - 1) * beat / 2}, {"dur", beat / 4}, {"key", 59 + id}},
                    "Draw Notes"));
        return requests;
    };
    engine::ProjectView view;
    view.refresh(*store);
    OpSubmitter submitter(*store, view);
    NoteWrites writes(*store);
    db.exec("CREATE TEMP TRIGGER deny_second BEFORE INSERT ON event_streams WHEN new.clip_id=12 BEGIN SELECT RAISE(ABORT,'refused'); END");
    const auto refused = submitter.submit(edit());
    check(!refused && !submitter.nextUndo() && !store->getEventStream(11, "notes") && !store->getEventStream(12, "notes"),
          "multi-clip gesture: failure on the second clip rolls back both streams and history");
    db.exec("DROP TRIGGER deny_second");
    writes.count = 0;
    const auto committed = submitter.submit(edit());
    check(committed.ok && writes.count == 2 && committed.seqs.size() == 2,
          "multi-clip gesture: one stream write and one journal row per clip");
    check(submitter.nextUndo() && submitter.nextUndo()->label == "Draw Notes" && submitter.nextUndo()->opCount == 2,
          "multi-clip gesture: one Undo step for all clips");
    check(submitter.undo().ok && !store->getEventStream(11, "notes") && !store->getEventStream(12, "notes"),
          "multi-clip gesture: one Undo restores both clips' absent streams");
}

void resizing() {
    const auto c = clip();
    const auto e = resizeNotes(c, {3, 9}, beat);
    check(e.ops.size() == 2 && e.ops[0].opType == "note.resize" && e.ops[0].label == "Resize Notes" &&
              e.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{3}}, {"dur", 2 * beat}}) &&
              e.ops[1].payload.at("dur") == 3 * beat,
          "the ends moved a beat later: a note.resize each");
    const auto shrink = resizeNotes(c, {3, 4}, -2 * beat);
    check(shrink.ops.size() == 1 && shrink.ops[0].payload.at("dur") == kShortestNote,
          "shortened past nothing, a note stops at the shortest; one already there is left alone");
    const auto trim = trimNotes(c, {9}, beat);
    check(trim.ops.size() == 2 && trim.ops[0].opType == "note.move" &&
              trim.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{9}}, {"start", 2 * beat}, {"key", 64}}) &&
              trim.ops[1].opType == "note.resize" && trim.ops[1].payload.at("dur") == beat && trim.ops[0].label == "Resize Note",
          "the start moved a beat later: the note starts later and ends where it did, as one batch");
    const auto past = trimNotes(c, {9}, 10 * beat);
    check(past.ops[0].payload.at("start") == beat + 2 * beat - kShortestNote && past.ops[1].payload.at("dur") == kShortestNote,
          "the start stops a shortest note before the end");
    const auto earlier = trimNotes(c, {9}, -beat);
    check(earlier.ops[0].payload.at("start") == 0 && earlier.ops[1].payload.at("dur") == 3 * beat, "moved earlier, the note grows");
    check(trimNotes(c, {4}, beat).ops.empty(), "a note already the shortest cannot be trimmed");
}

void velocities() {
    const auto c = clip();
    const auto e = changeVelocities(c, {3, 9, 4}, 10);
    check(e.ops.size() == 3 && e.ops[0].opType == "note.setVelocity" && e.ops[0].label == "Change Velocity" &&
              e.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{3}}, {"vel", 110}}) &&
              e.ops[1].payload.at("vel") == 127 && e.ops[2].payload.at("vel") == 15,
          "velocities raised by 10, each within 1 to 127");
    check(changeVelocities(c, {4}, -50).ops[0].payload.at("vel") == 1, "and lowered, never under 1");
    check(changeVelocities(c, {3}, 0).ops.empty(), "no change writes nothing");
}

void activating() {
    auto c = clip();
    const auto off = toggleNotesActive(c, {3, 9});
    check(off.ops.size() == 2 && off.ops[0].opType == "note.setMute" && off.ops[0].label == "Deactivate Notes" &&
              off.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{3}}, {"muted", true}}) &&
              off.select == std::vector<std::uint64_t>({3, 9}),
          "0 on two active notes deactivates both, still selected");
    c.notes[0].active = false;
    const auto mixed = toggleNotesActive(c, {3, 9});
    check(mixed.ops.size() == 1 && mixed.ops[0].payload.at("note") == 9 && mixed.ops[0].payload.at("muted") == true,
          "with one already off, only the other is deactivated");
    c.notes[1].active = false;
    const auto on = toggleNotesActive(c, {3, 9});
    check(on.ops.size() == 2 && on.ops[0].payload.at("muted") == false && on.ops[0].label == "Activate Notes",
          "with all of them off, 0 activates them");
    check(toggleNotesActive(c, {4}).ops[0].label == "Deactivate Note" && toggleNotesActive(c, {}).ops.empty(),
          "one note is named in the singular; none selected does nothing");
}

void refusals() {
    auto audio = clip();
    audio.kind = "audio";
    auto broken = clip();
    broken.notesProblem = "duplicate note ids";
    for (const auto &c : {audio, broken}) {
        check(!addNote(c, 0, beat, 60).refusal.empty() && addNote(c, 0, beat, 60).ops.empty() &&
                  !deleteNotes(c, {3}).refusal.empty() && !moveNotes(c, {3}, beat, 0).refusal.empty() &&
                  !resizeNotes(c, {3}, beat).refusal.empty() && !trimNotes(c, {3}, 1).refusal.empty() &&
                  !changeVelocities(c, {3}, 1).refusal.empty() && !toggleNotesActive(c, {3}).refusal.empty(),
              c.kind == "audio" ? "an audio clip has no notes to edit" : "a clip whose notes could not be read refuses every edit");
    }
    check(deleteNotes(broken, {3}).refusal.find("duplicate note ids") != std::string::npos, "and says what is wrong with them");
}

void clipFields() {
    const auto bar = textproj::kWhole;
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    c.lengthTicks = 2 * bar;
    check(endMarkerOf(c) == 2 * bar && loopLengthOf(c) == 2 * bar, "with no End marker or loop of its own, the clip's length gives both");
    const auto start = setClipStart(c, beat);
    check(start.ops.size() == 1 && start.ops[0].opType == "clip.setStartMarker" && start.ops[0].label == "Set Clip Start" &&
              start.ops[0].payload == Payload({{"id", 7}, {"ticks", beat}}),
          "Start: one clip.setStartMarker");
    check(setClipStart(c, 0).ops.empty() && setClipStart(c, 0).refusal.empty(), "Start where it is writes nothing");
    check(!setClipStart(c, 2 * bar).refusal.empty() && !setClipStart(c, -1).refusal.empty(),
          "Start at or past the End, or before the beginning, is refused");
    const auto end = setClipEnd(c, bar);
    check(end.ops.size() == 1 && end.ops[0].opType == "clip.setEndMarker" && end.ops[0].payload == Payload({{"id", 7}, {"ticks", bar}}) &&
              end.ops[0].label == "Set Clip End",
          "End: one clip.setEndMarker");
    check(!setClipEnd(c, 0).refusal.empty() && setClipEnd(c, 2 * bar).ops.empty(), "End at the Start is refused; where it is, nothing");

    // The Loop switch: a clip that never had a window gets Start to End; one that has keeps it.
    const auto on = toggleClipLoop(c);
    check(on.ops.size() == 1 && on.ops[0].label == "Activate Loop" &&
              on.ops[0].payload == Payload({{"id", 7}, {"on", true}, {"start", 0}, {"length", 2 * bar}}),
          "the Loop switch on a clip with no loop window: on, from Start to End");
    c.loopStartTicks = beat;
    c.loopLengthTicks = bar;
    check(toggleClipLoop(c).ops[0].payload == Payload({{"id", 7}, {"on", true}}), "with a window already, only the switch");
    c.loopEnabled = true;
    const auto off = toggleClipLoop(c);
    check(off.ops[0].payload == Payload({{"id", 7}, {"on", false}}) && off.ops[0].label == "Deactivate Loop", "and off, the same");
    const auto moved = setClipLoop(c, 2 * beat, bar);
    check(moved.ops.size() == 1 && moved.ops[0].label == "Set Loop Position" &&
              moved.ops[0].payload == Payload({{"id", 7}, {"on", true}, {"start", 2 * beat}, {"length", bar}}),
          "the loop's Position: the window moved, the switch as it is");
    check(setClipLoop(c, beat, 2 * bar).ops[0].label == "Set Loop Length" && setClipLoop(c, beat, bar).ops.empty(),
          "its Length; and the same window writes nothing");
    check(!setClipLoop(c, -1, bar).refusal.empty() && !setClipLoop(c, 0, 0).refusal.empty(), "a loop before the beginning, or with no length, is refused");
    c.loopEnabled = false;
    const auto setOn = setClipLoop(c, beat, bar, true);
    check(setOn.ops.size() == 1 && setOn.ops[0].payload == Payload({{"id", 7}, {"on", true}, {"start", beat}, {"length", bar}}),
          "Live's Set on the loop keeps the window and switches the loop on");
    c.loopEnabled = true;

    const auto signature = setClipSignature(c, 3, 4);
    check(signature.ops.size() == 1 && signature.ops[0].opType == "clip.setTimeSignature" &&
              signature.ops[0].payload == Payload({{"id", 7}, {"num", 3}, {"den", 4}}) &&
              signature.ops[0].label == "Change Clip Time Signature",
          "the Signature: one clip.setTimeSignature");
    check(setClipSignature(c, 4, 4).ops.size() == 1, "4/4 on a clip that inherits is still the clip's own choice");
    c.signature.local = true;
    check(setClipSignature(c, 4, 4).ops.empty(), "and writes nothing once it is");
    check(!setClipSignature(c, 0, 4).refusal.empty() && !setClipSignature(c, 100, 4).refusal.empty() &&
              !setClipSignature(c, 3, 5).refusal.empty() && !setClipSignature(c, 3, 32).refusal.empty(),
          "1 to 99 over 1, 2, 4, 8 or 16; anything else is refused");

    // What is typed.
    check(parseBarsBeats("2.0.0") == BarsBeats{2, 0, 0} && parseBarsBeats("1. 2. 3") == BarsBeats{1, 2, 3} &&
              parseBarsBeats("4") == BarsBeats{4, 0, 0} && parseBarsBeats("0:1") == BarsBeats{0, 1, 0},
          "a length as bars, beats and sixteenths from zero, the later ones 0 when left out");
    check(!parseBarsBeats("") && !parseBarsBeats("two") && !parseBarsBeats("1.2.3.4") && !parseBarsBeats("1234567"),
          "nothing, words, a fourth part and an endless number are not lengths");
    const textproj::Meter four{0, 4, 4}, six{0, 6, 8};
    check(ticksOf(BarsBeats{1, 2, 1}, four) == bar + 2 * beat + beat / 4 && ticksOf(BarsBeats{1, 1, 0}, six) == 3 * beat + beat / 2,
          "a length in ticks, in the clip's meter");
    check(barsBeats(ticksOf(BarsBeats{3, 1, 2}, four), four) == BarsBeats{3, 1, 2}, "and back");
    check(parseSignature("3/4") == std::pair<std::int64_t, std::int64_t>{3, 4} &&
              parseSignature("6 8") == std::pair<std::int64_t, std::int64_t>{6, 8} &&
              parseSignature(" 12 / 16 ") == std::pair<std::int64_t, std::int64_t>{12, 16},
          "a signature as 3/4 or 6 8");
    check(!parseSignature("3") && !parseSignature("3/4/4") && !parseSignature("three four") && !parseSignature(""),
          "one number, three, or words are not signatures");
}

void scales() {
    check(kScales.size() == 35 && std::string(kScales.front().name) == "Major" && findScale("major")->mask == 2741,
          "the catalogue starts with Major, whose mask is the engine's default");
    bool rooted = true, distinct = true;
    for (std::size_t i = 0; i < kScales.size(); ++i) {
        rooted = rooted && (kScales[i].mask & 1) != 0 && kScales[i].mask <= 0xfff;
        for (std::size_t j = i + 1; j < kScales.size(); ++j)
            distinct = distinct && std::string(kScales[i].id) != kScales[j].id && std::string(kScales[i].name) != kScales[j].name;
    }
    check(rooted && distinct, "every scale holds its root, and no id or name is used twice");
    check(findScale("minor-pentatonic")->mask == scaleMask({0, 3, 5, 7, 10}) && findScale("nowhere") == nullptr,
          "a scale is found by its id; an id from elsewhere is not in the catalogue");
    const auto major = findScale("major")->mask;
    check(inScale(60, 0, major) && !inScale(61, 0, major) && inScale(62, 2, major) && !inScale(60, 2, major) && inScale(1, 2, major),
          "a key belongs to a scale by its distance above the root, in every octave");
    check(nearestInScale(60, 0, major) == 60 && nearestInScale(61, 0, major) == 60 && nearestInScale(66, 0, major) == 65 &&
              nearestInScale(63, 0, findScale("minor-pentatonic")->mask) == 63,
          "the nearest key of the scale: itself, or the lower of two as near");
    check(nearestInScale(127, 1, scaleMask({0})) == 121 && nearestInScale(0, 1, scaleMask({0})) == 1 && nearestInScale(64, 0, 0) == 64,
          "at the ruler's ends it stays within the keys; an empty scale moves nothing");
}

void utilities() {
    const auto c = clip(); // C3 at 0 for a beat; E3 at beat 1 for two; F#8 at 0, the shortest
    const auto up = transposeNotes(c, {}, 12);
    check(up.ops.size() == 3 && up.ops[0].label == "Transpose Notes" && up.ops[0].payload.at("key") == 61 &&
              up.ops[2].payload.at("key") == 127 && up.select.empty(),
          "Transpose with none selected moves every note, stopping together at the top key; nothing becomes selected");
    const auto one = transposeNotes(c, {3}, -12);
    check(one.ops.size() == 1 && one.ops[0].payload.at("key") == 48 && one.select == std::vector<std::uint64_t>{3},
          "with one selected, only that note, and it stays selected");
    const auto fit = fitNotesToScale(c, {}, 0, findScale("major")->mask);
    check(fit.ops.size() == 1 && fit.ops[0].opType == "note.move" && fit.ops[0].label == "Fit to Scale" &&
              fit.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{4}}, {"start", 0}, {"key", 125}}),
          "Fit to Scale moves only the note outside the scale, to the nearest key in it");
    const auto invert = invertNotes(c, {3, 9});
    check(invert.ops.size() == 2 && invert.ops[0].payload.at("key") == 64 && invert.ops[1].payload.at("key") == 60 &&
              invert.ops[0].label == "Invert Notes",
          "Invert swaps the lowest and the highest");
    const auto twice = stretchNotes(c, {3, 9}, 2, 1);
    check(twice.ops.size() == 3 && twice.ops[0].opType == "note.resize" && twice.ops[0].payload.at("dur") == 2 * beat &&
              twice.ops[1].opType == "note.move" && twice.ops[1].payload.at("start") == 2 * beat &&
              twice.ops[2].payload.at("dur") == 4 * beat && twice.ops[0].label == "Stretch Notes",
          "x2: starts and lengths doubled from the first start");
    const auto half = stretchNotes(c, {9}, 1, 2);
    check(half.ops.size() == 1 && half.ops[0].opType == "note.resize" && half.ops[0].payload.at("dur") == beat,
          "/2 on one note: its start is where the stretch is from, its length halves");
    check(stretchNotes(c, {4}, 1, 2).ops.empty(), "a note already the shortest is not made shorter");
    const auto reverse = reverseNotes(c, {3, 9});
    check(reverse.ops.size() == 2 && reverse.ops[0].payload.at("start") == 2 * beat && reverse.ops[1].payload.at("start") == 0 &&
              reverse.ops[0].label == "Reverse Notes",
          "Reverse: the first note ends where the last ended, the last starts where the first did");
    const auto legato = legatoNotes(c, {});
    check(legato.ops.size() == 1 && legato.ops[0].opType == "note.resize" && legato.ops[0].payload.at("note") == 4 &&
              legato.ops[0].payload.at("dur") == beat && legato.ops[0].label == "Legato",
          "Legato: a note lasts until the next later start; with no loop or end, the last keeps its length");
    {
        // SC-236: Live carries the last note to the loop end, or to the end of the time selection.
        auto looped = clip();
        looped.loopEnabled = true;
        looped.loopStartTicks = 0;
        looped.loopLengthTicks = 4 * beat;
        const auto toLoop = legatoNotes(looped, {});
        const auto last = std::find_if(toLoop.ops.begin(), toLoop.ops.end(), [](const auto &op) {
            return op.payload.at("note") == 9;
        });
        check(toLoop.ops.size() == 2 && last != toLoop.ops.end() && last->opType == "note.resize" &&
                  last->payload.at("dur") == 3 * beat,
              "SC-236: Legato carries the last note to the end of the loop");
        const auto toRange = legatoNotes(looped, {}, 6 * beat);
        const auto ranged = std::find_if(toRange.ops.begin(), toRange.ops.end(), [](const auto &op) {
            return op.payload.at("note") == 9;
        });
        check(ranged != toRange.ops.end() && ranged->payload.at("dur") == 5 * beat,
              "SC-236: with a time selection, the last note reaches its end");
        auto marked = clip();
        marked.endMarkerTicks = 8 * beat;
        const auto toMarker = legatoNotes(marked, {9});
        check(toMarker.ops.size() == 1 && toMarker.ops[0].payload.at("dur") == 7 * beat,
              "SC-236: an unlooped clip's last note reaches the End marker");
        check(legatoNotes(looped, {}, 2 * beat).ops.size() == 1,
              "SC-236: a last note already past the selection's end keeps its length");
    }
    auto broken = clip();
    broken.notesProblem = "duplicate note ids";
    check(!transposeNotes(broken, {}, 1).refusal.empty() && !fitNotesToScale(broken, {}, 0, 2741).refusal.empty() &&
              !invertNotes(broken, {}).refusal.empty() && !stretchNotes(broken, {}, 2, 1).refusal.empty() &&
              !reverseNotes(broken, {}).refusal.empty() && !legatoNotes(broken, {}).refusal.empty(),
          "a clip whose notes could not be read refuses the utilities too");

    ClipDetails plain;
    plain.id = 7;
    plain.kind = "midi";
    const auto scale = setClipScale(plain, 2, "dorian", findScale("dorian")->mask);
    check(scale.ops.size() == 1 && scale.ops[0].opType == "clip.setScale" && scale.ops[0].label == "Change Clip Scale" &&
              scale.ops[0].payload == Payload({{"id", 7}, {"root", 2}, {"scale", "dorian"}, {"mask", findScale("dorian")->mask}}),
          "the clip's scale: one clip.setScale with its root, id and mask");
    check(!setClipScale(plain, 12, "dorian", 2741).refusal.empty() && !setClipScale(plain, 0, "", 2741).refusal.empty() &&
              !setClipScale(plain, 0, "odd", 2740).refusal.empty(),
          "a root past B, no id, or a scale without its root is refused");
    plain.scale.local = true;
    check(setClipScale(plain, plain.scale.root, plain.scale.id, plain.scale.mask).ops.empty(), "the same scale again writes nothing");
}

void copies() {
    auto c = clip(); // C3 at 0 for a beat; E3 at beat 1 for two; F#8 at 0, the shortest
    c.notes[1].active = false;
    c.notes[1].releaseVelocity = 40;
    c.notes[1].channel = 3;
    const auto copy = copyNotes(c, {3, 9}, 4 * beat, 2, "Copy Notes");
    check(copy.ops.size() == 3 && copy.ops[0].opType == "note.insert" && copy.ops[0].label == "Copy Notes" &&
              copy.ops[0].payload.at("note") == 10 && copy.ops[0].payload.at("start") == 4 * beat &&
              copy.ops[0].payload.at("key") == 62 && copy.ops[0].payload.at("dur") == beat && copy.ops[0].payload.at("vel") == 100 &&
              copy.ops[1].payload.at("note") == 11 && copy.ops[1].payload.at("key") == 66 && copy.ops[1].payload.at("velOff") == 40 &&
              copy.ops[1].payload.at("chan") == 3 && copy.ops[2].opType == "note.setMute" &&
              copy.ops[2].payload == Payload({{"clip", 7}, {"note", std::uint64_t{11}}, {"muted", true}}) &&
              copy.select == std::vector<std::uint64_t>({10, 11}),
          "copies take new ids, their originals' length, velocities and channel, stay deactivated, and are selected");
    const auto top = copyNotes(c, {3, 4}, 0, 12, "Copy Notes");
    check(top.ops[0].payload.at("key") == 61 && top.ops[1].payload.at("key") == 127, "copies stop together at the top key");
    check(copyNotes(c, {}, beat, 0, "Copy Notes").ops.empty() && copyNotes(c, {555}, beat, 0, "Copy Notes").ops.empty(),
          "nothing selected, or a note the clip does not hold, copies nothing");
    check(spanOf(c, {3, 9}) == 3 * beat && spanOf(c, {3}) == beat && spanOf(c, {}) == 0, "the span the notes cover");
}

void drawing() {
    const auto c = clip(); // C3 at 0 for a beat; E3 at beat 1 for two; F#8 at 0, the shortest
    const auto stroke = drawNotes(c, {0, beat, 2 * beat, 3 * beat}, beat, 64);
    check(stroke.ops.size() == 2 && stroke.ops[0].opType == "note.insert" && stroke.ops[0].label == "Draw Notes" &&
              stroke.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{10}}, {"start", 0}, {"dur", beat}, {"key", 64}, {"vel", 100}}) &&
              stroke.ops[1].payload.at("start") == 3 * beat && stroke.ops[1].payload.at("note") == 11 &&
              stroke.select == std::vector<std::uint64_t>({10, 11}),
          "a stroke draws a note at each step, skipping the steps a note on that key already fills");
    check(drawNotes(c, {5 * beat}, beat, 60).ops[0].label == "Draw Note" && drawNotes(c, {}, beat, 60).ops.empty(),
          "one step is one note; no step, nothing");
    check(drawNotes(c, {0}, 1, 10).ops[0].payload.at("dur") == kShortestNote && !drawNotes(c, {0}, beat, 128).refusal.empty(),
          "a drawn note is never shorter than the shortest, and there is no key past the top");
    // SC-234: Pitch Lock off, a stroke draws a melody across the keys. What it draws over is Live's overlap
    // rule's (manual 10.5.4), as the editor's commit applies it: a start overlapped is erased, a tail shortened.
    const auto melody = drawMelody(c, {{0, 60}, {beat, 62}, {2 * beat, 64}, {3 * beat, 65}}, beat, 90);
    check(melody.refusal.empty() && melody.ops.size() == 4 && melody.ops[0].label == "Draw Notes" &&
              melody.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{10}}, {"start", 0}, {"dur", beat}, {"key", 60}, {"vel", 90}}) &&
              melody.ops[1].payload.at("key") == 62 && melody.ops[2].payload.at("key") == 64 &&
              melody.ops[3].payload.at("key") == 65 && melody.ops[3].payload.at("start") == 3 * beat &&
              melody.select == std::vector<std::uint64_t>({10, 11, 12, 13}),
          "a note at each step on the key the stroke crossed there, all selected");
    const auto findOp = [](const NoteEdit &e, const char *type, std::uint64_t id) -> const OpRequest * {
        for (const auto &o : e.ops)
            if (o.opType == type && o.payload.contains("note") && o.payload.at("note") == id)
                return &o;
        return nullptr;
    };
    const auto resolved = withOverlaps(c, melody);
    const auto *shortened = findOp(resolved, "note.resize", 9);
    check(findOp(resolved, "note.delete", 3) != nullptr && findOp(resolved, "note.delete", 9) == nullptr && shortened != nullptr &&
              shortened->payload.at("dur") == beat,
          "the C3 whose start it draws on is erased; the E3 (beats 1 to 3) whose tail it crosses ends at beat 2");
    {
        // The review's case: a long C3 the stroke reaches only at its tail is shortened, not deleted.
        ClipDetails longNotes;
        longNotes.id = 7;
        longNotes.kind = "midi";
        ClipNote low, high;
        low.id = 1;
        low.key = 60;
        low.durationTicks = 4 * beat;
        low.velocity = 100;
        high = low;
        high.id = 2;
        high.key = 67;
        longNotes.notes = {low, high};
        const auto drawn = withOverlaps(longNotes, drawMelody(longNotes, {{0, 62}, {beat, 62}, {2 * beat, 64}, {3 * beat, 60}}, beat));
        const auto *cut = findOp(drawn, "note.resize", 1);
        check(findOp(drawn, "note.delete", 1) == nullptr && cut != nullptr && cut->payload.at("dur") == 3 * beat &&
                  findOp(drawn, "note.delete", 2) == nullptr && findOp(drawn, "note.resize", 2) == nullptr,
              "a 4-beat C3 the stroke crosses at beat 3 now ends there; the G3 it never crosses stays");
    }
    check(drawMelody(c, {{5 * beat, 40}}, beat).ops.size() == 1 && drawMelody(c, {{5 * beat, 40}}, beat).ops[0].label == "Draw Note" &&
              drawMelody(c, {}, beat).ops.empty() && drawMelody(c, {{0, 128}}, beat).ops.empty(),
          "one step is one note; no step, or no key there, nothing");
}

void chordEditing() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = 80;
        return n;
    };
    // A C major seventh chord at 0 (C3 E3 G3 B3), and a lone D3 a bar later.
    c.notes = {note(1, 60, 0, beat), note(2, 64, 0, beat), note(3, 67, 0, beat), note(4, 71, 0, beat), note(5, 62, 4 * beat, 2 * beat)};
    check(kChordTypes.size() == 14 && std::string(kChordTypes[0].name) == "Major" && kChordTypes[1].above[0] == 3,
          "the chord types start with Major and Minor");
    const auto minor = makeChords(c, {5}, kChordTypes[1]);
    check(minor.ops.size() == 2 && minor.ops[0].opType == "note.insert" && minor.ops[0].label == "Insert Chord" &&
              minor.ops[0].payload.at("clip") == 7 && minor.ops[0].payload.at("note") == std::uint64_t{6} &&
              minor.ops[0].payload.at("start") == 4 * beat && minor.ops[0].payload.at("dur") == 2 * beat &&
              minor.ops[0].payload.at("key") == 65 && minor.ops[0].payload.at("vel") == 80 &&
              minor.ops[1].payload.at("key") == 69 && minor.select == std::vector<std::uint64_t>({5, 6, 7}),
          "a minor chord on D3 adds F3 and A3 with the root's start, length and velocity; all three selected");
    {
        // What the root carries, its chord's notes carry (the outside review of 18 November).
        auto carried = c;
        carried.notes[4].releaseVelocity = 33;
        carried.notes[4].channel = 5;
        carried.notes[4].probability = 5000;
        carried.notes[4].tuningCents = 12.0f;
        carried.notes[4].active = false;
        const auto kept = makeChords(carried, {5}, kChordTypes[1]);
        check(kept.ops.size() == 4 && kept.ops[0].payload.at("velOff") == 33 && kept.ops[0].payload.at("chan") == 5 &&
                  kept.ops[0].payload.at("prob") == 5000 && kept.ops[0].payload.at("cents") == 12.0 &&
                  kept.ops[1].opType == "note.setMute" && kept.ops[1].payload.at("note") == std::uint64_t{6} &&
                  kept.ops[3].opType == "note.setMute",
              "a chord's notes carry the root's release velocity, channel, chance, tuning and deactivation");
        // Two roots a major third apart: an augmented chord on each wants G#3 twice; it is added once.
        auto two = c;
        two.notes = {note(1, 60, 0, beat), note(2, 64, 0, beat)};
        const auto once = makeChords(two, {1, 2}, kChordTypes[3]);
        int gSharp = 0;
        for (const auto &o : once.ops)
            gSharp += o.opType == "note.insert" && o.payload.at("key") == 68 ? 1 : 0;
        check(gSharp == 1, "two roots that want the same chord note get it once");
    }
    const auto seventh = makeChords(c, {1}, kChordTypes[6]);
    check(seventh.ops.empty() && seventh.refusal.empty(), "a chord whose notes are all there already adds nothing");
    auto high = c;
    high.notes = {note(1, 125, 0, beat)};
    check(makeChords(high, {1}, kChordTypes[0]).ops.empty(), "notes past the top key are left out");

    const auto up = invertChords(c, {1, 2, 3, 4, 5}, true);
    check(up.ops.size() == 1 && up.ops[0].opType == "note.move" && up.ops[0].label == "Invert Chord Up" &&
              up.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{1}}, {"start", 0}, {"key", 72}}),
          "inversion up: the chord's lowest note goes up an octave; a lone note is not a chord");
    const auto down = invertChords(c, {1, 2, 3, 4}, false);
    check(down.ops.size() == 1 && down.ops[0].payload.at("note") == 4 && down.ops[0].payload.at("key") == 59 &&
              down.ops[0].label == "Invert Chord Down",
          "inversion down: its highest note goes down an octave");
    const auto drop2 = dropVoicing(c, {1, 2, 3, 4}, {2}, "Drop 2");
    check(drop2.ops.size() == 1 && drop2.ops[0].payload.at("note") == 3 && drop2.ops[0].payload.at("key") == 55 && drop2.ops[0].label == "Drop 2",
          "Drop 2: the second note from the top goes down an octave");
    const auto drop3 = dropVoicing(c, {1, 2, 3, 4}, {3}, "Drop 3");
    check(drop3.ops.size() == 1 && drop3.ops[0].payload.at("note") == 2 && drop3.ops[0].payload.at("key") == 52, "Drop 3: the third");
    const auto drop24 = dropVoicing(c, {1, 2, 3, 4}, {2, 4}, "Drop 2+4");
    check(drop24.ops.size() == 2 && drop24.ops[1].payload.at("note") == 1 && drop24.ops[1].payload.at("key") == 48, "Drop 2+4: both");
    check(dropVoicing(c, {1, 2}, {3}, "Drop 3").ops.empty(), "a chord with fewer notes than the place asked for is left as it is");

    // Lengths: C3 for two beats at 0, C3 again at beat 1, E3 at beat 1 for four.
    c.notes = {note(1, 60, 0, 2 * beat), note(2, 60, beat, beat), note(3, 64, beat, 4 * beat), note(4, 67, 3 * beat, beat)};
    const auto fixed = fixedLengths(c, {1, 3}, beat);
    check(fixed.ops.size() == 2 && fixed.ops[0].opType == "note.resize" && fixed.ops[0].payload.at("dur") == beat &&
              fixed.ops[0].label == "Fixed Lengths" && fixed.select == std::vector<std::uint64_t>({1, 3}),
          "Fixed Lengths makes the selected notes a grid step long");
    // Fit to Time Range (manual 10.5.5): notes 2 (beat 1, a beat) and 3 (beat 1, four beats) into beats 1 to 3.
    const auto fitted = fitNotesToRange(c, {2, 3}, beat, 3 * beat);
    check(fitted.ops.size() == 2 && fitted.ops[0].opType == "note.resize" && fitted.ops[0].payload.at("note") == 2 &&
              fitted.ops[0].payload.at("dur") == 2 * beat && fitted.ops[1].payload.at("note") == 3 && fitted.ops[1].payload.at("dur") == 2 * beat &&
              fitted.ops[0].label == "Fit to Time Range" && fitted.select == std::vector<std::uint64_t>({2, 3}),
          "Fit to Time Range: both notes already begin at the range's start, so each is only resized to end with it");
    const auto moved = fitNotesToRange(c, {4}, beat, 3 * beat);
    check(moved.ops.size() == 2 && moved.ops[0].opType == "note.move" && moved.ops[0].payload.at("start") == beat && moved.ops[0].payload.at("key") == 67 &&
              moved.ops[1].opType == "note.resize" && moved.ops[1].payload.at("dur") == 2 * beat,
          "a note that begins elsewhere is moved to the range's start on its own key, then resized");
    check(fitNotesToRange(c, {}, beat, 3 * beat).ops.empty() && fitNotesToRange(c, {1}, 3 * beat, 3 * beat).ops.empty() &&
              fitNotesToRange(c, {1}, 0, 2 * beat).ops.empty(),
          "no notes named, an empty range, or a note that already fits: nothing to do");
    const auto mono = deleteOverlaps(c, {}, false);
    check(mono.ops.size() == 1 && mono.ops[0].payload.at("note") == 1 && mono.ops[0].payload.at("dur") == beat &&
              mono.ops[0].label == "Delete Overlaps (Mono)",
          "Delete Overlaps on one key: the first C3 ends where the second begins; other keys are left");
    const auto poly = deleteOverlaps(c, {}, true);
    check(poly.ops.size() == 2 && poly.ops[0].payload.at("note") == 1 && poly.ops[1].payload.at("note") == 3 &&
              poly.ops[1].payload.at("dur") == 2 * beat && poly.ops[0].label == "Delete Overlaps (Poly)",
          "on all keys: every note ends where the next later one begins; notes that start together are left");
}

void laneShapes() {
    check(kLaneShapeNames.size() == 7 && std::string(kLaneShapeNames[1]) == "Line", "the line tools: Pointer, Line and five more");
    check(shapeValue(LaneShape::Line, 0, 20, 100, 1) == 20 && shapeValue(LaneShape::Line, .5, 20, 100, 1) == 60 &&
              shapeValue(LaneShape::Line, 1, 20, 100, 1) == 100 && shapeValue(LaneShape::Line, 7, 20, 100, 1) == 100,
          "Line runs straight from the first value to the last, and stops at its ends");
    check(shapeValue(LaneShape::Parabola, .5, 20, 100, 1) == 40 && shapeValue(LaneShape::Parabola, 1, 20, 100, 1) == 100,
          "Parabola starts slowly: a quarter of the way at the middle");
    check(std::abs(shapeValue(LaneShape::Sine, .25, 64, 104, 1) - 104) < 1e-9 && std::abs(shapeValue(LaneShape::Sine, .75, 64, 104, 1) - 24) < 1e-9 &&
              std::abs(shapeValue(LaneShape::Sine, .5, 64, 104, 1) - 64) < 1e-9,
          "Sine swings around the first value by the difference to the last");
    check(shapeValue(LaneShape::Triangle, .25, 64, 104, 1) == 104 && shapeValue(LaneShape::Triangle, .5, 64, 104, 1) == 64 &&
              shapeValue(LaneShape::Triangle, .75, 64, 104, 1) == 24 && shapeValue(LaneShape::Triangle, .125, 64, 104, 1) == 84,
          "Triangle goes up to the peak, down to the trough and back, in straight lines");
    check(shapeValue(LaneShape::Square, .1, 64, 104, 1) == 104 && shapeValue(LaneShape::Square, .6, 64, 104, 1) == 24 &&
              shapeValue(LaneShape::Square, .3, 64, 104, 2) == 24,
          "Square is high for the first half of each cycle and low for the second");

    const auto c = clip(); // C3 velocity 100; E3 velocity 120; F#8 velocity 5
    const auto drawn = drawVelocities(c, {{3, 100}, {9, 60}, {4, 300}, {555, 64}});
    check(drawn.ops.size() == 2 && drawn.ops[0].opType == "note.setVelocity" && drawn.ops[0].label == "Draw Velocities" &&
              drawn.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{9}}, {"vel", 60}}) &&
              drawn.ops[1].payload.at("vel") == 127 && drawn.select == std::vector<std::uint64_t>({3, 9, 4}),
          "drawn velocities: an op for each note that changes, within 1 to 127; a note the clip lacks is left out");
}

void handlesAndTrim() {
    check(handleValue(LaneHandle::TiltLeft, 60, 0, 20, 0, 0) == 80 && handleValue(LaneHandle::TiltLeft, 60, 1, 20, 0, 0) == 60 &&
              handleValue(LaneHandle::TiltLeft, 60, .5, 20, 0, 0) == 70,
          "Tilt from the left raises the first value and leaves the last");
    check(handleValue(LaneHandle::TiltRight, 60, 0, -20, 0, 0) == 60 && handleValue(LaneHandle::TiltRight, 60, 1, -20, 0, 0) == 40,
          "Tilt from the right moves the last value and leaves the first");
    check(handleValue(LaneHandle::Scale, 100, 0, -50, 0, 100) == 50 && handleValue(LaneHandle::Scale, 40, 0, -50, 0, 100) == 20 &&
              handleValue(LaneHandle::Scale, 40, 0, -500, 0, 100) == 0,
          "Scale multiplies every value so the highest follows the pointer, never below nothing");
    check(handleValue(LaneHandle::Compress, 100, 0, -20, 60, 100) == 80 && handleValue(LaneHandle::Compress, 20, 0, -20, 60, 100) == 40 &&
              handleValue(LaneHandle::Compress, 60, 0, -20, 60, 100) == 60 && handleValue(LaneHandle::Compress, 100, 0, 20, 60, 100) == 120,
          "Compress draws values towards their mean, or away from it");
    check(handleValue(LaneHandle::None, 77, .3, 50, 10, 90) == 77, "no handle changes nothing");

    const auto c = clip(); // C3 for a beat; E3 for two beats; F#8, the shortest
    const auto trim = trimNotesTo(c, {{9, beat}, {3, beat}, {4, 1}, {555, beat}});
    check(trim.ops.size() == 1 && trim.ops[0].opType == "note.resize" && trim.ops[0].label == "Trim Notes" &&
              trim.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{9}}, {"dur", beat}}),
          "the trim writes a length for each note that changes; never shorter than the shortest");
    check(trimNotesTo(c, {{9, beat}}).ops[0].label == "Trim Note", "one note is named in the singular");
    check(drawVelocities(c, {{3, 50}}, "Tilt Velocities").ops[0].label == "Tilt Velocities", "a handle's batch carries its own label");
}

void pasting() {
    const auto c = clip(); // ids 3, 9, 4; a free id is 10
    auto a = c.notes[0], b = c.notes[1];
    a.startTicks = 0;
    b.startTicks = beat;
    b.active = false;
    const auto paste = pasteNotes(c, {a, b}, 8 * beat);
    check(paste.ops.size() == 3 && paste.ops[0].opType == "note.insert" && paste.ops[0].label == "Paste Notes" &&
              paste.ops[0].payload.at("note") == 10 && paste.ops[0].payload.at("start") == 8 * beat &&
              paste.ops[0].payload.at("key") == 60 && paste.ops[1].payload.at("start") == 9 * beat &&
              paste.ops[1].payload.at("dur") == 2 * beat && paste.ops[2].opType == "note.setMute" &&
              paste.select == std::vector<std::uint64_t>({10, 11}),
          "pasted notes land at the place given plus their own times, with new ids and what they carried, selected");
    check(pasteNotes(c, {a}, 0).ops[0].label == "Paste Note" && pasteNotes(c, {}, 0).ops.empty(), "one note is named in the singular; nothing pastes nothing");
    auto audio = c;
    audio.kind = "audio";
    check(!pasteNotes(audio, {a}, 0).refusal.empty(), "an audio clip takes no notes");
    auto grace = a;
    grace.startTicks = 0;
    grace.durationTicks = 10;
    const auto pastedGrace = pasteNotes(c, {grace}, 4 * beat);
    check(pastedGrace.ops.size() == 1 && pastedGrace.ops[0].payload.at("dur") == 10,
          "pasteNotes preserves sub-shortest note durations instead of stretching them");
}

void overlaps() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = 100;
        return n;
    };
    // As measured on Live: an older note from 26 to 34, a new one placed from 28 to 32, leaves the older 26 to 28.
    c.notes = {note(1, 60, 26 * beat, 8 * beat), note(2, 60, 40 * beat, beat), note(3, 62, 28 * beat, 4 * beat)};
    const auto added = withOverlaps(c, addNote(c, 28 * beat, 4 * beat, 60));
    check(added.ops.size() == 2 && added.ops[0].opType == "note.insert" && added.ops[1].opType == "note.resize" &&
              added.ops[1].payload == Payload({{"clip", 7}, {"note", std::uint64_t{1}}, {"dur", 2 * beat}}) &&
              added.ops[1].label == "Add Note",
          "a note placed inside an older one on its key cuts the older to end where the new one begins; its tail is gone");
    // An older note that begins inside the placed one is removed.
    const auto moved = withOverlaps(c, moveNotes(c, {2}, -13 * beat, 0)); // to 27, one beat long: inside note 1? no: it begins inside note 1
    check(moved.ops.size() == 2 && moved.ops[1].opType == "note.resize" && moved.ops[1].payload.at("note") == 1 &&
              moved.ops[1].payload.at("dur") == beat,
          "a note moved into an older one cuts it where the moved note begins");
    const auto over = withOverlaps(c, moveNotes(c, {1}, 14 * beat, 0)); // 40 to 48 covers note 2 at 40
    check(over.ops.size() == 2 && over.ops[1].opType == "note.delete" && over.ops[1].payload == Payload({{"clip", 7}, {"note", std::uint64_t{2}}}) &&
              over.ops[1].label == "Move Note",
          "an older note that begins inside the placed note is removed");
    const auto other = withOverlaps(c, moveNotes(c, {3}, 0, 1)); // key 63: nothing there
    check(other.ops.size() == 1, "notes on other keys are left alone");
    const auto onto = withOverlaps(c, moveNotes(c, {3}, 0, -2)); // onto key 60 at 28: cuts note 1
    check(onto.ops.size() == 2 && onto.ops[1].payload.at("note") == 1 && onto.ops[1].payload.at("dur") == 2 * beat,
          "a note moved onto another key cuts what it lands on there");
    const auto longer = withOverlaps(c, resizeNotes(c, {1}, 10 * beat)); // 26 to 44 covers note 2 at 40
    check(longer.ops.size() == 2 && longer.ops[1].opType == "note.delete" && longer.ops[1].payload.at("note") == 2,
          "a note made longer over a later one removes it");
    const auto together = withOverlaps(c, moveNotes(c, {1, 2}, beat, 0));
    check(together.ops.size() == 2, "notes moved together never cut each other");
    {
        // Two notes the batch itself carries to one key at one start are one note (Fit to Scale, an
        // inversion or a fold can do that): the first stays, the second goes.
        NoteEdit both;
        both.ops = {note_edits_detail::op("note.move", {{"clip", 7}, {"note", std::uint64_t{2}}, {"start", 100 * beat}, {"key", 70}}, "Fit to Scale"),
                    note_edits_detail::op("note.move", {{"clip", 7}, {"note", std::uint64_t{3}}, {"start", 100 * beat}, {"key", 70}}, "Fit to Scale")};
        both.select = {2, 3};
        const auto one = withOverlaps(c, both);
        check(one.ops.size() == 3 && one.ops[2].opType == "note.delete" && one.ops[2].payload.at("note") == std::uint64_t{3} &&
                  one.select == std::vector<std::uint64_t>{2},
              "two moved notes that land on one key and start: the second is deleted and leaves the selection");
        NoteEdit twice;
        twice.ops = {note_edits_detail::op("note.insert", {{"clip", 7}, {"note", std::uint64_t{90}}, {"start", 100 * beat}, {"dur", beat}, {"key", 70}, {"vel", 80}}, "Add"),
                     note_edits_detail::op("note.insert", {{"clip", 7}, {"note", std::uint64_t{91}}, {"start", 100 * beat}, {"dur", beat}, {"key", 70}, {"vel", 80}}, "Add")};
        twice.select = {90, 91};
        const auto single = withOverlaps(c, twice);
        check(single.ops.size() == 1 && single.ops[0].payload.at("note") == std::uint64_t{90} && single.select == std::vector<std::uint64_t>{90},
              "two notes added on one key and start: the second is not added");
    }
    const auto velocity = withOverlaps(c, changeVelocities(c, {1}, 5));
    check(velocity.ops.size() == 1, "an edit that places nothing cuts nothing");
    ClipDetails elsewhere = c;
    elsewhere.id = 8;
    check(withOverlaps(elsewhere, addNote(c, 28 * beat, 4 * beat, 60)).ops.size() == 1, "another clip's ops in the batch are not this clip's");
    {
        // Quantize follows the same overlap rule: unselected tails trim, same-start collisions deduplicate,
        // and newly overlapping quantized tails are trimmed without adding ops when notes do not collide.
        ClipDetails q;
        q.id = 7;
        q.kind = "midi";
        q.notes = {note(1, 60, 0, 2 * beat), note(2, 60, beat + beat / 8, beat)};
        const auto trimmed = withOverlaps(q, quantizeNotes(q, {2}, beat, 0));
        check(trimmed.ops.size() == 2 && trimmed.ops[0].opType == "note.quantize" &&
                  trimmed.ops[1].opType == "note.resize" && trimmed.ops[1].payload.at("note") == std::uint64_t{1} &&
                  trimmed.ops[1].payload.at("dur") == beat,
              "quantizing a note into an unselected earlier note on the same key trims the earlier tail");
        q.notes = {note(1, 60, beat / 8, beat), note(2, 60, beat / 4, beat)};
        const auto deduped = withOverlaps(q, quantizeNotes(q, {1, 2}, beat, 0));
        check(deduped.ops.size() == 2 && deduped.ops[0].opType == "note.quantize" &&
                  deduped.ops[1].opType == "note.delete" && deduped.ops[1].payload.at("note") == std::uint64_t{2} &&
                  deduped.select == std::vector<std::uint64_t>{1},
              "quantizing two same-pitch notes onto the same start deduplicates them");
        q.notes = {note(1, 60, 3 * beat / 10, 9 * beat / 10), note(2, 60, 12 * beat / 10, beat / 2)};
        const auto crossTrim = withOverlaps(q, quantizeNotes(q, {1, 2}, beat / 2, 0));
        check(crossTrim.ops.size() == 2 && crossTrim.ops[0].opType == "note.quantize" &&
                  crossTrim.ops[1].opType == "note.resize" && crossTrim.ops[1].payload.at("note") == std::uint64_t{1} &&
                  crossTrim.ops[1].payload.at("dur") == beat / 2,
              "quantizing non-overlapping notes whose snapped positions overlap trims the earlier note");
        q.notes = {note(1, 60, beat / 4, 2 * beat), note(2, 60, beat, beat)};
        const auto overOnGrid = withOverlaps(q, quantizeNotes(q, {}, beat, 0));
        check(overOnGrid.ops.size() == 2 && overOnGrid.ops[0].opType == "note.quantize" &&
                  overOnGrid.ops[1].opType == "note.resize" && overOnGrid.ops[1].payload.at("note") == std::uint64_t{1} &&
                  overOnGrid.ops[1].payload.at("dur") == beat,
              "whole-clip quantize trims an earlier moved note instead of deleting a targeted on-grid note");
        q.notes = {note(1, 60, 0, 2 * beat), note(2, 60, beat + beat / 8, beat)};
        const auto intoOnGrid = withOverlaps(q, quantizeNotes(q, {}, beat, 0));
        check(intoOnGrid.ops.size() == 2 && intoOnGrid.ops[0].opType == "note.quantize" &&
                  intoOnGrid.ops[1].opType == "note.resize" && intoOnGrid.ops[1].payload.at("note") == std::uint64_t{1} &&
                  intoOnGrid.ops[1].payload.at("dur") == beat,
              "whole-clip quantize trims a targeted on-grid earlier note when a later note snaps into its tail");
        q.notes = {note(1, 60, beat - beat / 8, beat), note(2, 60, beat, beat)};
        const auto ontoOnGrid = withOverlaps(q, quantizeNotes(q, {}, beat, 0));
        check(ontoOnGrid.ops.size() == 2 && ontoOnGrid.ops[0].opType == "note.quantize" &&
                  ontoOnGrid.ops[1].opType == "note.delete" && ontoOnGrid.ops[1].payload.at("note") == std::uint64_t{2},
              "whole-clip quantize deduplicates a moved note that lands on the start of a targeted on-grid note");
        q.notes = {note(1, 60, beat / 8, beat), note(2, 60, 2 * beat + beat / 8, beat)};
        check(withOverlaps(q, quantizeNotes(q, {1, 2}, beat, 0)).ops.size() == 1,
              "non-overlapping quantized notes emit only the single note.quantize op");
        q.notes = {note(1, 60, std::numeric_limits<std::int64_t>::max() - 1, 1)};
        const auto tooLate = withOverlaps(q, quantizeNotes(q, {1}, 4, 0));
        check(!tooLate.refusal.empty() && tooLate.ops.empty(),
              "quantize refuses a snap past the last representable tick before comparing tails");
        q.notes = {note(1, 60, beat / 8, beat / 2), note(2, 60, beat / 4, 2 * beat), note(3, 60, beat, beat / 2)};
        const auto dupKeepsUnselected = withOverlaps(q, quantizeNotes(q, {1, 2}, beat, 0));
        check(dupKeepsUnselected.ops.size() == 2 && dupKeepsUnselected.ops[0].opType == "note.quantize" &&
                  dupKeepsUnselected.ops[1].opType == "note.delete" &&
                  dupKeepsUnselected.ops[1].payload.at("note") == std::uint64_t{2},
              "a duplicate note discarded by quantize does not erase an unselected note past the survivor's end");
    }
}

void quantizeSplitJoin() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = 90;
        return n;
    };
    c.notes = {note(1, 60, beat / 8, beat), note(2, 60, 2 * beat, beat), note(3, 64, beat, 3 * beat)};
    const auto q = quantizeNotes(c, {1, 2}, beat, 0);
    check(q.ops.size() == 1 && q.ops[0].opType == "note.quantize" && q.ops[0].label == "Quantize Notes" &&
              q.ops[0].payload == Payload({{"clip", 7}, {"note_ids", std::vector<std::uint64_t>{1, 2}}, {"grid_ticks", beat}, {"origin_ticks", 0},
                                           {"strength", 10000}, {"swing", 0}, {"starts", true}, {"ends", false}}),
          "Quantize: one note.quantize with every setting, the starts in full");
    check(quantizeNotes(c, {2, 3}, beat, 0).ops.empty(), "notes already on the grid write nothing");
    check(quantizeNotes(c, {}, beat, 0).ops[0].payload.at("note_ids").size() == 3, "with none selected, every note");
    check(quantizeNotes(c, {2}, beat, beat / 2).ops.size() == 1, "the grid's origin decides what is on it");
    {
        // The settings (manual 10.5.11): the amount, the ends, and swing.
        QuantizeSettings half;
        half.strength = 5000;
        const auto partly = quantizeNotes(c, {1}, beat, 0, half);
        check(partly.ops.size() == 1 && partly.ops[0].payload.at("strength") == 5000 && partly.ops[0].payload.at("starts") == true &&
                  partly.ops[0].payload.at("ends") == false && partly.ops[0].payload.at("swing") == 0,
              "an amount of 50 per cent goes into the op as 5000");
        QuantizeSettings ends;
        ends.starts = false;
        ends.ends = true;
        check(quantizeNotes(c, {2, 3}, beat, 0, ends).ops.empty(), "ends alone: notes whose ends are on the grid write nothing");
        const auto endOnly = quantizeNotes(c, {1}, beat, 0, ends);
        check(endOnly.ops.size() == 1 && endOnly.ops[0].payload.at("starts") == false && endOnly.ops[0].payload.at("ends") == true,
              "a note whose end is off the grid is quantized by its end alone");
        QuantizeSettings neither;
        neither.starts = false;
        check(quantizeNotes(c, {1}, beat, 0, neither).ops.empty(), "with neither starts nor ends, nothing");
        QuantizeSettings none;
        none.strength = 0;
        check(quantizeNotes(c, {1}, beat, 0, none).ops.empty(), "an amount of 0 moves nothing");
        QuantizeSettings swung;
        swung.swing = 2500;
        const auto swing = quantizeNotes(c, {2, 3}, beat, 0, swung);
        check(swing.ops.size() == 1 && swing.ops[0].payload.at("swing") == 2500, "with swing, notes on the grid are sent too: the grid's own lines move");
    }

    const auto split = splitNotesAt(c, 2 * beat + beat / 2);
    check(split.ops.size() == 4 && split.ops[0].opType == "note.resize" && split.ops[0].payload.at("note") == 2 &&
              split.ops[0].payload.at("dur") == beat / 2 && split.ops[1].opType == "note.insert" &&
              split.ops[1].payload.at("start") == 2 * beat + beat / 2 && split.ops[1].payload.at("dur") == beat / 2 &&
              split.ops[1].payload.at("key") == 60 && split.ops[1].payload.at("vel") == 90 && split.ops[2].payload.at("note") == 3 &&
              split.ops[0].label == "Split Notes" && split.select.size() == 2,
          "Split cuts every note sounding at the point; the part after is a new note carrying the same");
    check(splitNotesAt(c, 2 * beat).ops.size() == 2, "a note that starts at the point is not cut; one that crosses it is");
    check(splitNotesAt(c, 100 * beat).ops.empty(), "where nothing sounds, nothing is cut");

    const auto chop = chopNotes(c, {3}, beat, 0);
    check(chop.ops.size() == 3 && chop.ops[0].opType == "note.resize" && chop.ops[0].payload.at("dur") == beat &&
              chop.ops[1].payload.at("start") == 2 * beat && chop.ops[2].payload.at("start") == 3 * beat &&
              chop.ops[2].payload.at("dur") == beat && chop.ops[0].label == "Chop Notes" && chop.select.size() == 3,
          "Chop cuts a three-beat note at each grid line: three notes of a beat, all selected");
    const auto offGrid = chopNotes(c, {1}, beat, 0);
    check(offGrid.ops.size() == 2 && offGrid.ops[0].payload.at("dur") == beat - beat / 8 && offGrid.ops[1].payload.at("dur") == beat / 8,
          "a note off the grid is cut where the grid line crosses it");
    check(chopNotes(c, {2}, beat, 0).ops.empty() && chopNotes(c, {2}, beat, 0).select == std::vector<std::uint64_t>{2},
          "a note no grid line crosses is left whole");
    {
        // Past the cap the chop is refused whole: it used to stop part way, leaving the note it had
        // reached cut to one piece and every later note cut to its first (the review of 18 November).
        auto wide = c;
        wide.notes = {note(1, 60, 0, 3000 * beat), note(2, 62, 0, 3000 * beat)};
        const auto tooMany = chopNotes(wide, {1, 2}, beat, 0);
        check(tooMany.ops.empty() && !tooMany.refusal.empty(), "a chop past the cap is refused whole, nothing cut");
        const auto within = chopNotes(wide, {1}, beat, 0);
        check(within.refusal.empty() && within.ops.size() == 3000 && within.ops.back().payload.at("start") == 2999 * beat,
              "a chop within the cap reaches the note's last piece");
    }

    const auto join = joinNotes(c, {1, 2, 3});
    check(join.ops.size() == 2 && join.ops[0].opType == "note.delete" && join.ops[0].payload.at("note") == 2 &&
              join.ops[1].opType == "note.resize" && join.ops[1].payload.at("note") == 1 &&
              join.ops[1].payload.at("dur") == 3 * beat - beat / 8 && join.ops[0].label == "Join Notes" &&
              join.select == std::vector<std::uint64_t>({1, 3}),
          "Join: the two C3s become one from the first start to the last end; the E3, alone on its key, is left");
    check(joinNotes(c, {3}).ops.empty(), "one note has nothing to join");
}

void functions() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration, int velocity) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = static_cast<std::uint8_t>(velocity);
        return n;
    };
    c.notes = {note(1, 60, 0, 4 * beat, 100), note(2, 60, 0, beat, 40), note(3, 62, beat, 4 * beat, 120),
               note(4, 64, 2 * beat, beat, 5), note(5, 65, 3 * beat, beat, 64)};
    const auto velocityOf = [](const NoteEdit &e, std::uint64_t id) {
        for (const auto &o : e.ops)
            if (o.payload.at("note") == id)
                return o.payload.at("vel").get<int>();
        return -1;
    };
    // Add and Subtract.
    const auto added = addToVelocities(c, {1, 3, 4}, 10);
    check(added.ops.size() == 3 && velocityOf(added, 1) == 110 && velocityOf(added, 3) == 127 && velocityOf(added, 4) == 15 &&
              added.ops[0].label == "Add Velocity" && added.select == std::vector<std::uint64_t>({1, 3, 4}),
          "Add: each velocity raised, none over 127; the selection kept");
    const auto subtracted = addToVelocities(c, {4, 5}, -10);
    check(velocityOf(subtracted, 4) == 1 && velocityOf(subtracted, 5) == 54 && subtracted.ops[0].label == "Subtract Velocity",
          "Subtract: none under 1");
    check(addToVelocities(c, {1}, 0).ops.empty(), "adding nothing writes nothing");
    check(addToVelocities(c, {}, 1).ops.size() == 5, "with none selected, every note");
    // Compress and Expand.
    const auto halved = scaleVelocities(c, {1, 2, 4}, 50);
    check(velocityOf(halved, 1) == 50 && velocityOf(halved, 2) == 20 && velocityOf(halved, 4) == 3 &&
              halved.ops[0].label == "Compress Velocities",
          "Scale under 100 per cent compresses, rounding to the nearest");
    const auto grown = scaleVelocities(c, {1, 2}, 150);
    check(velocityOf(grown, 1) == 127 && velocityOf(grown, 2) == 60 && grown.ops[0].label == "Expand Velocities",
          "Scale over 100 per cent expands, to 127 at most");
    check(scaleVelocities(c, {1}, 100).ops.empty(), "100 per cent writes nothing");
    check(velocityOf(scaleVelocities(c, {1}, 0), 1) == 1, "and nothing goes under 1");
    // Limit.
    const auto limited = limitVelocities(c, {}, 40, 100);
    check(limited.ops.size() == 2 && velocityOf(limited, 3) == 100 && velocityOf(limited, 4) == 40 && velocityOf(limited, 5) == -1 &&
              limited.ops[0].label == "Limit Velocities",
          "Limit: velocities outside the range brought to its ends; those inside left");
    check(velocityOf(limitVelocities(c, {3}, 100, 40), 3) == 100, "the range reads the same either way round");
    // Delete Doubles.
    const auto doubles = deleteDoubles(c, {});
    check(doubles.ops.size() == 1 && doubles.ops[0].opType == "note.delete" &&
              doubles.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{2}}}) && doubles.ops[0].label == "Delete Doubles",
          "Delete Doubles: of two notes on one key at one start, the first stays");
    check(deleteDoubles(c, {2, 3}).ops.empty(), "a double is one only among the notes acted on");
    check(deleteDoubles(c, {1, 2}).select == std::vector<std::uint64_t>({1}), "the survivor stays selected");
    // Restrict Polyphony.
    c.notes = {note(1, 60, 0, 4 * beat, 100), note(3, 62, beat, 4 * beat, 100), note(4, 64, 2 * beat, beat, 100),
               note(5, 65, 3 * beat, beat, 100)};
    const auto two = restrictPolyphony(c, {}, 2);
    check(two.ops.size() == 1 && two.ops[0].opType == "note.resize" &&
              two.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{1}}, {"dur", 2 * beat}}) &&
              two.ops[0].label == "Restrict Polyphony",
          "two voices: where a third note begins, the one that began earliest is cut to end there; a note that has ended frees its voice");
    const auto one = restrictPolyphony(c, {}, 1);
    check(one.ops.size() == 2 && one.ops[0].payload.at("dur") == beat && one.ops[1].payload.at("dur") == beat,
          "one voice: every note ends where the next begins");
    check(restrictPolyphony(c, {}, 4).ops.empty() && restrictPolyphony(c, {4, 5}, 1).ops.empty(), "within the limit, nothing is cut");
    c.notes = {note(1, 60, 0, 2 * beat, 100), note(2, 64, 0, 2 * beat, 100), note(3, 67, 0, 2 * beat, 100), note(4, 72, beat, beat, 100)};
    const auto chord = restrictPolyphony(c, {}, 2);
    check(chord.ops.size() == 2, "a chord wider than the limit is left whole, since its notes begin together; a later note cuts down to the limit");
    ClipDetails audio = c;
    audio.kind = "audio";
    check(!deleteDoubles(audio, {}).refusal.empty() && !restrictPolyphony(audio, {}, 2).refusal.empty() &&
              !limitVelocities(audio, {}, 1, 127).refusal.empty(),
          "an audio clip refuses them");
}

void splitsAtEdges() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = 90;
        return n;
    };
    c.notes = {note(1, 60, 0, 8 * beat), note(2, 62, 0, 2 * beat), note(3, 64, 3 * beat, beat), note(4, 65, 5 * beat, 2 * beat)};
    const auto cut = splitNotesAtEach(c, {6 * beat, 2 * beat});
    // Note 1 crosses both edges and becomes three; note 2 ends on the first edge; note 3 lies between; note 4 crosses the second.
    check(cut.ops.size() == 5 && cut.ops[0].opType == "note.resize" &&
              cut.ops[0].payload == Payload({{"clip", 7}, {"note", std::uint64_t{1}}, {"dur", 2 * beat}}) &&
              cut.ops[1].opType == "note.insert" && cut.ops[1].payload.at("start") == 2 * beat && cut.ops[1].payload.at("dur") == 4 * beat &&
              cut.ops[2].opType == "note.insert" && cut.ops[2].payload.at("start") == 6 * beat && cut.ops[2].payload.at("dur") == 2 * beat &&
              cut.ops[3].payload == Payload({{"clip", 7}, {"note", std::uint64_t{4}}, {"dur", beat}}) &&
              cut.ops[4].payload.at("start") == 6 * beat && cut.ops[4].payload.at("dur") == beat && cut.ops[0].label == "Split Notes",
          "a split at a time selection's two edges: a note crossing both becomes three, in one batch");
    check(cut.ops[1].payload.at("note") != cut.ops[2].payload.at("note") && cut.ops[2].payload.at("note") != cut.ops[4].payload.at("note"),
          "each new part has its own id");
    check(splitNotesAtEach(c, {3 * beat, 4 * beat}).ops.size() == 3, "an edge on a note's own start or end cuts nothing of it: only the long note is cut");
    check(splitNotesAtEach(c, {beat, beat}).ops.size() == 4, "the same place twice is one cut");
    check(splitNotesAtEach(c, {}).ops.empty(), "no edges, no cuts");
}

void velocityControls() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, int velocity) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = beat;
        n.velocity = static_cast<std::uint8_t>(velocity);
        return n;
    };
    // Out of time order in the clip, to show the ramp goes by time.
    c.notes = {note(1, 60, 2 * beat, 100), note(2, 64, 0, 100), note(3, 67, 4 * beat, 100), note(4, 60, beat, 100), note(5, 72, 4 * beat, 120)};
    const auto velocityOf = [](const NoteEdit &e, std::uint64_t id) {
        for (const auto &o : e.ops)
            if (o.payload.at("note") == id)
                return o.payload.at("vel").get<int>();
        return -1;
    };
    // Randomize.
    int calls = 0;
    const auto up = randomizeVelocities(c, {1, 2}, 20, [&](int amount) { return ++calls == 1 ? amount : -amount; });
    check(up.ops.size() == 2 && velocityOf(up, 1) == 120 && velocityOf(up, 2) == 80 && up.ops[0].label == "Randomize Velocities" &&
              up.select == std::vector<std::uint64_t>({1, 2}) && calls == 2,
          "Randomize: each selected note's velocity moves by its own value, up to the amount either way");
    check(randomizeVelocities(c, {}, 20, [](int) { return 5; }).ops.size() == 5, "with none selected, every note");
    check(velocityOf(randomizeVelocities(c, {5}, 20, [](int) { return 900; }), 5) == 127 &&
              velocityOf(randomizeVelocities(c, {5}, 20, [](int) { return -900; }), 5) == 100,
          "a value past the amount is held to it, and the velocity to 127");
    check(randomizeVelocities(c, {}, 0, [](int amount) { return amount; }).ops.empty(), "an amount of 0 changes nothing");
    // Ramp.
    const auto rise = rampVelocities(c, {}, 20, 100);
    check(rise.ops.size() == 5 && velocityOf(rise, 2) == 20 && velocityOf(rise, 4) == 40 && velocityOf(rise, 1) == 60 && velocityOf(rise, 3) == 80 &&
              velocityOf(rise, 5) == 100 && rise.ops[0].label == "Ramp Velocities",
          "Ramp: from the start value at the first note in time to the end value at the last, evenly; of two that begin together the higher is last");
    const auto fall = rampVelocities(c, {2, 4, 1}, 100, 1);
    check(velocityOf(fall, 2) == -1 && velocityOf(fall, 4) == 50 && velocityOf(fall, 1) == 1, "a falling ramp over the selected notes; the first already has the start value");
    check(velocityOf(rampVelocities(c, {3}, 30, 90), 3) == 30, "one note takes the start value");
    ClipDetails audio = c;
    audio.kind = "audio";
    check(!rampVelocities(audio, {}, 1, 2).refusal.empty(), "an audio clip refuses");
}

void scaleMode() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    c.scale.root = 2;
    c.scale.id = "minor";
    c.scale.mask = 1453;
    const Payload active{{"id", 7}, {"root", 2}, {"scale", "minor"}, {"mask", 1453}};
    const auto on = setClipScaleMode(c, true);
    check(on.ops.size() == 1 && on.ops[0].opType == "clip.setScale" &&
              on.ops[0].payload == active && on.ops[0].label == "Activate Scale",
          "Scale Mode on: the clip takes the scale it shows as its own");
    check(setClipScaleMode(c, false).ops.empty(), "off, when it holds none, writes nothing");
    c.scale.local = true;
    const auto off = setClipScaleMode(c, false);
    check(off.ops.size() == 1 && off.ops[0].opType == "clip.setScale" &&
              off.ops[0].payload == Payload({{"id", 7}, {"remember", {{"root", 2}, {"scale", "minor"}, {"mask", 1453}}}}) &&
              off.ops[0].label == "Deactivate Scale",
          "turning Scale Mode off remembers the clip's chooser values while it follows the project's scale");
    check(setClipScaleMode(c, true).ops.empty(), "on, when it already holds one, writes nothing");

    c.rememberedScale = c.scale;
    c.rememberedScale->local = false;
    c.scale.local = false;
    c.scale.root = 9;
    c.scale.id = "major";
    c.scale.mask = 2741;
    const auto reactivated = setClipScaleMode(c, true);
    check(reactivated.ops.size() == 1 && reactivated.ops[0].payload == active,
          "turning Scale Mode back on activates the remembered values over a different project scale");
}

void noteFilters() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    c.scale.root = 0;
    c.scale.mask = 2741; // C major
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration, int velocity) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = static_cast<std::uint8_t>(velocity);
        return n;
    };
    // A C major chord on beat 0, then C#3, D3, E4 and a long C2, a beat apart.
    c.notes = {note(1, 60, 0, beat, 100),        note(2, 64, 0, beat, 80),          note(3, 67, 0, beat, 60), note(4, 61, beat, beat / 2, 100),
               note(5, 62, 2 * beat, beat, 40), note(6, 76, 3 * beat, beat / 4, 127), note(7, 48, 4 * beat, 4 * beat, 100)};
    c.notes[4].probability = 5000;
    c.notes[5].active = false;
    using Ids = std::vector<std::uint64_t>;
    NoteFilters f;
    check(findNotes(c, f).empty() && !f.any(), "with no filter applied, nothing is found");
    const auto only = [&](NoteFilter which) {
        f.clear();
        f.invert.fill(false);
        f.applied[static_cast<std::size_t>(which)] = true;
    };
    // Pitch: in every octave.
    only(NoteFilter::Pitch);
    f.pitches = 1;
    check(findNotes(c, f) == Ids({1, 7}), "Pitch: C finds the Cs in every octave");
    f.pitches = (1 << 4) | (1 << 2);
    check(findNotes(c, f) == Ids({2, 5, 6}), "several pitches at once");
    f.invert[0] = true;
    check(findNotes(c, f) == Ids({1, 3, 4, 7}), "Invert selects the notes the filter does not find");
    // Time.
    only(NoteFilter::Time);
    f.timeStart = beat;
    f.timeLength = 2 * beat;
    f.timeRepeat = 0;
    check(findNotes(c, f) == Ids({4, 5}), "Time: the notes that begin in the range");
    f.timeStart = 0;
    f.timeLength = beat;
    f.timeRepeat = 2 * beat;
    check(findNotes(c, f) == Ids({1, 2, 3, 5, 7}), "with Repeat the range comes again: beats 0, 2 and 4");
    // Chance.
    only(NoteFilter::Chance);
    f.chanceMin = 0;
    f.chanceMax = 99;
    check(findNotes(c, f) == Ids({5}), "Chance: the notes whose probability is in the range");
    f.chanceMin = 100;
    f.chanceMax = 50;
    check(findNotes(c, f).size() == 7, "the range reads the same either way round");
    // Condition.
    only(NoteFilter::Condition);
    f.conditionActive = true;
    f.conditionChance = false;
    check(findNotes(c, f) == Ids({1, 2, 3, 4, 5, 7}), "Condition, Active: the notes that are not deactivated");
    f.conditionActive = false;
    f.conditionChance = true;
    check(findNotes(c, f) == Ids({5}), "Condition, Chance: the notes under 100 per cent");
    f.conditionActive = true;
    check(findNotes(c, f) == Ids({1, 2, 3, 4, 5, 7}), "two conditions on: a note that meets either");
    f.conditionActive = f.conditionChance = false;
    f.conditionDeviation = true;
    check(findNotes(c, f).empty(), "Velocity Deviation: no note has one yet");
    // Count: the chord is one.
    only(NoteFilter::Count);
    f.every = 2;
    f.offset = 0;
    f.quantized = false;
    check(findNotes(c, f) == Ids({1, 2, 3, 5, 7}), "Count, every second: the chord counts as one, so the first, third and fifth in time");
    f.offset = 1;
    check(findNotes(c, f) == Ids({4, 6}), "Offset moves which one is the first");
    f.every = 1;
    f.offset = 0;
    check(findNotes(c, f).size() == 7, "every first is every note");
    f.every = 4;
    f.quantized = true;
    check(findNotes(c, f, beat, 0) == Ids({1, 2, 3, 7}), "Quantized: the grid's steps are counted, empty ones too; every fourth beat");
    check(findNotes(c, f, beat / 2, 0) == Ids({1, 2, 3, 5, 7}), "on a finer grid, every fourth half beat");
    // Duration.
    only(NoteFilter::Duration);
    f.durationMin = beat / 4;
    f.durationMax = beat / 2;
    check(findNotes(c, f) == Ids({4, 6}), "Duration: the notes whose length is in the range");
    // Scale.
    only(NoteFilter::Scale);
    f.useClipScale = true;
    check(findNotes(c, f) == Ids({1, 2, 3, 5, 6, 7}), "Scale, the clip's own: every note but the C#");
    f.useClipScale = false;
    f.scaleRoot = 1;
    f.scaleMask = 2741; // C# major
    check(findNotes(c, f) == Ids({1, 4, 7}), "Scale, another: C# major holds C (its seventh) and C#");
    // Velocity.
    only(NoteFilter::Velocity);
    f.velocityMin = 60;
    f.velocityMax = 100;
    check(findNotes(c, f) == Ids({1, 2, 3, 4, 7}), "Velocity: the notes whose velocity is in the range");
    // Combined: all of them must pass.
    f.applied[static_cast<std::size_t>(NoteFilter::Pitch)] = true;
    f.pitches = 1;
    check(findNotes(c, f) == Ids({1, 7}), "two filters applied: the notes both find");
    f.invert[static_cast<std::size_t>(NoteFilter::Pitch)] = true;
    check(findNotes(c, f) == Ids({2, 3, 4}), "one of them inverted");
    f.clear();
    check(findNotes(c, f).empty(), "cleared, nothing is found");
}

void clipTime() {
    {
        controllers::ReadResult lanes;
        lanes.ok = true;
        lanes.lanes.push_back({10, 7, 0, 1,
                               {{1, beat, 0.0, 0.0f, 1, 0}, {2, 2 * beat, 1.0, 0.0f, 0, 0}},
                               {},
                               {}});
        NoteEdit envEdit;
        deleteTimeEnvelopes(envEdit, lanes, beat, 2 * beat);
        const auto written = std::find_if(envEdit.ops.begin(), envEdit.ops.end(),
                                          [](const OpRequest &r) { return r.opType == "cc.write"; });
        check(written != envEdit.ops.end() && written->payload.at("points").size() == 2 &&
                  written->payload.at("points")[0].at("time") == beat &&
                  written->payload.at("points")[0].at("value") == 0.0 &&
                  written->payload.at("points")[1].at("time") == beat &&
                  written->payload.at("points")[1].at("value") == 1.0,
              "Delete Time preserves the held opening controller value before a late first breakpoint");
        controllers::ReadResult stepLanes;
        stepLanes.ok = true;
        stepLanes.lanes.push_back({11, 7, 0, 1,
                                   {{1, beat, 0.0, 0.0f, 0, 0},
                                    {2, beat, 1.0, 0.0f, 1, 0},
                                    {3, 2 * beat, 0.0, 0.0f, 0, 0}},
                                   {},
                                   {}});
        NoteEdit insEdit;
        insertTimeEnvelopes(insEdit, stepLanes, beat, 2 * beat);
        const auto insWritten = std::find_if(insEdit.ops.begin(), insEdit.ops.end(),
                                             [](const OpRequest &r) { return r.opType == "cc.write"; });
        check(insWritten != insEdit.ops.end() && insWritten->payload.at("points").size() == 3 &&
                  insWritten->payload.at("points")[0].at("time") == 2 * beat &&
                  insWritten->payload.at("points")[0].at("value") == 0.0 &&
                  insWritten->payload.at("points")[1].at("time") == 2 * beat &&
                  insWritten->payload.at("points")[1].at("value") == 1.0,
              "Insert Time preserves the held opening value before a vertical step at the first breakpoint");
    }
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = 90;
        return n;
    };
    // Before, crossing in, inside, crossing out, after; and one across the whole range.
    c.notes = {note(1, 60, 0, beat),         note(2, 61, beat, 2 * beat), note(3, 62, 3 * beat, beat),
               note(4, 63, 5 * beat, 2 * beat), note(5, 64, 7 * beat, beat), note(6, 65, beat, 6 * beat)};
    const auto kind = [](const NoteEdit &e, std::uint64_t id, const char *type) {
        for (const auto &o : e.ops)
            if (o.opType == type && o.payload.at("note") == id)
                return true;
        return false;
    };
    const auto value = [](const NoteEdit &e, std::uint64_t id, const char *type, const char *field) -> std::int64_t {
        for (const auto &o : e.ops)
            if (o.opType == type && o.payload.at("note") == id)
                return o.payload.at(field).get<std::int64_t>();
        return -1;
    };
    // Crop to beats 2 to 6, cutting.
    const auto cut = cropNotes(c, 2 * beat, 6 * beat, true);
    check(kind(cut, 1, "note.delete") && kind(cut, 5, "note.delete") && !kind(cut, 3, "note.delete") && !kind(cut, 3, "note.move") &&
              !kind(cut, 3, "note.resize"),
          "Crop Clip: the notes outside go; a note inside is left as it is");
    check(value(cut, 2, "note.move", "start") == 2 * beat && value(cut, 2, "note.resize", "dur") == beat && !kind(cut, 4, "note.move") &&
              value(cut, 4, "note.resize", "dur") == beat && value(cut, 6, "note.move", "start") == 2 * beat &&
              value(cut, 6, "note.resize", "dur") == 4 * beat && cut.ops[0].label == "Crop Clip",
          "a note crossing an edge is cut at the edge; one crossing both, at both");
    c.notes.push_back(note(7, 66, beat, beat + 1));
    const auto markers = cropNotes(c, 2 * beat, 6 * beat, false);
    check(markers.ops.size() == 8 && kind(markers, 1, "note.delete") && kind(markers, 5, "note.delete") &&
              value(markers, 2, "note.move", "start") == 2 * beat && value(markers, 2, "note.resize", "dur") == beat &&
              value(markers, 6, "note.move", "start") == 2 * beat && value(markers, 6, "note.resize", "dur") == 5 * beat &&
              value(markers, 7, "note.move", "start") == 2 * beat && value(markers, 7, "note.resize", "dur") == 1,
          "SC-593: with Loop off, crop cuts crossing notes at Start and preserves their end and velocity");
    c.notes.pop_back();
    check(cropNotes(c, 0, 8 * beat, true).ops.empty() && cropNotes(c, 4 * beat, 4 * beat, true).ops.empty(), "nothing outside, nothing to do; no range, nothing");
    {
        ClipDetails tiny = c;
        tiny.notes = {note(1, 60, 2 * beat + 10, 10), note(2, 62, 6 * beat - 10, beat)};
        const auto croppedTiny = cropNotes(tiny, 2 * beat, 6 * beat, true);
        check(!kind(croppedTiny, 1, "note.resize") && value(croppedTiny, 2, "note.resize", "dur") == 10,
              "Crop Clip neither lengthens short interior notes nor extends notes past the crop end");
    }
    // Duplicate Time, beats 3 to 5.
    const auto twice = duplicateTime(c, 3 * beat, 5 * beat);
    int inserts = 0;
    std::int64_t copied = -1;
    for (const auto &o : twice.ops)
        if (o.opType == "note.insert") {
            ++inserts;
            copied = o.payload.at("start").get<std::int64_t>();
        }
    check(inserts == 1 && copied == 5 * beat && value(twice, 4, "note.move", "start") == 7 * beat && value(twice, 5, "note.move", "start") == 9 * beat &&
              !kind(twice, 1, "note.move") && !kind(twice, 2, "note.move") && !kind(twice, 6, "note.move") && twice.ops[0].label == "Duplicate Time" &&
              twice.select.empty(),
          "Duplicate Time: the note that begins in the time is copied after it, and the notes after it move on by its length");
    check(duplicateTime(c, 3 * beat, 5 * beat, "Duplicate Loop").ops[0].label == "Duplicate Loop", "Duplicate Loop is the same, under its own name");
    // Delete Time, beats 3 to 5.
    const auto gone = deleteTime(c, 3 * beat, 5 * beat);
    check(kind(gone, 3, "note.delete") && value(gone, 4, "note.move", "start") == 3 * beat && value(gone, 5, "note.move", "start") == 5 * beat &&
              !kind(gone, 2, "note.resize") && !kind(gone, 1, "note.move") && gone.ops[0].label == "Delete Time",
          "Delete Time: the note that begins in the time goes, later notes move back; a note that ends where it begins is left");
    check(value(gone, 6, "note.resize", "dur") == 4 * beat && !kind(gone, 6, "note.move"), "a note sounding across the whole deleted time loses that much length");
    const auto into = deleteTime(c, 2 * beat, 4 * beat);
    check(value(into, 2, "note.resize", "dur") == beat, "a note from before that ends inside the deleted time ends where it begins");
    {
        ClipDetails shortEdge = c;
        shortEdge.notes = {note(1, 60, 2 * beat - 10, beat)};
        const auto cutEdge = deleteTime(shortEdge, 2 * beat, 4 * beat);
        check(value(cutEdge, 1, "note.resize", "dur") == 10,
              "Delete Time trims notes ending inside the deleted span at the cut without stretching past it");
    }
    // Insert Time, beats 3 to 5.
    const auto room = insertTime(c, 3 * beat, 5 * beat);
    check(room.ops.size() == 3 && value(room, 3, "note.move", "start") == 5 * beat && value(room, 4, "note.move", "start") == 7 * beat &&
              value(room, 5, "note.move", "start") == 9 * beat && room.ops[0].label == "Insert Time",
          "Insert Time: the notes that begin at or after the time's start move on by its length");
    ClipDetails audio = c;
    audio.kind = "audio";
    check(!cropNotes(audio, 0, beat, true).refusal.empty() && !deleteTime(audio, 0, beat).refusal.empty(), "an audio clip refuses them");
    {
        controllers::ReadResult oddS;
        oddS.ok = true;
        const auto span = 2 * beat + 1;
        oddS.lanes.push_back({12, 7, 0, 11,
                              {{1, 0, 0.0, 0.9f, static_cast<std::uint8_t>(engine::CurveShape::SCurve), 0},
                               {2, span, 1.0, 0.0f, 0, 0}},
                              {},
                              {}});
        NoteEdit envEdit;
        insertTimeEnvelopes(envEdit, oddS, beat, 2 * beat);
        const auto written = std::find_if(envEdit.ops.begin(), envEdit.ops.end(),
                                          [](const OpRequest &r) { return r.opType == "cc.write"; });
        bool hasLogTail = false;
        double tailAtQuarter = -1.0;
        if (written != envEdit.ops.end()) {
            const auto &pts = written->payload.at("points");
            for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
                const auto t0 = pts[i].at("time").get<std::int64_t>();
                const auto t1 = pts[i + 1].at("time").get<std::int64_t>();
                const auto curve = pts[i].at("curve").get<std::uint8_t>();
                if (t0 >= 2 * beat && curve == static_cast<std::uint8_t>(engine::CurveShape::Log))
                    hasLogTail = true;
                const auto probe = 2 * beat + beat / 2;
                if (t0 <= probe && probe < t1) {
                    const double x = static_cast<double>(probe - t0) / static_cast<double>(t1 - t0);
                    tailAtQuarter = engine::curveValue(pts[i].at("value").get<double>(),
                                                       pts[i + 1].at("value").get<double>(), x, curve,
                                                       pts[i].at("tension").get<float>());
                }
            }
        }
        const double expected = engine::curveValue(0.0, 1.0, static_cast<double>(beat + beat / 2) / static_cast<double>(span),
                                                   static_cast<std::uint8_t>(engine::CurveShape::SCurve), 0.9f);
        check(hasLogTail && std::abs(tailAtQuarter - expected) < 1e-5,
              "Insert Time at the integer midpoint of an odd-length S-curve preserves its logarithmic upper half");
    }
    {
        controllers::ReadResult leading;
        leading.ok = true;
        leading.lanes.push_back({13, 7, 0, 74, {{1, 2 * beat, 0.8, 0.0f, 0, 0}}, {}, {}});
        NoteEdit envEdit;
        cropEnvelopes(envEdit, leading, 0, beat);
        const auto written = std::find_if(envEdit.ops.begin(), envEdit.ops.end(),
                                          [](const OpRequest &r) { return r.opType == "cc.write"; });
        bool keptLeading = false;
        if (written != envEdit.ops.end()) {
            const auto &pts = written->payload.at("points");
            keptLeading = pts.size() == 1 && pts[0].at("time").get<std::int64_t>() == 0 &&
                          std::abs(pts[0].at("value").get<double>() - 0.8) < 1e-12;
        }
        check(keptLeading,
              "Crop Clip preserves a lane's leading held value when all breakpoints lie at or after the crop end");
        NoteEdit emptyCrop;
        cropEnvelopes(emptyCrop, leading, beat, beat);
        check(emptyCrop.ops.empty(), "Crop Clip leaves envelopes untouched on an empty range");
    }
    {
        controllers::ReadResult curved;
        curved.ok = true;
        curved.lanes.push_back({14, 7, 0, 11,
                                {{1, 0, 0.0, 0.8f, static_cast<std::uint8_t>(engine::CurveShape::SCurve), 0},
                                 {2, 4 * beat, 1.0, 0.0f, 0, 0}},
                                {},
                                {}});
        NoteEdit envEdit;
        cropEnvelopes(envEdit, curved, 2 * beat, 3 * beat);
        const auto written = std::find_if(envEdit.ops.begin(), envEdit.ops.end(),
                                          [](const OpRequest &r) { return r.opType == "cc.write"; });
        double midVal = -1.0;
        if (written != envEdit.ops.end()) {
            const auto &pts = written->payload.at("points");
            if (pts.size() == 2) {
                midVal = engine::curveValue(pts[0].at("value").get<double>(), pts[1].at("value").get<double>(),
                                            0.5, pts[0].at("curve").get<std::uint8_t>(),
                                            pts[0].at("tension").get<float>());
            }
        }
        const double expected = engine::curveValue(0.0, 1.0, 0.625,
                                                   static_cast<std::uint8_t>(engine::CurveShape::SCurve), 0.8f);
        check(std::abs(midVal - expected) < 1e-5,
              "Crop Clip re-fits curved MIDI controller ramps to match the original trajectory inside the cropped range");
    }
}

void intervals() {
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = beat;
        n.velocity = 77;
        return n;
    };
    c.notes = {note(1, 60, 0), note(2, 61, beat), note(3, 125, 2 * beat)};
    const auto keyOf = [](const NoteEdit &e, std::size_t i) { return e.ops[i].payload.at("key").get<int>(); };
    const auto fifth = addInterval(c, {1}, 7);
    check(fifth.ops.size() == 1 && fifth.ops[0].opType == "note.insert" && keyOf(fifth, 0) == 67 && fifth.ops[0].payload.at("start") == 0 &&
              fifth.ops[0].payload.at("dur") == beat && fifth.ops[0].payload.at("vel") == 77 && fifth.ops[0].label == "Add Interval" &&
              fifth.select.size() == 1 && fifth.select[0] == fifth.ops[0].payload.at("note").get<std::uint64_t>(),
          "Add Interval: a new note a fifth above, with its note's start, length and velocity; the new note is the selection");
    const auto all = addInterval(c, {}, -12);
    check(all.ops.size() == 3 && keyOf(all, 0) == 48 && keyOf(all, 1) == 49 && keyOf(all, 2) == 113, "with none selected, beside every note; a negative size goes below");
    check(addInterval(c, {3}, 7).ops.empty() && addInterval(c, {1}, 0).ops.empty(), "a note that would leave the ruler is left out; a size of 0 adds none");
    // By the degrees of C major (mask 2741).
    const auto third = addInterval(c, {1}, 2, 2741, 0);
    check(third.ops.size() == 1 && keyOf(third, 0) == 64, "with the scale on, the size counts its degrees: two above C is E");
    const auto below = addInterval(c, {1}, -1, 2741, 0);
    check(keyOf(below, 0) == 59, "one degree below C is B");
    const auto outside = addInterval(c, {2}, 1, 2741, 0);
    check(outside.ops.size() == 1 && (keyOf(outside, 0) == 62 || keyOf(outside, 0) == 64),
          "a note outside the scale counts from the nearest degree");
}

void noteStretch() {
    check(stretchPoint(2 * beat, 0, 4 * beat, 0, 8 * beat) == 4 * beat && stretchPoint(3 * beat, beat, 5 * beat, beat, 3 * beat) == 2 * beat &&
              stretchPoint(beat, 0, 4 * beat, 4 * beat, 0) == 3 * beat && stretchPoint(7, 5, 5, 9, 20) == 9,
          "a place keeps its share of the way between the markers; turned round, it is mirrored");
    check(stretchPointAround(beat, 0, 2 * beat, 4 * beat, 3 * beat) == 3 * beat / 2 && stretchPointAround(3 * beat, 0, 2 * beat, 4 * beat, 3 * beat) == 7 * beat / 2 &&
              stretchPointAround(5 * beat, 0, 2 * beat, 4 * beat, 3 * beat) == 5 * beat && stretchPointAround(0, 0, 2 * beat, 4 * beat, 3 * beat) == 0,
          "the pseudo marker: what is before it and after it stretch to meet it; outside the pair nothing moves");
    ClipDetails c;
    c.id = 7;
    c.kind = "midi";
    auto note = [](std::uint64_t id, int key, std::int64_t start, std::int64_t duration) {
        ClipNote n;
        n.id = id;
        n.key = static_cast<std::uint8_t>(key);
        n.startTicks = start;
        n.durationTicks = duration;
        n.velocity = 90;
        return n;
    };
    c.notes = {note(1, 60, 0, beat), note(2, 62, beat, beat), note(3, 64, 3 * beat, beat), note(4, 65, 8 * beat, beat)};
    const auto value = [](const NoteEdit &e, std::uint64_t id, const char *type, const char *field) -> std::int64_t {
        for (const auto &o : e.ops)
            if (o.opType == type && o.payload.at("note") == id)
                return o.payload.at(field).get<std::int64_t>();
        return -1;
    };
    // The three notes from 0 to 4 stretched to twice the length: the End marker dragged from 4 to 8.
    const auto twice = remapNotes(c, {1, 2, 3}, [](std::int64_t t) { return stretchPoint(t, 0, 4 * beat, 0, 8 * beat); });
    check(value(twice, 1, "note.move", "start") == -1 && value(twice, 1, "note.resize", "dur") == 2 * beat && value(twice, 2, "note.move", "start") == 2 * beat &&
              value(twice, 2, "note.resize", "dur") == 2 * beat && value(twice, 3, "note.move", "start") == 6 * beat &&
              value(twice, 3, "note.resize", "dur") == 2 * beat && value(twice, 4, "note.move", "start") == -1 && twice.ops[0].label == "Stretch Notes" &&
              twice.select == std::vector<std::uint64_t>({1, 2, 3}),
          "the notes stretched to twice their span: starts and lengths in proportion; a note not named is left");
    // Mirrored: the End marker dragged to the Start marker's other side.
    const auto mirror = remapNotes(c, {1, 2, 3}, [](std::int64_t t) { return stretchPoint(t, 0, 4 * beat, 4 * beat, 0); });
    check(value(mirror, 1, "note.move", "start") == 3 * beat && value(mirror, 3, "note.move", "start") == 0 && value(mirror, 2, "note.move", "start") == 2 * beat &&
              value(mirror, 1, "note.resize", "dur") == -1,
          "a marker dragged past the other mirrors the notes: the first is last, each as long as it was");
    const auto flat = remapNotes(c, {1, 2}, [](std::int64_t) { return std::int64_t{0}; });
    check(value(flat, 1, "note.resize", "dur") == kShortestNote && value(flat, 2, "note.move", "start") == 0, "squeezed to nothing, a note is the shortest note long");
}

void midiClips() {
    engine::Snapshot snapshot;
    auto track = [](std::int64_t id, const char *kind, const char *name) {
        auto t = std::make_shared<engine::TrackNode>();
        t->id = id;
        t->kind = kind;
        t->name = name;
        return t;
    };
    auto keys = track(1, "midi", "Keys"), audio = track(2, "audio", "Audio"), bass = track(3, "midi", "Bass");
    auto existing = std::make_shared<engine::ClipNode>();
    existing->id = 40;
    existing->posTicks = 4 * beat;
    existing->lengthTicks = 4 * beat;
    bass->clips.push_back(existing);
    snapshot.tracks = {keys, audio, bass};
    const auto one = insertMidiClips(snapshot, {1}, 0, 4 * beat);
    check(one.refusal.empty() && one.ops.size() == 2 && one.ops[0].opType == "clip.create" &&
              one.ops[0].label == "Insert MIDI Clip" &&
              one.ops[0].payload == Payload({{"id", 41}, {"track", 1}, {"kind", "midi"}, {"pos", 0}, {"length", 4 * beat}}) &&
              one.ops[1].opType == "clip.setLoop" &&
              one.ops[1].payload == Payload({{"id", 41}, {"on", true}, {"start", 0}, {"length", 4 * beat}}) &&
              one.select == 1 && one.clip == 41,
          "an empty MIDI clip loops across its full source length and is selected");
    const auto both = insertMidiClips(snapshot, {1, 2, 3}, beat, 4 * beat);
    check(both.ops.size() == 4 && both.ops[0].payload.at("track") == 1 && both.ops[2].payload.at("track") == 3 &&
              both.ops[1].payload == Payload({{"id", 41}, {"on", true}, {"start", 0}, {"length", 3 * beat}}) &&
              both.ops[3].payload == Payload({{"id", 42}, {"on", true}, {"start", 0}, {"length", 3 * beat}}) && both.clip == 41,
          "on several tracks, each new MIDI clip loops from source zero regardless of Arrangement position");
    check(!insertMidiClips(snapshot, {2}, 0, beat).refusal.empty() && insertMidiClips(snapshot, {2}, 0, beat).ops.empty(),
          "with no MIDI track it is refused");
    check(!insertMidiClips(snapshot, {1}, beat, beat).refusal.empty(), "and with no time selected");
    const auto over = insertMidiClips(snapshot, {1, 3}, 2 * beat, 6 * beat);
    check(over.ops.empty() && over.refusal.find("Bass") != std::string::npos,
          "over an existing clip nothing is made on any track, and the track is named");
    check(insertMidiClips(snapshot, {3}, 8 * beat, 9 * beat).refusal.empty(), "right after a clip is free");
}
void loopPlayhead() {
    engine::ClipDetails clip;
    clip.posTicks = 8 * beat;
    clip.lengthTicks = 12 * beat;
    clip.startMarkerTicks = beat;
    clip.loopEnabled = true;
    clip.loopStartTicks = 2 * beat;
    clip.loopLengthTicks = 2 * beat;
    check(noteEditorPlayheadTick(clip, 8 * beat + beat / 2) == 8 * beat + beat / 2,
          "the pickup before the loop plays on its original beat");
    check(noteEditorPlayheadTick(clip, 11 * beat) == 9 * beat &&
              noteEditorPlayheadTick(clip, 15 * beat + beat / 2) == 9 * beat + beat / 2,
          "the loop end and later repeats map back to the notes' first occurrence");
    check(noteEditorPlayheadTick(clip, 20 * beat) == 20 * beat,
          "the end of the selected clip returns to song time");
    clip.startMarkerTicks = 5 * beat;
    check(noteEditorPlayheadTick(clip, 8 * beat) == 6 * beat,
          "a clip that starts inside a later loop occurrence opens at that source phase");
    clip.loopEnabled = false;
    check(noteEditorPlayheadTick(clip, 12 * beat) == 12 * beat,
          "a linear clip plays on the Arrangement time axis");
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--long-notes-speed-only") {
        longNoteGesture();
        multiClipNoteGesture();
        return g_failures ? 1 : 0;
    }
    adding();
    deleting();
    moving();
    longNoteGesture();
    multiClipNoteGesture();
    resizing();
    velocities();
    activating();
    refusals();
    clipFields();
    scales();
    utilities();
    copies();
    drawing();
    chordEditing();
    laneShapes();
    handlesAndTrim();
    pasting();
    overlaps();
    quantizeSplitJoin();
    functions();
    splitsAtEdges();
    velocityControls();
    scaleMode();
    noteFilters();
    clipTime();
    loopPlayhead();
    intervals();
    noteStretch();
    midiClips();
    std::printf("%s -- %d checks, %d failure(s)\n", g_failures ? "FAIL" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
