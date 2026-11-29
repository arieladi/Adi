// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sample_graphics.hpp"
#include "adi/engine/snapshot.hpp"

namespace adi::ui::builtin_card {
namespace oneshot_card {

inline constexpr std::array<std::string_view, 3> modes{"Classic", "1-Shot", "Slice"};
inline constexpr std::array<std::string_view, 4> filters{"Low", "High", "Band", "Notch"};
inline constexpr std::array<std::string_view, 6> waveShapes{"Sine", "Square", "Tri", "Saw", "Ramp", "Rnd"};

inline constexpr Control face[]{
    {"1", {26, 510, 377, 94}, Style::Choices, "Mode", modes},
    {"5", {418, 510, 103, 94}, Style::Switch, "Loop"},
    {"18", {42, 639, 162, 334}, Style::Main, "Volume"},
    {"19", {207, 666, 124, 280}, Style::Knob, "Transpose"},
    {"21", {331, 666, 119, 280}, Style::Knob, "Attack"},
    {"24", {450, 666, 119, 280}, Style::Knob, "Release"},
    {"30", {569, 666, 129, 280}, Style::Knob, "Filter"},
    {"34", {698, 666, 132, 280}, Style::Mod, "LFO Rate"},
};

// Slice keeps its original panel. Its four specific parameters are there.
inline constexpr Control opened[]{
    {"1", {15, 19, 249, 63}, Style::Choices, "Mode", modes},
    {"5", {272, 19, 65, 63}, Style::Switch, "Loop"},
    {"8", {341, 19, 62, 63}, Style::Switch, "Snap"},
    {"2", {410, 19, 83, 63}, Style::Field, "Start"},
    {"3", {499, 19, 83, 63}, Style::Field, "End"},
    {"4", {588, 19, 84, 63}, Style::Field, "Length"},
    {"6", {678, 19, 130, 63}, Style::Field, "Loop Length"},
    {"7", {813, 19, 127, 63}, Style::Field, "Loop Fade"},
    {"18", {20, 507, 107, 260}, Style::Main, "Volume"},
    {"19", {127, 521, 87, 218}, Style::Knob, "Transpose"},
    {"20", {218, 521, 75, 218}, Style::Knob, "Detune"},
    {"41", {17, 769, 78, 216}, Style::Knob, "Vel > Vol"},
    {"17", {95, 769, 65, 216}, Style::Knob, "Gain"},
    {"9", {166, 764, 127, 63}, Style::Field, "Voices"},
    {"10", {166, 831, 71, 63}, Style::Switch, "Retrig"},
    {"11", {240, 831, 53, 63}, Style::Switch, "Gate"},
    {"16", {166, 897, 127, 63}, Style::Field, "Tempo"},
    {"21", {315, 685, 51, 193}, Style::Knob, "Attack"},
    {"22", {366, 685, 51, 193}, Style::Knob, "Decay"},
    {"23", {417, 685, 51, 193}, Style::Knob, "Sustain"},
    {"24", {468, 685, 51, 193}, Style::Knob, "Release"},
    {"25", {315, 889, 100, 67}, Style::Field, "Fade In"},
    {"26", {419, 889, 100, 67}, Style::Field, "Fade Out"},
    {"27", {680, 449, 58, 65}, Style::Switch, "On"},
    {"30", {534, 685, 70, 193}, Style::Knob, "Frequency"},
    {"31", {604, 685, 70, 193}, Style::Knob, "Resonance"},
    {"29", {676, 757, 62, 63}, Style::Switch, "24 dB"},
    {"28", {536, 889, 202, 67}, Style::Choices, "Filter Type", filters},
    {"32", {872, 449, 68, 65}, Style::Switch, "On"},
    {"33", {750, 529, 190, 66}, Style::Choices, "LFO Shape", waveShapes},
    {"34", {750, 607, 67, 174}, Style::Mod, "Rate"},
    {"35", {822, 612, 58, 64}, Style::Switch, "Sync"},
    {"36", {822, 680, 118, 65}, Style::Field, "Period"},
    {"37", {749, 787, 45, 195}, Style::Mod, "Pitch"},
    {"38", {796, 787, 46, 195}, Style::Mod, "Volume"},
    {"39", {844, 787, 47, 195}, Style::Mod, "Pan"},
    {"40", {893, 787, 47, 195}, Style::Mod, "Filter"},
};

inline double filterAt(const DevicePanelData &data, double position, double rate) noexcept {
    if (value(data, "27", 1.) < .5) return .73;
    const double frequency = 20. * std::pow(std::min(20000., rate * .49) / 20., position);
    const double cutoff = std::min(30. + 21970. * value(data, "30", 1.), rate * .45);
    const double resonance = value(data, "31");
    const double damping = 1. / (.7071067811865476 + resonance * resonance * 9.292893218813452);
    const double frequencyRatio = std::tan(juce::MathConstants<double>::pi * frequency / rate) /
                                  std::tan(juce::MathConstants<double>::pi * cutoff / rate);
    const double square = frequencyRatio * frequencyRatio;
    const double denominator = std::hypot(1. - square, frequencyRatio * damping);
    const auto type = static_cast<int>(std::lround(value(data, "28") * 3.));
    const double numerator = type == 0 ? 1. : type == 1 ? square : type == 2 ? frequencyRatio
                                                                             : std::abs(1. - square);
    const auto stages = value(data, "29", 1.) >= .5 ? 2. : 1.;
    const auto decibels = stages * 20. * std::log10(std::max(1.e-6, numerator / denominator));
    return std::clamp(.73 + decibels / 48., 0., 1.);
}

inline std::uint32_t tint(std::string_view id, const DevicePanelData &, const Selection &) noexcept {
    return id.size() == 2 && id >= "32" && id <= "40" ? sample_graphics::modulationTint : 0;
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &data,
                     const Selection &, const engine::Snapshot *snapshot) {
    using namespace sample_graphics;
    const auto envelopeShape = envelope(data, "21", "22", "23", "24");
    title(graphics, subArea(area, {6, 2, 290, 94}), "SOUND");
    title(graphics, subArea(area, {328, 2, 211, 94}), "ENVELOPE");
    title(graphics, subArea(area, {563, 2, 211, 94}), "FILTER");
    title(graphics, subArea(area, {806, 2, 125, 94}), "LFO");
    drawGraph(graphics, subArea(area, {328, 127, 218, 273}), orange,
              [&](double position) { return envelopeAt(envelopeShape, position); });
    const double rate = snapshot ? std::clamp(static_cast<double>(snapshot->sampleRate), 8000., 768000.) : 48000.;
    drawGraph(graphics, subArea(area, {563, 127, 218, 273}), orange,
              [&](double position) { return filterAt(data, position, rate); });
    graphics.setColour(edge);
    for (const int division : {317, 551, 792}) {
        const float x = subArea(area, {division, 0, 0, 0}).getX();
        graphics.drawVerticalLine(juce::roundToInt(x), area.getY(), area.getBottom());
    }
}
} // namespace oneshot_card

inline constexpr Profile oneShot{
    .uid = "org.adidaw.builtin.oneshot",
    .face = {.width = 449, .controls = oneshot_card::face, .sample = {24, 24, 947, 453},
             .meter = {945, 532, 33, 402}},
    .opened = {.width = 700, .controls = oneshot_card::opened, .sample = {15, 99, 926, 327},
               .meter = {950, 496, 29, 453}, .complete = true, .decoration = {15, 449, 925, 531}},
    .signal = Signal::None,
    .decorate = oneshot_card::decorate,
    .tint = oneshot_card::tint,
};
} // namespace adi::ui::builtin_card
