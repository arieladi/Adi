// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace adi::ui::builtin_card {
namespace delay_card {
inline constexpr std::string_view beats[]{"1","2","3","4","5","6","8","16"};
inline constexpr double positions[]{0.,1./15,2./15,3./15,4./15,5./15,7./15,1.};
inline constexpr std::string_view transitions[]{"Repitch","Fade","Jump"};
inline constexpr Control controls[]{
    {"9", {11, 19, 84, 98}, Style::Switch, "Link"},
    {"3", {95, 19, 105, 98}, Style::Switch, "L Sync"},
    {"4", {205, 19, 105, 98}, Style::Switch, "R Sync"},
    {"sync", {95, 19, 215, 98}, Style::Switch, "L + R Sync"},
    {"5", {11, 142, 147, 238}, Style::Choices, {}, beats, -1, 4, .5, positions},
    {"6", {163, 142, 147, 238}, Style::Choices, {}, beats, -1, 4, .5, positions},
    {"1", {11, 122, 147, 279}, Style::Knob, "Left"},
    {"2", {163, 122, 147, 279}, Style::Knob, "Right"},
    {"beats", {11, 142, 299, 238}, Style::Choices, {}, beats, -1, 4, .5, positions},
    {"time", {11, 122, 299, 279}, Style::Main, "Time"},
    {"7", {11, 413, 147, 99}, Style::Field, "L Offset"},
    {"8", {163, 413, 147, 99}, Style::Field, "R Offset"},
    {"10", {10, 545, 158, 400}, Style::Main, "Feedback"},
    {"11", {172, 581, 138, 101}, Style::Switch, "Freeze"},
    {"24", {172, 711, 138, 101}, Style::Switch, "Ping Pong"},
    {"26", {172, 841, 138, 101}, Style::Switch, "HQ"},

    {"12", {345, 19, 95, 98}, Style::Switch, "Filter"},
    {"13", {441, 19, 135, 98}, Style::Field, "Freq"},
    {"14", {577, 19, 145, 98}, Style::Field, "Width"},
    {"23", {345, 577, 377, 98}, Style::Choices, {}, transitions},
    {"15", {345, 700, 125, 277}, Style::Mod, "Delay Mod"},
    {"16", {470, 700, 125, 277}, Style::Mod, "Filter Mod"},
    {"22", {595, 700, 127, 277}, Style::Mod, "Morph"},

    {"21", {740, 19, 245, 98}, Style::Menu, "Wave"},
    {"17", {740, 137, 245, 98}, Style::Menu, "Mode"},
    {"18", {740, 255, 245, 100}, Style::Field, "Rate"},
    {"19", {740, 255, 245, 100}, Style::Field, "Time"},
    {"20", {740, 255, 245, 100}, Style::Field, "Beats"},
    {"27", {740, 411, 245, 100}, Style::Switch, "Equal Loudness"},
    {"25", {740, 538, 245, 427}, Style::Main, "Dry/Wet"},
};
inline std::string_view resolve(std::string_view id, const DevicePanelData &d, const Selection &) noexcept {
    const bool linked = value(d,"9") >= .5, left = value(d,"3") >= .5, right = value(d,"4") >= .5;
    if (id == "sync") return linked ? "3" : "";
    if (id == "time") return linked && !left ? "1" : "";
    if (id == "beats") return linked && left ? "5" : "";
    if (id.size() == 1 && id <= "6" && linked) return {};
    if ((id == "1" && left) || (id == "2" && right) || (id == "5" && !left) || (id == "6" && !right)) return {};
    const int mode = juce::roundToInt(value(d,"17") * 5);
    if ((id == "18" && mode != 0) || (id == "19" && mode != 1) || (id == "20" && mode < 2)) return {};
    return id;
}
inline bool enabled(std::string_view id, const DevicePanelData &d, const Selection &) noexcept {
    if (id == "22") return juce::roundToInt(value(d,"21") * 6) < 5;
    if (id == "13" || id == "14" || id == "16") return value(d,"12") >= .5;
    return true;
}
inline std::size_t handles(const DevicePanelData &d, const Selection &, std::span<Handle> out) noexcept {
    if (out.empty() || value(d,"12") < .5) return 0;
    const double hz = 50 * std::pow(360.,value(d,"13"));
    out[0] = {static_cast<float>(std::log10(hz/20) / 3), static_cast<float>(value(d,"14")), "13","14",-1,0xff4dbfe3};
    return 1;
}
inline double drag(std::string_view id, const DevicePanelData &, const Selection &, double v) noexcept {
    return id == "13" ? std::log(.4 * std::pow(1000.,v)) / std::log(360.) : v;
}
inline void response(const DevicePanelData &d, const Selection &, double rate, std::span<float> out) noexcept {
    if (!(rate >= 8000.)) rate = 48000.;
    const double centre = 50 * std::pow(360.,value(d,"13")), spread = std::exp2(.25 + 4.25 * value(d,"14"));
    const auto warp = [rate](double hz) { return std::tan(std::numbers::pi * hz / rate); };
    const double low = warp(std::clamp(centre / spread, 10., rate * .45));
    const double high = warp(std::min(centre * spread, rate * .49));
    const bool on = value(d,"12") >= .5;
    // LiveDelay's loop cascades a pair of 12 dB/oct Butterworth cuts.
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double hz = 20 * std::pow(1000., static_cast<double>(i) / static_cast<double>(out.size()-1));
        const double f = warp(std::min(hz, rate * .499));
        const double gain = 1 / std::sqrt((1 + std::pow(low/f,4)) * (1 + std::pow(f/high,4)));
        out[i] = on ? static_cast<float>(.06 + .8 * gain) : .86f;
    }
}
} // namespace delay_card
inline constexpr Profile delay{
    .uid="org.adidaw.builtin.delay",
    .face={.width=792, .controls=delay_card::controls, .graph={345,143,377,391}, .meter={318,25,18,916}, .complete=true},
    .handles=delay_card::handles, .resolve=delay_card::resolve, .dragValue=delay_card::drag,
    .enabled=delay_card::enabled, .curveSamples=delay_card::response, .curveTint=0xff4dbfe3,
};
} // namespace adi::ui::builtin_card
