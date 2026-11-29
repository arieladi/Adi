// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sample_graphics.hpp"
#include "adi/engine/snapshot.hpp"

namespace adi::ui::builtin_card {
namespace sampler_card {

inline constexpr std::array<std::string_view, 4> filters{"Low", "High", "Band", "Notch"};

inline constexpr Control face[]{
    {"1", {42, 625, 162, 344}, Style::Main, "Volume"},
    {"2", {207, 651, 124, 292}, Style::Knob, "Transpose"},
    {"3", {331, 651, 119, 292}, Style::Knob, "Attack"},
    {"6", {450, 651, 119, 292}, Style::Knob, "Release"},
    {"12", {569, 651, 129, 292}, Style::Knob, "Filter"},
    {"16", {698, 651, 132, 292}, Style::Mod, "LFO Rate"},
};

inline constexpr Control opened[]{
    {"1", {22, 575, 142, 215}, Style::Main, "Volume"},
    {"2", {169, 590, 111, 196}, Style::Knob, "Transpose"},
    {"23", {19, 794, 92, 181}, Style::Knob, "Vel > Vol"},
    {"7", {118, 791, 167, 53}, Style::Field, "Voices"},
    {"8", {118, 852, 167, 54}, Style::Switch, "Retrigger"},
    {"24", {118, 914, 167, 54}, Style::Field, "Sample Select"},
    {"3", {304, 716, 74, 170}, Style::Knob, "Attack"},
    {"4", {378, 716, 74, 170}, Style::Knob, "Decay"},
    {"5", {452, 716, 74, 170}, Style::Knob, "Sustain"},
    {"6", {526, 716, 74, 170}, Style::Knob, "Release"},
    {"9", {545, 883, 57, 48}, Style::Switch, "On"},
    {"10", {307, 933, 293, 50}, Style::Choices, "Filter Type", filters},
    {"12", {617, 551, 116, 160}, Style::Knob, "Frequency"},
    {"13", {735, 551, 111, 160}, Style::Knob, "Resonance"},
    {"11", {849, 610, 86, 56}, Style::Switch, "24 dB"},
    {"14", {668, 709, 59, 50}, Style::Switch, "On"},
    {"15", {731, 709, 100, 50}, Style::Menu, "Shape"},
    {"17", {834, 709, 101, 50}, Style::Switch, "Sync"},
    {"16", {616, 765, 64, 161}, Style::Mod, "Rate"},
    {"19", {680, 765, 64, 161}, Style::Mod, "Pitch"},
    {"20", {744, 765, 64, 161}, Style::Mod, "Vol"},
    {"21", {808, 765, 64, 161}, Style::Mod, "Pan"},
    {"22", {872, 765, 64, 161}, Style::Mod, "Filter"},
    {"18", {616, 932, 319, 51}, Style::Field, "LFO Period"},
};

inline double envelopeCurve(const DevicePanelData &data, const Selection &, double position) noexcept {
    return sample_graphics::envelopeAt(sample_graphics::envelope(data, "3", "4", "5", "6"), position);
}

inline std::uint32_t tint(std::string_view id, const DevicePanelData &, const Selection &) noexcept {
    return id.size() == 2 && id >= "14" && id <= "22" ? sample_graphics::modulationTint : 0;
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> area, const DevicePanelData &data,
                     const Selection &selection, const engine::Snapshot *snapshot) {
    using namespace sample_graphics;
    const bool expanded = area.getHeight() * 4.f > area.getWidth();
    const auto map = expanded ? subArea(area, {0, 0, 1000, 433}) : area;
    const auto zones = map.withTrimmedBottom(map.getHeight() * .34f).reduced(3.f);
    const auto keys = map.withTrimmedTop(map.getHeight() * .69f).reduced(3.f);
    graphics.setColour(screen);
    graphics.fillRoundedRectangle(map, 3.f);
    const float laneHeight = std::min(13.f, zones.getHeight() / 3.f);
    if (snapshot) {
        const auto assigned = [&](const auto &slot) {
            return slot->deviceId == data.id && !slot->empty && !slot->missing;
        };
        const int count = static_cast<int>(std::count_if(snapshot->sampleSlots.begin(), snapshot->sampleSlots.end(),
                                                         assigned));
        const float height = count > 0 ? std::min(laneHeight, zones.getHeight() / static_cast<float>(count)) : 0.f;
        constexpr std::array<std::uint32_t, 6> swatches{
            0xffce7350, 0xff61a681, 0xff58a8cc, 0xff9578c8, 0xffc59a53, 0xffc45174};
        int row = 0;
        for (const auto &slot : snapshot->sampleSlots) {
            if (!assigned(slot)) continue;
            const bool selected = selection.index[2] + 1 == slot->slot;
            const auto colour = juce::Colour(swatches[static_cast<std::size_t>(slot->slot - 1) % swatches.size()]);
            const auto strip = zones.withY(zones.getY() + height * static_cast<float>(row++))
                                   .withHeight(std::max(.75f, height - 1.f));
            graphics.setColour(colour.withAlpha(selected ? .92f : .45f));
            graphics.fillRoundedRectangle(strip, 2.f);
            if (height >= 8.f) {
                const auto label = juce::String(slot->slot) + "  " + juce::String::fromUTF8(slot->fileName.c_str());
                title(graphics, strip.withTrimmedLeft(4.f), label);
            }
        }
        if (count == 0) title(graphics, zones.withHeight(13.f), "Sample zones");
    }
    keyboard(graphics, keys, 0, 11);
    if (!expanded) return;
    title(graphics, subArea(area, {2, 533, 277, 43}), "SOUND");
    title(graphics, subArea(area, {307, 533, 281, 43}), "ENVELOPE");
    title(graphics, subArea(area, {307, 893, 229, 43}), "FILTER TYPE");
    title(graphics, subArea(area, {655, 533, 258, 43}), "FILTER");
    title(graphics, subArea(area, {655, 714, 44, 43}), "LFO");
    graphics.setColour(edge);
    for (const int division : {293, 641}) {
        const float x = subArea(area, {division, 0, 0, 0}).getX();
        graphics.drawVerticalLine(juce::roundToInt(x), area.getY() + area.getHeight() * .56f, area.getBottom());
    }
}
} // namespace sampler_card

inline constexpr Profile sampler{
    .uid = "org.adidaw.builtin.sampler",
    .face = {.width = 449, .controls = sampler_card::face, .sample = {24, 277, 947, 294},
             .meter = {945, 597, 33, 345}, .decoration = {24, 24, 947, 234}},
    .opened = {.width = 584, .controls = sampler_card::opened, .graph = {308, 573, 290, 137},
               .sample = {22, 441, 914, 102}, .meter = {952, 548, 31, 397},
               .complete = true, .decoration = {22, 12, 914, 971}},
    .signal = Signal::None,
    .curve = sampler_card::envelopeCurve,
    .decorate = sampler_card::decorate,
    .tint = sampler_card::tint,
};
} // namespace adi::ui::builtin_card
