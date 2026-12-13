// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/dsp/redux.hpp"
#include "../ui_builtin_cards.hpp"
#include "sample_graphics.hpp"
#include <cmath>

namespace adi::ui::builtin_card {
namespace redux_card {

inline constexpr std::array controls{
    Control{"1", {174, 64, 372, 363}, Style::Main, "Rate"},
    Control{"3", {563, 64, 372, 363}, Style::Main, "Bits"},
    Control{"2", {43, 493, 223, 236}, Style::Knob, "Jitter"},
    Control{"4", {274, 493, 212, 236}, Style::Knob, "Shape"},
    Control{"7", {489, 493, 213, 236}, Style::Knob, "Octave"},
    Control{"9", {706, 493, 250, 236}, Style::Knob, "Dry / Wet"},
    Control{"5", {50, 804, 280, 83}, Style::Switch, "Pre"},
    Control{"6", {354, 804, 280, 83}, Style::Switch, "Post"},
    Control{"8", {658, 804, 297, 83}, Style::Switch, "DC Shift"},
};

inline double rateHz(const DevicePanelData &data) noexcept {
    const double u = std::clamp(value(data, "1", 1.), 0., 1.);
    return dsp::Redux::kRateMinHz *
           std::pow(dsp::Redux::kRateOffValue / dsp::Redux::kRateMinHz, u);
}

inline double bitsValue(const DevicePanelData &data) noexcept {
    const double u = std::clamp(value(data, "3", 1.), 0., 1.);
    return dsp::Redux::kBitsMin +
           (dsp::Redux::kBitsOffValue - dsp::Redux::kBitsMin) * u;
}

inline bool enabled(std::string_view id, const DevicePanelData &data, const Selection &) noexcept {
    const bool rateActive = !dsp::Redux::isRateOff(rateHz(data));
    const bool bitsActive = !dsp::Redux::isBitsOff(bitsValue(data));
    if (id == "2" || id == "5" || id == "6") return rateActive;
    if (id == "7") return rateActive && value(data, "6") >= .5;
    if (id == "4" || id == "8") return bitsActive;
    return true;
}

inline juce::String sliderText(std::string_view id, const DevicePanelData &data, const Selection &) {
    if (id == "1") {
        const double hz = rateHz(data);
        if (dsp::Redux::isRateOff(hz)) return "Off";
        const double active = dsp::Redux::activeRateHz(hz);
        if (active >= 999.95) return juce::String(active / 1000., 2) + " kHz";
        return juce::String(active, 1) + " Hz";
    }
    if (id == "3") {
        const double bits = bitsValue(data);
        if (dsp::Redux::isBitsOff(bits)) return "Off";
        return juce::String(dsp::Redux::activeBits(bits), 1) + " bits";
    }
    return {};
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &,
                     const Selection &, const engine::Snapshot *) {
    sample_graphics::title(graphics, area, "FILTER");
}

} // namespace redux_card

inline constexpr Profile redux{
    .uid = "org.adidaw.builtin.redux",
    .face = {.width = 228, .controls = redux_card::controls,
             .meter = {49, 73, 40, 362}, .complete = true, .decoration = {50, 748, 350, 49}},
    .signal = Signal::None,
    .decorate = redux_card::decorate,
    .enabled = redux_card::enabled,
    .sliderText = redux_card::sliderText,
};

} // namespace adi::ui::builtin_card
