// SPDX-License-Identifier: GPL-3.0-or-later
//
// The curve formulas of AEXP and AAUT points (SPEC §6.3.2, normative;
// ADR-0159). One evaluator, so the engine, the converters and the UI draw the
// same line.
//
// A segment runs from a point (x = 0, value v0) to the next (x = 1, value v1).
// The first point's `curve` and `tension` shape it:
//
//     u = curveShape(curve, x, tension)        u(0) = 0, u(1) = 1 exactly
//     v = v0 + (v1 - v0) * u                   v(0) = v0, v(1) = v1 exactly
//
// Every function here is pure, noexcept and allocation-free: callable on the
// audio thread. Tension is clamped to [-1, 1]; a NaN tension reads as 0.

#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>

namespace adi::engine {

/// The shapes, as stored in the `curve` byte. Not `tempo_map.curve`.
enum class CurveShape : std::uint8_t {
    Hold = 0, Linear = 1, Exp = 2, Log = 3, SCurve = 4, Bezier = 5,
};

/// The highest `curve` a reader accepts. A reader refuses a larger value
/// (ADR-0159); the evaluator, to stay total, draws it as linear.
inline constexpr std::uint8_t kMaxCurve = 5;

/// ln(1000): at tension +1 the exponential spans a 1000:1 range, the 60 dB
/// of a classic exponential fade.
inline constexpr double kExpRange = 6.907755278982137;

/// The normalised shape u(x) for x in [0, 1]. x at or below 0 gives 0, at or
/// above 1 gives 1 (except Hold, which is 0 until x reaches 1).
[[nodiscard]] double curveShape(std::uint8_t curve, double x, double tension) noexcept;

/// The value at x of a segment from v0 to v1: v0 at x <= 0, v1 at x >= 1,
/// bit for bit, and v0 + (v1 - v0) * u between.
[[nodiscard]] double curveValue(double v0, double v1, double x, std::uint8_t curve,
                                double tension) noexcept;

struct CurveSlice {
    double begin=0,end=1,sourceFirst=0,sourceLast=0;
};

/// A lane with no floor: its segments run between their stored values.
inline constexpr double kNoFloor = -std::numeric_limits<double>::infinity();
/// The floor of a fader's lane, in dB (SPEC §6.3.3): the foot of the lane, the
/// lowest level the track fader and a send's knob show above silence.
inline constexpr double kFaderFloorDb = -70.0;
/// The mixer scale's distance from its top, and the inverse on the marked scale.
[[nodiscard]] double meterDepth(double db) noexcept;
[[nodiscard]] double meterLevel(double depth) noexcept;
/// The mixer fader uses the meter scale and gives the bottom stop its own value.
inline double faderLevel(double depth) noexcept {
    return depth >= 1.0 ? kFaderFloorDb : meterLevel(depth);
}
/// A value's height on a fader's lane (SC-513), as the lane draws it: 0 at the
/// foot (every value at or below the meter's last mark), 1 at `top` dB.
inline double faderHeight(double db, double top) noexcept {
    return (1.0 - meterDepth(db)) / (1.0 - meterDepth(top));
}
/// The value at a height of a fader's lane: the foot, kFaderFloorDb, at 0.
inline double faderHeightValue(double height, double top) noexcept {
    return faderLevel(std::lerp(1.0, meterDepth(top), height));
}
/// A lane's floor: kFaderFloorDb for a fader's lane (a track's `volume`, a
/// send's `gain_db`, in `real` dB), kNoFloor for every other lane.
[[nodiscard]] double automationFloor(std::string_view ownerKind, std::string_view paramRef,
                                     std::string_view valueDomain) noexcept;

/// A trimmed segment retains the source curve instead of fitting a different
/// curve to its new endpoints. Endpoints remain the stored point values.
///
/// On a fader lane (automationFloor), interpolate in mixer-scale depth and
/// convert back to dB. A point at or below the floor is at depth 1. Holds and
/// segments whose endpoints share a depth keep their dB interpolation and
/// a quiet rise from silence still starts at the floor. A trimmed segment
/// applies the same rule to its source values.
[[nodiscard]] double curveSliceValue(double v0,double v1,double x,std::uint8_t curve,double tension,
                                      const CurveSlice* slice=nullptr,double laneFloor=kNoFloor) noexcept;

}  // namespace adi::engine
