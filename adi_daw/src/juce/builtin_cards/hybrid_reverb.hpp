// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "sample_graphics.hpp"

#include <cmath>

namespace adi::ui::builtin_card {
namespace hybrid_reverb_card {

inline constexpr std::array controls{
    Control{"1", {31, 417, 938, 76}, Style::Choices},
    Control{"predelay-time", {35, 522, 148, 229}, Style::Knob, "Predelay"},
    Control{"9", {174, 522, 180, 229}, Style::Knob, "Size"},
    Control{"8", {365, 497, 263, 303}, Style::Main, "Decay"},
    Control{"2", {656, 522, 173, 229}, Style::Knob, "Blend"},
    Control{"14", {830, 522, 155, 229}, Style::Knob, "Dry / Wet"},
    Control{"3", {29, 798, 144, 179}, Style::Knob, "Send"},
    Control{"7", {174, 798, 140, 179}, Style::Knob, "Feedback"},
    Control{"5", {316, 857, 100, 73}, Style::Switch, "Sync"},
    Control{"11", {424, 857, 108, 73}, Style::Switch, "Freeze"},
    Control{"12", {540, 857, 130, 73}, Style::Switch, "Freeze In"},
    Control{"10", {673, 798, 156, 179}, Style::Knob, "Algo Delay"},
    Control{"13", {831, 798, 154, 179}, Style::Knob, "Stereo"},
};

inline std::string_view resolve(std::string_view id, const DevicePanelData &data,
                                const Selection &) noexcept {
    if (id == "predelay-time") return value(data, "5") >= .5 ? "6" : "4";
    return id;
}

inline double curve(const DevicePanelData &data, const Selection &, double x) noexcept {
    const auto route = value(data, "1");
    if (route >= 5. / 6.) return 0.;
    const auto elapsed = .02 * std::expm1(std::log(501.) * x);
    const auto start = .25 * value(data, "10");
    if (elapsed < start) return 0.;
    const auto decay = .1 * std::pow(200., value(data, "8", .511));
    const auto level = route >= .5 ? 1. : value(data, "2", .5);
    return .8 * level * (value(data, "11") >= .5 ? 1. : std::pow(.001, (elapsed - start) / decay));
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &,
                     const Selection &, const engine::Snapshot *) {
    using sample_graphics::subArea;
    using sample_graphics::title;
    title(graphics, subArea(area, {681, 20, 307, 190}), "Algorithm");
    title(graphics, subArea(area, {12, 788, 50, 190}), "0");
    title(graphics, subArea(area, {288, 788, 250, 190}), "100 ms");
    title(graphics, subArea(area, {632, 788, 100, 190}), "1 s");
    title(graphics, subArea(area, {882, 788, 115, 190}), "10 s");
}

} // namespace hybrid_reverb_card

inline constexpr Profile hybridReverb{
    .uid = "org.adidaw.builtin.hybrid-reverb",
    .face = {.width = 439, .controls = hybrid_reverb_card::controls,
             .graph = {359, 39, 610, 350}, .sample = {65, 39, 285, 350},
             .meter = {22, 70, 33, 294}, .complete = true, .decoration = {359, 39, 610, 350}},
    .signal = Signal::None,
    .secondCurve = hybrid_reverb_card::curve,
    .resolve = hybrid_reverb_card::resolve,
    .decorate = hybrid_reverb_card::decorate,
};

} // namespace adi::ui::builtin_card
