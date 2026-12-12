// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include "adi/pd_builtins/native_devices.hpp"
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
    {"12", {629, 499, 350, 73}, Style::Menu, "Bands"},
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
    return 4 * (1 + static_cast<int>(std::clamp(std::round(9. * value(data, "12", 4. / 9.)), 0., 9.)));
}

inline constexpr float vocoderGraphInset = .045f;
inline constexpr float vocoderGraphSpan = 1.f - 2.f * vocoderGraphInset;

inline float vocoderBandPosition(const DevicePanelData &data, int band) noexcept {
    return vocoderGraphInset + vocoderGraphSpan * static_cast<float>(value(data, numericId(25 + band), 60. / 72.));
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

inline void paintVocoderBands(juce::Graphics &graphics, juce::Rectangle<float> graph,
                              const DevicePanelData &data, bool live) {
    const int bands = vocoderBandCount(data);
    const auto width = graph.getWidth() / static_cast<float>(bands);
    for (int b = 0; b < bands; ++b) {
        const auto x = graph.getX() + width * static_cast<float>(b);
        const auto bar = graph.withX(x).withWidth(width).reduced(.5f, 0.f);
        if (live && data.vocoderMeters) {
            const float power = data.vocoderMeters->power[static_cast<std::size_t>(b)].load(std::memory_order_relaxed);
            const float level = std::clamp((10.f * std::log10(std::max(power, 1.e-6f)) + 60.f) / 72.f, 0.f, 1.f);
            graphics.setColour(look::textDim);
            graphics.fillRect(bar.withTop(bar.getBottom() - bar.getHeight() * level));
        }
        graphics.setColour(look::text);
        graphics.fillRect(bar.withY(bar.getBottom() - bar.getHeight() * vocoderBandPosition(data, b) - 1.f)
                             .withHeight(2.f));
    }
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
}

inline constexpr Profile vocoder{
    .uid = "org.adidaw.builtin.vocoder",
    .face = {.width = 520, .controls = vocoderControls, .graph = {629, 45, 349, 421},
             .meter = {24, 73, 27, 401}, .decoration = {0, 0, 1000, 1000}},
    .signal = Signal::None,
    .handles = vocoderBandHandles,
    .dragValue = vocoderBandDrag,
    .existingOpenedView = true,
    .decorate = drawVocoderGroups,
};

} // namespace adi::ui::builtin_card
