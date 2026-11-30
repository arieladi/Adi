// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ui/arrangement_geometry.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <cmath>

namespace adi::ui {
enum class WheelTimeZoom { None, Pointer, Selection };

inline WheelTimeZoom wheelTimeZoom(const juce::ModifierKeys &mods) noexcept {
    if (mods.isCommandDown())
        return WheelTimeZoom::Selection;
#if JUCE_MAC
    // The physical Control key on a Mac is distinct from Cmd.
    if (mods.isCtrlDown())
        return WheelTimeZoom::Pointer;
#endif
    return WheelTimeZoom::None;
}

inline void zoomTimeWithWheel(ArrangementGeometry &time, const juce::MouseWheelDetails &wheel, double pointer,
                              int width, std::optional<std::int64_t> selected) noexcept {
    if (wheel.deltaY == 0.f)
        return;

    // The native JUCE peers express one mouse notch in different units.
#if JUCE_MAC
    constexpr double notch = 10. / 256.;
#elif JUCE_WINDOWS
    constexpr double notch = 60. / 256.;
#elif JUCE_LINUX || JUCE_BSD
    constexpr double notch = 50. / 256.;
#else
    constexpr double notch = 1.;
#endif
    const auto delta = static_cast<double>(wheel.deltaY);
    const double factor = wheel.isSmooth ? std::exp(delta * 2.) : std::pow(ArrangementGeometry::kTimeZoomStep, delta / notch);
    const double anchor = selected ? time.x(*selected) : -1.;
    time.zoom(factor, anchor >= 0. && anchor < width ? anchor : pointer);
}

inline float shiftedWheelDelta(const juce::MouseWheelDetails &wheel) noexcept {
    // macOS can deliver Shift and a vertical mouse wheel as a horizontal delta.
    return std::abs(wheel.deltaX) < 1e-6f ? wheel.deltaY : wheel.deltaX;
}
} // namespace adi::ui
