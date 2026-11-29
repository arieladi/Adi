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

    constexpr std::array stageEnables{Core::FilterOn, Core::SweepOn, Core::DriveOn, Core::CrushOn};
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
    if (id == "stage-on") return idOf(mapping.on);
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
                     -1, look::accent.getARGB(), labels[i]};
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
    if (mapped.empty() || mapped == "1" || mapped == numericId(mapping.on) || mapped == numericId(mapping.bands) ||
        mapped == numericId(mapping.curve[selectedShape(mapping, selection)]) || mapped == numericId(mapping.clock))
        return 0;
    return bandColour(static_cast<std::size_t>(std::clamp(selection.index[1], 0, 2))).getARGB();
}

inline void paintBandStrip(juce::Graphics &graphics, juce::Rectangle<float> bounds, const DevicePanelData &data,
                           const Selection &selection, const engine::Snapshot *) {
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

inline constexpr std::array faceSelectors{
    Selector{{24, 16, 952, 96}, 0, stages},
    Selector{{24, 629, 314, 95}, 1, bands},
    Selector{{364, 629, 290, 95}, 2, {}, shapeLabels},
};
inline constexpr std::array faceControls{
    Control{"mix", {28, 727, 142, 253}, Style::Knob, "Mix"},
    Control{"beat-cycle", {173, 727, 150, 253}, Style::Knob, "Cycle"},
    Control{"hertz-rate", {173, 727, 150, 253}, Style::Knob, "Rate"},
    Control{"curve", {364, 753, 290, 94}, Style::Choices, "Between Points", interpolation},
    Control{"clock", {364, 866, 290, 94}, Style::Choices, "Clock", clocks},
    Control{"1", {792, 656, 177, 331}, Style::Main, "Master Mix"},
};

inline constexpr std::array openedSelectors{
    Selector{{16, 15, 968, 89}, 0, stages},
    Selector{{716, 132, 268, 87}, 1, bands},
    Selector{{16, 253, 273, 87}, 2, {}, shapeLabels},
};
inline constexpr std::array openedControls{
    Control{"mix", {707, 223, 107, 257}, Style::Main, "Mix"},
    Control{"cycle", {818, 245, 76, 214}, Style::Knob, "Cycle"},
    Control{"rate", {901, 245, 77, 214}, Style::Knob, "Rate"},
    Control{"filter-type", {707, 497, 277, 72}, Style::Choices, "Filter Type"},
    Control{"sweep-type", {707, 497, 184, 72}, Style::Menu, "Sweep Type"},
    Control{"polarity", {895, 497, 89, 72}, Style::Switch, "Polarity"},
    Control{"drive-type", {707, 497, 277, 72}, Style::Choices, "Drive Style"},
    Control{"input-trim", {707, 586, 126, 72}, Style::Field, "Input Trim"},
    Control{"output-trim", {850, 586, 134, 72}, Style::Field, "Output Trim"},
    Control{"dither", {707, 497, 126, 72}, Style::Switch, "Dither"},
    Control{"delay-blend", {707, 497, 152, 72}, Style::Field, "Delay Blend"},
    Control{"low-split", {707, 677, 132, 72}, Style::Field, "Low Split"},
    Control{"high-split", {707, 758, 132, 72}, Style::Field, "High Split"},
    Control{"low-slope", {848, 677, 136, 72}, Style::Choices, "Low Slope", slopes},
    Control{"high-slope", {848, 758, 136, 72}, Style::Choices, "High Slope", slopes},
    Control{"bands", {16, 891, 284, 79}, Style::Choices, "Bands", modes},
    Control{"curve", {311, 891, 183, 79}, Style::Choices, "Between Points", interpolation},
    Control{"clock", {505, 891, 151, 79}, Style::Choices, "Clock", clocks},
    Control{"1", {707, 838, 96, 153}, Style::Main, "Master Mix"},
    Control{"stage-on", {879, 859, 105, 79}, Style::Switch, "Shaper On"},
    Control{"point-1", {16, 796, 74, 73}, Style::Field, "Point 1"},
    Control{"point-2", {97, 796, 74, 73}, Style::Field, "Point 2"},
    Control{"point-3", {178, 796, 74, 73}, Style::Field, "Point 3"},
    Control{"point-4", {259, 796, 74, 73}, Style::Field, "Point 4"},
    Control{"point-5", {340, 796, 74, 73}, Style::Field, "Point 5"},
    Control{"point-6", {421, 796, 74, 73}, Style::Field, "Point 6"},
    Control{"point-7", {502, 796, 74, 73}, Style::Field, "Point 7"},
    Control{"point-8", {583, 796, 73, 73}, Style::Field, "Point 8"},
};

} // namespace shaper_card

inline constexpr Profile shaper{
    .uid = "org.adidaw.builtin.adi-shaper",
    .face = {.width = 510, .controls = shaper_card::faceControls, .graph = {24, 137, 952, 468},
             .meter = {703, 656, 55, 302}, .selectors = shaper_card::faceSelectors},
    .opened = {.width = 870, .controls = shaper_card::openedControls, .graph = {16, 353, 640, 429},
               .meter = {818, 862, 48, 103}, .selectors = shaper_card::openedSelectors,
               .complete = true, .decoration = {16, 124, 640, 104}},
    .signal = Signal::Waveform,
    .curve = shaper_card::curve,
    .secondCurve = shaper_card::secondCurve,
    .handles = shaper_card::handles,
    .resolve = shaper_card::resolve,
    .initial = {{0, 1, 0}},
    .decorate = shaper_card::paintBandStrip,
    .enabled = shaper_card::enabled,
    .tint = shaper_card::tint,
};

} // namespace adi::ui::builtin_card
