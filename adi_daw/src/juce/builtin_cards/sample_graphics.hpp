// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "juce/ui_builtin_cards.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace adi::ui::builtin_card::sample_graphics {

inline const auto orange = juce::Colour(0xffffaa38);
inline const auto edge = juce::Colour(0xff32343a);
inline const auto screen = juce::Colour(0xff15161a);
inline const auto caption = juce::Colour(0xffa1a8b4);
inline constexpr std::uint32_t modulationTint = 0xff4dbfe3;

inline juce::String percentage(double fraction) {
    return juce::String(juce::roundToInt(100. * fraction)) + " %";
}

inline void title(juce::Graphics &graphics, juce::Rectangle<float> area, juce::String text) {
    graphics.setColour(caption);
    graphics.setFont(juce::FontOptions(9.f));
    graphics.drawFittedText(text, area.toNearestInt(), juce::Justification::centredLeft, 1);
}

// An envelope display uses logarithmic time shares. That keeps the default
// sub-millisecond attack visible beside releases measured in seconds.
inline std::array<double, 4> envelope(const DevicePanelData &data, std::string_view attackId,
                                      std::string_view decayId, std::string_view sustainId,
                                      std::string_view releaseId) noexcept {
    const double attack = std::log1p(.1 + 19999.9 * value(data, attackId));
    const double decay = std::log1p(1. + 59999. * value(data, decayId));
    const double sustain = std::pow(10., (-70. + 70. * value(data, sustainId)) / 20.);
    const double release = std::log1p(1. + 59999. * value(data, releaseId));
    const double span = attack + decay + release + 12.;
    const double attackEdge = (attack + .9) / span;
    const double decayEdge = attackEdge + (decay + 1.) / span;
    const double releaseEdge = std::clamp(1. - (release + 1.) / span, decayEdge, 1.);
    return {attackEdge, decayEdge, releaseEdge, sustain};
}

inline double envelopeAt(const std::array<double, 4> &points, double position) noexcept {
    if (position <= points[0]) return position / points[0];
    if (position <= points[1])
        return 1. + (points[3] - 1.) * (position - points[0]) / (points[1] - points[0]);
    if (position <= points[2]) return points[3];
    return points[3] * (1. - position) / (1. - points[2]);
}

// Twelve semitones starting on C in each octave. Black keys are drawn over
// the white keys, so both the sample map and the chord can light real notes.
inline void keyboard(juce::Graphics &graphics, juce::Rectangle<float> area,
                     int firstNote, int octaves, std::span<const int> notes = {}) {
    constexpr std::array whiteSteps{0, 2, 4, 5, 7, 9, 11};
    constexpr std::array blackSteps{1, 3, -1, 6, 8, 10, -1};
    const int finalOctave = firstNote + 12 * (octaves - 1);
    const auto lastWhiteCount = static_cast<int>(std::count_if(whiteSteps.begin(), whiteSteps.end(),
        [finalOctave](int step) { return finalOctave + step <= 127; }));
    const float whiteWidth = area.getWidth() / static_cast<float>(7 * (octaves - 1) + lastWhiteCount);
    const auto lit = [notes](int note) {
        return std::find(notes.begin(), notes.end(), note) != notes.end();
    };
    for (int octave = 0; octave < octaves; ++octave)
        for (std::size_t step = 0; step < whiteSteps.size(); ++step) {
            const auto note = firstNote + 12 * octave + whiteSteps[step];
            if (note > 127) continue;
            const float left = area.getX() + whiteWidth * static_cast<float>(octave * 7 + static_cast<int>(step));
            graphics.setColour(lit(note) ? orange : juce::Colour(0xffd8dbe0));
            graphics.fillRoundedRectangle(left, area.getY(), std::max(.75f, whiteWidth - .65f), area.getHeight(), 1.f);
        }
    for (int octave = 0; octave < octaves; ++octave)
        for (std::size_t step = 0; step < blackSteps.size(); ++step) {
            if (blackSteps[step] < 0) continue;
            const auto note = firstNote + 12 * octave + blackSteps[step];
            if (note > 127) continue;
            const float left = area.getX() + whiteWidth * (static_cast<float>(octave * 7 + static_cast<int>(step)) + .68f);
            graphics.setColour(lit(note) ? orange : screen);
            graphics.fillRoundedRectangle(left, area.getY(), whiteWidth * .58f, area.getHeight() * .6f, 1.f);
        }
}

template <typename Ordinate>
inline void drawGraph(juce::Graphics &graphics, juce::Rectangle<float> area, juce::Colour colour,
                      Ordinate ordinate) {
    graphics.setColour(screen);
    graphics.fillRoundedRectangle(area, 3.f);
    const auto plot = area.reduced(3.f);
    graphics.setColour(edge.withAlpha(.55f));
    for (int division = 1; division < 5; ++division) {
        const float x = plot.getX() + plot.getWidth() * static_cast<float>(division) / 5.f;
        graphics.drawVerticalLine(juce::roundToInt(x), plot.getY(), plot.getBottom());
    }
    for (int division = 1; division < 3; ++division) {
        const float y = plot.getY() + plot.getHeight() * static_cast<float>(division) / 3.f;
        graphics.drawHorizontalLine(juce::roundToInt(y), plot.getX(), plot.getRight());
    }
    juce::Path curve;
    const int segments = std::max(1, juce::roundToInt(plot.getWidth()));
    for (int segment = 0; segment <= segments; ++segment) {
        const double position = static_cast<double>(segment) / static_cast<double>(segments);
        const float x = plot.getX() + plot.getWidth() * static_cast<float>(position);
        const float y = plot.getBottom() - plot.getHeight() * static_cast<float>(ordinate(position));
        if (segment == 0) curve.startNewSubPath(x, y);
        else curve.lineTo(x, y);
    }
    auto fill = curve;
    fill.lineTo(plot.getBottomRight());
    fill.lineTo(plot.getBottomLeft());
    fill.closeSubPath();
    graphics.setGradientFill(juce::ColourGradient(colour.withAlpha(.3f), plot.getTopLeft(),
                                                   colour.withAlpha(.03f), plot.getBottomLeft(), false));
    graphics.fillPath(fill);
    graphics.setColour(colour);
    graphics.strokePath(curve, juce::PathStrokeType(1.25f));
}

inline juce::Rectangle<float> subArea(juce::Rectangle<float> body, Area part) noexcept {
    return {body.getX() + body.getWidth() * static_cast<float>(part.x) / 1000.f,
            body.getY() + body.getHeight() * static_cast<float>(part.y) / 1000.f,
            body.getWidth() * static_cast<float>(part.w) / 1000.f,
            body.getHeight() * static_cast<float>(part.h) / 1000.f};
}

} // namespace adi::ui::builtin_card::sample_graphics
