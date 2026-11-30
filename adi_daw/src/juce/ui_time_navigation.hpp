// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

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
} // namespace adi::ui
