// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The MIDI Note Editor's edits (STEP-7-PLAN 7.7 step 3; Live 12 manual 10.4, 10.5), headless: each
// builds the ops of one gesture from the clip as it was read (`engine::readClipDetails`), for the
// window to commit as one undo step. Nothing here touches the store.
//
// A note is addressed by its exact id (`ClipNote::id`); times are source-relative ticks. A clip
// whose notes could not be read, or whose ids are ambiguous, refuses every edit (ENGINE-CLIP-DETAILS).
#pragma once
#include "adi/engine/clip_details.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/engine/curves.hpp"
#include "adi/note_transforms.hpp"
#include "adi/ops.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/note_geometry.hpp"
#include "adi/ui/scales.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace adi::ui {
struct NoteEdit {
    std::vector<OpRequest> ops;
    std::vector<std::uint64_t> select; // the notes selected once the batch lands
    std::string refusal;               // why nothing is done; empty when the ops are ready
};
// The shortest note an edit leaves: a 128th note.
inline constexpr std::int64_t kShortestNote = textproj::kPPQ / 32;

namespace note_edits_detail {
inline OpRequest op(const char *type, Payload payload, const char *label) {
    OpRequest r;
    r.opType = type;
    r.payload = std::move(payload);
    r.label = label;
    return r;
}
inline const engine::ClipNote *find(const engine::ClipDetails &clip, std::uint64_t id) noexcept {
    for (const auto &n : clip.notes)
        if (n.id == id)
            return &n;
    return nullptr;
}
// Why this clip's notes cannot be edited at all; empty when they can.
inline std::string closed(const engine::ClipDetails &clip) {
    if (clip.kind != "midi")
        return "Only a MIDI clip has notes.";
    if (!clip.notesProblem.empty())
        return "This clip's notes cannot be edited: " + clip.notesProblem;
    return {};
}
// The notes named by `ids` that the clip holds, in the clip's order.
inline std::vector<const engine::ClipNote *> pick(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    if (ids.empty()) return {};
    const std::unordered_set<std::uint64_t> selected(ids.begin(), ids.end());
    std::vector<const engine::ClipNote *> out;
    out.reserve(std::min(clip.notes.size(), selected.size()));
    for (const auto &n : clip.notes)
        if (selected.contains(n.id))
            out.push_back(&n);
    return out;
}
// Group numbers are clip-local. A copied group gets one new number,
// independent of both the original group and the destination's groups.
struct CopiedGroups {
    std::unordered_set<std::int64_t> used;
    std::map<std::int64_t,std::int64_t> copies;
    std::int64_t next = 1;
    explicit CopiedGroups(const engine::ClipDetails& clip) {
        for (const auto& n : clip.notes)
            if (n.variation.group) used.insert(n.variation.group);
    }
    std::int64_t fresh() {
        while (used.contains(next)) ++next;
        return next++;
    }
    engine::ClipNote copy(engine::ClipNote note) {
        auto& group = note.variation.group;
        if (group) {
            const auto [it, inserted] = copies.try_emplace(group);
            if (inserted) it->second = fresh();
            group = it->second;
        }
        return note;
    }
};
inline void carryVariation(NoteEdit& edit, std::int64_t clip, std::uint64_t id, const engine::ClipNote& note, const char* label) {
    const auto& v = note.variation;
    if (!v.group && !v.deviation) return;
    edit.ops.push_back(op("note.setVariation",{{"clip",clip},{"note",id},
        {"deviation",std::clamp(v.deviation,1-note.velocity,127-note.velocity)},{"group",v.group},
        {"mode",v.group ? (v.playOne ? "one" : "all") : ""}},label));
}
} // namespace note_edits_detail

// An id no note of the clip has: one past the highest, never zero.
inline std::uint64_t freeNoteId(const engine::ClipDetails &clip) noexcept {
    std::uint64_t highest = 0;
    for (const auto &n : clip.notes)
        highest = std::max(highest, n.id);
    return highest + 1;
}

// A new note (manual 10.4): a double-click in the editor.
inline NoteEdit addNote(const engine::ClipDetails &clip, std::int64_t start, std::int64_t duration, int key,
                        int velocity = 100) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    if (key < 0 || key >= kNoteKeys) {
        edit.refusal = "There is no key there.";
        return edit;
    }
    const auto id = freeNoteId(clip);
    edit.ops.push_back(op("note.insert",
                          {{"clip", clip.id},
                           {"note", id},
                           {"start", start},
                           {"dur", std::max(kShortestNote, duration)},
                           {"key", key},
                           {"vel", std::clamp(velocity, 1, 127)}},
                          "Add Note"));
    edit.select.push_back(id);
    return edit;
}

// Notes drawn in Draw Mode (manual 10.4.1): one a grid step long at each of `starts`, on `key`,
// skipping a step where a note on that key already sounds. One batch, however long the stroke.
inline NoteEdit drawNotes(const engine::ClipDetails &clip, const std::vector<std::int64_t> &starts, std::int64_t step,
                          int key, int velocity = 100) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    if (key < 0 || key >= kNoteKeys) {
        edit.refusal = "There is no key there.";
        return edit;
    }
    const auto length = std::max(kShortestNote, step);
    auto id = freeNoteId(clip);
    const char *label = starts.size() == 1 ? "Draw Note" : "Draw Notes";
    for (const auto start : starts) {
        const bool taken = std::any_of(clip.notes.begin(), clip.notes.end(), [&](const engine::ClipNote &n) {
            return n.key == key && n.startTicks < start + length && n.startTicks + n.durationTicks > start;
        });
        if (taken)
            continue;
        edit.ops.push_back(op("note.insert",
                              {{"clip", clip.id}, {"note", id}, {"start", start}, {"dur", length}, {"key", key},
                               {"vel", std::clamp(velocity, 1, 127)}},
                              label));
        edit.select.push_back(id++);
    }
    return edit;
}

// A step of a freehand stroke: where it starts, in the clip's time, and the key the stroke crossed there.
struct DrawnStep {
    std::int64_t start = 0;
    int key = 0;
};

// A melody drawn freehand in Draw Mode, Pitch Lock off (manual 10.4.1): one note a grid step long at
// each step, on the key the stroke crossed there. One batch, however long the stroke. What it draws
// over is left to withOverlaps (manual 10.5.4), which the editor's commit runs: a note whose start it
// covers is erased, one whose tail it crosses is shortened.
inline NoteEdit drawMelody(const engine::ClipDetails &clip, const std::vector<DrawnStep> &steps, std::int64_t step,
                           int velocity = 100) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto length = std::max(kShortestNote, step);
    const char *label = steps.size() == 1 ? "Draw Note" : "Draw Notes";
    auto id = freeNoteId(clip);
    for (const auto &drawn : steps) {
        if (drawn.key < 0 || drawn.key >= kNoteKeys)
            continue;
        edit.ops.push_back(op("note.insert",
                              {{"clip", clip.id}, {"note", id}, {"start", drawn.start}, {"dur", length}, {"key", drawn.key},
                               {"vel", std::clamp(velocity, 1, 127)}},
                              label));
        edit.select.push_back(id++);
    }
    return edit;
}

// The notes deleted (manual 10.4, 10.5): a double-click on one, or Delete on the selection.
inline NoteEdit deleteNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    const char *label = notes.size() == 1 ? "Delete Note" : "Delete Notes";
    for (const auto *n : notes)
        edit.ops.push_back(op("note.delete", {{"clip", clip.id}, {"note", n->id}}, label));
    return edit;
}

// The notes moved in time and pitch together (manual 10.5.4). A move that would take any of them
// past the lowest or highest key stops at it for all, so the chord keeps its shape.
inline NoteEdit moveNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t ticks,
                          int keys) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    if (notes.empty())
        return edit;
    int low = kNoteKeys - 1, high = 0;
    for (const auto *n : notes) {
        low = std::min(low, static_cast<int>(n->key));
        high = std::max(high, static_cast<int>(n->key));
    }
    const int by = std::clamp(keys, -low, kNoteKeys - 1 - high);
    edit.select = ids;
    if (ticks == 0 && by == 0)
        return edit;
    const char *label = notes.size() == 1 ? "Move Note" : "Move Notes";
    for (const auto *n : notes)
        edit.ops.push_back(op("note.move",
                              {{"clip", clip.id}, {"note", n->id}, {"start", n->startTicks + ticks}, {"key", n->key + by}},
                              label));
    return edit;
}

// Copies of the notes, moved by `ticks` and `keys` from their originals (manual 10.5.4: Ctrl/Option
// and a drag; 10.5.3: Duplicate): each copy keeps its original's length, velocities, channel,
// probability and tuning, and is deactivated if its original is. The copies become the selection.
inline NoteEdit copyNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t ticks,
                          int keys, const char *label) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    if (notes.empty())
        return edit;
    int low = kNoteKeys - 1, high = 0;
    for (const auto *n : notes) {
        low = std::min(low, static_cast<int>(n->key));
        high = std::max(high, static_cast<int>(n->key));
    }
    const int by = std::clamp(keys, -low, kNoteKeys - 1 - high);
    CopiedGroups groups(clip);
    auto id = freeNoteId(clip);
    for (const auto *n : notes) {
        edit.ops.push_back(op("note.insert",
                              {{"clip", clip.id},
                               {"note", id},
                               {"start", n->startTicks + ticks},
                               {"dur", n->durationTicks},
                               {"key", n->key + by},
                               {"vel", n->velocity},
                               {"velOff", n->releaseVelocity},
                               {"chan", n->channel},
                               {"prob", n->probability},
                               {"cents", static_cast<double>(n->tuningCents)}},
                              label));
        carryVariation(edit,clip.id,id,groups.copy(*n),label);
        if (!n->active)
            edit.ops.push_back(op("note.setMute", {{"clip", clip.id}, {"note", id}, {"muted", true}}, label));
        edit.select.push_back(id++);
    }
    return edit;
}
// Folded vertical move and copy: each note maps through visible key tracks rather than one
// chromatic offset, so chords keep their scale/folded intervals.
template <class MapKey>
NoteEdit moveNotesMapped(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t ticks,
                         MapKey &&mapKey) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    if (notes.empty())
        return edit;
    edit.select = ids;
    bool changed = ticks != 0;
    for (const auto *n : notes)
        if (std::clamp(static_cast<int>(mapKey(static_cast<int>(n->key))), 0, kNoteKeys - 1) != n->key)
            changed = true;
    if (!changed)
        return edit;
    const char *label = notes.size() == 1 ? "Move Note" : "Move Notes";
    for (const auto *n : notes) {
        const int key = std::clamp(static_cast<int>(mapKey(static_cast<int>(n->key))), 0, kNoteKeys - 1);
        edit.ops.push_back(op("note.move",
                              {{"clip", clip.id}, {"note", n->id}, {"start", n->startTicks + ticks}, {"key", key}},
                              label));
    }
    return edit;
}
template <class MapKey>
NoteEdit copyNotesMapped(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t ticks,
                         MapKey &&mapKey, const char *label) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    if (notes.empty())
        return edit;
    CopiedGroups groups(clip);
    auto id = freeNoteId(clip);
    for (const auto *n : notes) {
        const int key = std::clamp(static_cast<int>(mapKey(static_cast<int>(n->key))), 0, kNoteKeys - 1);
        edit.ops.push_back(op("note.insert",
                              {{"clip", clip.id},
                               {"note", id},
                               {"start", n->startTicks + ticks},
                               {"dur", n->durationTicks},
                               {"key", key},
                               {"vel", n->velocity},
                               {"velOff", n->releaseVelocity},
                               {"chan", n->channel},
                               {"prob", n->probability},
                               {"cents", static_cast<double>(n->tuningCents)}},
                              label));
        carryVariation(edit, clip.id, id, groups.copy(*n), label);
        if (!n->active)
            edit.ops.push_back(op("note.setMute", {{"clip", clip.id}, {"note", id}, {"muted", true}}, label));
        edit.select.push_back(id++);
    }
    return edit;
}
// Notes pasted into a clip (manual 10.5.4): `notes` hold their times relative to the first of them
// (the earliest starts at 0); each is inserted at `at` plus its own time, with a new id and all it
// carried. The pasted notes become the selection.
inline NoteEdit pasteNotes(const engine::ClipDetails &clip, const std::vector<engine::ClipNote> &notes, std::int64_t at) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    CopiedGroups groups(clip);
    auto id = freeNoteId(clip);
    const char *label = notes.size() == 1 ? "Paste Note" : "Paste Notes";
    for (const auto &n : notes) {
        edit.ops.push_back(op("note.insert",
                              {{"clip", clip.id},
                               {"note", id},
                               {"start", at + n.startTicks},
                               {"dur", std::max(kShortestNote, n.durationTicks)},
                               {"key", n.key},
                               {"vel", std::clamp<int>(n.velocity, 1, 127)},
                               {"velOff", n.releaseVelocity},
                               {"chan", n.channel},
                               {"prob", n.probability},
                               {"cents", static_cast<double>(n.tuningCents)}},
                              label));
        if (clip.variationsAvailable) carryVariation(edit,clip.id,id,groups.copy(n),label);
        if (!n.active)
            edit.ops.push_back(op("note.setMute", {{"clip", clip.id}, {"note", id}, {"muted", true}}, label));
        edit.select.push_back(id++);
    }
    return edit;
}
// The span of time the notes cover: from the first start to the last end; nothing for none.
inline std::int64_t spanOf(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    const auto notes = note_edits_detail::pick(clip, ids);
    if (notes.empty())
        return 0;
    std::int64_t from = notes.front()->startTicks, to = from;
    for (const auto *n : notes) {
        from = std::min(from, n->startTicks);
        to = std::max(to, n->startTicks + n->durationTicks);
    }
    return to - from;
}

// The notes' ends moved (manual 10.5.5): each keeps at least the shortest length.
inline NoteEdit resizeNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t ticks) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    edit.select = ids;
    const char *label = notes.size() == 1 ? "Resize Note" : "Resize Notes";
    for (const auto *n : notes) {
        const auto duration = std::max(kShortestNote, n->durationTicks + ticks);
        if (duration != n->durationTicks)
            edit.ops.push_back(op("note.resize", {{"clip", clip.id}, {"note", n->id}, {"dur", duration}}, label));
    }
    return edit;
}

// The notes' starts moved, their ends staying where they are (manual 10.5.5).
inline NoteEdit trimNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t ticks) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    edit.select = ids;
    const char *label = notes.size() == 1 ? "Resize Note" : "Resize Notes";
    for (const auto *n : notes) {
        // The start stops a shortest note before the end.
        const auto by = std::min(ticks, std::max<std::int64_t>(0, n->durationTicks - kShortestNote));
        if (by == 0)
            continue;
        edit.ops.push_back(
            op("note.move", {{"clip", clip.id}, {"note", n->id}, {"start", n->startTicks + by}, {"key", n->key}}, label));
        edit.ops.push_back(
            op("note.resize", {{"clip", clip.id}, {"note", n->id}, {"dur", n->durationTicks - by}}, label));
    }
    return edit;
}

// The trim tool (ADR-0241 d2; Cubase's Trim tool): each note named ends at its new length, never
// shorter than the shortest; one batch for the stroke.
inline NoteEdit trimNotesTo(const engine::ClipDetails &clip, const std::vector<std::pair<std::uint64_t, std::int64_t>> &lengths) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const char *label = lengths.size() == 1 ? "Trim Note" : "Trim Notes";
    for (const auto &[id, length] : lengths) {
        const auto *n = find(clip, id);
        const auto duration = std::max(kShortestNote, length);
        if (n != nullptr && duration != n->durationTicks)
            edit.ops.push_back(op("note.resize", {{"clip", clip.id}, {"note", id}, {"dur", duration}}, label));
    }
    return edit;
}

// Velocities drawn by a line tool (ADR-0241 d2): each note named takes its value, within 1 to 127;
// one batch for the stroke. A note the clip does not hold, or one already at its value, is left out.
inline NoteEdit drawVelocities(const engine::ClipDetails &clip, const std::vector<std::pair<std::uint64_t, int>> &values,
                               const char *label = "Draw Velocities") {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    for (const auto &[id, value] : values) {
        const auto *n = find(clip, id);
        const int velocity = std::clamp(value, 1, 127);
        if (n == nullptr)
            continue;
        edit.select.push_back(id);
        if (velocity != n->velocity)
            edit.ops.push_back(
                op("note.setVelocity", {{"clip", clip.id}, {"note", id}, {"vel", velocity}}, label));
    }
    return edit;
}

// The notes' velocities changed by `by` (manual 10.6): each stays within 1 to 127.
inline NoteEdit changeVelocities(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int by) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    for (const auto *n : pick(clip, ids)) {
        const int velocity = std::clamp(static_cast<int>(n->velocity) + by, 1, 127);
        if (velocity != n->velocity)
            edit.ops.push_back(
                op("note.setVelocity", {{"clip", clip.id}, {"note", n->id}, {"vel", velocity}}, "Change Velocity"));
    }
    return edit;
}
// The notes deactivated, or activated when every one of them already is off (manual 10.5.7): the
// 0 key. A deactivated note stays in the clip, grey and silent.
inline NoteEdit toggleNotesActive(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = pick(clip, ids);
    edit.select = ids;
    const bool allOff = !notes.empty() && std::none_of(notes.begin(), notes.end(), [](const auto *n) { return n->active; });
    const bool plural = notes.size() != 1;
    const char *label = allOff ? (plural ? "Activate Notes" : "Activate Note") : (plural ? "Deactivate Notes" : "Deactivate Note");
    for (const auto *n : notes)
        if (n->active == !allOff)
            edit.ops.push_back(op("note.setMute", {{"clip", clip.id}, {"note", n->id}, {"muted", !allOff}}, label));
    return edit;
}
// ---- The Pitch and Time utilities (manual 8.5, 10.5.9; STEP-7-PLAN 7.7 step 4) ---------------------
// Each acts on the selected notes, or on every note of the clip when none is selected, as Live's
// do, and is one batch of the same note ops, so one undo step.
namespace note_edits_detail {
// The notes a utility acts on: those named, or all of them when none is.
inline std::vector<const engine::ClipNote *> targets(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    if (!ids.empty())
        return pick(clip, ids);
    std::vector<const engine::ClipNote *> out;
    for (const auto &n : clip.notes)
        out.push_back(&n);
    return out;
}
inline std::vector<std::uint64_t> idsOf(const std::vector<const engine::ClipNote *> &notes) {
    std::vector<std::uint64_t> out;
    for (const auto *n : notes)
        out.push_back(n->id);
    return out;
}
// A note placed at `start` on `key` for `duration`: the ops that differ from where it is.
inline void place(NoteEdit &edit, std::int64_t clip, const engine::ClipNote &n, std::int64_t start, int key,
                  std::int64_t duration, const char *label) {
    if (start != n.startTicks || key != n.key)
        edit.ops.push_back(op("note.move", {{"clip", clip}, {"note", n.id}, {"start", start}, {"key", key}}, label));
    if (duration != n.durationTicks)
        edit.ops.push_back(op("note.resize", {{"clip", clip}, {"note", n.id}, {"dur", duration}}, label));
}
} // namespace note_edits_detail

// Transpose (manual 8.5.1): by semitones; the notes stop together at the ruler's ends.
inline NoteEdit transposeNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int semitones) {
    using namespace note_edits_detail;
    auto edit = moveNotes(clip, idsOf(targets(clip, ids)), 0, semitones);
    for (auto &o : edit.ops)
        o.label = "Transpose Notes";
    edit.select = ids;
    return edit;
}

// Fit to Scale (manual 8.5.1): a note outside the scale moves to the nearest key in it, the lower
// one when two are as near. `root` is 0 to 11, `mask` the scale's pitches above the root.
inline NoteEdit fitNotesToScale(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int root,
                                std::int64_t mask) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    for (const auto *n : targets(clip, ids))
        place(edit, clip.id, *n, n->startTicks, nearestInScale(n->key, root, mask), n->durationTicks, "Fit to Scale");
    return edit;
}

// Invert (manual 8.5.1): the notes mirrored in pitch between their lowest and highest key.
inline NoteEdit invertNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    const auto notes = targets(clip, ids);
    int low = kNoteKeys - 1, high = 0;
    for (const auto *n : notes) {
        low = std::min(low, static_cast<int>(n->key));
        high = std::max(high, static_cast<int>(n->key));
    }
    for (const auto *n : notes)
        place(edit, clip.id, *n, n->startTicks, low + high - n->key, n->durationTicks, "Invert Notes");
    return edit;
}

// Stretch by `numerator`/`denominator` (manual 8.5.2: x2 and /2): starts and lengths scaled together
// from the first note's start.
inline NoteEdit stretchNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids,
                             std::int64_t numerator, std::int64_t denominator) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    const auto notes = targets(clip, ids);
    if (notes.empty() || numerator <= 0 || denominator <= 0)
        return edit;
    std::int64_t from = notes.front()->startTicks;
    for (const auto *n : notes)
        from = std::min(from, n->startTicks);
    for (const auto *n : notes)
        place(edit, clip.id, *n, from + (n->startTicks - from) * numerator / denominator, n->key,
              std::max(kShortestNote, n->durationTicks * numerator / denominator), "Stretch Notes");
    return edit;
}

// Reverse (manual 8.5.2): the notes mirrored in time between the first start and the last end.
inline NoteEdit reverseNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    const auto notes = targets(clip, ids);
    if (notes.empty())
        return edit;
    std::int64_t from = notes.front()->startTicks, to = from;
    for (const auto *n : notes) {
        from = std::min(from, n->startTicks);
        to = std::max(to, n->startTicks + n->durationTicks);
    }
    for (const auto *n : notes)
        place(edit, clip.id, *n, from + (to - (n->startTicks + n->durationTicks)), n->key, n->durationTicks,
              "Reverse Notes");
    return edit;
}

// Where Legato carries the last notes: the clip's loop end, else its End marker (SC-236).
inline std::optional<std::int64_t> legatoEnd(const engine::ClipDetails &clip) noexcept {
    if (clip.loopEnabled && clip.loopLengthTicks && *clip.loopLengthTicks > 0)
        return clip.loopStartTicks + *clip.loopLengthTicks;
    if (clip.endMarkerTicks)
        return *clip.endMarkerTicks;
    if (clip.lengthTicks && *clip.lengthTicks > 0)
        return clip.startMarkerTicks + *clip.lengthTicks;
    return std::nullopt;
}
// Legato (manual 10.5.9.9): each note lasts until the next later start among them; the last reach
// the end of the time selection (`end`, in the clip's own ticks), or the loop end when there is none.
// A last note that already reaches past that end keeps its length.
inline NoteEdit legatoNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids,
                            std::optional<std::int64_t> end = std::nullopt) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    if (!end)
        end = legatoEnd(clip);
    const auto notes = targets(clip, ids);
    for (const auto *n : notes) {
        std::optional<std::int64_t> next;
        for (const auto *other : notes)
            if (other->startTicks > n->startTicks && (!next || other->startTicks < *next))
                next = other->startTicks;
        if (!next && end && *end > n->startTicks + n->durationTicks)
            next = end;
        if (next)
            place(edit, clip.id, *n, n->startTicks, n->key, *next - n->startTicks, "Legato");
    }
    return edit;
}
// ---- Chord editing and the length functions (ADR-0241 d2; Cubase Pro 15 manual, the Key Editor's
// Chord Editing section and MIDI functions). ADI's additions to Live's editor: each is a composition
// of the same note ops, one undo step, on the selected notes.

// A chord built on a root: its name and the semitones above the root of its other notes.
struct ChordType {
    const char *id;
    const char *name;
    std::array<int, 3> above; // 0 where the chord has no further note
};
inline constexpr std::array<ChordType, 14> kChordTypes{{
    {"major", "Major", {4, 7, 0}},
    {"minor", "Minor", {3, 7, 0}},
    {"diminished", "Diminished", {3, 6, 0}},
    {"augmented", "Augmented", {4, 8, 0}},
    {"sus2", "Sus 2", {2, 7, 0}},
    {"sus4", "Sus 4", {5, 7, 0}},
    {"major7", "Major 7", {4, 7, 11}},
    {"dominant7", "7", {4, 7, 10}},
    {"minor7", "Minor 7", {3, 7, 10}},
    {"minor-major7", "Minor Major 7", {3, 7, 11}},
    {"half-diminished", "Minor 7 b5", {3, 6, 10}},
    {"diminished7", "Diminished 7", {3, 6, 9}},
    {"major6", "6", {4, 7, 9}},
    {"minor6", "Minor 6", {3, 7, 9}},
}};

namespace note_edits_detail {
// The selected notes as chords: those that start together, each chord's notes from the highest down.
inline std::vector<std::vector<const engine::ClipNote *>> chords(const engine::ClipDetails &clip,
                                                                 const std::vector<std::uint64_t> &ids) {
    auto notes = pick(clip, ids);
    std::stable_sort(notes.begin(), notes.end(), [](const auto *a, const auto *b) {
        return a->startTicks != b->startTicks ? a->startTicks < b->startTicks : a->key > b->key;
    });
    std::vector<std::vector<const engine::ClipNote *>> out;
    for (const auto *n : notes) {
        if (out.empty() || out.back().front()->startTicks != n->startTicks)
            out.emplace_back();
        out.back().push_back(n);
    }
    return out;
}
} // namespace note_edits_detail

// A chord made on each selected note, taken as its root: the chord's other notes are added with the
// root's start, length and velocity. A note that is already there, or would lie past the top key, is
// left out. The roots and the new notes are selected.
namespace note_edits_detail {
// Defined with Split, below: a new note that carries everything `n` carries.
inline void piece(NoteEdit &edit, std::int64_t clip, const engine::ClipNote &n, std::uint64_t id, std::int64_t start,
                  std::int64_t duration, const char *label);
} // namespace note_edits_detail
inline NoteEdit makeChords(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, const ChordType &type) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    auto id = freeNoteId(clip);
    std::vector<std::pair<std::int64_t, int>> made; // where this batch has put a note already
    for (const auto *root : pick(clip, ids))
        for (const int above : type.above) {
            const int key = root->key + above;
            if (above == 0 || key >= kNoteKeys)
                continue;
            const bool there = std::any_of(clip.notes.begin(), clip.notes.end(), [&](const engine::ClipNote &n) {
                return n.key == key && n.startTicks == root->startTicks;
            }) || std::find(made.begin(), made.end(), std::pair<std::int64_t, int>{root->startTicks, key}) != made.end();
            if (there)
                continue;
            // The chord's note carries what its root carries: release velocity, channel, chance,
            // tuning and whether it is deactivated.
            auto added = *root;
            added.key = static_cast<std::uint8_t>(key);
            piece(edit, clip.id, added, id++, root->startTicks, root->durationTicks, "Insert Chord");
            made.emplace_back(root->startTicks, key);
        }
    return edit;
}

// Inversions: in each selected chord (the notes that start together) the lowest note goes up an
// octave, or the highest down one. A chord that would leave the keys is left as it is.
inline NoteEdit invertChords(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, bool up) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    const char *label = up ? "Invert Chord Up" : "Invert Chord Down";
    for (const auto &chord : chords(clip, ids)) {
        if (chord.size() < 2)
            continue;
        const auto *n = up ? chord.back() : chord.front();
        const int key = n->key + (up ? 12 : -12);
        if (key < 0 || key >= kNoteKeys)
            continue;
        edit.ops.push_back(op("note.move", {{"clip", clip.id}, {"note", n->id}, {"start", n->startTicks}, {"key", key}}, label));
    }
    return edit;
}

// Drop voicings: in each selected chord the second-highest note (Drop 2), the third-highest (Drop 3),
// or the second and the fourth (Drop 2+4) go down an octave. `which` lists the places from the top,
// from 1.
inline NoteEdit dropVoicing(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids,
                            std::initializer_list<int> which, const char *label) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    for (const auto &chord : chords(clip, ids))
        for (const int place : which) {
            if (place < 1 || static_cast<std::size_t>(place) > chord.size())
                continue;
            const auto *n = chord[static_cast<std::size_t>(place - 1)];
            if (n->key < 12)
                continue;
            edit.ops.push_back(
                op("note.move", {{"clip", clip.id}, {"note", n->id}, {"start", n->startTicks}, {"key", n->key - 12}}, label));
        }
    return edit;
}

// Fixed Lengths: every selected note as long as `length` (the editing grid's step).
inline NoteEdit fixedLengths(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t length) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    const auto duration = std::max(kShortestNote, length);
    for (const auto *n : targets(clip, ids))
        place(edit, clip.id, *n, n->startTicks, n->key, duration, "Fixed Lengths");
    return edit;
}

// Fit to Time Range (Live 12 manual 10.5.5): every chosen note begins at the range's start and ends
// at its end. In the clip's own time; the notes are named, never "all of them". One undo step.
inline NoteEdit fitNotesToRange(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t from,
                                std::int64_t to) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty() || ids.empty() || to <= from)
        return edit;
    edit.select = ids;
    for (const auto *n : pick(clip, ids))
        place(edit, clip.id, *n, from, n->key, std::max(kShortestNote, to - from), "Fit to Time Range");
    return edit;
}

// Delete Overlaps: a note that still sounds when a later one begins is cut to end there. Mono: only
// against later notes on the same key. Poly: against any later note, so no two notes sound together.
// Notes that start together are left as they are (a chord is not an overlap).
inline NoteEdit deleteOverlaps(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, bool poly) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    const auto notes = targets(clip, ids);
    const char *label = poly ? "Delete Overlaps (Poly)" : "Delete Overlaps (Mono)";
    for (const auto *n : notes) {
        std::optional<std::int64_t> next;
        for (const auto *other : notes)
            if (other->startTicks > n->startTicks && (poly || other->key == n->key) && (!next || other->startTicks < *next))
                next = other->startTicks;
        if (next && *next < n->startTicks + n->durationTicks)
            place(edit, clip.id, *n, n->startTicks, n->key,
                  std::min(n->durationTicks, std::max(kShortestNote, *next - n->startTicks)), label);
    }
    return edit;
}
// Quantize (manual 10.5.11; Ctrl/Cmd+U): the notes' starts to the grid, in full, as Live's default
// settings do. `grid` is the step and `origin` a grid line, both in the clip's own ticks. The engine's
// one op carries every setting (OPS 9.5), and its inverse restores the notes exactly.
// The Quantize settings (manual 10.5.11, the Quantize tool): how far towards the grid, in hundredths
// of a per cent; whether starts and ends move; and swing, the engine's, which delays every other
// division by up to half of one (ADI's addition, ADR-0242 d1).
struct QuantizeSettings {
    int strength = 10000, swing = 0;
    bool starts = true, ends = false;
    std::int64_t alternateGridTicks = 0;
};
inline NoteEdit quantizeNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t grid,
                              std::int64_t origin, QuantizeSettings settings = {}) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    const auto notes = targets(clip, ids);
    const int strength = std::clamp(settings.strength, 0, 10000), swing = std::clamp(settings.swing, 0, 10000);
    if (notes.empty() || grid <= 0 || strength == 0 || (!settings.starts && !settings.ends))
        return edit;
    // Nothing to write when every start and end that would move is on the grid already; with
    // swing the grid's own lines move, so the engine is asked.
    const auto offGrid = [&](std::int64_t ticks) {
        const auto relative = ticks - origin;
        return relative % grid != 0 &&
               (settings.alternateGridTicks <= 0 || relative % settings.alternateGridTicks != 0);
    };
    const bool off = swing != 0 || std::any_of(notes.begin(), notes.end(), [&](const auto *n) {
        return (settings.starts && offGrid(n->startTicks)) ||
               (settings.ends && offGrid(n->startTicks + n->durationTicks));
    });
    if (!off)
        return edit;
    edit.ops.push_back(op("note.quantize",
                          {{"clip", clip.id},
                           {"note_ids", idsOf(notes)},
                           {"grid_ticks", grid},
                           {"origin_ticks", origin},
                           {"strength", strength},
                           {"swing", swing},
                           {"starts", settings.starts},
                           {"ends", settings.ends}},
                          "Quantize Notes"));
    if (settings.alternateGridTicks > 0)
        edit.ops.back().payload["alternate_grid_ticks"] = settings.alternateGridTicks;
    return edit;
}

namespace note_edits_detail {
// A piece of `n` from `start` for `duration`, as a new note carrying what `n` carries.
inline void piece(NoteEdit &edit, std::int64_t clip, const engine::ClipNote &n, std::uint64_t id, std::int64_t start,
                  std::int64_t duration, const char *label) {
    edit.ops.push_back(op("note.insert",
                          {{"clip", clip},
                           {"note", id},
                           {"start", start},
                           {"dur", duration},
                           {"key", n.key},
                           {"vel", std::clamp<int>(n.velocity, 1, 127)},
                           {"velOff", n.releaseVelocity},
                           {"chan", n.channel},
                           {"prob", n.probability},
                           {"cents", static_cast<double>(n.tuningCents)}},
                          label));
    carryVariation(edit,clip,id,n,label);
    if (!n.active)
        edit.ops.push_back(op("note.setMute", {{"clip", clip}, {"note", id}, {"muted", true}}, label));
    edit.select.push_back(id);
}
// The most ops one Chop may hold.
inline constexpr std::size_t kMostChopOps = 4096;
} // namespace note_edits_detail

// Split (manual 10.5.8.1; Ctrl/Cmd+E with no note selected): every note sounding at `at` is cut
// there; the part after it is a new note.
inline NoteEdit splitNotesAt(const engine::ClipDetails &clip, std::int64_t at) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    auto id = freeNoteId(clip);
    for (const auto &n : clip.notes) {
        if (at <= n.startTicks || at >= n.startTicks + n.durationTicks)
            continue;
        edit.ops.push_back(op("note.resize", {{"clip", clip.id}, {"note", n.id}, {"dur", at - n.startTicks}}, "Split Notes"));
        piece(edit, clip.id, n, id++, at, n.startTicks + n.durationTicks - at, "Split Notes");
    }
    return edit;
}

// Split at a time selection's edges (manual 10.5.8.1): every note is cut at each of `cuts` that
// falls inside it, in one batch; a note crossing two of them becomes three.
inline NoteEdit splitNotesAtEach(const engine::ClipDetails &clip, std::vector<std::int64_t> cuts) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    auto id = freeNoteId(clip);
    for (const auto &n : clip.notes) {
        const auto end = n.startTicks + n.durationTicks;
        std::vector<std::int64_t> inside;
        for (const auto at : cuts)
            if (at > n.startTicks && at < end)
                inside.push_back(at);
        if (inside.empty())
            continue;
        edit.ops.push_back(op("note.resize", {{"clip", clip.id}, {"note", n.id}, {"dur", inside.front() - n.startTicks}}, "Split Notes"));
        for (std::size_t i = 0; i < inside.size(); ++i)
            piece(edit, clip.id, n, id++, inside[i], (i + 1 < inside.size() ? inside[i + 1] : end) - inside[i], "Split Notes");
    }
    return edit;
}

// Chop (manual 10.5.8.2; Ctrl/Cmd+E with notes selected): each selected note is cut at every grid
// line that crosses it. `grid` is the step and `origin` a grid line, in the clip's own ticks.
inline NoteEdit chopNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, std::int64_t grid,
                          std::int64_t origin) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    if (grid <= 0)
        return edit;
    // The first grid line after a note's start.
    const auto firstLine = [&](const engine::ClipNote &n) {
        const auto rel = n.startTicks - origin;
        auto line = origin + (rel >= 0 ? rel / grid + 1 : -((-rel) / grid)) * grid;
        if (line <= n.startTicks)
            line += grid;
        return line;
    };
    const auto notes = pick(clip, ids);
    // Counted first, and refused whole past the cap: a chop that stopped part way would leave a
    // note cut to its first piece with the rest of it gone.
    std::size_t count = 0;
    for (const auto *n : notes) {
        const auto end = n->startTicks + n->durationTicks;
        const auto line = firstLine(*n);
        if (line >= end)
            continue;
        const auto pieces = static_cast<std::size_t>((end - line + grid - 1) / grid);
        if (pieces > kMostChopOps || (count += 1 + pieces * (n->active ? 1u : 2u)) > kMostChopOps) {
            edit.refusal = "That is too many pieces to chop into. Choose a wider grid or fewer notes.";
            return edit;
        }
    }
    auto id = freeNoteId(clip);
    for (const auto *n : notes) {
        const auto end = n->startTicks + n->durationTicks;
        auto line = firstLine(*n);
        if (line >= end) {
            edit.select.push_back(n->id);
            continue;
        }
        edit.ops.push_back(op("note.resize", {{"clip", clip.id}, {"note", n->id}, {"dur", line - n->startTicks}}, "Chop Notes"));
        edit.select.push_back(n->id);
        for (; line < end; line += grid)
            piece(edit, clip.id, *n, id++, line, std::min(grid, end - line), "Chop Notes");
    }
    return edit;
}

// Join (manual 10.5.8.3; Ctrl/Cmd+J): the selected notes of each key become one note, from the first
// one's start to the last one's end; the first survives and the others go.
inline NoteEdit joinNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    auto notes = pick(clip, ids);
    std::stable_sort(notes.begin(), notes.end(), [](const auto *a, const auto *b) {
        return a->key != b->key ? a->key < b->key : a->startTicks < b->startTicks;
    });
    for (std::size_t i = 0; i < notes.size();) {
        std::size_t j = i + 1;
        auto end = notes[i]->startTicks + notes[i]->durationTicks;
        while (j < notes.size() && notes[j]->key == notes[i]->key) {
            end = std::max(end, notes[j]->startTicks + notes[j]->durationTicks);
            ++j;
        }
        edit.select.push_back(notes[i]->id);
        if (j - i > 1) {
            for (std::size_t k = i + 1; k < j; ++k)
                edit.ops.push_back(op("note.delete", {{"clip", clip.id}, {"note", notes[k]->id}}, "Join Notes"));
            if (end - notes[i]->startTicks != notes[i]->durationTicks)
                edit.ops.push_back(op("note.resize", {{"clip", clip.id}, {"note", notes[i]->id}, {"dur", end - notes[i]->startTicks}}, "Join Notes"));
        }
        i = j;
    }
    return edit;
}

// ---- Live's Velocity Controls (manual 10.5.12) --------------------------------------------------
// Randomize: each velocity raised or lowered by a value between zero and `amount`. `offset(amount)`
// gives one such value, from -amount to +amount; the caller owns the randomness.
template <class Offset>
NoteEdit randomizeVelocities(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int amount, Offset &&offset) {
    using namespace note_edits_detail;
    const int range = std::clamp(amount, 0, 127);
    std::vector<std::pair<std::uint64_t, int>> values;
    for (const auto *n : targets(clip, ids))
        values.emplace_back(n->id, static_cast<int>(n->velocity) + std::clamp(static_cast<int>(offset(range)), -range, range));
    auto edit = drawVelocities(clip, values, "Randomize Velocities");
    edit.select = ids;
    return edit;
}
// The Ramp: the first note in time takes `start`, the last takes `end`, and those between are
// spread evenly, in the order they begin (of notes that begin together, the lower first).
inline NoteEdit rampVelocities(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int start, int end) {
    using namespace note_edits_detail;
    auto notes = targets(clip, ids);
    std::stable_sort(notes.begin(), notes.end(), [](const auto *a, const auto *b) {
        return a->startTicks != b->startTicks ? a->startTicks < b->startTicks : a->key < b->key;
    });
    std::vector<std::pair<std::uint64_t, int>> values;
    const auto last = static_cast<std::int64_t>(notes.size()) - 1;
    for (std::int64_t i = 0; i <= last; ++i) {
        const auto span = static_cast<std::int64_t>(end) - start;
        const auto value = last == 0 ? start : start + (span * i * 2 + (span >= 0 ? last : -last)) / (2 * last);
        values.emplace_back(notes[static_cast<std::size_t>(i)]->id, static_cast<int>(value));
    }
    auto edit = drawVelocities(clip, values, "Ramp Velocities");
    edit.select = ids;
    return edit;
}

// ---- Velocity and note functions (ADR-0242 d1: N4, N5; Cubase Pro 15 manual, MIDI functions) ------
// ADI's additions. Each acts on the selected notes, or on every note when none is selected.

// Compress or Expand: every velocity multiplied by `percent` (under 100 compresses, over 100 expands),
// within 1 to 127.
inline NoteEdit scaleVelocities(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int percent) {
    using namespace note_edits_detail;
    std::vector<std::pair<std::uint64_t, int>> values;
    for (const auto *n : targets(clip, ids))
        values.emplace_back(n->id, static_cast<int>((static_cast<std::int64_t>(n->velocity) * std::max(0, percent) + 50) / 100));
    auto edit = drawVelocities(clip, values, percent < 100 ? "Compress Velocities" : "Expand Velocities");
    edit.select = ids;
    return edit;
}
// Limit: every velocity brought inside `low` to `high`.
inline NoteEdit limitVelocities(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int low, int high) {
    using namespace note_edits_detail;
    const int floor = std::clamp(std::min(low, high), 1, 127), ceiling = std::clamp(std::max(low, high), 1, 127);
    std::vector<std::pair<std::uint64_t, int>> values;
    for (const auto *n : targets(clip, ids))
        values.emplace_back(n->id, std::clamp<int>(n->velocity, floor, ceiling));
    auto edit = drawVelocities(clip, values, "Limit Velocities");
    edit.select = ids;
    return edit;
}
// Add or Subtract: `amount` added to every velocity, within 1 to 127.
inline NoteEdit addToVelocities(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int amount) {
    using namespace note_edits_detail;
    std::vector<std::pair<std::uint64_t, int>> values;
    for (const auto *n : targets(clip, ids))
        values.emplace_back(n->id, static_cast<int>(n->velocity) + amount);
    auto edit = drawVelocities(clip, values, amount < 0 ? "Subtract Velocity" : "Add Velocity");
    edit.select = ids;
    return edit;
}
// Delete Doubles: of notes on the same key that start together, the first stays and the others go.
inline NoteEdit deleteDoubles(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    const auto notes = targets(clip, ids);
    for (std::size_t i = 0; i < notes.size(); ++i) {
        bool doubled = false;
        for (std::size_t j = 0; j < i && !doubled; ++j)
            doubled = notes[j]->key == notes[i]->key && notes[j]->startTicks == notes[i]->startTicks;
        if (doubled)
            edit.ops.push_back(op("note.delete", {{"clip", clip.id}, {"note", notes[i]->id}}, "Delete Doubles"));
        else if (!ids.empty())
            edit.select.push_back(notes[i]->id);
    }
    return edit;
}
// Restrict Polyphony: no more than `voices` notes sound at once. Where a note begins while that many
// already sound, the ones that began earliest are cut to end there.
inline NoteEdit restrictPolyphony(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int voices) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    struct Sounding {
        const engine::ClipNote *note;
        std::int64_t end;
    };
    auto notes = targets(clip, ids);
    std::stable_sort(notes.begin(), notes.end(), [](const auto *a, const auto *b) { return a->startTicks < b->startTicks; });
    std::vector<Sounding> sounding, all;
    const std::size_t limit = static_cast<std::size_t>(std::max(1, voices));
    for (const auto *n : notes) {
        std::erase_if(sounding, [&](const Sounding &s) { return s.end <= n->startTicks; });
        // Notes that start together are one chord: only earlier notes are cut for it.
        while (sounding.size() >= limit) {
            auto earliest = std::min_element(sounding.begin(), sounding.end(), [](const Sounding &a, const Sounding &b) {
                return a.note->startTicks < b.note->startTicks;
            });
            if (earliest->note->startTicks >= n->startTicks)
                break;
            for (auto &kept : all)
                if (kept.note == earliest->note)
                    kept.end = n->startTicks;
            sounding.erase(earliest);
        }
        sounding.push_back({n, n->startTicks + n->durationTicks});
        all.push_back({n, n->startTicks + n->durationTicks});
    }
    for (const auto &kept : all) {
        // Cut, never lengthened: a note already shorter than the shortest stays as it is.
        const auto duration = std::min(kept.note->durationTicks, std::max(kShortestNote, kept.end - kept.note->startTicks));
        if (duration != kept.note->durationTicks)
            edit.ops.push_back(
                op("note.resize", {{"clip", clip.id}, {"note", kept.note->id}, {"dur", duration}}, "Restrict Polyphony"));
    }
    return edit;
}

// Add Interval (manual 10.5.9.4): a new note beside each note, `interval` semitones above it (below,
// when negative), or that many degrees of the scale when `mask` is given (the clip's scale is on).
// The new notes carry what theirs carry and are the selection. One that would leave the ruler is
// left out.
inline NoteEdit addInterval(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, int interval, std::int64_t mask = 0,
                            int tonic = 0) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty() || interval == 0)
        return edit;
    auto id = freeNoteId(clip);
    for (const auto *n : targets(clip, ids)) {
        int key = n->key;
        if (mask == 0) {
            key += interval;
        } else {
            // By the scale's degrees, from the note's own place in it (the nearest, when it is outside).
            key = nearestInScale(key, tonic, mask);
            for (int step = 0; step < std::abs(interval) && key >= 0 && key < kNoteKeys; ++step)
                do
                    key += interval > 0 ? 1 : -1;
                while (key >= 0 && key < kNoteKeys && !inScale(key, tonic, mask));
        }
        if (key < 0 || key >= kNoteKeys)
            continue;
        auto added = *n;
        added.key = static_cast<std::uint8_t>(key);
        piece(edit, clip.id, added, id++, n->startTicks, n->durationTicks, "Add Interval");
    }
    return edit;
}

// ---- MIDI Note Stretch (manual 10.5.6) ------------------------------------------------------------
// A place between `a` and `b` carried to the same share of the way between `a2` and `b2`; with
// `a2` after `b2` the order is turned round.
inline std::int64_t stretchPoint(std::int64_t t, std::int64_t a, std::int64_t b, std::int64_t a2, std::int64_t b2) noexcept {
    if (b == a)
        return a2;
    return a2 + static_cast<std::int64_t>(std::llround(static_cast<double>(t - a) * static_cast<double>(b2 - a2) / static_cast<double>(b - a)));
}
// The pseudo marker's map: what lies between `a` and `p` goes between `a` and `p2`, what lies
// between `p` and `b` goes between `p2` and `b`; outside `a` to `b` nothing moves.
inline std::int64_t stretchPointAround(std::int64_t t, std::int64_t a, std::int64_t p, std::int64_t b, std::int64_t p2) noexcept {
    if (t <= a || t >= b)
        return t;
    return t <= p ? stretchPoint(t, a, p, a, p2) : stretchPoint(t, p, b, p2, b);
}
// The named notes with their starts and ends carried through `map`, a place in the clip's ticks
// to its new place: stretched in proportion; a map that turns the order round mirrors them.
template <class Map>
NoteEdit remapNotes(const engine::ClipDetails &clip, const std::vector<std::uint64_t> &ids, Map &&map, const char *label = "Stretch Notes") {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty())
        return edit;
    edit.select = ids;
    for (const auto *n : pick(clip, ids)) {
        const std::int64_t a = map(n->startTicks), b = map(n->startTicks + n->durationTicks);
        place(edit, clip.id, *n, std::min(a, b), n->key, std::max(kShortestNote, std::abs(b - a)), label);
    }
    return edit;
}

// ---- Time inside the clip (manual 10.7) -----------------------------------------------------------
// Crop Clip (10.7.1; Ctrl/Cmd+Shift+J): notes outside the range go. With Loop off, only
// the Start marker cuts a crossing note. With a loop or time selection, both edges cut it.
inline NoteEdit cropNotes(const engine::ClipDetails &clip, std::int64_t from, std::int64_t to, bool cut) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    if (!edit.refusal.empty() || to <= from)
        return edit;
    for (const auto &n : clip.notes) {
        const auto end = n.startTicks + n.durationTicks;
        if (end <= from || n.startTicks >= to) {
            edit.ops.push_back(op("note.delete", {{"clip", clip.id}, {"note", n.id}}, "Crop Clip"));
            continue;
        }
        if (!cut && n.startTicks >= from)
            continue;
        const auto start = std::max(n.startTicks, from);
        const auto duration = cut ? std::max(kShortestNote, std::min(end, to) - start) : end - start;
        place(edit, clip.id, n, start, n.key, duration, "Crop Clip");
    }
    return edit;
}
// SC-598: reuse the adjacent point IDs at the cuts. The controller ops
// preserve unknown record bytes and capture the original streams for Undo.
inline void cropEnvelopes(NoteEdit &edit, controllers::ReadResult lanes, std::int64_t from, std::int64_t to) {
    if (!lanes.ok) {
        edit.refusal = lanes.error;
        return;
    }
    for (auto &lane : lanes.lanes) {
        if (!lane.error.empty() || !lane.channel || !lane.controller) {
            edit.refusal = "Cannot crop this MIDI envelope. " + lane.error;
            return;
        }
        auto &points = lane.points;
        std::stable_sort(points.begin(), points.end(), [](const auto &a, const auto &b) {
            return a.timeTicks < b.timeTicks;
        });
        std::vector<std::uint64_t> removed;
        std::vector<controllers::Point> edges;
        const auto atCut = [](const auto &left, const auto &right, std::int64_t tick) {
            const auto x = (static_cast<double>(tick) - static_cast<double>(left.timeTicks)) /
                           (static_cast<double>(right.timeTicks) - static_cast<double>(left.timeTicks));
            return engine::curveValue(left.value, right.value, x, left.curve, left.tension);
        };
        for (std::size_t i = 0; i < points.size(); ++i) {
            auto point = points[i];
            if (point.timeTicks >= from && point.timeTicks < to) continue;
            if (point.timeTicks < from && (i + 1 == points.size() || points[i + 1].timeTicks > from)) {
                if (i + 1 < points.size()) point.value = atCut(point, points[i + 1], from);
                point.timeTicks = from;
            } else if (point.timeTicks >= to && i && points[i - 1].timeTicks < to && points[i - 1].curve != 0) {
                // A ramp needs its endpoint. A held value needs no later change.
                if (point.timeTicks == to) continue;
                point.value = atCut(points[i - 1], point, to);
                point.timeTicks = to;
            } else {
                removed.push_back(point.id);
                continue;
            }
            edges.push_back(point);
        }
        const controllers::Address address{lane.id, lane.clipId, static_cast<int>(*lane.channel),
                                           static_cast<int>(*lane.controller)};
        if (!edges.empty()) edit.ops.push_back(controllers::writeRequest(address, edges));
        if (!removed.empty()) edit.ops.push_back(controllers::deleteRequest(address, removed));
    }
}
namespace midi_envelope_edit {
inline float fitBezierTension(double targetMid) noexcept {
    double lo = -1.0, hi = 1.0;
    for (int i = 0; i < 32; ++i) {
        const double mid = 0.5 * (lo + hi);
        if (engine::curveShape(static_cast<std::uint8_t>(engine::CurveShape::Bezier), 0.5, mid) > targetMid)
            lo = mid;
        else
            hi = mid;
    }
    return static_cast<float>(0.5 * (lo + hi));
}
inline void pushOrMerge(std::vector<controllers::Point> &dst, std::int64_t time, double value, std::uint8_t curve,
                        float tension, std::uint8_t flags = 0) {
    const double clamped = std::clamp(value, 0.0, 1.0);
    if (!dst.empty() && dst.back().timeTicks == time) {
        if (std::abs(dst.back().value - clamped) <= 1e-12) {
            dst.back().value = clamped;
            dst.back().curve = curve;
            dst.back().tension = tension;
            dst.back().flags = flags;
            return;
        }
        dst.back().curve = 0;
        dst.back().tension = 0.0f;
    }
    dst.push_back({0, time, clamped, tension, curve, flags});
}
inline void emitBezierPiece(std::vector<controllers::Point> &dst, const controllers::Point &a,
                            const controllers::Point &b, std::int64_t t0, std::int64_t t1, std::int64_t shift,
                            int depth = 0) {
    const double width = static_cast<double>(b.timeTicks) - static_cast<double>(a.timeTicks);
    const double fa = (static_cast<double>(t0) - static_cast<double>(a.timeTicks)) / width;
    const double fb = (static_cast<double>(t1) - static_cast<double>(a.timeTicks)) / width;
    const double va = t0 == a.timeTicks ? a.value : engine::curveValue(a.value, b.value, fa, a.curve, a.tension);
    const double vb = t1 == b.timeTicks ? b.value : engine::curveValue(a.value, b.value, fb, a.curve, a.tension);
    if (std::abs(vb - va) <= 1e-12 || t1 - t0 <= 1) {
        pushOrMerge(dst, t0 + shift, va, 1, 0.0f, t0 == a.timeTicks ? a.flags : std::uint8_t{0});
        pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, t1 == b.timeTicks ? b.flags : std::uint8_t{0});
        return;
    }
    const double vm = engine::curveValue(a.value, b.value, 0.5 * (fa + fb), a.curve, a.tension);
    const float tension = fitBezierTension(std::clamp((vm - va) / (vb - va), 0.0, 1.0));
    constexpr auto kBezier = static_cast<std::uint8_t>(engine::CurveShape::Bezier);
    double maxErr = 0.0;
    for (const double q : {0.125, 0.25, 0.75, 0.875}) {
        const double approx = engine::curveValue(va, vb, q, kBezier, tension);
        const double exact = engine::curveValue(a.value, b.value, fa + (fb - fa) * q, a.curve, a.tension);
        maxErr = std::max(maxErr, std::abs(approx - exact));
    }
    if (maxErr > 5e-4 && depth < 6 && t1 - t0 >= 2) {
        const auto tm = t0 + (t1 - t0) / 2;
        emitBezierPiece(dst, a, b, t0, tm, shift, depth + 1);
        emitBezierPiece(dst, a, b, tm, t1, shift, depth + 1);
        return;
    }
    pushOrMerge(dst, t0 + shift, va, kBezier, tension, t0 == a.timeTicks ? a.flags : std::uint8_t{0});
    pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, t1 == b.timeTicks ? b.flags : std::uint8_t{0});
}
inline void emitSegment(std::vector<controllers::Point> &dst, const controllers::Point &a, const controllers::Point &b,
                        std::int64_t t0, std::int64_t t1, std::int64_t shift) {
    if (a.curve == static_cast<std::uint8_t>(engine::CurveShape::Hold)) {
        if (t0 == a.timeTicks || dst.empty() || std::abs(dst.back().value - a.value) > 1e-12 || dst.back().curve != 0)
            pushOrMerge(dst, t0 + shift, a.value, 0, 0.0f, t0 == a.timeTicks ? a.flags : std::uint8_t{0});
        return;
    }
    if (t0 == a.timeTicks && t1 == b.timeTicks) {
        pushOrMerge(dst, t0 + shift, a.value, a.curve, a.tension, a.flags);
        pushOrMerge(dst, t1 + shift, b.value, 0, 0.0f, b.flags);
        return;
    }
    const double width = static_cast<double>(b.timeTicks) - static_cast<double>(a.timeTicks);
    const double fa = (static_cast<double>(t0) - static_cast<double>(a.timeTicks)) / width;
    const double fb = (static_cast<double>(t1) - static_cast<double>(a.timeTicks)) / width;
    const double va = t0 == a.timeTicks ? a.value : engine::curveValue(a.value, b.value, fa, a.curve, a.tension);
    const double vb = t1 == b.timeTicks ? b.value : engine::curveValue(a.value, b.value, fb, a.curve, a.tension);
    const std::uint8_t startFlags = t0 == a.timeTicks ? a.flags : std::uint8_t{0};
    const std::uint8_t endFlags = t1 == b.timeTicks ? b.flags : std::uint8_t{0};
    const double w = fb - fa;
    if (a.curve == static_cast<std::uint8_t>(engine::CurveShape::Linear) || a.tension == 0.0f) {
        pushOrMerge(dst, t0 + shift, va, 1, 0.0f, startFlags);
        pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, endFlags);
        return;
    }
    if (a.curve == static_cast<std::uint8_t>(engine::CurveShape::Exp) ||
        a.curve == static_cast<std::uint8_t>(engine::CurveShape::Log)) {
        const float subT = static_cast<float>(std::clamp(static_cast<double>(a.tension) * w, -1.0, 1.0));
        pushOrMerge(dst, t0 + shift, va, a.curve, subT, startFlags);
        pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, endFlags);
        return;
    }
    if (a.curve == static_cast<std::uint8_t>(engine::CurveShape::SCurve)) {
        constexpr auto kExp = static_cast<std::uint8_t>(engine::CurveShape::Exp);
        constexpr auto kLog = static_cast<std::uint8_t>(engine::CurveShape::Log);
        if (fb <= 0.5) {
            pushOrMerge(dst, t0 + shift, va, kExp,
                        static_cast<float>(std::clamp(static_cast<double>(a.tension) * 2.0 * w, -1.0, 1.0)),
                        startFlags);
            pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, endFlags);
        } else if (fa >= 0.5) {
            pushOrMerge(dst, t0 + shift, va, kLog,
                        static_cast<float>(std::clamp(static_cast<double>(a.tension) * 2.0 * w, -1.0, 1.0)),
                        startFlags);
            pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, endFlags);
        } else {
            const auto tMid = a.timeTicks + (b.timeTicks - a.timeTicks) / 2;
            if (t0 < tMid && tMid < t1) {
                const double fMid = (static_cast<double>(tMid) - static_cast<double>(a.timeTicks)) / width;
                const double vMid = engine::curveValue(a.value, b.value, fMid, a.curve, a.tension);
                pushOrMerge(dst, t0 + shift, va, kExp,
                            static_cast<float>(std::clamp(static_cast<double>(a.tension) * 2.0 * (fMid - fa), -1.0, 1.0)),
                            startFlags);
                pushOrMerge(dst, tMid + shift, vMid, kLog,
                            static_cast<float>(std::clamp(static_cast<double>(a.tension) * 2.0 * (fb - fMid), -1.0, 1.0)));
                pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, endFlags);
            } else if (t0 == tMid && tMid + 1 < t1) {
                const auto tNext = tMid + 1;
                const double fNext = (static_cast<double>(tNext) - static_cast<double>(a.timeTicks)) / width;
                const double vNext = engine::curveValue(a.value, b.value, fNext, a.curve, a.tension);
                pushOrMerge(dst, t0 + shift, va, 1, 0.0f, startFlags);
                pushOrMerge(dst, tNext + shift, vNext, kLog,
                            static_cast<float>(std::clamp(static_cast<double>(a.tension) * 2.0 * (fb - fNext), -1.0, 1.0)));
                pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, endFlags);
            } else {
                pushOrMerge(dst, t0 + shift, va, 1, 0.0f, startFlags);
                pushOrMerge(dst, t1 + shift, vb, 0, 0.0f, endFlags);
            }
        }
        return;
    }
    emitBezierPiece(dst, a, b, t0, t1, shift);
}
inline void appendSlice(const std::vector<controllers::Point> &src, std::optional<std::int64_t> lo,
                        std::optional<std::int64_t> hi, std::int64_t shift, std::vector<controllers::Point> &dst) {
    if (src.empty())
        return;
    if (lo && *lo < src.front().timeTicks) {
        if (hi && *hi <= src.front().timeTicks) {
            if (dst.empty() || std::abs(dst.back().value - src.front().value) > 1e-12 || dst.back().curve != 0)
                pushOrMerge(dst, *lo + shift, src.front().value, 0, 0.0f);
            return;
        }
        if (!dst.empty() && (std::abs(dst.back().value - src.front().value) > 1e-12 || dst.back().curve != 0))
            pushOrMerge(dst, *lo + shift, src.front().value, 0, 0.0f);
    }
    if (src.size() == 1) {
        const auto &p = src.front();
        if ((!lo || p.timeTicks >= *lo) && (!hi || p.timeTicks < *hi))
            pushOrMerge(dst, p.timeTicks + shift, p.value, 0, 0.0f, p.flags);
        else if (lo && *lo >= p.timeTicks &&
                 (dst.empty() || std::abs(dst.back().value - p.value) > 1e-12 || dst.back().curve != 0))
            pushOrMerge(dst, *lo + shift, p.value, 0, 0.0f);
        return;
    }
    for (std::size_t i = 0; i + 1 < src.size(); ++i) {
        const auto &a = src[i], &b = src[i + 1];
        if (a.timeTicks == b.timeTicks) {
            if ((!lo || a.timeTicks > *lo) && (!hi || a.timeTicks < *hi))
                pushOrMerge(dst, a.timeTicks + shift, a.value, 0, 0.0f, a.flags);
            continue;
        }
        const auto t0 = lo ? std::max(a.timeTicks, *lo) : a.timeTicks;
        const auto t1 = hi ? std::min(b.timeTicks, *hi) : b.timeTicks;
        if (t0 < t1)
            emitSegment(dst, a, b, t0, t1, shift);
    }
    const auto &last = src.back();
    if (!hi) {
        if (!lo || last.timeTicks >= *lo)
            pushOrMerge(dst, last.timeTicks + shift, last.value, 0, 0.0f, last.flags);
        else if (dst.empty() || std::abs(dst.back().value - last.value) > 1e-12 || dst.back().curve != 0)
            pushOrMerge(dst, *lo + shift, last.value, 0, 0.0f);
    } else if ((!lo || last.timeTicks >= *lo) && last.timeTicks < *hi) {
        pushOrMerge(dst, last.timeTicks + shift, last.value, 0, 0.0f, last.flags);
    } else if (lo && *lo >= last.timeTicks &&
               (dst.empty() || std::abs(dst.back().value - last.value) > 1e-12 || dst.back().curve != 0)) {
        pushOrMerge(dst, *lo + shift, last.value, 0, 0.0f);
    }
}
inline bool samePointShape(const controllers::Point &a, const controllers::Point &b) noexcept {
    return a.timeTicks == b.timeTicks && a.value == b.value && a.curve == b.curve && a.tension == b.tension &&
           a.flags == b.flags;
}
template <class Transform>
void applyTimeEdit(NoteEdit &edit, controllers::ReadResult lanes, const char *label, const char *refusalPrefix,
                   std::int64_t boundary, std::int64_t rightShift, Transform &&transform) {
    if (!edit.refusal.empty())
        return;
    if (!lanes.ok) {
        edit.refusal = lanes.error;
        return;
    }
    for (auto &lane : lanes.lanes) {
        if (!lane.error.empty() || !lane.channel || !lane.controller) {
            edit.refusal = std::string(refusalPrefix) + lane.error;
            return;
        }
        auto &src = lane.points;
        if (src.empty())
            continue;
        std::stable_sort(src.begin(), src.end(),
                         [](const auto &a, const auto &b) { return a.timeTicks < b.timeTicks; });
        std::vector<controllers::Point> dst;
        const auto last = std::max(boundary, src.back().timeTicks);
        const auto first = src.front().timeTicks;
        constexpr auto maxTick = std::numeric_limits<std::int64_t>::max();
        if (last > maxTick - rightShift || (first < 0 && last > maxTick + first)) {
            edit.refusal = std::string(refusalPrefix) + "The edited time is out of range.";
            return;
        }
        dst.reserve(src.size() * 2 + 4);
        transform(src, dst);
        if (src.size() == dst.size() && std::equal(src.begin(), src.end(), dst.begin(), samePointShape))
            continue;
        std::size_t prefix = 0;
        while (prefix < src.size() && prefix < dst.size() && samePointShape(src[prefix], dst[prefix]))
            ++prefix;
        // Keep same-tick vertical pairs intact when modifying the boundary tick.
        while (prefix > 0 && prefix < dst.size() && dst[prefix].timeTicks == src[prefix - 1].timeTicks)
            --prefix;
        const controllers::Address address{lane.id, lane.clipId, static_cast<int>(*lane.channel),
                                           static_cast<int>(*lane.controller)};
        bool hasSameTickInSuffix = false;
        for (std::size_t i = prefix + 1; i < dst.size(); ++i)
            if (dst[i].timeTicks == dst[i - 1].timeTicks)
                hasSameTickInSuffix = true;
        // Pure in-place shift/update of existing records preserves future record strides.
        if (src.size() == dst.size() && !hasSameTickInSuffix) {
            std::vector<controllers::Point> written;
            written.reserve(dst.size() - prefix);
            for (std::size_t i = prefix; i < dst.size(); ++i) {
                auto p = dst[i];
                p.id = src[i].id;
                written.push_back(p);
            }
            if (!written.empty()) {
                auto req = controllers::writeRequest(address, written);
                req.label = label;
                edit.ops.push_back(std::move(req));
            }
            continue;
        }
        std::unordered_set<std::uint64_t> used;
        used.reserve(src.size() + dst.size() + 1);
        std::uint64_t nextId = 0;
        for (std::size_t i = 0; i < prefix; ++i) {
            used.insert(src[i].id);
            if (src[i].id > nextId && src[i].id < std::numeric_limits<std::uint64_t>::max())
                nextId = src[i].id;
        }
        std::vector<std::uint64_t> removed;
        for (std::size_t i = prefix; i < src.size(); ++i) {
            removed.push_back(src[i].id);
            if (src[i].id > nextId && src[i].id < std::numeric_limits<std::uint64_t>::max())
                nextId = src[i].id;
        }
        const auto allocateId = [&]() -> std::uint64_t {
            do {
                nextId = nextId == std::numeric_limits<std::uint64_t>::max() ? 1 : nextId + 1;
            } while (used.contains(nextId));
            used.insert(nextId);
            return nextId;
        };
        std::vector<controllers::Point> written;
        written.reserve(dst.size() - prefix);
        for (std::size_t i = prefix; i < dst.size(); ++i) {
            auto p = dst[i];
            p.id = allocateId();
            written.push_back(p);
        }
        if (!removed.empty()) {
            auto req = controllers::deleteRequest(address, removed);
            req.label = label;
            edit.ops.push_back(std::move(req));
        }
        if (!written.empty()) {
            auto req = controllers::writeRequest(address, written);
            req.label = label;
            edit.ops.push_back(std::move(req));
        }
    }
}
} // namespace midi_envelope_edit
// Duplicate Time / Duplicate Loop on MIDI controller lanes: copies [from, to) after `to`
// and shifts [to, +inf) by `to - from`, subdividing curved ramps across cut boundaries.
inline void duplicateTimeEnvelopes(NoteEdit &edit, controllers::ReadResult lanes, std::int64_t from, std::int64_t to,
                                   const char *label = "Duplicate Time") {
    const auto length = to - from;
    if (length <= 0)
        return;
    midi_envelope_edit::applyTimeEdit(edit, std::move(lanes), label, "Cannot duplicate this MIDI envelope. ",
                                      to, length,
                                      [from, to, length](const auto &src, auto &dst) {
                                          midi_envelope_edit::appendSlice(src, std::nullopt, to, 0, dst);
                                          midi_envelope_edit::appendSlice(src, from, to, length, dst);
                                          midi_envelope_edit::appendSlice(src, to, std::nullopt, length, dst);
                                      });
}
namespace midi_envelope_edit {
inline void preserveLeadingValue(const std::vector<controllers::Point> &src, std::vector<controllers::Point> &dst,
                                 std::int64_t anchor) {
    if (!dst.empty() && std::abs(dst.front().value - src.front().value) > 1e-12)
        dst.insert(dst.begin(), {0, anchor, std::clamp(src.front().value, 0.0, 1.0), 0.0f, 0, 0});
}
} // namespace midi_envelope_edit
inline void deleteTimeEnvelopes(NoteEdit &edit, controllers::ReadResult lanes, std::int64_t from, std::int64_t to) {
    const auto length = to - from;
    if (length <= 0)
        return;
    midi_envelope_edit::applyTimeEdit(edit, std::move(lanes), "Delete Time", "Cannot edit this MIDI envelope. ",
                                      to, 0,
                                      [from, to, length](const auto &src, auto &dst) {
                                          midi_envelope_edit::appendSlice(src, std::nullopt, from, 0, dst);
                                          const bool emptyPrefix = dst.empty();
                                          midi_envelope_edit::appendSlice(src, to, std::nullopt, -length, dst);
                                          if (emptyPrefix)
                                              midi_envelope_edit::preserveLeadingValue(src, dst, from);
                                      });
}
inline void insertTimeEnvelopes(NoteEdit &edit, controllers::ReadResult lanes, std::int64_t from, std::int64_t to) {
    const auto length = to - from;
    if (length <= 0)
        return;
    midi_envelope_edit::applyTimeEdit(edit, std::move(lanes), "Insert Time", "Cannot edit this MIDI envelope. ",
                                      from, length,
                                      [from, length](const auto &src, auto &dst) {
                                          midi_envelope_edit::appendSlice(src, std::nullopt, from, 0, dst);
                                          const bool emptyPrefix = dst.empty();
                                          midi_envelope_edit::appendSlice(src, from, std::nullopt, length, dst);
                                          if (emptyPrefix)
                                              midi_envelope_edit::preserveLeadingValue(src, dst, from + length);
                                      });
}
// Duplicate Time (10.7.2): a copy of the notes that begin in `from` to `to` is placed after it, and
// the notes that begin at or after `to` move on by its length. Duplicate Loop (10.7.3) is the same
// over the loop, under its own name; the loop's new length is the caller's op.
inline NoteEdit duplicateTime(const engine::ClipDetails &clip, std::int64_t from, std::int64_t to, const char *label = "Duplicate Time") {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    const auto length = to - from;
    if (!edit.refusal.empty() || length <= 0)
        return edit;
    CopiedGroups groups(clip);
    auto id = freeNoteId(clip);
    for (const auto &n : clip.notes) {
        if (n.startTicks >= to)
            place(edit, clip.id, n, n.startTicks + length, n.key, n.durationTicks, label);
        else if (n.startTicks >= from)
            piece(edit, clip.id, groups.copy(n), id++, n.startTicks + length, n.durationTicks, label);
    }
    edit.select.clear();
    return edit;
}
// Delete Time (10.7.2): the notes that begin in `from` to `to` go; later notes move back by its
// length; a note from before that reaches into it ends at `from`, or loses the deleted time when
// it reaches past `to`.
inline NoteEdit deleteTime(const engine::ClipDetails &clip, std::int64_t from, std::int64_t to) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    const auto length = to - from;
    if (!edit.refusal.empty() || length <= 0)
        return edit;
    for (const auto &n : clip.notes) {
        const auto end = n.startTicks + n.durationTicks;
        if (n.startTicks >= to)
            place(edit, clip.id, n, n.startTicks - length, n.key, n.durationTicks, "Delete Time");
        else if (n.startTicks >= from)
            edit.ops.push_back(op("note.delete", {{"clip", clip.id}, {"note", n.id}}, "Delete Time"));
        else if (end > from)
            place(edit, clip.id, n, n.startTicks, n.key, std::max(kShortestNote, (end <= to ? from : end - length) - n.startTicks), "Delete Time");
    }
    return edit;
}
// Insert Time (10.7.2): as much empty time as `from` to `to` holds, before it: the notes that begin
// at or after `from` move on by its length.
inline NoteEdit insertTime(const engine::ClipDetails &clip, std::int64_t from, std::int64_t to) {
    using namespace note_edits_detail;
    NoteEdit edit;
    edit.refusal = closed(clip);
    const auto length = to - from;
    if (!edit.refusal.empty() || length <= 0)
        return edit;
    for (const auto &n : clip.notes)
        if (n.startTicks >= from)
            place(edit, clip.id, n, n.startTicks + length, n.key, n.durationTicks, "Insert Time");
    return edit;
}

// Live's overlap rule, as measured on Live 12.4 (manual 10.5.4): where an edit puts a note over
// another on the same key, the note just placed survives whole. An older note that begins inside it
// is removed; an older note that began before it is cut to end where it begins, and what the older
// note had after it is gone. The edit's batch gains those ops, so the whole is still one undo step.
// Only this clip's ops are read. Quantize can also shorten one target at the next target on its key.
inline NoteEdit withOverlaps(const engine::ClipDetails &clip, NoteEdit edit) {
    using namespace note_edits_detail;
    if (!edit.refusal.empty() || edit.ops.empty())
        return edit;
    struct Placed {
        std::uint64_t id;
        std::int64_t start, duration;
        int key;
        bool touched, gone;
        bool placed = false;         // put where it is by this batch: inserted, or moved
        bool quantizeTarget = false; // targeted by note.quantize (even if already on-grid)
    };
    std::vector<Placed> notes;
    for (const auto &n : clip.notes)
        notes.push_back({n.id, n.startTicks, n.durationTicks, n.key, false, false});
    const auto find = [&](std::uint64_t id) -> Placed * {
        for (auto &n : notes)
            if (n.id == id)
                return &n;
        return nullptr;
    };
    bool hasQuantize = false;
    for (const auto &o : edit.ops) {
        if (!o.payload.contains("clip") || o.payload.at("clip") != clip.id)
            continue;
        if (o.opType == "note.quantize" && o.payload.contains("note_ids") && o.payload.at("note_ids").is_array()) {
            try {
                const adi::notes::Quantizer quantizer(o.payload);
                for (const auto &rawId : o.payload.at("note_ids")) {
                    auto *n = find(rawId.get<std::uint64_t>());
                    if (n == nullptr || n->gone)
                        continue;
                    n->quantizeTarget = true;
                    const auto [start, duration] = quantizer.timing(n->start, n->duration);
                    if (start != n->start || duration != n->duration) {
                        n->touched = true;
                        n->placed = n->placed || start != n->start;
                        hasQuantize = true;
                        n->start = start;
                        n->duration = duration;
                    }
                }
            } catch (const std::exception &error) {
                return {{}, {}, error.what()};
            }
            continue;
        }
        if (!o.payload.contains("note"))
            continue;
        const auto id = o.payload.at("note").get<std::uint64_t>();
        if (o.opType == "note.insert") {
            notes.push_back({id, o.payload.at("start").get<std::int64_t>(), o.payload.at("dur").get<std::int64_t>(),
                             o.payload.at("key").get<int>(), true, false, true});
        } else if (auto *n = find(id); n != nullptr) {
            if (o.opType == "note.move") {
                n->start = o.payload.at("start").get<std::int64_t>();
                n->key = o.payload.at("key").get<int>();
                n->touched = true;
                n->placed = true;
            } else if (o.opType == "note.resize") {
                n->duration = o.payload.at("dur").get<std::int64_t>();
                n->touched = true;
            } else if (o.opType == "note.delete") {
                n->gone = true;
            }
        }
    }
    const char *label = edit.ops.front().label.c_str();
    std::vector<OpRequest> extra;
    std::vector<std::uint64_t> dropped, removed;
    const auto active = [&](const Placed &p) noexcept { return p.touched || (hasQuantize && p.quantizeTarget); };
    // Two notes this batch puts on one key at one start are one note: the first stays. (Fit to Scale,
    // an inversion, quantize or a fold can carry two notes to one place.) Deduplicate before testing
    // unselected notes so a discarded duplicate cannot trim or erase material past the survivor's end.
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const auto &first = notes[i];
        if (!active(first) || first.gone)
            continue;
        for (std::size_t j = i + 1; j < notes.size(); ++j) {
            auto &second = notes[j];
            if (!active(second) || second.gone || second.key != first.key || second.start != first.start ||
                !(first.placed || second.placed))
                continue;
            second.gone = true;
            removed.push_back(second.id);
            if (note_edits_detail::find(clip, second.id) != nullptr)
                extra.push_back(op("note.delete", {{"clip", clip.id}, {"note", second.id}}, label));
            else
                dropped.push_back(second.id); // made by this batch: its ops go instead
        }
    }
    for (auto &old : notes) {
        if (active(old) || old.gone)
            continue;
        for (const auto &placed : notes) {
            if (!placed.touched || placed.gone || placed.key != old.key)
                continue;
            const auto placedEnd = placed.start + placed.duration, oldEnd = old.start + old.duration;
            if (old.start >= placed.start && old.start < placedEnd) {
                old.gone = true;
                break;
            }
            if (old.start < placed.start && oldEnd > placed.start)
                old.duration = placed.start - old.start;
        }
        const auto *was = note_edits_detail::find(clip, old.id);
        if (was == nullptr)
            continue;
        if (old.gone) {
            removed.push_back(old.id);
            extra.push_back(op("note.delete", {{"clip", clip.id}, {"note", old.id}}, label));
        } else if (old.duration != was->durationTicks) {
            extra.push_back(op("note.resize", {{"clip", clip.id}, {"note", old.id}, {"dur", std::max<std::int64_t>(1, old.duration)}}, label));
        }
    }
    if (hasQuantize) {
        // Trim any quantized note whose tail now overlaps a later surviving note on the same key.
        // An already on-grid targeted note survives rather than being deleted above, and trims only
        // against a moved note that lands inside its tail.
        for (auto &n : notes) {
            if (!active(n) || n.gone)
                continue;
            std::optional<std::int64_t> nextStart;
            for (const auto &other : notes) {
                if (&other == &n || other.gone || other.key != n.key || other.start <= n.start)
                    continue;
                if (!n.touched && !other.touched)
                    continue;
                if (!nextStart || other.start < *nextStart)
                    nextStart = other.start;
            }
            if (nextStart && n.start + n.duration > *nextStart) {
                n.duration = std::max<std::int64_t>(1, *nextStart - n.start);
                extra.push_back(op("note.resize", {{"clip", clip.id}, {"note", n.id}, {"dur", n.duration}}, label));
            }
        }
    }
    const auto among = [](const std::vector<std::uint64_t> &ids, std::uint64_t id) {
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    };
    if (!dropped.empty())
        std::erase_if(edit.ops, [&](const OpRequest &o) {
            return o.payload.contains("clip") && o.payload.at("clip") == clip.id && o.payload.contains("note") &&
                   among(dropped, o.payload.at("note").get<std::uint64_t>());
        });
    if (!removed.empty())
        std::erase_if(edit.select, [&](std::uint64_t id) { return among(removed, id); });
    for (auto &o : extra)
        edit.ops.push_back(std::move(o));
    return edit;
}
} // namespace adi::ui
