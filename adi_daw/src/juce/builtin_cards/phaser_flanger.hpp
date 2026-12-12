// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>

namespace adi::ui::builtin_card {

inline constexpr std::string_view phaserStereoChoices[]{"Phase", "Spin"};
inline constexpr Control phaserFlangerControls[] = {
    {"3", {84, 62, 192, 428}, Style::Main},
    {"19", {304, 126, 121, 302}, Style::Mod, "Amount"},
    {"8", {430, 126, 121, 302}, Style::Mod, "Rate"},
    {"20", {558, 131, 121, 295}, Style::Knob, "Feedback"},
    {"2", {687, 144, 115, 271}, Style::Knob, "Notches"},
    {"30", {817, 122, 148, 311}, Style::Knob, "Dry / Wet"},
    {"1", {294, 499, 441, 73}, Style::Choices},
    {"11", {753, 499, 223, 73}, Style::Choices, {}, phaserStereoChoices},
    {"10", {636, 607, 340, 67}, Style::Menu, "Wave"},
    {"4", {630, 726, 92, 238}, Style::Knob, "Spread"},
    {"12", {725, 726, 93, 238}, Style::Mod},
    {"23", {818, 726, 80, 238}, Style::Mod, "Env"},
    {"29", {899, 726, 87, 238}, Style::Knob, "Warmth"},
};

inline constexpr Control phaserFlangerOpened[] = {
    {"1", {20, 20, 250, 70}, Style::Choices},
    {"11", {290, 20, 180, 70}, Style::Choices, {}, phaserStereoChoices},
    {"10", {490, 20, 200, 70}, Style::Menu, "Wave"},
    {"26", {710, 40, 100, 55}, Style::Switch, "Safe Bass"},
    {"27", {820, 20, 160, 180}, Style::Knob, "Safe Bass"},
    {"3", {20, 220, 180, 200}, Style::Main},
    {"2", {210, 220, 120, 200}, Style::Knob, "Notches"},
    {"4", {340, 220, 120, 200}, Style::Knob, "Spread"},
    {"5", {470, 220, 120, 200}, Style::Knob, "Blend"},
    {"19", {600, 220, 120, 200}, Style::Mod, "Amount"},
    {"20", {730, 220, 120, 200}, Style::Knob, "Feedback"},
    {"21", {860, 250, 120, 60}, Style::Switch, "Invert"},
    {"8", {20, 440, 150, 200}, Style::Mod, "Rate"},
    {"7", {180, 470, 100, 60}, Style::Switch, "Sync"},
    {"lfo1-offset", {300, 440, 150, 200}, Style::Mod, "Offset"},
    {"12", {470, 440, 150, 200}, Style::Mod, "Phase / Spin"},
    {"14", {640, 440, 150, 200}, Style::Mod, "Duty"},
    {"29", {810, 440, 150, 200}, Style::Knob, "Warmth"},
    {"15", {20, 660, 150, 200}, Style::Mod, "LFO 2 Mix"},
    {"lfo2-rate", {190, 660, 150, 200}, Style::Mod, "LFO 2 Rate"},
    {"16", {360, 690, 100, 60}, Style::Switch, "Sync 2"},
    {"23", {480, 660, 140, 200}, Style::Mod, "Env"},
    {"22", {640, 690, 100, 60}, Style::Switch, "Env Fol"},
    {"24", {750, 660, 110, 200}, Style::Mod, "Attack"},
    {"25", {870, 660, 110, 200}, Style::Mod, "Release"},
    {"28", {20, 880, 150, 110}, Style::Knob, "Output"},
    {"30", {190, 880, 150, 110}, Style::Knob, "Dry / Wet"},
};

inline int phaserMode(const DevicePanelData &data) noexcept {
    return static_cast<int>(std::round(2. * value(data, "1")));
}

inline std::string_view phaserControl(std::string_view id, const DevicePanelData &data,
                                      const Selection &) noexcept {
    if (id == "3" && phaserMode(data) != 0) return "6";
    if (id == "8" && value(data, "7") >= .5) return "9";
    if (id == "12" && value(data, "11") >= .5) return "13";
    if (id == "lfo2-rate") return value(data, "16") >= .5 ? "18" : "17";
    if (id == "lfo1-offset") return "31";
    return id;
}

inline bool phaserControlEnabled(std::string_view id, const DevicePanelData &data,
                                 const Selection &) noexcept {
    if (id == "2") return phaserMode(data) == 0;
    if (id == "4" || id == "5") return phaserMode(data) == 0;
    if (id == "20" || id == "21") return phaserMode(data) != 2;
    if (id == "23") return value(data, "22", 1.) >= .5;
    if (id == "12") {
        const bool spin = value(data, "11") >= .5;
        const int wave = static_cast<int>(std::round(9. * value(data, "10")));
        return !spin || wave < 8;
    }
    return true;
}

inline std::uint32_t phaserTint(std::string_view id, const DevicePanelData &, const Selection &) noexcept {
    return id == "10" || id == "11" ? look::value.getARGB() : 0;
}

// The frozen small-signal response at the centre of the modulation range.
// The live signal behind it comes from the card's broker tap.
inline void phaserResponse(const DevicePanelData &data, const Selection &, double sampleRate,
                           std::span<float> response) noexcept {
    constexpr double tau = 2. * std::numbers::pi;
    using Complex = std::complex<double>;
    struct AllPass { double b0 = 1., b1 = 0.; };
    if (response.empty()) return;
    const double rate = std::isfinite(sampleRate) && sampleRate >= 100. ? sampleRate : 48000.;
    const int mode = phaserMode(data);
    const auto stages = static_cast<int>(std::clamp(std::round(1. + 41. * value(data, "2", 1. / 41.)), 1., 42.));
    const double centre = std::clamp(70. * std::pow(18500. / 70.,
        value(data, "3", std::log(400. / 70.) / std::log(18500. / 70.))), 20., 18000.);
    const double spread = value(data, "4", .3515625);
    const double quality = .5 + 4. * spread;
    std::array<AllPass, 42> filters{};
    if (mode == 0) {
        for (int stage = 0; stage < stages; ++stage) {
            const double offset = static_cast<double>(stage) - static_cast<double>(stages - 1) * .5;
            const double hz = std::clamp(centre * std::exp2(offset * spread), 5., .45 * rate);
            const double omega = tau * hz / rate;
            const double alpha = std::sin(omega) / (2. * quality);
            filters[static_cast<std::size_t>(stage)] = {(1. - alpha) / (1. + alpha),
                                                        -2. * std::cos(omega) / (1. + alpha)};
        }
    }
    const double time = .1 * std::pow(1000., value(data, "6", std::log(25.) / std::log(1000.)));
    const double amount = value(data, "19", .75);
    const double delay = std::clamp(time * (mode == 1 ? 1. - .45 * amount : 1.) * rate / 1000.,
                                    1., .3 * rate + 2.);
    const double whole = std::floor(delay);
    const double fraction = delay - whole;
    const double fb = mode == 2 ? 0. : .99 * value(data, "20") * (value(data, "21") >= .5 ? -1. : 1.);
    const double mix = value(data, "30", 1.);
    const double warmth = value(data, "29");
    const double dbGain = std::clamp(-60. + 66. * value(data, "28", 60. / 66.), -60., 12.);
    const double bassHz = 5. * std::pow(600., value(data, "27", std::log(16.) / std::log(600.)));
    const double bassPole = value(data, "26") >= .5 ? std::exp(-tau * bassHz / rate) : 0.;
    const double warmPole = warmth > 0. ? std::exp(-tau * (18000. - 15000. * warmth) / rate) : 0.;
    const auto count = static_cast<double>(std::max<std::size_t>(1, response.size() - 1));
    for (std::size_t pixel = 0; pixel < response.size(); ++pixel) {
        const double hz = std::min(20. * std::pow(1000., static_cast<double>(pixel) / count), .49 * rate);
        const double angle = -tau * hz / rate;
        const Complex z = std::polar(1., angle);
        Complex path = 1.;
        if (mode == 0) {
            const Complex z2 = z * z;
            for (int stage = 0; stage < stages; ++stage) {
                const auto [b0, b1] = filters[static_cast<std::size_t>(stage)];
                path *= (b0 + b1 * z + z2) / (1. + b1 * z + b0 * z2);
            }
        } else {
            path = std::polar(1., angle * whole) * (1. - fraction + fraction * z);
        }
        Complex wet = path / (1. - fb * path);
        if (mode == 0) wet = .5 * (1. + wet);
        if (warmth > 0.) wet *= (1. - warmPole) / (1. - warmPole * z);
        if (bassPole > 0.) {
            const Complex bass = (1. - bassPole) / (1. - bassPole * z);
            wet = wet * (1. - bass) + bass;
        }
        const double amplitude = std::max(1.e-9, std::abs(1. - mix + mix * wet));
        response[pixel] = static_cast<float>(std::clamp((20. * std::log10(amplitude) + dbGain + 30.) / 36., 0., 1.));
    }
}

inline constexpr Profile phaserFlanger{
    .uid = "org.adidaw.builtin.phaser-flanger",
    .face = {.width = 465, .controls = phaserFlangerControls, .graph = {24, 607, 592, 349},
             .meter = {26, 73, 28, 402}},
    .opened = {.width = 1000, .controls = phaserFlangerOpened, .complete = true},
    .resolve = phaserControl,
    .enabled = phaserControlEnabled,
    .tint = phaserTint,
    .curveSamples = phaserResponse,
};

} // namespace adi::ui::builtin_card
