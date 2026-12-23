// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/note_diff.hpp"
#include "adi/ui/note_edits.hpp"

namespace adi::ui::midi_tools {
struct Point {
    double time, value;
    bool operator==(const Point&) const = default;
};
struct Shaper {
    std::vector<Point> points{{0., 1.}, {.125, .38}, {.25, .12}, {.5, 0.}, {1., 0.}};
    int low = 1, high = 127, loops = 1, rotate = 0, division = 16;
    bool operator==(const Shaper&) const = default;
};
struct Voice {
    bool on = true;
    int key = 36, velocity = 100, rotation = 0;
    bool operator==(const Voice&) const = default;
};
struct Euclidean {
    std::array<Voice, 4> voices{{{true, 39}, {true, 38}, {true, 37}, {true, 36}}};
    int steps = 16, density = 8, division = 16;
    bool operator==(const Euclidean&) const = default;
};
struct Range {
    std::int64_t start, end; // clip source ticks, end excluded
};
using Selection = std::optional<std::pair<std::int64_t, std::int64_t>>; // editor (song) ticks
Range range(const engine::ClipDetails&, Selection);
int nextKey(const engine::ClipDetails&, int key, int direction);
bool hit(const Euclidean&, int voice, int step);
NoteEdit shape(const engine::ClipDetails&, const Shaper&, const std::vector<std::uint64_t>& selected,
               Selection, std::int64_t grid);
NoteEdit generate(const engine::ClipDetails&, const Euclidean&, Selection, std::int64_t grid);

struct Preview {
    notes::PreparedDiff diff;
    std::optional<engine::ClipDetails> image;
};
// Prepare a single guarded note.applyDiff. The displayed clip is read inside
// a rollback-only transaction. The next adjustment uses the original again.
Preview preview(Store&, const engine::ClipDetails&, const NoteEdit&);
} // namespace adi::ui::midi_tools
