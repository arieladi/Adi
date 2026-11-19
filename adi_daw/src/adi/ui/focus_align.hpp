// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "focus_scope.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>

namespace adi::ui {
struct FocusAlignReading {
    FocusScopeRange range;
    double correlation = 0.;
};

// Signed zero-lag correlation over common heard time. The caller must have
// already admitted both publications to its current live transport interval.
// No lag, polarity or parameter change is proposed by this measurement.
[[nodiscard]] inline std::optional<FocusAlignReading>
focusReadAlign(const SharedAnalysis::Result &main, const SharedAnalysis::Result &target) noexcept {
    if (main.request.track <= 0 || target.request.track <= 0 || main.request.track == target.request.track ||
        main.request.point != target.request.point || main.request.device || target.request.device ||
        !main.generation || !target.generation || !main.windowSerial || !target.windowSerial)
        return {};
    const auto range = focusScopeRange(std::array{&main, &target});
    // Shorter overlaps are also excluded by the engine's alignment measurement.
    if (!range || range->frames < 16) return {};

    const auto stereo = [&range](const SharedAnalysis::Result &source) {
        const auto offset = static_cast<std::size_t>(range->first - source.firstStamp);
        return std::array{
            std::span<const float>(source.scopeLeft).subspan(offset, range->frames),
            std::span<const float>(source.scopeRight).subspan(offset, range->frames),
        };
    };
    const auto a = stereo(main), b = stereo(target);
    double aEnergy = 0., bEnergy = 0., cross = 0.;
    const auto count = static_cast<double>(range->frames);
    for (std::size_t channel = 0; channel < a.size(); ++channel) {
        double aMean = 0., bMean = 0.;
        for (std::size_t frame = 0; frame < range->frames; ++frame) {
            const double x = a[channel][frame], y = b[channel][frame];
            if (!std::isfinite(x) || !std::isfinite(y)) return {};
            aMean += x;
            bMean += y;
        }
        aMean /= count;
        bMean /= count;
        for (std::size_t frame = 0; frame < range->frames; ++frame) {
            const double x = static_cast<double>(a[channel][frame]) - aMean;
            const double y = static_cast<double>(b[channel][frame]) - bMean;
            aEnergy += x * x;
            bEnergy += y * y;
            cross += x * y;
        }
    }
    // Centre each lane before pooling only corresponding L/L and R/R pairs.
    // A stereo signal that cancels in mono can still be fully correlated.
    if (aEnergy == 0. || bEnergy == 0.) return {};
    return FocusAlignReading{*range, std::clamp(cross / std::sqrt(aEnergy * bEnergy), -1., 1.)};
}
} // namespace adi::ui
