// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include "adi/dsp/multiband_dynamics.hpp"
#include <algorithm>
#include <cmath>

namespace adi::ui::builtin_card {
namespace dynamics_card {
inline constexpr std::string_view pages[]{"Below", "Above", "Time"};
inline constexpr std::string_view detection[]{"RMS", "Peak"};
inline constexpr Selector views[]{{{500, 153, 230, 94}, 0, pages}};
inline constexpr Area source{109, 840, 154, 119};
inline constexpr Control controls[]{
    {"38", {12, 24, 66, 110}, Style::Switch, "Low"},
    {"1", {79, 24, 96, 110}, Style::Field, " "},
    {"2", {661, 24, 96, 110}, Style::Field, " "},
    {"39", {758, 24, 66, 110}, Style::Switch, "High"},

    {"16", {12, 300, 102, 116}, Style::Switch, "High"},
    {"42", {119, 300, 35, 116}, Style::Switch, "S"},
    {"13", {157, 300, 96, 116}, Style::Field, " "},
    {"high-left", {500, 300, 120, 116}, Style::Field, " "},
    {"high-right", {621, 300, 109, 116}, Style::Field, " "},
    {"10", {733, 300, 91, 116}, Style::Field, " "},

    {"15", {12, 472, 102, 116}, Style::Switch, "Mid"},
    {"41", {119, 472, 35, 116}, Style::Switch, "S"},
    {"12", {157, 472, 96, 116}, Style::Field, " "},
    {"mid-left", {500, 472, 120, 116}, Style::Field, " "},
    {"mid-right", {621, 472, 109, 116}, Style::Field, " "},
    {"9", {733, 472, 91, 116}, Style::Field, " "},

    {"14", {12, 644, 102, 116}, Style::Switch, "Low"},
    {"40", {119, 644, 35, 116}, Style::Switch, "S"},
    {"11", {157, 644, 96, 116}, Style::Field, " "},
    {"low-left", {500, 644, 120, 116}, Style::Field, " "},
    {"low-right", {621, 644, 109, 116}, Style::Field, " "},
    {"8", {733, 644, 91, 116}, Style::Field, " "},

    {"35", {12, 840, 96, 119}, Style::Switch, "Sidechain"},
    {"36", {265, 840, 135, 119}, Style::Field, "Gain"},
    {"37", {402, 840, 125, 119}, Style::Field, "Dry/Wet"},
    {"43", {528, 840, 75, 119}, Style::Switch, "Listen"},
    {"3", {617, 840, 104, 119}, Style::Switch, "Soft Knee"},
    {"4", {723, 840, 101, 119}, Style::Choices, {}, detection},
    {"6", {841, 16, 150, 310}, Style::Knob, "Amount"},
    {"7", {841, 345, 150, 310}, Style::Knob, "Time"},
    {"5", {841, 674, 150, 310}, Style::Knob, "Output"},
};

// The two editable columns share the same three band rows in each view.
inline std::string_view resolve(std::string_view id, const DevicePanelData &, const Selection &selection) noexcept {
    if (!id.ends_with("-left") && !id.ends_with("-right")) return id;
    const int band = id.starts_with("low") ? 0 : id.starts_with("mid") ? 1 : 2;
    const int page = selection.index[0];
    const bool right = id.ends_with("-right");
    return numericId(band + (page == 2 ? (right ? 32 : 29) :
                             page == 1 ? (right ? 23 : 17) : (right ? 26 : 20)));
}

inline bool enabled(std::string_view id, const DevicePanelData &data, const Selection &) noexcept {
    if (id == "1" || id == "14" || id == "40" || id == "11" || id == "8" || id.starts_with("low-"))
        return value(data, "38", 1) >= .5;
    if (id == "2" || id == "16" || id == "42" || id == "13" || id == "10" || id.starts_with("high-"))
        return value(data, "39", 1) >= .5;
    if (id == "36" || id == "37") return value(data, "35") >= .5;
    return true;
}

inline constexpr std::uint32_t low = 0xffffab40, mid = 0xff78cd91, high = 0xff4dbfe3;
inline std::uint32_t tint(std::string_view id, const DevicePanelData &, const Selection &) noexcept {
    if (id == "39" || id == "16" || id == "42") return high;
    if (id == "15" || id == "41") return mid;
    return low;
}

inline std::size_t handles(const DevicePanelData &data, const Selection &selection,
                           std::span<Handle> out) noexcept {
    std::size_t count = 0;
    for (const auto id : {"1", "2"}) {
        if (count == out.size() || !enabled(id, data, selection)) continue;
        const bool first = id[0] == '1';
        const double hz = first ? 30 * std::pow(100., value(data, id, std::log(4.) / std::log(100.)))
                                : 300 * std::pow(50., value(data, id, std::log(25./3) / std::log(50.)));
        out[count++] = {static_cast<float>(std::log(hz / 20.) / std::log(1000.)), .5f, id, {}, -1,
                        first ? low : high};
    }
    return count;
}
inline double drag(std::string_view id, const DevicePanelData &, const Selection &, double x) noexcept {
    const auto hz = 20 * std::pow(1000., x);
    return id == "1" ? std::log(hz / 30.) / std::log(100.) : std::log(hz / 300.) / std::log(50.);
}

inline void paint(juce::Graphics &g, juce::Rectangle<float> area, const DevicePanelData &data,
                  const Selection &selection, const engine::Snapshot *) {
    const auto box = [&](int x, int y, int w, int h) {
        return juce::Rectangle<float>(area.getX() + float(x) * area.getWidth() / 1000.f,
                                      area.getY() + float(y) * area.getHeight() / 1000.f,
                                      float(w) * area.getWidth() / 1000.f, float(h) * area.getHeight() / 1000.f);
    };
    g.setColour(juce::Colour(0xff3c3e46));
    g.fillRect(box(834, 20, 2, 960));
    g.fillRect(box(12, 794, 812, 5));
    std::array<Handle, 2> points{};
    const auto count = handles(data, selection, points);
    const auto graph = box(184, 24, 468, 110);
    for (std::size_t i = 0; i < count; ++i) {
        g.setColour(juce::Colour(points[i].colour));
        g.fillRect(graph.withX(graph.getX() + graph.getWidth() * points[i].x).withWidth(1.f));
    }
    g.setColour(juce::Colour(0xffa8afbd));
    g.setFont(look::font(std::clamp(area.getHeight() * .044f, 8.f, 11.f), true));
    const auto title = [&](int x, int y, int w, const char *text) {
        g.drawFittedText(text, box(x, y, w, 52).toNearestInt(), juce::Justification::centred, 1);
    };
    title(12, 224, 142, "BAND ON");
    title(157, 224, 96, "INPUT");
    title(260, 224, 230, "LEVEL  /  GAIN");
    title(733, 224, 91, "OUTPUT");
    const bool time = selection.index[0] == 2;
    title(500, 244, 120, time ? "ATTACK" : "THRESHOLD");
    title(621, 244, 109, time ? "RELEASE" : "RATIO");
    for (int row = 0; row < 3; ++row) {
        const auto band = static_cast<std::size_t>(2 - row);
        const auto level = box(264, 313 + row * 172, 224, 45);
        const auto change = box(264, 368 + row * 172, 224, 31);
        g.setColour(juce::Colour(0xff101116));
        g.fillRoundedRectangle(level, 2.f);
        g.fillRoundedRectangle(change, 2.f);
        if (!enabled(numericId(14 + 2 - row), data, selection)) continue;
        if (data.multibandMonitor && selection.index[2] && data.enabledNow()) {
            const auto peak = data.multibandMonitor->level[band].load(std::memory_order_relaxed);
            const auto db = data.multibandMonitor->gainChangeDb[band].load(std::memory_order_relaxed);
            const float amount = std::clamp(1.f + std::log10(std::max(peak, .0001f)) / 4.f, 0.f, 1.f);
            g.setColour(juce::Colour(mid));
            g.fillRect(level.withWidth(amount * level.getWidth()));
            const float width = std::clamp(std::abs(db) / 24.f, 0.f, 1.f) * change.getWidth() * .5f;
            g.setColour(juce::Colour(db < 0 ? low : high));
            g.fillRect(change.withX(change.getCentreX() - (db < 0 ? width : 0.f)).withWidth(width));
        }
        // The markers follow both thresholds even while editing attack/release.
        for (int base : {20, 17}) {
            const auto pos = static_cast<float>(value(data, numericId(base + 2 - row)));
            g.setColour(juce::Colour(base == 20 ? high : low));
            g.fillRect(level.withX(level.getX() + pos * level.getWidth()).withWidth(1.5f).expanded(0.f, 2.f));
        }
    }
}
} // namespace dynamics_card

inline constexpr Profile multibandDynamics{
    .uid = "org.adidaw.builtin.multiband-dynamics",
    .face = {.width = 824, .controls = dynamics_card::controls, .graph = {184, 24, 468, 110},
             .meter = {}, .selectors = dynamics_card::views, .complete = true, .decoration = {0, 0, 1000, 1000}},
    .handles = dynamics_card::handles, .resolve = dynamics_card::resolve, .dragValue = dynamics_card::drag,
    .initial = {{1, 0, 0}}, .decorate = dynamics_card::paint, .enabled = dynamics_card::enabled,
    .tint = dynamics_card::tint,
};
} // namespace adi::ui::builtin_card
