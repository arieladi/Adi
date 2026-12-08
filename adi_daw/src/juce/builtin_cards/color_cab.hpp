// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sample_graphics.hpp"
#include "adi/engine/snapshot.hpp"

namespace adi::ui::builtin_card {
namespace color_cab_card {

inline constexpr Control face[]{
    {"2", {70, 568, 218, 397}, Style::Main, "Dry / Wet"},
};
inline constexpr Area sizeButtons{299, 578, 309, 165};
inline constexpr Area designControls{618, 570, 368, 400};
inline constexpr Area buildStatus{535, 484, 445, 76};

inline juce::String controlText(std::string_view id, const DevicePanelData &data, const Selection &) {
    return id == "2" ? sample_graphics::percentage(value(data, id)) : juce::String{};
}

inline bool response(const DevicePanelData &data, const engine::Snapshot *snapshot, std::span<float> result) noexcept {
    if (!snapshot) return false;
    const auto found = std::find_if(snapshot->sampleSlots.begin(), snapshot->sampleSlots.end(),
                                    [&](const auto &slot) { return slot->deviceId == data.id && slot->slot == 1; });
    if (found == snapshot->sampleSlots.end() || (*found)->missing || (*found)->colorCabResponse.empty()) return false;
    const auto &samples = (*found)->colorCabResponse;
    const double intervals = static_cast<double>(std::max<std::size_t>(2, result.size()) - 1);
    for (std::size_t index = 0; index < result.size(); ++index) {
        const double bin = static_cast<double>(index) / intervals * static_cast<double>(samples.size() - 1);
        const auto left = static_cast<std::size_t>(bin);
        const auto right = std::min(left + 1, samples.size() - 1);
        result[index] = std::lerp(samples[left], samples[right], static_cast<float>(bin - static_cast<double>(left)));
    }
    return true;
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &,
                     const Selection &, const engine::Snapshot *) {
    using namespace sample_graphics;
    const auto graph = subArea(area, {511, 0, 489, 425});
    title(graphics, graph.reduced(6.f, 4.f).withHeight(13.f), "The colour taken from it");
    title(graphics, subArea(area, {298, 484, 235, 76}), "HOW THE COLOUR IS MADE");
    graphics.setColour(edge);
    graphics.drawHorizontalLine(juce::roundToInt(subArea(area, {0, 461, 0, 0}).getY()), area.getX(), area.getRight());
}
} // namespace color_cab_card

inline constexpr Profile colorCab{
    .uid = "org.adidaw.builtin.color-cab",
    .face = {.width = 510, .controls = color_cab_card::face, .graph = {511, 37, 466, 400}, .sample = {24, 37, 471, 400},
             .meter = {24, 600, 33, 345}, .decoration = {24, 37, 953, 942}},
    .signal = Signal::Spectrum,
    .decorate = color_cab_card::decorate,
    .sliderText = color_cab_card::controlText,
    .snapshotCurve = color_cab_card::response,
};
} // namespace adi::ui::builtin_card
