// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include <algorithm>
#include <cmath>

namespace adi::ui::builtin_card {

inline constexpr std::string_view resonatorsFilterChoices[]{"LP", "BP", "HP", "Notch"};
inline constexpr std::string_view resonatorsModes[]{"A", "B"};
inline constexpr Control resonatorsControls[] = {
    {"8", {60, 63, 170, 420}, Style::Main, "Note"},
    {"5", {237, 113, 98, 324}, Style::Knob, "Decay"},
    {"7", {341, 128, 90, 299}, Style::Knob, "Color"},
    {"1", {581, 45, 62, 64}, Style::Switch, "On"},
    {"2", {456, 130, 228, 69}, Style::Choices, {}, resonatorsFilterChoices},
    {"3", {456, 222, 70, 212}, Style::Knob, "Freq"},
    {"4", {553, 298, 84, 68}, Style::Choices, {}, resonatorsModes},
    {"6", {647, 298, 72, 68}, Style::Switch, "Const"},
    {"28", {746, 134, 81, 292}, Style::Knob, "Width"},
    {"29", {828, 134, 76, 292}, Style::Knob, "Gain"},
    {"30", {901, 120, 88, 322}, Style::Knob, "Dry / Wet"},
    // Voice I takes its Note from the large control above. It has its own trim and gain.
    {"10", {28, 521, 34, 70}, Style::Switch, "I"},
    {"9", {71, 521, 123, 70}, Style::Field, "Fine"},
    {"11", {62, 633, 104, 304}, Style::Knob, "Gain"},
    {"12", {221, 521, 34, 70}, Style::Switch, "II"},
    {"14", {264, 521, 123, 70}, Style::Field, "Fine"},
    {"13", {222, 633, 85, 304}, Style::Knob, "Pitch"},
    {"15", {306, 633, 82, 304}, Style::Knob, "Gain"},
    {"16", {414, 521, 34, 70}, Style::Switch, "III"},
    {"18", {457, 521, 123, 70}, Style::Field, "Fine"},
    {"17", {415, 633, 85, 304}, Style::Knob, "Pitch"},
    {"19", {499, 633, 82, 304}, Style::Knob, "Gain"},
    {"20", {607, 521, 34, 70}, Style::Switch, "IV"},
    {"22", {650, 521, 123, 70}, Style::Field, "Fine"},
    {"21", {608, 633, 85, 304}, Style::Knob, "Pitch"},
    {"23", {692, 633, 82, 304}, Style::Knob, "Gain"},
    {"24", {800, 521, 34, 70}, Style::Switch, "V"},
    {"26", {843, 521, 123, 70}, Style::Field, "Fine"},
    {"25", {801, 633, 85, 304}, Style::Knob, "Pitch"},
    {"27", {885, 633, 82, 304}, Style::Knob, "Gain"},
};

inline bool resonatorControlEnabled(std::string_view id, const DevicePanelData &data,
                                     const Selection &) noexcept {
    if (id == "2" || id == "3") return value(data, "1") >= .5;
    if (id == "9" || id == "11") return value(data, "10", 1.) >= .5;
    if (id == "13" || id == "14" || id == "15") return value(data, "12", 1.) >= .5;
    if (id == "17" || id == "18" || id == "19") return value(data, "16", 1.) >= .5;
    if (id == "21" || id == "22" || id == "23") return value(data, "20", 1.) >= .5;
    if (id == "25" || id == "26" || id == "27") return value(data, "24", 1.) >= .5;
    return true;
}

inline juce::String resonatorValueText(std::string_view id, const DevicePanelData &data, const Selection &) {
    int note = static_cast<int>(std::lround(92. * value(data, "8", 48. / 92.)));
    if (id != "8") {
        if (id != "13" && id != "17" && id != "21" && id != "25") return {};
        note += static_cast<int>(std::lround(48. * value(data, id, .5))) - 24;
    }
    constexpr std::array<const char *, 12> notes{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    // Offset by two octaves so negative transpositions use floor division.
    const auto shifted = std::clamp(note, -24, 116) + 24;
    return juce::String(notes[static_cast<std::size_t>(shifted % 12)]) + juce::String(shifted / 12 - 4);
}

inline void drawResonatorGroups(juce::Graphics &graphics, juce::Rectangle<float> bounds,
                                const DevicePanelData &, const Selection &, const engine::Snapshot *) {
    const auto box = [bounds](float x, float y, float width, float height) {
        return juce::Rectangle<float>(bounds.getX() + x * bounds.getWidth(), bounds.getY() + y * bounds.getHeight(),
                                      width * bounds.getWidth(), height * bounds.getHeight());
    };
    for (int voice = 0; voice < 5; ++voice) {
        const auto card = box(.018f + .193f * static_cast<float>(voice), .499f, .184f, .453f);
        graphics.setColour(look::display);
        graphics.fillRoundedRectangle(card, 4.f);
        graphics.setColour(look::outline);
        graphics.drawRoundedRectangle(card, 4.f, 1.f);
    }
    graphics.setColour(look::textDim);
    graphics.setFont(look::font(8.f, true));
    graphics.drawText("INPUT FILTER", box(.456f, .041f, .119f, .063f), juce::Justification::centredLeft);
    graphics.drawText("MODE", box(.553f, .239f, .084f, .060f), juce::Justification::centredLeft);
}

inline constexpr Profile resonators{
    .uid = "org.adidaw.builtin.resonators",
    .face = {.width = 580, .controls = resonatorsControls, .meter = {19, 73, 25, 377},
             .complete = true, .decoration = {0, 0, 1000, 1000}},
    .signal = Signal::None,
    .decorate = drawResonatorGroups,
    .enabled = resonatorControlEnabled,
    .sliderText = resonatorValueText,
};

} // namespace adi::ui::builtin_card
