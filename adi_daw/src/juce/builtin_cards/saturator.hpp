// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include "adi/dsp/saturator.hpp"
#include <algorithm>
#include <cmath>

namespace adi::ui::builtin_card {
namespace saturator_card {
inline constexpr std::string_view types[]{"Analog Clip", "Soft Sine", "Bass Shaper", "Medium Curve",
                                          "Hard Curve", "Sinoid Fold", "Digital Clip", "Waveshaper"};
inline constexpr std::string_view clips[]{"Off","Soft Clip","Hard"};
inline constexpr Control controls[]{
    {"2", {38, 14, 211, 470}, Style::Main, "Drive"},
    {"3", {41, 486, 207, 94}, Style::Field, "Threshold"},
    {"1", {258, 406, 482, 175}, Style::Choices, {}, types, -1, 4},
    {"19", {754, 20, 103, 95}, Style::Switch, "DC"},
    {"18", {859, 20, 125, 95}, Style::Switch, "HQ"},
    {"4", {754, 142, 230, 96}, Style::Choices, {}, clips},
    {"10", {754, 267, 111, 312}, Style::Knob, "Output"},
    {"11", {865, 267, 119, 312}, Style::Knob, "Dry/Wet"},

    {"wide5", {20, 709, 152, 126}, Style::Switch, "Colour"},
    {"wide6", {172, 630, 203, 330}, Style::Knob, "Base"},
    {"wide8", {375, 630, 203, 330}, Style::Knob, "Freq"},
    {"wide9", {578, 630, 203, 330}, Style::Knob, "Width"},
    {"wide7", {781, 630, 203, 330}, Style::Knob, "Depth"},
    {"5", {20, 709, 114, 126}, Style::Switch, "Colour"},
    {"6", {135, 630, 93, 330}, Style::Knob, "Base"},
    {"8", {228, 630, 93, 330}, Style::Knob, "Freq"},
    {"9", {321, 630, 93, 330}, Style::Knob, "Width"},
    {"7", {414, 630, 93, 330}, Style::Knob, "Depth"},
    {"12", {516, 630, 78, 330}, Style::Mod, "Drive"},
    {"13", {594, 630, 78, 330}, Style::Mod, "Curve"},
    {"14", {672, 630, 78, 330}, Style::Mod, "Depth"},
    {"15", {750, 630, 78, 330}, Style::Mod, "Linear"},
    {"16", {828, 630, 78, 330}, Style::Mod, "Damp"},
    {"17", {906, 630, 78, 330}, Style::Mod, "Period"},
};
inline int type(const DevicePanelData &d) noexcept { return juce::roundToInt(value(d,"1") * 7); }
inline std::string_view resolve(std::string_view id, const DevicePanelData &d, const Selection &) noexcept {
    if (id.starts_with("wide")) return type(d) == 7 ? std::string_view{} : id.substr(4);
    if (id.size() == 1 && id >= "5" && type(d) != 7) return {};
    if (id == "3" && type(d) != 2) return {};
    if (id.size() == 2 && id >= "12" && id <= "17" && type(d) != 7) return {};
    return id;
}
inline bool enabled(std::string_view id, const DevicePanelData &d, const Selection &) noexcept {
    if (id.starts_with("wide")) id.remove_prefix(4);
    return (id != "6" && id != "7" && id != "8" && id != "9") || value(d,"5") >= .5;
}
// Probe a private, fully wet shaper. Bypass time-dependent colour, DC and
// resampling filters. Let the bass split settle at each transfer point.
inline void transfer(const DevicePanelData &d, const Selection &, double, std::span<float> out) noexcept {
    using S = dsp::Saturator;
    S probe;
    probe.prepare(4000.);
    probe.set(S::HiQuality, 0);
    probe.set(S::ColorOn, 0);
    probe.set(S::CurveType, type(d));
    probe.set(S::Drive, 72 * value(d,"2",.5) - 36);
    probe.set(S::BassThreshold, 50 * value(d,"3") - 50);
    probe.set(S::PostClip, 2 * value(d,"4"));
    probe.set(S::ShaperDrive, 100 * value(d,"12",1));
    probe.set(S::Curve, 200 * value(d,"13",.5) - 100);
    probe.set(S::Depth, 100 * value(d,"14"));
    probe.set(S::Linear, 100 * value(d,"15",.5));
    probe.set(S::Damp, 100 * value(d,"16"));
    probe.set(S::Period, .1 * std::pow(200.,value(d,"17")));
    std::array<float,24> input{}, left{}, right{};
    const std::size_t samples = type(d) == 2 ? input.size() : 1;
    for (std::size_t i = 0; i < out.size(); ++i) {
        input.fill(2.f * static_cast<float>(i) / static_cast<float>(out.size()-1) - 1.f);
        probe.process(input.data(), input.data(), left.data(), right.data(), samples);
        out[i] = .5f + .47f * std::clamp(left[samples-1], -1.f, 1.f);
    }
}
} // namespace saturator_card
inline constexpr Profile saturator{
    .uid="org.adidaw.builtin.saturator",
    .face={.width=740, .controls=saturator_card::controls, .graph={258,22,482,366}, .meter={12,45,20,472}, .complete=true},
    .signal=Signal::None, .resolve=saturator_card::resolve, .enabled=saturator_card::enabled,
    .curveSamples=saturator_card::transfer,
};
} // namespace adi::ui::builtin_card
