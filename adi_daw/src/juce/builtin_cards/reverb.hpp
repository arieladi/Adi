// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include <algorithm>
#include <cmath>

namespace adi::ui::builtin_card {
namespace reverb_card {
inline constexpr Control controls[]{
    {"1", {10, 18, 103, 93}, Style::Switch, "Low Cut"},
    {"3", {113, 18, 103, 93}, Style::Switch, "High Cut"},
    {"5", {230, 18, 188, 93}, Style::Switch, "Spin"},
    {"12", {435, 18, 165, 93}, Style::Switch, "Low Shelf"},
    {"9", {600, 18, 165, 93}, Style::Switch, "High Shelf"},
    {"2", {10, 449, 103, 93}, Style::Field, " "},
    {"4", {113, 449, 103, 93}, Style::Field, " "},
    {"7", {224, 449, 100, 93}, Style::Field, " "},
    {"6", {324, 449, 100, 93}, Style::Field, " "},
    {"13", {435, 449, 90, 93}, Style::Field, " "},
    {"14", {525, 449, 75, 93}, Style::Field, " "},
    {"10", {600, 449, 90, 93}, Style::Field, " "},
    {"11", {690, 449, 75, 93}, Style::Field, " "},

    {"28", {10, 571, 139, 99}, Style::Menu, "Quality"},
    {"21", {149, 571, 135, 99}, Style::Menu, "Smooth"},
    {"24", {299, 571, 100, 99}, Style::Switch, "Freeze"},
    {"25", {399, 571, 68, 99}, Style::Switch, "Flat"},
    {"26", {467, 571, 68, 99}, Style::Switch, "Cut"},
    {"17", {545, 571, 100, 99}, Style::Switch, "Chorus"},
    {"19", {645, 571, 120, 99}, Style::Field, "Rate"},
    {"20", {10, 697, 91, 285}, Style::Mod, "Predelay"},
    {"8", {101, 697, 86, 285}, Style::Mod, "Shape"},
    {"22", {187, 697, 92, 285}, Style::Knob, "Size"},
    {"23", {279, 675, 126, 324}, Style::Main, "Decay"},
    {"32", {405, 697, 89, 285}, Style::Knob, "Density"},
    {"16", {494, 697, 82, 285}, Style::Knob, "Scale"},
    {"15", {576, 697, 94, 285}, Style::Knob, "Diffusion"},
    {"18", {670, 697, 95, 285}, Style::Mod, "Amount"},

    {"29", {787, 30, 98, 286}, Style::Knob, "Reflect"},
    {"30", {885, 30, 98, 286}, Style::Knob, "Diffuse"},
    {"27", {799, 335, 172, 277}, Style::Knob, "Stereo"},
    {"31", {799, 624, 172, 367}, Style::Main, "Dry/Wet"},
};
// The host retains separate logarithmic cutoffs in v1 songs. Keep each
// editable in its original domain instead of writing centre/width to them.
inline bool separateEdges(const DevicePanelData &d) noexcept {
    const auto *width = record(d,"4");
    return width && width->name == "HighCut";
}
inline juce::String readout(std::string_view id, const DevicePanelData &d, const Selection &) {
    if (id == "4" && !separateEdges(d)) return juce::String(.1 + 9.9 * value(d,id), 2) + " oct";
    if (id == "7") return juce::String(.01 * std::pow(1000.,value(d,id)), 2) + " Hz";
    return {};
}
inline bool enabled(std::string_view id, const DevicePanelData &d, const Selection &) noexcept {
    if ((id == "2" || id == "4") && separateEdges(d)) return value(d,id == "2" ? "1" : "3") >= .5;
    if (id == "2" || id == "4") return value(d,"1") >= .5 || value(d,"3") >= .5;
    if (id == "6" || id == "7") return value(d,"5") >= .5;
    if (id == "18" || id == "19") return value(d,"17") >= .5;
    if (id == "10" || id == "11" || id == "13" || id == "14")
        return (value(d,"24") < .5 || value(d,"25") < .5) &&
               value(d, id == "10" || id == "11" ? "9" : "12") >= .5;
    return true;
}
// Three adjacent pads share a single gesture surface. Both shelves use
// the same logarithmic 20 Hz to 20 kHz axis despite their different ranges.
struct Axis {
    double start, extent;
    float position(double v) const { return static_cast<float>(start + extent * v); }
};
inline Axis axis(std::string_view id) noexcept {
    if (id == "2") return {.015, .24};
    if (id == "7") return {.295, .24};
    if (id == "13") return {.58, .405 * 2 / 3};
    if (id == "10") return {.58 + .405 * std::log10(25.) / 3, .405 * std::log10(36.) / 3};
    return {.09, .82};
}
inline Axis edge(std::string_view id) noexcept {
    const auto input = axis("2");
    const double highStart = std::log10(50.) / 3;
    return id == "2" ? Axis{input.start, input.extent * 2 / 3}
                     : Axis{input.start + input.extent * highStart, input.extent * (1-highStart)};
}
inline double drag(std::string_view id, const DevicePanelData &d, const Selection &, double v) noexcept {
    if ((id == "2" || id == "4") && separateEdges(d)) {
        const auto a = edge(id);
        return (v - a.start) / a.extent;
    }
    const auto a = axis(id);
    return (v - a.start) / a.extent;
}
inline std::size_t handles(const DevicePanelData &d, const Selection &s, std::span<Handle> out) noexcept {
    std::size_t n = 0;
    const auto add = [&](std::string_view x, std::string_view y, std::uint32_t colour) {
        if (n < out.size() && enabled(x,d,s))
            out[n++] = {axis(x).position(value(d,x)), axis(y).position(value(d,y)), x, y, -1, colour};
    };
    if (separateEdges(d)) {
        for (std::string_view id : {"2","4"})
            if (n < out.size() && enabled(id,d,s))
                out[n++] = {edge(id).position(value(d,id)), id == "2" ? .45f : .70f, id};
    } else add("2","4",0xffffab40);
    add("7","6",0xff4dbfe3);
    add("13","14",0xff4dbfe3);
    add("10","11",0xffffab40);
    return n;
}
inline void paint(juce::Graphics &g, juce::Rectangle<float> r, const DevicePanelData &d) {
    const auto x = [&](float u) { return r.getX() + r.getWidth() * u; };
    const auto y = [&](float v) { return r.getBottom() - r.getHeight() * v; };
    g.setColour(juce::Colour(0xff24252b));
    for (float u : {.275f, .557f}) g.fillRect(x(u)-3.f, r.getY(), 6.f, r.getHeight());
    if (enabled("7",d,{})) {
        g.setColour(juce::Colour(0x994dbfe3));
        const float a = x(axis("7").position(value(d,"7"))), b = y(axis("6").position(value(d,"6")));
        g.drawLine(a,y(0),a,y(1));
        g.drawLine(x(.28f),b,x(.55f),b);
    }
    const bool lo = value(d,"1") >= .5, hi = value(d,"3") >= .5;
    double centre = value(d,"2"), spread = std::exp2(.05 + 4.95 * value(d,"4"));
    if (separateEdges(d)) {
        const double a = 20 * std::pow(100.,value(d,"2")), b = 1000 * std::pow(20.,value(d,"4"));
        spread = std::exp2(.5 * std::clamp(std::log2(b/a), .1, 10.));
        centre = std::log10((hi && !lo ? b/spread : a*spread)/20) / 3;
    }
    const double low = enabled("13",d,{}) ? 1 - value(d,"14") : 0;
    const double high = enabled("10",d,{}) ? 1 - value(d,"11") : 0;
    const double lowHz = 20 * std::pow(100.,value(d,"13")), highHz = 500 * std::pow(36.,value(d,"10"));
    juce::Path input, tail;
    for (int i = 0; i <= 120; ++i) {
        const double u = i / 120., hz = 20 * std::pow(1000.,u), ratio = std::pow(1000.,u-centre);
        const double cut = lo && hi ? (ratio - 1/ratio) / (spread - 1/spread)
                         : lo ? 1 / std::pow(ratio * spread,2) : hi ? std::pow(ratio / spread,2) : 0;
        const double shelf = 1 - low / (1 + std::pow(hz/lowHz,2)) - high / (1 + std::pow(highHz/hz,2));
        const auto point = [&](juce::Path &p, float a, double v) {
            const float b = y(axis("").position(std::max(0.,v)));
            if (i == 0) p.startNewSubPath(x(a),b); else p.lineTo(x(a),b);
        };
        point(input, axis("2").position(u), 1 / std::sqrt(1 + cut * cut));
        point(tail, Axis{.58,.405}.position(u), shelf);
    }
    g.setColour(juce::Colour(0xffffab40));
    g.strokePath(input, juce::PathStrokeType(1.7f));
    g.strokePath(tail, juce::PathStrokeType(1.7f));
}
} // namespace reverb_card
inline constexpr Profile reverb{
    .uid = "org.adidaw.builtin.reverb",
    .face = {.width=784, .controls=reverb_card::controls, .graph={10,126,755,307}, .meter={772,32,15,920}, .complete=true},
    .signal=Signal::None, .handles=reverb_card::handles, .dragValue=reverb_card::drag,
    .enabled=reverb_card::enabled, .sliderText=reverb_card::readout,
};
} // namespace adi::ui::builtin_card
