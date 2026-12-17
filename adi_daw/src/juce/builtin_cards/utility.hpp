// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "sample_graphics.hpp"

namespace adi::ui::builtin_card {
namespace utility_card {

inline constexpr std::array controls{
    Control{.id = "11", .area = {112, 57, 422, 412}, .style = Style::Main, .label = "Gain",
            .dialCentre = 120. / 155.}, // 0 dB at half travel, retaining the saved dB mapping
    Control{"width-or-mid-side", {553, 75, 238, 284}},
    Control{"12", {798, 97, 170, 253}, Style::Knob, "Balance"},
    Control{"5", {560, 380, 224, 68}, Style::Switch, "Mid / Side"},
    Control{"3", {43, 549, 914, 82}, Style::Choices, "Channel"},
    Control{"1", {43, 659, 163, 82}, Style::Switch, "Ø L"},
    Control{"2", {222, 659, 163, 82}, Style::Switch, "Ø R"},
    Control{"7", {400, 659, 183, 82}, Style::Switch, "Mono"},
    Control{"14", {599, 659, 158, 82}, Style::Switch, "DC"},
    Control{"13", {773, 659, 184, 82}, Style::Switch, "Mute"},
    Control{"8", {43, 771, 281, 82}, Style::Switch, "Bass Mono"},
    Control{"9", {344, 771, 397, 82}, Style::Field, "Below"},
    Control{"10", {757, 771, 200, 82}, Style::Switch, "Listen"},
};

inline std::string_view resolve(std::string_view id, const DevicePanelData &data,
                                const Selection &) noexcept {
    if (id == "width-or-mid-side") return value(data, "5") >= 0.5 ? "6" : "4";
    return id;
}

inline bool enabled(std::string_view id, const DevicePanelData &data, const Selection &selection) noexcept {
    const bool mono = value(data, "7") >= .5;
    std::string_view channel;
    if (const auto *item = record(data, "3")) {
        channel = item->text;
        const auto &labels = item->choiceLabels;
        if (!labels.empty()) {
            const double last = static_cast<double>(labels.size() - 1);
            channel = labels[static_cast<std::size_t>(std::round(std::clamp(item->playing, 0., 1.) * last))];
        }
    }
    const bool singleInput = channel == "Left" || channel == "Right";
    const auto parameter = resolve(id, data, selection);
    if (id == "width-or-mid-side" || parameter == "4" || parameter == "6") return !mono && !singleInput;
    if (id == "1") return channel != "Right";
    if (id == "2") return channel != "Left";
    if (id == "5" || id == "7") return !singleInput;
    if (id == "8") return !singleInput && !mono;
    if (id == "9") return singleInput || !mono;
    if (id == "10") return !mono;
    return true;
}

inline juce::String sliderText(std::string_view id, const DevicePanelData &data, const Selection &selection) {
    if (id == "11" && value(data, id, controls.front().dialCentre) <= 0.) return "-inf dB";
    if (id == "12") {
        const auto balance = std::lround(100. * (value(data, id, .5) - .5));
        return balance == 0 ? juce::String("C") : juce::String(std::abs(balance)) + (balance < 0 ? "L" : "R");
    }
    if (resolve(id, data, selection) == "6") {
        const auto amount = std::lround(200. * (value(data, "6", .5) - .5));
        return amount == 0 ? juce::String("0") : juce::String(std::abs(amount)) + (amount < 0 ? "M" : "S");
    }
    return {};
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &,
                     const Selection &, const engine::Snapshot *) {
    sample_graphics::title(graphics, area, "CHANNEL");
}

} // namespace utility_card

inline constexpr Profile utility{
    .uid = "org.adidaw.builtin.utility",
    .face = {.width = 276, .controls = utility_card::controls,
             .meter = {43, 73, 38, 393}, .complete = true, .decoration = {43, 495, 350, 48}},
    .signal = Signal::None,
    .resolve = utility_card::resolve,
    .decorate = utility_card::decorate,
    .enabled = utility_card::enabled,
    .sliderText = utility_card::sliderText,
};

} // namespace adi::ui::builtin_card
