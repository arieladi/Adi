// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/ui/midi_tools.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <cmath>
#include <map>
#include <stdexcept>

namespace adi::ui::midi_tools {
namespace {
using engine::ClipDetails;
using note_edits_detail::op;

std::int64_t divisionTicks(int division, std::int64_t grid) {
    return division > 0 ? textproj::kWhole / division : grid;
}

double envelope(const Shaper& shape, double phase) {
    const auto& points = shape.points;
    const auto right = std::upper_bound(points.begin(), points.end(), phase,
        [](double x, const Point& p) { return x < p.time; });
    if (right == points.begin()) return points.front().value;
    if (right == points.end()) return points.back().value;
    const auto& left = *(right - 1);
    return std::lerp(left.value, right->value, (phase - left.time) / (right->time - left.time));
}

bool available(const ClipDetails& clip, int key) {
    return !clip.scale.local || inScale(key, static_cast<int>(clip.scale.root), clip.scale.mask);
}
} // namespace

Range range(const ClipDetails& clip, Selection selection) {
    if (selection) {
        const auto window = ClipWindow::of(clip);
        return {window.toSource(selection->first), window.toSource(selection->second)};
    }
    if (clip.loopEnabled && clip.loopLengthTicks)
        return {clip.loopStartTicks, clip.loopStartTicks + *clip.loopLengthTicks};
    return {clip.startMarkerTicks, clip.endMarkerTicks.value_or(clip.startMarkerTicks + clip.lengthTicks.value_or(0))};
}

int nextKey(const ClipDetails& clip, int key, int direction) {
    for (int i = key + direction; direction != 0 && i >= 0 && i < 128; i += direction)
        if (available(clip, i)) return i;
    return key;
}

NoteEdit shape(const ClipDetails& clip, const Shaper& settings, const std::vector<std::uint64_t>& selected,
               Selection selection, std::int64_t grid) {
    NoteEdit edit;
    edit.refusal = note_edits_detail::closed(clip);
    if (!edit.refusal.empty()) return edit;
    if (settings.points.empty() || settings.low < 1 || settings.high > 127 || settings.low > settings.high ||
        settings.loops < 1 || settings.loops > 16 || settings.rotate < 0 || settings.rotate > 255) return {{}, {}, "Check the velocity range and envelope."};
    double previous = -1.;
    for (const auto& point : settings.points) {
        if (!(point.time >= 0 && point.time <= 1 && point.time > previous && point.value >= 0 && point.value <= 1))
            return {{}, {}, "Check the envelope breakpoints."};
        previous = point.time;
    }
    auto span = range(clip, selection);
    auto notes = note_edits_detail::pick(clip, selected);
    // An explicit note selection defines both the targets and the envelope span.
    if (!selected.empty()) {
        if (notes.empty()) return edit;
        span = {notes.front()->startTicks, notes.front()->startTicks};
        for (const auto* note : notes) {
            span.start = std::min(span.start, note->startTicks);
            span.end = std::max(span.end, note->startTicks + note->durationTicks);
        }
    } else {
        notes.clear();
        for (const auto& note : clip.notes)
            if (note.startTicks >= span.start && note.startTicks < span.end) notes.push_back(&note);
    }
    if (span.end <= span.start) return edit;
    const double shift = settings.rotate * static_cast<double>(divisionTicks(settings.division, grid));
    for (const auto* note : notes) {
        const double pos = (static_cast<double>(note->startTicks - span.start) - shift) *
                           settings.loops / static_cast<double>(span.end - span.start);
        const double value = envelope(settings, pos - std::floor(pos));
        const auto velocity = static_cast<int>(std::lround(std::lerp(static_cast<double>(settings.low),
                                                                    static_cast<double>(settings.high), value)));
        if (velocity != note->velocity)
            edit.ops.push_back(op("note.setVelocity", {{"clip", clip.id}, {"note", note->id}, {"vel", velocity}}, "Velocity Shaper"));
    }
    return edit;
}

// Each enabled voice has the same pulses before its individual rotation.
// The diagram and the generator share the pattern.
bool hit(const Euclidean& settings, int voice, int step) {
    if (voice < 0 || voice >= 4 || settings.steps < 2 || settings.steps > 16) return false;
    const auto& part = settings.voices[static_cast<std::size_t>(voice)];
    const int count = std::clamp(settings.density, 1, settings.steps);
    const int i = (step - part.rotation % settings.steps + settings.steps) % settings.steps;
    // Start hit k at floor(k * steps / count), e.g. 0, 3, 6 over ten steps.
    return part.on && (i * count + count - 1) % settings.steps < count;
}

NoteEdit generate(const ClipDetails& clip, const Euclidean& settings, Selection selection, std::int64_t grid) {
    NoteEdit edit;
    edit.refusal = note_edits_detail::closed(clip);
    if (!edit.refusal.empty()) return edit;
    const auto span = range(clip, selection);
    const auto length = span.end - span.start;
    const auto step = divisionTicks(settings.division, grid);
    if (length <= 0 || step <= 0 || settings.steps < 2 || settings.steps > 16 ||
        settings.density < 1 || settings.density > 16)
        return {{}, {}, "Check the pattern length and division."};
    const auto cells = (length - 1) / step + 1;
    if (cells > 65536) return {{}, {}, "Select a shorter passage or a longer division."};
    // Stop at the loop end. For an explicit time selection, fold an
    // overhanging pattern back into the selection (manual 11.3.5).
    const auto endCell = selection ? ((cells - 1) / settings.steps + 1) * settings.steps : cells;
    std::map<std::pair<int, std::int64_t>, int> hits;
    for (int v = 0; v < 4; ++v) {
        const auto& part = settings.voices[static_cast<std::size_t>(v)];
        if (!part.on) continue;
        if (part.key < 0 || part.key > 127 || part.velocity < 1 || part.velocity > 127)
            return {{}, {}, "Check the voice pitch and velocity."};
        const int key = clip.scale.local ? nearestInScale(part.key, static_cast<int>(clip.scale.root), clip.scale.mask) : part.key;
        if (!available(clip, key)) return {{}, {}, "Choose a pitch in the clip scale."};
        for (std::int64_t cell = 0; cell < endCell; ++cell) {
            if (!hit(settings, v, static_cast<int>(cell % settings.steps))) continue;
            const auto tick = span.start + (cell * step) % length;
            hits.try_emplace({key, tick}, part.velocity);
        }
    }
    if (hits.empty()) return edit;
    // Live's overlap rule on each key. Use ordered lookups for long loops.
    for (const auto& note : clip.notes) {
        const auto next = hits.upper_bound({note.key, note.startTicks});
        if (next != hits.begin()) {
            const auto [key, tick] = std::prev(next)->first;
            if (key == note.key && note.startTicks < span.end && note.startTicks - tick < step) {
                edit.ops.push_back(op("note.delete", {{"clip", clip.id}, {"note", note.id}}, "Euclidean"));
                continue;
            }
        }
        if (next != hits.end() && next->first.first == note.key &&
            next->first.second - note.startTicks < note.durationTicks)
            edit.ops.push_back(op("note.resize", {{"clip", clip.id}, {"note", note.id},
                                  {"dur", next->first.second - note.startTicks}}, "Euclidean"));
    }
    auto id = freeNoteId(clip);
    for (auto it = hits.begin(); it != hits.end(); ++it) {
        const auto [key, tick] = it->first;
        const auto next = std::next(it);
        const auto end = next != hits.end() && next->first.first == key ? next->first.second : span.end;
        if (id == 0) return {{}, {}, "No free note identifiers."};
        edit.ops.push_back(op("note.insert", {{"clip", clip.id}, {"note", id++}, {"start", tick},
                              {"dur", std::min(step, end - tick)}, {"key", key}, {"vel", it->second}}, "Euclidean"));
    }
    return edit;
}

Preview preview(Store& store, const ClipDetails& clip, const NoteEdit& edit) {
    Preview result;
    auto& diff = result.diff;
    try {
        if (!edit.refusal.empty()) throw std::runtime_error(edit.refusal);
        if (edit.ops.empty()) { diff.ok = true; return result; }
        auto captured = notes::captureNotes(store, clip.id);
        if (captured.ok && !captured.hasStream())
            captured = notes::captureNotes(store, clip.id, RowIds(store.db()).next("event_streams"));
        diff = notes::prepareBatch(captured, edit.ops);
        if (!diff.ok || diff.requests.empty()) return result;
        auto& request = diff.requests.front();
        request.label = edit.ops.front().label;
        const auto* descriptor = OpRegistry::instance().find("note.applyDiff");
        if (!descriptor || diff.requests.size() != 1 || request.opType != descriptor->name)
            throw std::runtime_error("Expected a single note edit.");
        SQLite::Transaction scratch(store.db());
        OpContext context{store, store.db()};
        Payload inverse;
        std::string error;
        if (!descriptor->buildInverse(context, request.payload, inverse, error) ||
            !descriptor->apply(context, request.payload, error)) throw std::runtime_error(error);
        auto read = engine::readClipDetails(store, clip.id, true, true);
        if (!read.clip) throw std::runtime_error(read.error);
        scratch.rollback();
        result.image = std::move(read.clip);
    } catch (const std::exception& ex) {
        diff = {};
        diff.error = ex.what();
    }
    return result;
}
} // namespace adi::ui::midi_tools
