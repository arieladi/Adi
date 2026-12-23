// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include "adi/dsp/auto_filter.hpp"
#include "adi/dsp/spectrum.hpp"
#include <algorithm>
#include <cmath>

namespace adi::ui::builtin_card {
namespace filter_card {
using Filter = dsp::AutoFilterPath;
inline constexpr std::string_view pages[]{"Envelope","Sidechain"};
inline constexpr Selector tabs[]{{{10,22,226,102},0,pages}};
inline constexpr Area source{10, 248, 226, 92};
inline constexpr std::string_view slopes[]{"12 dB","24 dB"};
inline constexpr std::string_view stereo[]{"Phase","Spin"};
inline constexpr Control controls[]{
    {"24", {10, 167, 226, 324}, Style::Mod, "Envelope"},
    {"25", {10, 502, 112, 261}, Style::Mod, "Attack"},
    {"27", {124, 502, 112, 261}, Style::Mod, "Release"},
    {"26", {10, 782, 110, 91}, Style::Switch, "Hold"},
    {"28", {126, 782, 110, 91}, Style::Switch, "S&H"},
    {"29", {10, 886, 226, 93}, Style::Field, "Interval"},

    {"33", {10, 142, 108, 92}, Style::Switch, "External"},
    {"36", {120, 142, 116, 92}, Style::Switch, "Listen"},
    {"34", {10, 350, 110, 241}, Style::Knob, "Mix"},
    {"35", {126, 350, 110, 241}, Style::Knob, "Gain"},
    {"42", {10, 600, 76, 95}, Style::Switch, "Mono"},
    {"37", {86, 600, 56, 95}, Style::Switch, "EQ"},
    {"38", {142, 600, 94, 95}, Style::Menu, " "},
    {"39", {10, 705, 78, 281}, Style::Knob, "Freq"},
    {"40", {88, 705, 68, 281}, Style::Knob, "Q"},
    {"41", {156, 705, 80, 281}, Style::Knob, "Gain"},

    {"1", {266, 22, 130, 102}, Style::Menu, "Type"},
    {"2", {399, 22, 134, 102}, Style::Choices, {}, slopes},
    {"legacy", {399, 22, 134, 102}, Style::Menu, "Slope"},
    {"9", {536, 22, 114, 102}, Style::Menu, "Circuit"},
    {"3", {266, 560, 121, 303}, Style::Main, "Frequency"},
    {"high", {266, 560, 121, 303}, Style::Main, "High Cut"},
    {"43", {387, 560, 91, 303}, Style::Knob, "Low Cut"},
    {"dualRes", {478, 560, 87, 303}, Style::Knob, "Res"},
    {"6", {266, 560, 121, 303}, Style::Main, "Control"},
    {"7", {266, 560, 121, 303}, Style::Main, "Pitch"},
    {"res", {387, 560, 178, 303}, Style::Knob, "Resonance"},
    {"4", {387, 560, 91, 303}, Style::Knob, "Res"},
    {"8", {387, 560, 91, 303}, Style::Knob, "Formant"},
    {"5", {478, 560, 87, 303}, Style::Knob, "Morph"},
    {"10", {565, 560, 85, 303}, Style::Knob, "Drive"},
    {"30", {266, 886, 79, 93}, Style::Switch, "Clip"},
    {"31", {345, 886, 148, 93}, Style::Field, "Output"},
    {"32", {493, 886, 157, 93}, Style::Field, "Dry/Wet"},

    {"15", {667, 22, 156, 102}, Style::Menu, "LFO"},
    {"13", {823, 22, 166, 102}, Style::Menu, "Mode"},
    {"11", {667, 152, 106, 275}, Style::Mod, "Amount"},
    {"12", {773, 152, 110, 275}, Style::Mod, "Rate"},
    {"14", {773, 152, 110, 275}, Style::Mod, "Beats"},
    {"16", {883, 152, 106, 275}, Style::Mod, "Shape"},
    {"17", {667, 465, 163, 98}, Style::Choices, {}, stereo},
    {"21", {835, 465, 154, 98}, Style::Menu, "Quantize"},
    {"18", {667, 634, 106, 305}, Style::Mod, "Phase"},
    {"19", {667, 634, 106, 305}, Style::Mod, "Spin"},
    {"20", {773, 634, 110, 305}, Style::Mod, "Offset"},
    {"22", {883, 634, 106, 305}, Style::Mod, "Steps"},
    {"23", {883, 634, 106, 305}, Style::Mod, "S&H"},
};
inline int type(const DevicePanelData &d) noexcept {
    const auto *menu = record(d,"1");
    return juce::roundToInt(value(d,"1") * (menu && menu->stepCount == 11 ? 10 : 9));
}
inline bool legacy(const DevicePanelData &d) noexcept {
    const auto *slope = record(d,"2");
    return slope && slope->stepCount == 4;
}
inline juce::String readout(std::string_view id, const DevicePanelData &d, const Selection &) {
    if (id != "12") return {};
    const double rate = .1 * std::pow(600.,value(d,id));
    return juce::String(rate,2) + (value(d,"13") < .16 ? " Hz" : " s");
}
inline std::string_view horizontal(int t) noexcept {
    return t == Filter::DJ ? "6" : t == Filter::Vowel ? "7" : "3";
}
inline std::string_view resolve(std::string_view id, const DevicePanelData &d, const Selection &s) noexcept {
    const bool dual = type(d) == Filter::LowHigh;
    if (id == "43") return dual ? "43" : "";
    if (id == "high") return dual ? "3" : "";
    if (id == "dualRes") return dual ? "4" : "";
    if (dual && (id == "3" || id == "res")) return {};
    if (id.size() == 2 && id >= "33" && s.index[0] == 0) return {};
    if (id.size() == 2 && id >= "24" && id <= "29" && s.index[0] != 0) return {};
    const int t = type(d);
    if (id == "legacy") return legacy(d) ? "2" : "";
    if (id == "2" && legacy(d)) return {};
    const bool extra = t == Filter::MorphFilter || t == Filter::NotchLP || t == Filter::Comb || t == Filter::Vowel;
    if (id == "res") return extra ? "" : "4";
    if (id == "4" && (!extra || t == Filter::Vowel)) return {};
    if ((id == "3" || id == "6" || id == "7") && id != horizontal(t)) return {};
    if (id == "5" && !extra) return {};
    if (id == "8" && t != Filter::Vowel) return {};
    if ((id == "12" || id == "14") && (id == "14") != (value(d,"13") >= .5)) return {};
    if ((id == "18" || id == "19") && (id == "19") != (value(d,"17") >= .5)) return {};
    if ((id == "22" || id == "23") && (id == "23") != (value(d,"21") >= .75)) return {};
    return id;
}
inline bool enabled(std::string_view id, const DevicePanelData &d, const Selection &) noexcept {
    if (id == "2" || id == "legacy") return type(d) <= Filter::MorphFilter || type(d) == Filter::NotchLP || type(d) == Filter::LowHigh;
    if (id == "4" || id == "res") return type(d) != Filter::Resampling;
    if (id == "9" || id == "10") return type(d) <= Filter::MorphFilter || type(d) == Filter::LowHigh;
    if (id == "16" || id == "19") {
        const int wave = juce::roundToInt(value(d,"15") * 7);
        // S&H uses Shape for smoothing. Neither random waveform uses Spin.
        return id == "16" ? wave != 6 : wave < 6;
    }
    if (id == "20") return value(d,"13") >= .5;
    if (id == "22") return value(d,"21") >= .25;
    if (id == "29") return value(d,"28") >= .5;
    if (id == "34" || id == "35") return value(d,"33") >= .5;
    if (id == "38" || id == "39" || id == "40" || id == "41")
        return value(d,"37") >= .5 && (id != "41" || value(d,"38") < .5);
    return true;
}
inline std::size_t handles(const DevicePanelData &d, const Selection &, std::span<Handle> out) noexcept {
    if (out.empty()) return 0;
    const int t = type(d);
    if (t == Filter::LowHigh && out.size() >= 2) {
        const auto resonance = static_cast<float>(value(d,"4"));
        out[0] = {static_cast<float>(value(d,"43")), resonance, "43", "4"};
        out[1] = {static_cast<float>(value(d,"3")), resonance, "3", "4"};
        return 2;
    }
    const auto x = horizontal(t);
    const std::string_view y = t == Filter::Vowel ? "8" : t == Filter::Resampling ? "" : "4";
    out[0] = {static_cast<float>(value(d,x)), static_cast<float>(value(d,y,.5)), x, y};
    return 1;
}
// Measure the unmodulated path, including the selected circuit. Reuse the
// last response on spectrum repaints while the filter settings are steady.
inline void response(const DevicePanelData &d, const Selection &, double rate, std::span<float> out) noexcept {
    if (!(rate >= 8000. && rate <= 384000.)) rate = 48000.;
    // v1 projects retain four slope positions on the wire.
    constexpr double oldSlopes[]{Filter::LegacySix, Filter::Twelve, Filter::TwentyFour, Filter::LegacyFortyEight};
    const double slope = legacy(d) ? oldSlopes[static_cast<std::size_t>(std::round(3 * value(d,"2")))] : value(d,"2");
    const std::array settings{static_cast<double>(type(d)), slope, 20 * std::pow(1000.,value(d,"3")),
        100 * value(d,"4"), 100 * value(d,"5"), 200 * value(d,"6",.5)-100, 48 * value(d,"7",.5)-24,
        4 * value(d,"8"), 3 * value(d,"9"), 100 * value(d,"10"), 20 * std::pow(1000.,value(d,"43")), rate};
    constexpr int n = 4096;
    static thread_local std::array<double,12> previous{};
    static thread_local std::array<float,n/2+1> bins{};
    if (previous != settings) {
        static thread_local dsp::Spectrum fft(n, dsp::Window::Rectangular);
        Filter probe;
        for (int i = 0; i <= Filter::Drive; ++i)
            probe.set(static_cast<Filter::Param>(i), settings[static_cast<std::size_t>(i)]);
        probe.set(Filter::LowCut, settings[10]);
        probe.prepare(rate);
        std::array<float,n> input{1.f}, left{}, right{};
        probe.process(input.data(), input.data(), left.data(), right.data(), input.size());
        fft.analyse(left, bins);
        // Spectrum calibrates a full-scale sine, with single-sided DC/Nyquist.
        bins.front() *= 2;
        bins.back() *= 2;
        previous = settings;
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double hz = 20 * std::pow(1000., static_cast<double>(i) / static_cast<double>(out.size()-1));
        const double bin = std::min(n * hz / rate, n * .5 - 1.e-6);
        const auto k = static_cast<std::size_t>(bin);
        const double mag = std::lerp(bins[k], bins[k+1], bin - static_cast<double>(k)) * (n/2);
        out[i] = static_cast<float>(std::clamp(.7 + std::log10(std::max(1.e-5, mag)) / 3, .02, .98));
    }
}
} // namespace filter_card
inline constexpr Profile autoFilter{
    .uid="org.adidaw.builtin.auto-filter",
    .face={.width=892, .controls=filter_card::controls, .graph={266,146,384,388}, .meter={244,30,14,932},
           .selectors=filter_card::tabs, .complete=true},
    .handles=filter_card::handles, .resolve=filter_card::resolve, .enabled=filter_card::enabled,
    .sliderText=filter_card::readout, .curveSamples=filter_card::response,
};
} // namespace adi::ui::builtin_card
