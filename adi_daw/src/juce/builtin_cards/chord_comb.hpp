// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sample_graphics.hpp"

#include <complex>
#include <numbers>

namespace adi::ui::builtin_card {
namespace chord_comb_card {

// Both native and Pd Chord Comb presets transpose these six notes in semitones.
inline constexpr std::array baseNotes{45, 48, 52, 57, 60, 64};
inline constexpr std::array<std::string_view, 8> chords{"Am", "Bbm", "Bm", "Cm", "C#m", "Dm", "Ebm", "Em"};
inline constexpr std::array<std::string_view, 2> waves{"Saw", "Square"};

inline constexpr Control face[]{
    {"1", {25, 83, 465, 310}, Style::Choices, "Chord", chords, -1, 4},
    {"3", {57, 639, 180, 331}, Style::Main, "Decay"},
    {"4", {244, 670, 103, 277}, Style::Knob, "Color"},
    {"5", {348, 670, 109, 277}, Style::Knob, "Dry / Wet"},
    {"6", {463, 670, 109, 277}, Style::Knob, "Output"},
    {"2", {583, 737, 234, 98}, Style::Choices, "Wave", waves},
};

inline std::array<int, baseNotes.size()> notes(const DevicePanelData &data) noexcept {
    const auto state = static_cast<int>(std::lround(std::clamp(value(data, "1"), 0., 1.) * 7.));
    auto pitches = baseNotes;
    for (auto &note : pitches) note += state;
    return pitches;
}

inline juce::String controlText(std::string_view id, const DevicePanelData &data, const Selection &) {
    if (id == "4" || id == "5") return sample_graphics::percentage(value(data, id));
    return {};
}

struct Resonator {
    double delay = 0., allpass = 0., feedback = 0.;
};

inline void curveSamples(const DevicePanelData &data, const Selection &, double rate, std::span<float> result) noexcept {
    using Complex = std::complex<double>;
    const double sampleRate = std::clamp(rate, 44100., 768000.);
    const double decay = .05 * std::pow(400., value(data, "3", .5));
    const double colourPole = value(data, "4") * .5;
    const double wet = value(data, "5", 1.);
    const double output = -60. + 72. * value(data, "6", 5. / 6.);
    const bool squareWave = value(data, "2") >= .5;
    const auto pitches = notes(data);

    // Transfer function of the delay, fractional allpass and colour pole used
    // by Chord Comb. Evaluate the settled recurrence without running audio.
    std::array<Resonator, baseNotes.size()> chordVoices;
    for (std::size_t voice = 0; voice < chordVoices.size(); ++voice) {
        const double fundamental = 440. * std::exp2(static_cast<double>(pitches[voice] - 69) / 12.);
        const double angle = 2. * std::numbers::pi * fundamental / sampleRate;
        const double period = sampleRate / fundamental / (squareWave ? 2. : 1.);
        const double phaseDelay = std::atan2(colourPole * std::sin(angle), 1. - colourPole * std::cos(angle)) / angle;
        const double delay = period - phaseDelay;
        const double frames = std::floor(delay - .5);
        const double fraction = delay - frames;
        const double allpass = std::sin(angle * (1. - fraction) / 2.) / std::sin(angle * (1. + fraction) / 2.);
        const double feedback = (squareWave ? -1. : 1.) * std::pow(10., -3. * period / (sampleRate * decay));
        chordVoices[voice] = {frames, allpass, feedback};
    }
    const auto level = [&](double position) {
        const double hz = 20. * std::pow(1000., position);
        const double angle = 2. * std::numbers::pi * hz / sampleRate;
        const Complex unitDelay = std::polar(1., -angle);
        const Complex lowPass = (1. - colourPole) / (1. - colourPole * unitDelay);
        Complex sum{};
        for (const auto &resonator : chordVoices) {
            const Complex fractional = (resonator.allpass + unitDelay) / (1. + resonator.allpass * unitDelay);
            const Complex loop = resonator.feedback * std::polar(1., -angle * resonator.delay) * fractional * lowPass;
            sum += (1. - std::abs(resonator.feedback)) / (1. - loop);
        }
        sum /= static_cast<double>(chordVoices.size());
        const double magnitude = std::abs(1. - wet + wet * sum);
        const double db = 20. * std::log10(std::max(1.e-6, magnitude)) + output;
        return std::clamp((db + 60.) / 72., 0., 1.);
    };
    const double intervals = static_cast<double>(std::max<std::size_t>(result.size(), 2) - 1);
    for (std::size_t i = 0; i < result.size(); ++i) {
        const double center = static_cast<double>(i);
        const double peak = std::max({level(center / intervals),
                                      level(std::max(0., center - .33) / intervals),
                                      level(std::min(intervals, center + .33) / intervals)});
        result[i] = static_cast<float>(peak);
    }
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &data,
                     const Selection &, const engine::Snapshot *) {
    using namespace sample_graphics;
    static constexpr std::array<const char *, 12> names{
        "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    const auto pitches = notes(data);
    juce::String text;
    for (const auto pitch : pitches) {
        if (text.isNotEmpty()) text += "  ";
        text += juce::String(names[static_cast<std::size_t>(pitch % 12)]) + juce::String(pitch / 12 - 1);
    }
    title(graphics, subArea(area, {0, 0, 473, 65}), "CHORD");
    title(graphics, subArea(area, {0, 405, 178, 61}), "ITS SIX NOTES");
    title(graphics, subArea(area, {180, 405, 293, 61}), text);
    title(graphics, subArea(area, {579, 675, 201, 58}), "WAVE");
    keyboard(graphics, subArea(area, {0, 476, 473, 115}), 36, 4, pitches);
    graphics.setColour(edge);
    graphics.drawHorizontalLine(juce::roundToInt(subArea(area, {0, 626, 0, 0}).getY()), area.getX(), area.getRight());
}
} // namespace chord_comb_card

inline constexpr Profile chordComb{
    .uid = "org.adidaw.builtin.chord-comb",
    .face = {.width = 501, .controls = chord_comb_card::face, .graph = {519, 30, 460, 554},
             .meter = {24, 671, 35, 283}, .complete = true, .decoration = {25, 24, 954, 942}},
    .signal = Signal::Spectrum,
    .decorate = chord_comb_card::decorate,
    .sliderText = chord_comb_card::controlText,
    .curveSamples = chord_comb_card::curveSamples,
};
} // namespace adi::ui::builtin_card
