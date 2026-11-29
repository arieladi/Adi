// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include <algorithm>
#include <cmath>

namespace adi::ui::builtin_card {

inline constexpr std::string_view vocoderCarrierChoices[]{"Noise", "External", "Modulator", "Pitch"};
inline constexpr std::string_view vocoderChannelsChoices[]{"Mono", "Stereo", "L / R"};
inline constexpr Control vocoderControls[] = {
    {"23", {76, 62, 178, 430}, Style::Main, "Formant"},
    {"19", {264, 127, 119, 310}, Style::Knob, "Depth"},
    {"15", {386, 132, 99, 296}, Style::Knob, "Width"},
    {"24", {489, 124, 111, 313}, Style::Knob, "Dry / Wet"},
    {"1", {263, 499, 347, 73}, Style::Choices, {}, vocoderCarrierChoices},
    {"12", {702, 499, 277, 73}, Style::Choices},
    {"20", {22, 681, 101, 221}, Style::Mod, "Attack"},
    {"21", {144, 681, 101, 221}, Style::Mod, "Release"},
    {"13", {265, 681, 101, 221}, Style::Knob, "Low"},
    {"14", {385, 681, 101, 221}, Style::Knob, "High"},
    {"17", {507, 681, 101, 221}, Style::Knob, "Gate"},
    {"18", {627, 681, 101, 221}, Style::Knob, "Level"},
    {"9", {748, 681, 101, 221}, Style::Knob, "Unvoiced"},
    {"10", {869, 681, 108, 221}, Style::Knob, "Sens."},
    {"8", {21, 905, 105, 67}, Style::Switch, "Enhance"},
    {"16", {134, 905, 84, 67}, Style::Switch, "Retro"},
    {"11", {226, 905, 77, 67}, Style::Switch, "Fast"},
    {"22", {716, 905, 263, 67}, Style::Choices, {}, vocoderChannelsChoices},
};

inline int vocoderBandCount(const DevicePanelData &data) noexcept {
    return 4 * (1 + static_cast<int>(std::clamp(std::round(4. * value(data, "12", 1.)), 0., 4.)));
}

inline constexpr float vocoderGraphInset = .045f;
inline constexpr float vocoderGraphSpan = 1.f - 2.f * vocoderGraphInset;

inline float vocoderBandPosition(const DevicePanelData &data, int band) noexcept {
    return vocoderGraphInset + vocoderGraphSpan * static_cast<float>(value(data, numericId(25 + band), 1.));
}

inline std::size_t vocoderBandHandles(const DevicePanelData &data, const Selection &,
                                      std::span<Handle> handles) noexcept {
    const int bands = vocoderBandCount(data);
    const auto count = std::min(handles.size(), static_cast<std::size_t>(bands));
    for (std::size_t at = 0; at < count; ++at) {
        const auto band = static_cast<int>(at);
        handles[at] = {(static_cast<float>(band) + .5f) / static_cast<float>(bands),
                       vocoderBandPosition(data, band), {}, numericId(25 + band)};
    }
    return count;
}

inline double vocoderBandCurve(const DevicePanelData &data, const Selection &, double x) noexcept {
    const int bands = vocoderBandCount(data);
    const auto band = std::clamp(static_cast<int>(x * bands), 0, bands - 1);
    return vocoderBandPosition(data, band);
}

inline double vocoderBandDrag(std::string_view, const DevicePanelData &, const Selection &,
                              double position) noexcept {
    return std::clamp((position - vocoderGraphInset) / vocoderGraphSpan, 0., 1.);
}

inline void drawVocoderGroups(juce::Graphics &graphics, juce::Rectangle<float> bounds,
                               const DevicePanelData &, const Selection &, const engine::Snapshot *) {
    graphics.setColour(look::outline);
    graphics.drawHorizontalLine(juce::roundToInt(bounds.getY() + .607f * bounds.getHeight()),
                                bounds.getX() + .021f * bounds.getWidth(),
                                bounds.getX() + .98f * bounds.getWidth());
    graphics.setColour(look::textDim);
    graphics.setFont(look::font(8.f, true));
    graphics.drawText("BANDS", juce::Rectangle<float>(bounds.getX() + .629f * bounds.getWidth(),
                      bounds.getY() + .499f * bounds.getHeight(), .071f * bounds.getWidth(),
                      .073f * bounds.getHeight()), juce::Justification::centredLeft);
}

inline constexpr Profile vocoder{
    .uid = "org.adidaw.builtin.vocoder",
    .face = {.width = 520, .controls = vocoderControls, .graph = {629, 45, 349, 421},
             .meter = {24, 73, 27, 401}, .decoration = {0, 0, 1000, 1000}},
    .curve = vocoderBandCurve,
    .handles = vocoderBandHandles,
    .dragValue = vocoderBandDrag,
    .existingOpenedView = true,
    .decorate = drawVocoderGroups,
};

} // namespace adi::ui::builtin_card
