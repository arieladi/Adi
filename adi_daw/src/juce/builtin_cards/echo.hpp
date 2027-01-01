// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "sample_graphics.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace adi::ui::builtin_card {
namespace echo_card {

inline constexpr std::array<std::string_view, 4> timeModes{"Notes", "Trip.", "Dot.", "16th"};
inline constexpr std::array<std::string_view, 3> stereoModes{"Stereo", "Ping Pong", "Mid / Side"};
inline constexpr std::array<std::string_view, 6> waveforms{"Sine", "Tri", "Saw Up", "Saw Dn", "Square", "Noise"};
inline constexpr std::uint32_t modulationBlue = 0xff4dbfe3;

inline constexpr std::array controls{
    Control{"left-time", {62, 52, 118, 288}, Style::Main, "Time L"},
    Control{"10", {181, 194, 51, 55}, Style::Switch, "Link"},
    Control{"right-time", {233, 52, 118, 288}, Style::Main, "Time R"},
    Control{"8", {49, 361, 151, 52}, Style::Choices, "", timeModes},
    Control{"9", {212, 361, 151, 52}, Style::Choices, "", timeModes},
    Control{"4", {49, 425, 65, 48}, Style::Switch, "Sync"},
    Control{"11", {118, 425, 82, 48}, Style::Field, "Offset"},
    Control{"5", {212, 425, 65, 48}, Style::Switch, "Sync"},
    Control{"12", {281, 425, 82, 48}, Style::Field, "Offset"},
    Control{"1", {49, 494, 314, 55}, Style::Choices, "", stereoModes},
    Control{"17", {690, 417, 55, 48}, Style::Switch, "On"},
    Control{"18", {397, 458, 79, 156}, Style::Mod, "HP"},
    Control{"19", {476, 477, 58, 132}, Style::Mod, "HP Res"},
    Control{"20", {594, 458, 79, 156}, Style::Mod, "LP"},
    Control{"21", {673, 477, 72, 132}, Style::Mod, "LP Res"},
    Control{"15", {761, 48, 105, 232}, Style::Main, "Feedback"},
    Control{"13", {881, 63, 101, 209}, Style::Knob, "Input"},
    Control{"16", {772, 288, 92, 52}, Style::Switch, "Invert"},
    Control{"14", {876, 288, 99, 52}, Style::Switch, "Distort"},
    Control{"44", {766, 390, 73, 153}, Style::Knob, "Amount"},
    Control{"46", {840, 390, 73, 153}, Style::Knob, "Decay"},
    Control{"47", {914, 390, 73, 153}, Style::Knob, "Width"},
    Control{"45", {766, 550, 221, 55}, Style::Choices},
    Control{"22", {106, 640, 321, 60}, Style::Choices, "", waveforms},
    Control{"mod-rate", {16, 719, 80, 164}, Style::Mod, "Rate"},
    Control{"26", {96, 719, 82, 164}, Style::Mod, "Phase"},
    Control{"27", {178, 719, 82, 164}, Style::Mod, "To Delay"},
    Control{"29", {260, 719, 82, 164}, Style::Mod, "To Filter"},
    Control{"30", {342, 719, 85, 164}, Style::Mod, "Env Mix"},
    Control{"23", {27, 897, 64, 54}, Style::Switch, "Sync"},
    Control{"28", {185, 897, 64, 54}, Style::Switch, "×4"},
    Control{"31", {453, 684, 76, 54}, Style::Switch, "Gate"},
    Control{"34", {538, 684, 76, 54}, Style::Switch, "Ducking"},
    Control{"37", {623, 684, 76, 54}, Style::Switch, "Noise"},
    Control{"40", {708, 684, 76, 54}, Style::Switch, "Wobble"},
    Control{"32", {446, 753, 43, 127}, Style::Knob, "Thresh"},
    Control{"33", {489, 753, 43, 127}, Style::Knob, "Rel"},
    Control{"35", {532, 753, 43, 127}, Style::Knob, "Thresh"},
    Control{"36", {575, 753, 43, 127}, Style::Knob, "Rel"},
    Control{"38", {618, 753, 43, 127}, Style::Knob, "Amt"},
    Control{"39", {661, 753, 43, 127}, Style::Knob, "Morph"},
    Control{"41", {704, 753, 43, 127}, Style::Knob, "Amt"},
    Control{"42", {747, 753, 43, 127}, Style::Knob, "Morph"},
    Control{"43", {454, 897, 85, 54}, Style::Switch, "Repitch"},
    Control{"48", {813, 705, 78, 178}, Style::Knob, "Output"},
    Control{"49", {900, 700, 87, 183}, Style::Main, "Dry / Wet"},
    Control{"50", {810, 897, 177, 54}, Style::Switch, "Equal Loudness"},
};

inline std::string_view resolve(std::string_view id, const DevicePanelData &data,
                                const Selection &) noexcept {
    if (id == "left-time") return value(data, "4") >= .5 ? "6" : "2";
    if (id == "right-time") return value(data, "5") >= .5 ? "7" : "3";
    if (id == "mod-rate") return value(data, "23") >= .5 ? "25" : "24";
    return id;
}

inline constexpr double plotLowHz = 20., plotRange = 1000.;
inline constexpr double highPassLowHz = 20., highPassRange = 500.;
inline constexpr double lowPassLowHz = 100., lowPassRange = 200.;

inline double cutoff(const DevicePanelData &data, bool highPass) noexcept {
    if (highPass) return highPassLowHz * std::pow(highPassRange, value(data, "18", .259));
    return lowPassLowHz * std::pow(lowPassRange, value(data, "20", .904));
}

inline double filterGain(double ratio, double resonance, bool highPass) noexcept {
    const auto real = 1. - ratio * ratio;
    const auto imaginary = ratio / resonance;
    const auto numerator = highPass ? ratio * ratio : 1.;
    return numerator / std::hypot(real, imaginary);
}

inline double curve(const DevicePanelData &data, const Selection &, double x) noexcept {
    if (value(data, "17") < .5) return .75;
    const auto frequency = plotLowHz * std::pow(plotRange, x);
    const auto gain = filterGain(frequency / cutoff(data, true), .5 + 9.5 * value(data, "19"), true)
                    * filterGain(frequency / cutoff(data, false), .5 + 9.5 * value(data, "21"), false);
    return std::clamp((20. * std::log10(gain) + 36.) / 48., 0., 1.);
}

inline void samples(const DevicePanelData &data, const Selection &, double sampleRate,
                    std::span<float> output) noexcept {
    if (value(data, "17") < .5) {
        std::fill(output.begin(), output.end(), .75f);
        return;
    }
    if (!std::isfinite(sampleRate) || sampleRate < 8000.) sampleRate = 48000.;
    const auto radiansPerHz = std::numbers::pi / sampleRate;
    const auto highCorner = std::tan(radiansPerHz * std::min(cutoff(data, true), sampleRate * .45));
    const auto lowCorner = std::tan(radiansPerHz * std::min(cutoff(data, false), sampleRate * .45));
    const auto highResonance = .5 + 9.5 * value(data, "19");
    const auto lowResonance = .5 + 9.5 * value(data, "21");
    const auto intervals = static_cast<double>(output.size() > 1 ? output.size() - 1 : 1);
    for (std::size_t index = 0; index < output.size(); ++index) {
        const auto frequency = plotLowHz * std::pow(plotRange, static_cast<double>(index) / intervals);
        // Prewarp before evaluating the cascaded feedback filters used by dsp::Echo.
        const auto warped = std::tan(radiansPerHz * std::min(frequency, sampleRate * .499));
        const auto gain = filterGain(warped / highCorner, highResonance, true)
                        * filterGain(warped / lowCorner, lowResonance, false);
        output[index] = static_cast<float>(std::clamp((20. * std::log10(gain) + 36.) / 48., 0., 1.));
    }
}

inline std::size_t handles(const DevicePanelData &data, const Selection &selection,
                           std::span<Handle> result) noexcept {
    if (result.size() < 2 || value(data, "17") < .5) return 0;
    const auto highPass = std::log(cutoff(data, true) / plotLowHz) / std::log(plotRange);
    const auto lowPass = std::log(cutoff(data, false) / plotLowHz) / std::log(plotRange);
    result[0] = {.x = static_cast<float>(highPass), .y = static_cast<float>(curve(data, selection, highPass)),
                 .xParameter = "18", .yParameter = "19", .colour = modulationBlue, .relativeY = true};
    result[1] = {.x = static_cast<float>(lowPass), .y = static_cast<float>(curve(data, selection, lowPass)),
                 .xParameter = "20", .yParameter = "21", .colour = modulationBlue, .relativeY = true};
    return 2;
}

inline double dragValue(std::string_view id, const DevicePanelData &, const Selection &,
                        double position) noexcept {
    if (id != "18" && id != "20") return position;
    const auto frequency = plotLowHz * std::pow(plotRange, position);
    const auto lower = id == "18" ? highPassLowHz : lowPassLowHz;
    const auto range = id == "18" ? highPassRange : lowPassRange;
    return std::clamp(std::log(frequency / lower) / std::log(range), 0., 1.);
}

inline std::uint32_t tint(std::string_view id, const DevicePanelData &, const Selection &) noexcept {
    return id == "17" || id == "22" || id == "23" || id == "28" ? modulationBlue : 0;
}

inline bool enabled(std::string_view id, const DevicePanelData &data, const Selection &) noexcept {
    if (id == "right-time" || id == "3" || id == "5" || id == "7" || id == "9")
        return value(data, "10") < .5;
    if (id == "32" || id == "33") return value(data, "31") >= .5;
    if (id == "35" || id == "36") return value(data, "34") >= .5;
    if (id == "38" || id == "39") return value(data, "37") >= .5;
    if (id == "41" || id == "42") return value(data, "40") >= .5;
    return true;
}

inline juce::String controlText(std::string_view id, const DevicePanelData &data, const Selection &) {
    const char *unit = nullptr;
    if (id == "32" || id == "35") unit = " dB";
    if (id == "33" || id == "36") unit = " ms";
    if (id == "38" || id == "39" || id == "41" || id == "42") unit = " %";
    const auto *item = unit ? record(data, id) : nullptr;
    if (!item || item->missing || item->text.empty()) return {};
    const auto number = juce::String(item->text).getDoubleValue();
    return juce::String(juce::roundToInt(number)) + unit;
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &,
                     const Selection &, const engine::Snapshot *) {
    using sample_graphics::subArea;
    using sample_graphics::title;
    title(graphics, subArea(area, {387, 417, 260, 42}), "FEEDBACK FILTER");
    title(graphics, subArea(area, {766, 345, 150, 42}), "REVERB");
    title(graphics, subArea(area, {16, 647, 88, 43}), "MODULATION");
    title(graphics, subArea(area, {453, 635, 192, 44}), "CHARACTER");
    title(graphics, subArea(area, {813, 635, 190, 44}), "OUTPUT");
}

} // namespace echo_card

inline constexpr Profile echo{
    .uid = "org.adidaw.builtin.echo",
    // Sheet 4 approves the full panel. Use it directly until a compact view is drawn.
    .face = {.width = 904, .controls = echo_card::controls,
             .graph = {387, 30, 357, 372}, .meter = {20, 60, 18, 330}, .complete = true,
             .decoration = {0, 0, 1000, 1000}},
    .curve = echo_card::curve,
    .handles = echo_card::handles,
    .resolve = echo_card::resolve,
    .dragValue = echo_card::dragValue,
    .decorate = echo_card::decorate,
    .enabled = echo_card::enabled,
    .tint = echo_card::tint,
    .sliderText = echo_card::controlText,
    .curveSamples = echo_card::samples,
    .curveTint = echo_card::modulationBlue,
};

} // namespace adi::ui::builtin_card
