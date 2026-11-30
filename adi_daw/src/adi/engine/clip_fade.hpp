// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/curves.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace adi::engine {
struct FadeShapePoint {
    double position = 0; // Normalized progress from silence to unity.
    double gain = 0;
    double tension = 0; // Bezier bend of the segment leaving this point.
    bool operator==(const FadeShapePoint&) const = default;
};
using FadeShape = std::vector<FadeShapePoint>;
using FadeShapes = std::array<FadeShape, 2>; // In, Out.

/// The same envelope for playback and the window's fade handle. Absence keeps
/// legacy files' exact arithmetic at their original width; explicit tension,
/// including zero, selects the shared continuous curve evaluator.
template<class T>
[[nodiscard]] T clipFadeShape(T x,std::int64_t curve,const std::optional<double>& tension={}) noexcept {
    x=std::clamp(x,T{0},T{1});
    if(tension)return static_cast<T>(curveShape(static_cast<std::uint8_t>(curve),static_cast<double>(x),*tension));
    switch(curve) {
        case 0:return x>=T{1}?T{1}:T{0};
        case 2:return x*x;
        case 3:return std::sqrt(x);
        case 4:return x*x*(T{3}-T{2}*x);
        default:return x;
    }
}

/// The owner validates points before publishing playback. A ramp has fixed
/// endpoints and can bend between any two points without overshooting.
template<class T>
[[nodiscard]] T clipFadeShape(T x, std::int64_t curve, const std::optional<double>& tension,
                             std::span<const FadeShapePoint> points) noexcept {
    if (points.size() < 2) return clipFadeShape(x, curve, tension);
    if (!(x > T{0})) return T{0};
    if (x >= T{1}) return T{1};
    const auto* data = points.data();
    std::size_t first = 1, last = points.size() - 1;
    while (first < last) {
        const auto mid = first + (last - first) / 2;
        if (data[mid].position < static_cast<double>(x)) first = mid + 1;
        else last = mid;
    }
    const auto& start = data[first - 1];
    const auto& finish = data[first];
    const double fraction = (static_cast<double>(x) - start.position) / (finish.position - start.position);
    return static_cast<T>(curveValue(start.gain, finish.gain, fraction,
                                     static_cast<std::uint8_t>(CurveShape::Bezier), start.tension));
}
} // namespace adi::engine
