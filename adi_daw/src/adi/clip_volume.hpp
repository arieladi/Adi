// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ops.hpp"
#include <map>

namespace adi::clip_volume {

inline constexpr char kTable[] = "clip_volume_envelopes";
inline constexpr double kMinDb = -150.0;
inline constexpr double kMaxDb = 12.0;

// The original Bezier segment behind a piece cut from it. The fraction is
// measured along that segment's source-frame interval.
struct CurveSlice {
    double begin = 0, end = 1, sourceFirst = 0, sourceLast = 0;
    bool operator==(const CurveSlice&) const = default;
};

struct Point {
    // Absolute forward physical frame in the original media file.
    double sourceFrame = 0;
    double db = 0;
    double tension = 0; // Bezier shape leaving this point.
    std::optional<CurveSlice> curveSlice{};
    bool operator==(const Point&) const = default;
};

using Envelope = std::vector<Point>;

[[nodiscard]] Envelope read(const Store&, std::int64_t clipId);
[[nodiscard]] std::map<std::int64_t, Envelope> readProject(const Store&);
[[nodiscard]] double decibels(std::span<const Point>, double sourceFrame) noexcept;
[[nodiscard]] double gain(std::span<const Point>, double sourceFrame) noexcept;
/// Insert a knot without changing the gain curve. Returns false at an existing knot.
[[nodiscard]] bool subdivide(Envelope&, double sourceFrame);
/// Raise or lower existing points in dB. An absent curve starts at unity at
/// initialFrame. A saturated segment keeps its monotone Bezier tension.
[[nodiscard]] Envelope moveLevel(std::span<const Point>, double deltaDb, double initialFrame);

enum class CopyMode { FromStart, FitToClip };
// Visible window in playback order. Reversed audio has a decreasing window.
// The supplied file-frame rate determines the distance retained by FromStart.
struct CopyWindow {
    double firstFrame = 0, lastFrame = 0, framesPerSecond = 1;
};
struct CopyResult {
    Envelope points;
    std::size_t droppedPoints = 0;
};
/// Project the visible curve onto a new source. Use set() for each destination
/// in one journal batch. A shorter destination reports omitted authored knots.
[[nodiscard]] CopyResult copy(std::span<const Point>, CopyWindow source, CopyWindow destination, CopyMode);

// Submit several requests together for a single undoable envelope edit.
[[nodiscard]] OpRequest set(std::int64_t clipId, std::span<const Point>);
[[nodiscard]] const OpDescriptor& operation();
[[nodiscard]] bool isKnownTrigger(std::string_view name, std::string_view sql) noexcept;

// Clip image row helpers. A split adds a knot without reshaping its neighbors.
void subdivideRow(Payload& row, double sourceFrame);
[[nodiscard]] bool isSubdivision(const Payload& before, const Payload& after);

} // namespace adi::clip_volume
