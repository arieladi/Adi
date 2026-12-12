// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"

namespace adi::ui::builtin_card {

inline constexpr std::string_view chorusTapChoices[]{"1 tap", "2 taps"};
inline constexpr Control chorusEnsembleControls[] = {
    {"11", {103, 68, 239, 411}, Style::Main, "Amount"},
    {"10", {367, 127, 144, 301}, Style::Mod, "Rate"},
    {"12", {523, 139, 139, 279}, Style::Knob, "Feedback"},
    {"4", {666, 146, 138, 271}, Style::Knob, "Width"},
    {"16", {811, 130, 160, 301}, Style::Knob, "Dry / Wet"},
    {"1", {357, 498, 615, 73}, Style::Choices},
    {"9", {25, 690, 132, 233}, Style::Mod, "Shape"},
    {"8", {155, 690, 124, 233}, Style::Mod, "Offset"},
    {"6", {280, 690, 124, 233}, Style::Knob, "Time"},
    {"3", {405, 690, 126, 233}, Style::Knob, "High Pass"},
    {"15", {532, 690, 121, 233}, Style::Knob, "Warmth"},
    {"14", {657, 690, 120, 233}, Style::Knob, "Output"},
    {"2", {797, 651, 175, 67}, Style::Switch, "High pass"},
    {"5", {797, 736, 175, 67}, Style::Switch, "Auto delay"},
    {"13", {797, 820, 175, 67}, Style::Switch, "Invert"},
    {"7", {797, 904, 175, 62}, Style::Choices, {}, chorusTapChoices},
};

inline bool chorusControlEnabled(std::string_view id, const DevicePanelData &data,
                                 const Selection &) noexcept {
    if (id == "3") return value(data, "2") >= .5;
    const auto mode = value(data, "1");
    const bool chorus = mode < .25, vibrato = mode >= .75;
    if (id == "4" || id == "12" || id == "13" || id == "16") return !vibrato;
    if (id == "8" || id == "9") return vibrato;
    if (id == "5" || id == "7") return chorus;
    if (id == "6") return chorus && value(data, "5", 1.) < .5;
    return true;
}

inline constexpr Profile chorusEnsemble{
    .uid = "org.adidaw.builtin.chorus-ensemble",
    .face = {.width = 380, .controls = chorusEnsembleControls, .meter = {31, 73, 33, 403}, .complete = true},
    .signal = Signal::None,
    .enabled = chorusControlEnabled,
};

} // namespace adi::ui::builtin_card
