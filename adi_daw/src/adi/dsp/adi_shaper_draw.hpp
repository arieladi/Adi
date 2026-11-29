// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/dsp/adi_shaper_wave.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The drawing operations on a free curve, as plain functions with no window.
// A curve is a list of points kept in order of x (0..1 is one cycle, y 0..1 is
// the graph height). Points that share an x keep their list order; the pool
// plays them in that order, so two points at one x make a hard step.
// Each operation works on the part of the cycle from x0 to x1 (inclusive)
// and leaves the rest of the list as it was.
namespace adi::dsp::shaper_draw {

using Point = AdiShaperWaveBank::Point;
using Shape = AdiShaperWaveBank::Shape;
using Points = std::vector<Point>;

enum class Corner { Hard, Medium, Soft };

// Order by x; equal x keep their order.
void sortPoints(Points& points);
// Remove the points from x0 to x1.
void erase(Points& points, double x0, double x1);
// A straight segment from (x0, y0) to (x1, y1) in place of the points between.
void line(Points& points, double x0, double y0, double x1, double y1);
// A curved segment: bend in -1..1 bows it (positive starts slowly, negative
// starts quickly; 0 is a straight line).
void arc(Points& points, double x0, double y0, double x1, double y1, double bend);
// Two arcs meeting halfway with opposite bends: a curve with one inflection.
void sCurve(Points& points, double x0, double y0, double x1, double y1, double bend);
// `count` held steps from y0 to y1, evenly spaced; the last step holds until the next point.
void steps(Points& points, double x0, double x1, int count, double y0, double y1);
// `count` rising (or falling) ramps from y0 to y1, each ending in a hard step back to y0.
void ramps(Points& points, double x0, double x1, int count, double y0, double y1);
// Corner weight of the points in range: hard, medium or soft (rounded) corners.
void corners(Points& points, double x0, double x1, Corner corner);
// Smoothing: each point in range moves toward the mean of its two neighbours
// (around the cycle) by `amount` (0..1). Applied `passes` times.
void smooth(Points& points, double x0, double x1, double amount, int passes = 1);
// Snap the points in range to a grid of `divisions` per cycle (a triplet grid
// has one and a half times as many); with `levels` > 0 heights snap to that
// many even steps too.
void snap(Points& points, double x0, double x1, int divisions, bool triplet = false, int levels = 0);
// Randomise the heights and corner weights in range by up to `amount` (0..1);
// unless `keepRhythm`, positions move too, never past a neighbour. The same
// seed gives the same result.
void randomise(Points& points, double x0, double x1, double amount, std::uint64_t seed, bool keepRhythm);
// Play the whole curve `times` times in one cycle (double time is 2, triple time 3).
void repeat(Points& points, int times);
// Double and triple time on a selection: the points from x0 to x1 play
// `times` times across the span from the first of them to the last. Each copy
// starts at the first point's height and ends at the last one's (a hard step
// where one copy ends and the next starts, unless those heights are equal);
// the curve outside the selection plays as before. A range of 0..1 is the
// whole wave, as `repeat`.
void repeatSelection(Points& points, double x0, double x1, int times);
// Flip the heights in range upside down.
void flipVertical(Points& points, double x0, double x1);

// The editor's further operations. For flipHorizontal and nudge a range of
// 0..1 means the whole wave; any other range selects the points in it.

// One grid step: a grid of `divisions` per cycle (a triplet grid has one and a
// half times as many cells). 0 when there is no grid.
[[nodiscard]] double gridStep(int divisions, bool triplet = false) noexcept;
// The smallest step the pool keeps: one of its 8,191 positions in a cycle.
inline constexpr double fineStep = 1.0 / 8191.0;

// Flip left to right. The whole wave mirrors about the middle of the cycle,
// the turn of the cycle included; a selection mirrors about the middle of its
// own points, and the curve outside them stays as it was. Lines, bends and
// held steps mirror exactly (a held step gains a point where it must end);
// rounded corners keep their weights and the spline runs through them.
void flipHorizontal(Points& points, double x0, double x1);
// Nudge horizontally by dx (a grid step, fineStep, or any part of a cycle).
// The whole wave turns around the cycle; a selection moves, never past the
// points on either side of it, nor past the cycle's ends.
void nudge(Points& points, double x0, double x1, double dx);
// Move the selection by dx and dy (heights stop at 0 and 1; positions as nudge).
void moveSelection(Points& points, double x0, double x1, double dx, double dy);
// Scale the selection about (anchorX, anchorY) by sx and sy (0 or more):
// positions stay between the points on either side, heights within 0..1.
void scaleSelection(Points& points, double x0, double x1, double sx, double sy, double anchorX, double anchorY);
// Skew the selection: its heights lean across it, by `amount` at its ends
// (the left end lowered by half, the right end raised by half, for a positive amount).
void skewSelection(Points& points, double x0, double x1, double amount);
// Shift every height in range by `amount` (-1..1). The shape is kept until a
// point meets 0 or 1; such a point stays there.
void shiftVertical(Points& points, double x0, double x1, double amount);
// Height-match: scale and move the heights so that their lowest and highest
// equal those of `reference` (a flat curve takes the middle of that range).
// Heights are the points' own; a rounded corner may pass beyond them.
void matchHeight(Points& points, const Points& reference);

// A copied part of a wave, positions 0..1 across the part it was copied from.
struct Clip {
    Points points;
};
// Copy the points from x0 to x1 (the whole wave for 0..1).
[[nodiscard]] Clip copyRange(const Points& points, double x0, double x1);
// Paste a clip in place of the points from x0 to x1, stretched or squeezed to
// fill them; heights scale by `heightScale` and move by `heightOffset`, and
// stop at 0 and 1. The same clip goes to any band, stage or instance: copy
// from one list and paste into another.
void pasteRange(Points& points, const Clip& clip, double x0, double x1, double heightScale = 1.0,
                double heightOffset = 0.0);

// The height the pool plays at x (0..1), for this list alone.
[[nodiscard]] double heightAt(const Points& points, double x);

// Put `points` into the pool's words as curve `curve`, releasing the slots the
// curve held. Free slots are taken lowest first, in list order. Returns false
// and leaves the words unchanged when the pool has too few free slots.
// Real-time safe: no allocation.
bool replaceCurve(std::span<int> words, int curve, std::span<const Point> points) noexcept;
// Read curve `curve` back out of the words, in the order the pool plays it.
[[nodiscard]] Points readCurve(std::span<const int> words, int curve);

} // namespace adi::dsp::shaper_draw
