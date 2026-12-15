// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace adi::ui::builtin_card {
namespace overdrive_card {

inline constexpr double plotLowHz = 20., plotRange = 1000.;
inline constexpr double centreLowHz = 50., centreRange = 18500. / centreLowHz;
inline constexpr double bandwidthLowOct = .1, bandwidthRange = 9. / bandwidthLowOct;

inline constexpr std::array controls{
    Control{"3", {139, 51, 455, 439}, Style::Main, "Drive"},
    Control{"4", {590, 67, 187, 212}, Style::Knob, "Tone"},
    Control{"5", {784, 67, 199, 212}, Style::Knob, "Dynamics"},
    Control{"6", {658, 288, 252, 225}, Style::Knob, "Dry / Wet"},
    Control{"1", {64, 559, 317, 54}, Style::Field, "Frequency"},
    Control{"2", {398, 559, 313, 54}, Style::Field, "Bandwidth"},
};

inline double centre(const DevicePanelData &data) noexcept {
    return centreLowHz * std::pow(centreRange, value(data, "1", std::log(1000. / centreLowHz) / std::log(centreRange)));
}

inline void samples(const DevicePanelData &data, const Selection &, double sampleRate,
                    std::span<float> output) noexcept {
    if (!std::isfinite(sampleRate) || sampleRate < 8000.) sampleRate = 48000.;
    const auto radiansPerHz = 2. * std::numbers::pi / sampleRate;
    const auto wCentre = radiansPerHz * std::min(centre(data), sampleRate * .45);
    const auto bandwidth = bandwidthLowOct * std::pow(bandwidthRange, value(data, "2",
        std::log(3. / bandwidthLowOct) / std::log(bandwidthRange)));
    const auto alpha = std::sin(wCentre) * std::sinh(std::log(2.) * bandwidth * .5);
    const auto cosCentre = std::cos(wCentre);
    const auto intervals = static_cast<double>(output.size() > 1 ? output.size() - 1 : 1);
    for (std::size_t index = 0; index < output.size(); ++index) {
        const auto frequency = plotLowHz * std::pow(plotRange, static_cast<double>(index) / intervals);
        const auto w = radiansPerHz * std::min(frequency, sampleRate * .499);
        // Magnitude of the pre-shaper bandpass in dsp::Overdrive at this frequency.
        const auto skew = (std::cos(w) - cosCentre) / (alpha * std::sin(w));
        const auto decibels = -10. * std::log10(1. + skew * skew);
        output[index] = static_cast<float>(std::clamp((decibels + 36.) / 44., 0., 1.));
    }
}

inline std::size_t handles(const DevicePanelData &data, const Selection &,
                           std::span<Handle> result) noexcept {
    if (result.empty()) return 0;
    const auto x = std::log(centre(data) / plotLowHz) / std::log(plotRange);
    result.front() = {.x = static_cast<float>(x), .y = 36.f / 44.f,
                      .xParameter = "1", .yParameter = "2", .relativeY = true};
    return 1;
}

inline double dragValue(std::string_view id, const DevicePanelData &, const Selection &,
                        double position) noexcept {
    if (id != "1") return position;
    const auto frequency = plotLowHz * std::pow(plotRange, position);
    return std::clamp(std::log(frequency / centreLowHz) / std::log(centreRange), 0., 1.);
}

} // namespace overdrive_card

inline constexpr Profile overdrive{
    .uid = "org.adidaw.builtin.overdrive",
    .face = {.width = 251, .controls = overdrive_card::controls,
             .graph = {50, 552, 900, 409}, .meter = {55, 72, 38, 397}, .complete = true},
    .handles = overdrive_card::handles,
    .dragValue = overdrive_card::dragValue,
    .curveSamples = overdrive_card::samples,
};

} // namespace adi::ui::builtin_card
