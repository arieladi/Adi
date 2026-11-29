// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "sample_graphics.hpp"

namespace adi::ui::builtin_card {
namespace redux_card {

inline constexpr std::array controls{
    Control{"1", {174, 64, 372, 363}, Style::Main, "Rate"},
    Control{"3", {563, 64, 372, 363}, Style::Main, "Bits"},
    Control{"2", {43, 493, 223, 236}, Style::Knob, "Jitter"},
    Control{"4", {274, 493, 212, 236}, Style::Knob, "Shape"},
    Control{"7", {489, 493, 213, 236}, Style::Knob, "Octave"},
    Control{"9", {706, 493, 250, 236}, Style::Knob, "Dry / Wet"},
    Control{"5", {50, 804, 280, 83}, Style::Switch, "Pre"},
    Control{"6", {354, 804, 280, 83}, Style::Switch, "Post"},
    Control{"8", {658, 804, 297, 83}, Style::Switch, "DC Shift"},
};

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &,
                     const Selection &, const engine::Snapshot *) {
    sample_graphics::title(graphics, area, "FILTER");
}

} // namespace redux_card

inline constexpr Profile redux{
    .uid = "org.adidaw.builtin.redux",
    .face = {.width = 228, .controls = redux_card::controls,
             .meter = {49, 73, 40, 362}, .complete = true, .decoration = {50, 748, 350, 49}},
    .signal = Signal::None,
    .decorate = redux_card::decorate,
};

} // namespace adi::ui::builtin_card
