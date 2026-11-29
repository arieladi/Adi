// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"
#include "adi/dsp/adi_shaper.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace adi::ui::builtin_card {
namespace shaper_card {

inline constexpr std::array<std::string_view, 7> stages{"Volume", "Width", "Pan", "Filter", "Sweep", "Drive", "Crush"};
inline constexpr std::array<std::string_view, 3> bands{"Low", "Mid", "High"};
inline constexpr std::array<std::string_view, 4> modes{"Full", "Low Split", "High Split", "Three"};
inline constexpr std::array<std::string_view, 2> shapesFilter{"Cutoff", "Resonance"};
inline constexpr std::array<std::string_view, 2> shapesSweep{"Centre", "Feedback"};
inline constexpr std::array<std::string_view, 2> shapesCrush{"Bits", "Hold Rate"};
inline constexpr std::array<std::string_view, 2> interpolation{"Hold", "Line"};
inline constexpr std::array<std::string_view, 2> clocks{"Beat", "Hz"};
inline constexpr std::array<std::string_view, 3> slopes{"6", "12", "24 dB"};
inline constexpr std::array<std::string_view, 5> filterTypes{"LP 6", "LP 12", "HP 6", "HP 12", "BP 12"};
inline constexpr std::array<std::string_view, 3> driveTypes{"Saturate", "Hard Clip", "Rectify"};
inline constexpr std::uint32_t selectedBandColour = 0xff56c560;
inline constexpr std::array stageEnables{dsp::AdiShaper::FilterOn, dsp::AdiShaper::SweepOn,
                                         dsp::AdiShaper::DriveOn, dsp::AdiShaper::CrushOn};
inline constexpr std::array<std::string_view, 4> stageSwitches{"filter-on", "sweep-on", "drive-on", "crush-on"};

struct ShaperParameters {
    int on = 0;
    int bands = 0;
    std::array<int, 2> split{}, slope{};
    int mix = 0, clock = 0, cycle = 0, rate = 0;
    int type = 0;
    std::array<int, 2> extra{};
    std::array<int, 2> curve{}, firstPoint{};
};

// The native core uses zero-based IDs and the authored Pd controls expose those
// same IDs plus one. Additional stage controls use separate persisted ranges.
constexpr ShaperParameters shaperParameters(int stageIndex, int bandIndex) noexcept {
    using Core = dsp::AdiShaper;
    using Stage = Core::Stage;
    const auto stage = static_cast<Stage>(stageIndex);
    const auto band = static_cast<Core::Band>(bandIndex);
    const auto bandId = [stage, band](Core::BandControl control) { return Core::bandParam(stage, band, control) + 1; };
    const auto modId = [stage, band](Core::ModControl control) { return Core::modParam(stage, band, control) + 1; };
    const auto driveId = [band](Core::DriveControl control) { return Core::driveParam(band, control) + 1; };
    ShaperParameters result;

    if (stage <= Stage::Pan) {
        result.bands = Core::VolumeBands + stageIndex * Core::stageParameterCount + 1;
        result.split = {result.bands + 1, result.bands + 2};
        result.slope = {Core::VolumeLowSlope + stageIndex + 1, Core::VolumeHighSlope + stageIndex + 1};
        result.mix = bandId(Core::Mix);
        result.clock = bandId(Core::Clock);
        result.cycle = bandId(Core::Cycle);
        result.rate = bandId(Core::Rate);
        result.curve[0] = bandId(Core::Curve);
        result.firstPoint[0] = bandId(Core::Point1);
        if (stage == Stage::Pan) result.extra[0] = Core::PanLowDelayBlend + bandIndex + 1;
        return result;
    }

    result.on = stageEnables[static_cast<std::size_t>(stageIndex - static_cast<int>(Stage::Filter))] + 1;
    result.bands = result.on + 1;
    result.split = {result.on + 2, result.on + 3};
    result.slope = {result.on + 4, result.on + 5};
    if (stage == Stage::Drive) {
        result.type = driveId(Core::DriveStyle);
        result.mix = driveId(Core::DriveMix);
        result.clock = driveId(Core::DriveClock);
        result.cycle = driveId(Core::DriveCycle);
        result.rate = driveId(Core::DriveRate);
        result.curve[0] = driveId(Core::DriveCurve);
        result.firstPoint[0] = driveId(Core::Drive1);
        result.extra = {driveId(Core::InputTrim), driveId(Core::OutputTrim)};
        return result;
    }

    result.type = modId(Core::Type);
    result.mix = modId(Core::ModMix);
    result.clock = modId(Core::ModClock);
    result.cycle = modId(Core::ModCycle);
    result.rate = modId(Core::ModRate);
    result.curve = {modId(Core::PrimaryCurve), modId(Core::SecondaryCurve)};
    result.firstPoint = {modId(Core::Primary1), modId(Core::Secondary1)};
    if (stage == Stage::Sweep) result.extra[0] = Core::SweepLowPolarity + bandIndex + 1;
    return result;
}

inline ShaperParameters parameters(const Selection &selection) noexcept {
    return shaperParameters(std::clamp(selection.index[0], 0, 6), std::clamp(selection.index[1], 0, 2));
}

inline std::size_t selectedShape(const ShaperParameters &mapping, const Selection &selection) noexcept {
    return mapping.firstPoint[1] && selection.index[2] == 1 ? 1u : 0u;
}

inline std::span<const std::string_view> shapeLabels(const DevicePanelData &, const Selection &selection) noexcept {
    using Stage = dsp::AdiShaper::Stage;
    switch (static_cast<Stage>(selection.index[0])) {
    case Stage::Filter: return shapesFilter;
    case Stage::Sweep: return shapesSweep;
    case Stage::Crush: return shapesCrush;
    default: return {};
    }
}

inline double parameterValue(const DevicePanelData &data, int id, double fallback = 0.) noexcept {
    const auto idText = numericId(id);
    const auto &records = data.parameters();
    // The canonical declaration is in ID order up to Crush's last point. Pan's
    // three later additions follow it. Validate the shortcut for other feeds.
    if (id > 0 && id <= dsp::AdiShaper::BaseCount) {
        const auto ordinal = static_cast<std::size_t>(id - 1);
        if (ordinal < records.size() && records[ordinal].id == idText && !records[ordinal].missing &&
            std::isfinite(records[ordinal].playing))
            return records[ordinal].playing;
    }
    return value(data, idText, fallback);
}

inline std::string_view resolve(std::string_view id, const DevicePanelData &data, const Selection &selection) noexcept {
    using Stage = dsp::AdiShaper::Stage;
    const auto mapping = parameters(selection);
    const auto stage = static_cast<Stage>(selection.index[0]);
    const auto shape = selectedShape(mapping, selection);
    const auto idOf = [](int number) { return number > 0 ? numericId(number) : std::string_view{}; };
    if (id == "mix") return idOf(mapping.mix);
    if (id == "clock") return idOf(mapping.clock);
    if (id == "cycle") return idOf(mapping.cycle);
    if (id == "rate") return idOf(mapping.rate);
    if (id == "beat-cycle" || id == "hertz-rate") {
        const bool hertz = parameterValue(data, mapping.clock) >= 0.5;
        return id == "beat-cycle" ? idOf(hertz ? 0 : mapping.cycle) : idOf(hertz ? mapping.rate : 0);
    }
    if (id == "curve") return idOf(mapping.curve[shape]);
    if (id == "bands") return idOf(mapping.bands);
    if (id == "low-split") return idOf(mapping.split[0]);
    if (id == "high-split") return idOf(mapping.split[1]);
    if (id == "low-slope") return idOf(mapping.slope[0]);
    if (id == "high-slope") return idOf(mapping.slope[1]);
    if (const auto on = std::find(stageSwitches.begin(), stageSwitches.end(), id); on != stageSwitches.end())
        return idOf(stageEnables[static_cast<std::size_t>(on - stageSwitches.begin())] + 1);
    if (id == "filter-type") return idOf(stage == Stage::Filter ? mapping.type : 0);
    if (id == "sweep-type") return idOf(stage == Stage::Sweep ? mapping.type : 0);
    if (id == "drive-type") return idOf(stage == Stage::Drive ? mapping.type : 0);
    if (id == "dither") return idOf(stage == Stage::Crush ? mapping.type : 0);
    if (id == "delay-blend") return idOf(stage == Stage::Pan ? mapping.extra[0] : 0);
    if (id == "polarity") return idOf(stage == Stage::Sweep ? mapping.extra[0] : 0);
    if (id == "input-trim") return idOf(stage == Stage::Drive ? mapping.extra[0] : 0);
    if (id == "output-trim") return idOf(stage == Stage::Drive ? mapping.extra[1] : 0);
    if (id.size() == 7 && id.starts_with("point-") && id.back() >= '1' && id.back() <= '8')
        return idOf(mapping.firstPoint[shape] + (id.back() - '1'));
    return id;
}

inline double contour(const DevicePanelData &data, const ShaperParameters &mapping,
                      std::size_t shape, double x) noexcept {
    const auto first = mapping.firstPoint[shape];
    if (first == 0 || data.parameters().empty() || !std::isfinite(x))
        return std::numeric_limits<double>::quiet_NaN();
    constexpr int pointCount = 8;
    const auto position = std::clamp(x, 0., 1.) * pointCount;
    const auto cell = static_cast<int>(position) % pointCount;
    const auto start = parameterValue(data, first + cell);
    if (parameterValue(data, mapping.curve[shape]) < 0.5) return start;
    const auto finish = parameterValue(data, first + ((cell + 1) % pointCount));
    return std::lerp(start, finish, position - std::floor(position));
}

inline double curve(const DevicePanelData &data, const Selection &selection, double x) noexcept {
    const auto mapping = parameters(selection);
    return contour(data, mapping, selectedShape(mapping, selection), x);
}

inline double secondCurve(const DevicePanelData &data, const Selection &selection, double x) noexcept {
    const auto mapping = parameters(selection);
    return contour(data, mapping, 1u - selectedShape(mapping, selection), x);
}

inline juce::Colour bandColour(std::size_t index) noexcept {
    return index == 0 ? look::accent : index == 1 ? look::meterLevel : look::value;
}

inline std::size_t handles(const DevicePanelData &data, const Selection &selection, std::span<Handle> output) noexcept {
    const auto mapping = parameters(selection);
    const auto shape = selectedShape(mapping, selection);
    const auto first = mapping.firstPoint[shape];
    if (data.parameters().empty()) return 0;
    constexpr std::array<std::string_view, 8> labels{
        "Point 1", "Point 2", "Point 3", "Point 4", "Point 5", "Point 6", "Point 7", "Point 8"};
    const auto count = std::min(output.size(), labels.size());
    for (std::size_t i = 0; i < count; ++i) {
        const auto id = first + static_cast<int>(i);
        output[i] = {static_cast<float>(i) / 8.f, static_cast<float>(parameterValue(data, id)), {}, numericId(id),
                     -1, look::accent.getARGB(), labels[i], true};
    }
    return count;
}

inline bool enabled(std::string_view id, const DevicePanelData &data, const Selection &selection) noexcept {
    const auto mapping = parameters(selection);
    if (id == "cycle" || id == numericId(mapping.cycle)) return parameterValue(data, mapping.clock) < 0.5;
    if (id == "rate" || id == numericId(mapping.rate)) return parameterValue(data, mapping.clock) >= 0.5;
    return true;
}

inline std::uint32_t tint(std::string_view id, const DevicePanelData &data, const Selection &selection) noexcept {
    const auto mapped = resolve(id, data, selection);
    const auto mapping = parameters(selection);
    if (mapped.empty() || mapped == "1" || mapped == numericId(mapping.bands) ||
        mapped == numericId(mapping.curve[selectedShape(mapping, selection)]) || mapped == numericId(mapping.clock))
        return 0;
    for (const auto stageEnable : stageEnables)
        if (mapped == numericId(stageEnable + 1)) return 0;
    return bandColour(static_cast<std::size_t>(std::clamp(selection.index[1], 0, 2))).getARGB();
}

inline void paintBandStrip(juce::Graphics &graphics, juce::Rectangle<float> bounds, const DevicePanelData &data,
                           const Selection &selection) {
    const auto mapping = parameters(selection);
    const int mode = std::clamp(static_cast<int>(std::lround(parameterValue(data, mapping.bands) * 3.)), 0, 3);
    // Match the split limits used by AdiShaper::updateSplits. The two knobs
    // retain their requested frequencies if a crossover has to be constrained.
    const auto logPosition = [](double hertz) { return std::log(hertz / 20.) / std::log(1000.); };
    constexpr double lowest = 20.601722307054366;
    constexpr double minimumRatio = 1.4142135623730951;
    const auto lowEdge = std::clamp(parameterValue(data, mapping.split[0], 1. / 3.),
                                    logPosition(lowest), logPosition(lowest * minimumRatio * 512.));
    const auto upperFloor = mode == 3 ? lowEdge + std::log(minimumRatio) / std::log(1000.)
                                     : logPosition(lowest * minimumRatio);
    const auto highEdge = std::clamp(parameterValue(data, mapping.split[1], 2. / 3.), upperFloor, 1.);
    const float lowX = (mode & 1) != 0 ? bounds.getX() + bounds.getWidth() * static_cast<float>(lowEdge) : bounds.getX();
    const float highX = (mode & 2) != 0 ? bounds.getX() + bounds.getWidth() * static_cast<float>(highEdge) : bounds.getRight();
    const juce::Graphics::ScopedSaveState clip(graphics);
    graphics.reduceClipRegion(bounds.toNearestInt());
    graphics.setColour(look::display);
    graphics.fillRoundedRectangle(bounds, 4.f);
    const auto paintBand = [&](std::size_t bandIndex, float left, float right, std::string_view label) {
        if (right <= left) return;
        const auto area = juce::Rectangle<float>{left, bounds.getY(), right - left, bounds.getHeight()};
        const bool selected = static_cast<int>(bandIndex) == selection.index[1];
        graphics.setColour(bandColour(bandIndex).withAlpha(selected ? .24f : .1f));
        graphics.fillRect(area.reduced(1.f));
        graphics.setColour(look::text);
        graphics.setFont(look::font(10.f, selected));
        graphics.drawFittedText(juce::String::fromUTF8(label.data(), static_cast<int>(label.size())), area.toNearestInt(),
                                juce::Justification::centred, 1);
    };
    paintBand(0, bounds.getX(), lowX, bands[0]);
    paintBand(1, lowX, highX, mode == 0 ? "Full" : bands[1]);
    paintBand(2, highX, bounds.getRight(), bands[2]);
    graphics.setColour(look::outline);
    graphics.drawRoundedRectangle(bounds, 4.f, 1.f);
    graphics.setColour(look::text);
    if ((mode & 1) != 0) graphics.drawVerticalLine(static_cast<int>(lowX), bounds.getY() + 2.f, bounds.getBottom() - 2.f);
    if ((mode & 2) != 0) graphics.drawVerticalLine(static_cast<int>(highX), bounds.getY() + 2.f, bounds.getBottom() - 2.f);
}

inline void paintOpened(juce::Graphics &graphics, juce::Rectangle<float> bounds, const DevicePanelData &data,
                        const Selection &selection, const engine::Snapshot *) {
    const auto panel = [&](Area area) {
        return juce::Rectangle<float>{bounds.getX() + bounds.getWidth() * (static_cast<float>(area.x) / 1000.f),
                                      bounds.getY() + bounds.getHeight() * (static_cast<float>(area.y) / 1000.f),
                                      bounds.getWidth() * (static_cast<float>(area.w) / 1000.f),
                                      bounds.getHeight() * (static_cast<float>(area.h) / 1000.f)};
    };
    paintBandStrip(graphics, panel({16, 121, 640, 88}), data, selection);
    const auto selected = static_cast<std::size_t>(std::clamp(selection.index[1], 0, 2));
    const auto colour = bandColour(selected);
    const auto bandPane = panel({693, 117, 293, 551});
    graphics.setColour(colour.withAlpha(.095f));
    graphics.fillRoundedRectangle(bandPane, 5.f);
    graphics.setColour(colour.withAlpha(.28f));
    graphics.drawRoundedRectangle(bandPane, 5.f, 1.f);
    graphics.setColour(look::outline.withAlpha(.70f));
    graphics.drawRoundedRectangle(panel({693, 682, 293, 300}), 5.f, 1.f);
}

inline constexpr std::array faceSelectors{
    Selector{{24, 16, 952, 96}, 0, stages},
    Selector{{24, 617, 314, 95}, 1, bands, nullptr, selectedBandColour},
    Selector{{364, 617, 290, 95}, 2, {}, shapeLabels},
};
inline constexpr std::array faceControls{
    Control{"mix", {28, 727, 142, 253}, Style::Knob, "Mix"},
    Control{"beat-cycle", {173, 727, 150, 253}, Style::Knob, "Cycle"},
    Control{"hertz-rate", {173, 727, 150, 253}, Style::Knob, "Rate"},
    Control{"curve", {364, 753, 290, 94}, Style::Choices, "Between Points", interpolation},
    Control{"clock", {364, 866, 290, 94}, Style::Choices, "Clock", clocks},
    Control{"1", {787, 646, 186, 342}, Style::Main, "Master Mix"},
};

inline constexpr std::array openedSelectors{
    Selector{{16, 15, 843, 89}, 0, stages},
    Selector{{716, 132, 268, 87}, 1, bands, nullptr, selectedBandColour},
    Selector{{16, 220, 273, 72}, 2, {}, shapeLabels},
};
inline constexpr std::array openedControls{
    Control{"mix", {705, 221, 104, 205}, Style::Main, "Mix"},
    Control{"cycle", {811, 226, 80, 195}, Style::Knob, "Cycle"},
    Control{"rate", {894, 226, 80, 195}, Style::Knob, "Rate"},
    Control{"filter-type", {704, 431, 273, 71}, Style::Choices, "Filter Type", filterTypes},
    Control{"sweep-type", {704, 431, 166, 71}, Style::Menu, "Sweep Type"},
    Control{"polarity", {872, 431, 105, 71}, Style::Switch, "Polarity"},
    Control{"drive-type", {704, 431, 273, 71}, Style::Choices, "Drive Style", driveTypes},
    Control{"input-trim", {16, 220, 148, 72}, Style::Field, "Input Trim"},
    Control{"output-trim", {174, 220, 158, 72}, Style::Field, "Output Trim"},
    Control{"dither", {704, 431, 126, 71}, Style::Switch, "Dither"},
    Control{"delay-blend", {704, 431, 157, 71}, Style::Field, "Delay Blend"},
    Control{"low-split", {704, 514, 134, 66}, Style::Field, "Low Split"},
    Control{"high-split", {704, 589, 134, 66}, Style::Field, "High Split"},
    Control{"low-slope", {844, 514, 133, 66}, Style::Choices, "Low Slope", slopes},
    Control{"high-slope", {844, 589, 133, 66}, Style::Choices, "High Slope", slopes},
    Control{"bands", {16, 891, 295, 79}, Style::Choices, "Bands", modes},
    Control{"curve", {323, 891, 177, 79}, Style::Choices, "Between Points", interpolation},
    Control{"clock", {512, 891, 144, 79}, Style::Choices, "Clock", clocks},
    Control{"1", {703, 698, 131, 274}, Style::Main, "Master Mix"},
    Control{stageSwitches[0], {868, 698, 107, 62}, Style::Switch, stages[3]},
    Control{stageSwitches[1], {868, 768, 107, 62}, Style::Switch, stages[4]},
    Control{stageSwitches[2], {868, 838, 107, 62}, Style::Switch, stages[5]},
    Control{stageSwitches[3], {868, 908, 107, 62}, Style::Switch, stages[6]},
    Control{"point-1", {16, 796, 75, 73}, Style::Field, "1"},
    Control{"point-2", {97, 796, 75, 73}, Style::Field, "2"},
    Control{"point-3", {178, 796, 75, 73}, Style::Field, "3"},
    Control{"point-4", {259, 796, 75, 73}, Style::Field, "4"},
    Control{"point-5", {340, 796, 75, 73}, Style::Field, "5"},
    Control{"point-6", {421, 796, 75, 73}, Style::Field, "6"},
    Control{"point-7", {502, 796, 75, 73}, Style::Field, "7"},
    Control{"point-8", {583, 796, 73, 73}, Style::Field, "8"},
};

} // namespace shaper_card

inline constexpr Profile shaper{
    .uid = "org.adidaw.builtin.adi-shaper",
    .face = {.width = 410, .controls = shaper_card::faceControls, .graph = {24, 132, 952, 468},
             .meter = {703, 656, 55, 302}, .selectors = shaper_card::faceSelectors},
    .opened = {.width = 590, .controls = shaper_card::openedControls, .graph = {16, 307, 640, 475},
               .meter = {835, 750, 28, 211}, .selectors = shaper_card::openedSelectors,
               .complete = true, .decoration = {0, 0, 1000, 1000}},
    .signal = Signal::Waveform,
    .curve = shaper_card::curve,
    .secondCurve = shaper_card::secondCurve,
    .handles = shaper_card::handles,
    .resolve = shaper_card::resolve,
    .initial = {{0, 1, 0}},
    .decorate = shaper_card::paintOpened,
    .enabled = shaper_card::enabled,
    .tint = shaper_card::tint,
};

} // namespace adi::ui::builtin_card
