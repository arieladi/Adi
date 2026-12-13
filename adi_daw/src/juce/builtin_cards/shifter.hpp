// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/dsp/shifter.hpp"
#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include <cmath>

namespace adi::ui::builtin_card {

inline constexpr std::string_view shifterModes[]{"Pitch", "Freq", "Ring"};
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

inline int shifterMode(const DevicePanelData &data) noexcept {
    return static_cast<int>(std::clamp(std::round(2. * value(data, "1")), 0., 2.));
}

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
    const int mode = shifterMode(data);
    const bool midiMode = value(data, "31") >= .5;
    if (id == "2" || id == "3") return !midiMode;
    if (id == "6") return mode == 0;
    if (id == "4") return value(data, "5") >= .5;
    if (id == "8" || id == "9" || id == "10" || id == "11" || id == "12") return value(data, "7") >= .5;
    if (id == "25" || id == "26" || id == "27") return value(data, "24") >= .5;
    if (id == "28") return mode == 2;
    if (id == "29") return mode == 2 && value(data, "28") >= .5;
    const int shape = static_cast<int>(std::clamp(std::round(9. * value(data, "13")), 0., 9.));
    const int stereo = static_cast<int>(std::clamp(std::round(2. * value(data, "15")), 0., 2.));
    if (id == "14") return shape < 8;
    if (id == "16") return stereo == 0;
    if (id == "17") return stereo == 1 && shape < 8;
    if (id == "18") return stereo == 2 && shape >= 8;
    if (id == "20") return value(data, "19") >= .5;
    if (id == "32" || id == "33") return midiMode;
    return true;
}

inline juce::String shifterFormatHz(double hz) {
    if (std::abs(hz) < 0.05) hz = 0.0;
    if (std::abs(hz) >= 999.95) return juce::String(hz / 1000., 2) + " kHz";
    return juce::String(hz, 1) + " Hz";
}

inline juce::String shifterValueText(std::string_view id, const DevicePanelData &data, const Selection &) {
    const int mode = shifterMode(data);
    const auto formatSt = [](double st) {
        if (std::abs(st) < 0.05) st = 0.0;
        return juce::String(st, 1) + " st";
    };
    const auto formatCt = [](double ct) {
        if (std::abs(ct) < 0.5) ct = 0.0;
        return juce::String(ct, 0) + " ct";
    };
    if (id == "2") {
        const double raw = 48. * value(data, id, .5) - 24.;
        if (mode == 0) return formatSt(raw);
        if (mode == 1) return shifterFormatHz(dsp::Shifter::freqCoarseHz(raw));
        return shifterFormatHz(dsp::Shifter::ringCoarseHz(raw));
    }
    if (id == "3") {
        const double raw = 100. * value(data, id, .5) - 50.;
        return mode == 0 ? formatCt(raw) : shifterFormatHz(dsp::Shifter::fineHz(raw));
    }
    if (id == "4") {
        const double raw = 100. * value(data, id);
        return mode == 0 ? formatCt(raw) : shifterFormatHz(raw);
    }
    if (id == "23") {
        const double raw = 24. * value(data, id);
        return mode == 0 ? formatSt(raw) : shifterFormatHz(dsp::Shifter::freqLfoAmountHz(raw));
    }
    if (id == "27") {
        const double raw = 48. * value(data, id, .5) - 24.;
        return mode == 0 ? formatSt(raw) : shifterFormatHz(dsp::Shifter::freqEnvAmountHz(raw));
    }
    if (id == "9" && value(data, "8") < .5) {
        const double ms = std::pow(1000., value(data, id, std::log(250.) / std::log(1000.)));
        return juce::String(ms, 1) + " ms";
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
