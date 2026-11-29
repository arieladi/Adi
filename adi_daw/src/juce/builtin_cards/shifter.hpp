// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include <cmath>

namespace adi::ui::builtin_card {

inline constexpr std::string_view shifterModes[]{"Pitch", "Frequency", "Ring"};
inline constexpr Control shifterControls[] = {
    {"2", {86, 68, 230, 423}, Style::Main, "Coarse"},
    {"3", {337, 127, 131, 302}, Style::Knob, "Fine"},
    {"6", {478, 142, 110, 277}, Style::Knob, "Window"},
    {"12", {593, 142, 111, 277}, Style::Knob, "Tone"},
    {"4", {707, 142, 112, 277}, Style::Knob, "Spread"},
    {"30", {821, 129, 151, 303}, Style::Knob, "Dry / Wet"},
    {"1", {328, 499, 443, 73}, Style::Choices, {}, shifterModes},
    {"5", {790, 499, 184, 73}, Style::Switch, "Wide"},
    {"7", {170, 635, 85, 62}, Style::Switch, "On"},
    {"9", {30, 743, 109, 219}, Style::Knob, "Time"},
    {"11", {143, 743, 115, 219}, Style::Knob, "Feedback"},
    {"13", {348, 635, 176, 62}, Style::Menu, "Wave"},
    {"21", {293, 743, 112, 219}, Style::Mod, "Rate"},
    {"23", {409, 743, 116, 219}, Style::Mod, "Amount"},
    {"24", {719, 635, 85, 62}, Style::Switch, "On"},
    {"27", {550, 743, 102, 219}, Style::Mod, "Amount"},
    {"25", {654, 743, 91, 219}, Style::Mod, "Attack"},
    {"26", {746, 743, 101, 219}, Style::Mod, "Release"},
    {"28", {914, 635, 61, 62}, Style::Switch, "On"},
    {"29", {850, 743, 112, 219}, Style::Knob, "Drive"},
};

inline std::string_view shifterControl(std::string_view id, const DevicePanelData &data,
                                       const Selection &) noexcept {
    if (id == "9" && value(data, "8") >= .5)
        return "10";
    if (id == "21" && value(data, "19") >= .5)
        return "22";
    return id;
}

inline bool shifterControlEnabled(std::string_view id, const DevicePanelData &data,
                                   const Selection &) noexcept {
    if (id == "9" || id == "10" || id == "11") return value(data, "7") >= .5;
    if (id == "25" || id == "26" || id == "27") return value(data, "24") >= .5;
    if (id == "29") return value(data, "28") >= .5;
    return true;
}

inline juce::String shifterValueText(std::string_view id, const DevicePanelData &data, const Selection &) {
    const bool pitchMode = value(data, "1") < .25;
    const auto interpreted = [pitchMode](double amount, const char *pitchUnit, const char *frequencyUnit,
                                          int decimals = 0) {
        return juce::String(amount, decimals) + (pitchMode ? pitchUnit : frequencyUnit);
    };
    if (id == "2") return interpreted(96. * value(data, id, .5) - 48., " st", " kHz", 1);
    if (id == "3") return interpreted(200. * value(data, id, .5) - 100., " ct", " Hz");
    if (id == "4") return interpreted(100. * value(data, id), " ct", " Hz");
    if (id == "23") return interpreted(24. * value(data, id), " st", " kHz", 1);
    if (id == "27") return interpreted(48. * value(data, id, .5) - 24., " st", " kHz", 1);
    if (id == "9" && value(data, "8") < .5) {
        const auto delayRate = .1 * std::pow(10000.,
            value(data, id, std::log(40.) / std::log(10000.)));
        return juce::String(1000. / delayRate, 1) + " ms";
    }
    return {};
}

inline std::uint32_t shifterTint(std::string_view id, const DevicePanelData &, const Selection &) noexcept {
    return id == "13" || id == "24" ? look::value.getARGB() : 0;
}

inline void drawShifterGroups(juce::Graphics &graphics, juce::Rectangle<float> bounds,
                              const DevicePanelData &, const Selection &, const engine::Snapshot *) {
    const auto x = [bounds](float position) { return bounds.getX() + bounds.getWidth() * position; };
    const auto y = [bounds](float position) { return bounds.getY() + bounds.getHeight() * position; };
    graphics.setColour(look::outline);
    graphics.drawHorizontalLine(juce::roundToInt(bounds.getY()), bounds.getX(), bounds.getRight());
    constexpr std::array<float, 3> boundaries{.256f, .543f, .869f};
    for (const auto boundary : boundaries)
        graphics.drawVerticalLine(juce::roundToInt(x(boundary)), y(.08f), bounds.getBottom());
    graphics.setColour(look::textDim);
    graphics.setFont(look::font(8.f, true));
    constexpr std::array<std::pair<float, const char *>, 4> sections{{
        {0.f, "DELAY"}, {.277f, "LFO"}, {.563f, "ENVELOPE"}, {.886f, "DRIVE"}
    }};
    for (const auto &[position, label] : sections)
        graphics.drawText(label, juce::Rectangle<float>(x(position), y(.08f), bounds.getWidth() * .14f, y(.25f) - y(.08f)),
                          juce::Justification::centredLeft);
}

inline constexpr Profile shifter{
    .uid = "org.adidaw.builtin.shifter",
    .face = {.width = 420, .controls = shifterControls, .meter = {28, 73, 30, 403},
             .decoration = {26, 608, 947, 360}},
    .signal = Signal::None,
    .resolve = shifterControl,
    .existingOpenedView = true,
    .decorate = drawShifterGroups,
    .enabled = shifterControlEnabled,
    .tint = shifterTint,
    .sliderText = shifterValueText,
};

} // namespace adi::ui::builtin_card
