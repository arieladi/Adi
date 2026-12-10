// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "sample_graphics.hpp"

namespace adi::ui::builtin_card {
namespace utility_card {

inline constexpr std::array controls{
    Control{"11", {112, 57, 422, 412}, Style::Main, "Gain"},
    Control{"width-or-mid-side", {553, 75, 238, 284}},
    Control{"12", {798, 97, 170, 253}, Style::Knob, "Balance"},
    Control{"5", {560, 380, 224, 68}, Style::Switch, "Mid / Side"},
    Control{"3", {43, 549, 914, 82}, Style::Choices, "Channel"},
    Control{"1", {43, 659, 163, 82}, Style::Switch, "Ø L"},
    Control{"2", {222, 659, 163, 82}, Style::Switch, "Ø R"},
    Control{"7", {400, 659, 183, 82}, Style::Switch, "Mono"},
    Control{"14", {599, 659, 158, 82}, Style::Switch, "DC"},
    Control{"13", {773, 659, 184, 82}, Style::Switch, "Mute"},
    Control{"8", {43, 771, 281, 82}, Style::Switch, "Bass Mono"},
    Control{"9", {344, 771, 397, 82}, Style::Field, "Below"},
    Control{"10", {757, 771, 200, 82}, Style::Switch, "Listen"},
};

inline std::string_view resolve(std::string_view id, const DevicePanelData &data,
                                const Selection &) noexcept {
    if (id == "width-or-mid-side") return value(data, "5") >= 0.5 ? "6" : "4";
    return id;
}

inline bool enabled(std::string_view id, const DevicePanelData &data, const Selection &selection) noexcept {
    const auto parameter = resolve(id, data, selection);
    return (parameter != "4" && parameter != "8") || value(data, "7") < .5;
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &,
                     const Selection &, const engine::Snapshot *) {
    sample_graphics::title(graphics, area, "CHANNEL");
}

} // namespace utility_card

inline constexpr Profile utility{
    .uid = "org.adidaw.builtin.utility",
    .face = {.width = 276, .controls = utility_card::controls,
             .meter = {43, 73, 38, 393}, .complete = true, .decoration = {43, 495, 350, 48}},
    .signal = Signal::None,
    .resolve = utility_card::resolve,
    .decorate = utility_card::decorate,
    .enabled = utility_card::enabled,
};

} // namespace adi::ui::builtin_card
