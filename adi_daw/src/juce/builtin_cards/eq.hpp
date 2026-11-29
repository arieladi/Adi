// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/dsp/eq_eight.hpp"
#include "../ui_builtin_cards.hpp"
#include "../ui_look.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace adi::ui::builtin_card {
namespace eq_card {

using dsp::EqEight;
using dsp::surge_eq::Coeff;

constexpr int bands = 8;
constexpr int paramsPerBand = 5;
constexpr int modeId = 81, editId = 82, adaptiveId = 83, scaleId = 84, outputId = 85;
constexpr int auditionId = 86, qualityId = 87;
constexpr double lowHz = 10., highHz = 22000., dbSpan = 30.;
constexpr double axisLowHz = 20., axisHighHz = 20000.;
constexpr double defaultRate = 48000.;

enum BandOffset { On, Type, Frequency, Gain, Resonance };

inline int bank(const DevicePanelData &data) noexcept {
    return value(data, numericId(modeId)) > .25 && value(data, numericId(editId)) >= .5 ? 1 : 0;
}

inline int parameter(int curve, int band, BandOffset offset) noexcept {
    return 1 + (curve * bands + band) * paramsPerBand + offset;
}

inline double frequencyAt(double position) noexcept {
    return lowHz * std::pow(highHz / lowHz, position);
}
inline double axisFrequencyAt(double position) noexcept {
    return axisLowHz * std::pow(axisHighHz / axisLowHz, position);
}
inline double axisPositionOf(double hz) noexcept {
    return std::log(hz / axisLowHz) / std::log(axisHighHz / axisLowHz);
}

inline EqEight::Type filterType(double position) noexcept {
    return static_cast<EqEight::Type>(std::lround(std::clamp(position, 0., 1.) * 7.));
}

inline bool hasGain(EqEight::Type type) noexcept {
    return type == EqEight::LowShelf || type == EqEight::Peak || type == EqEight::HighShelf;
}

struct BandResponse {
    std::array<Coeff, 4> sections;
    std::size_t size = 0;
};

// Mirror EqEight::update using the same coefficient functions as the processor.
// Output Gain is a separate stage, so the graph plots the filter response.
inline BandResponse bandResponse(const DevicePanelData &data, int curve, int band, double rate,
                                 bool adaptive, double scale, int audition) noexcept {
    const auto at = [&](BandOffset offset) {
        return value(data, numericId(parameter(curve, band, offset)));
    };
    BandResponse result{};
    if (at(On) < .5 || (audition != 0 && audition != band + 1)) return result;

    const auto type = filterType(at(Type));
    const double db = (at(Gain) - .5) * dbSpan * scale;
    const double q = std::clamp(.1 * std::pow(180., at(Resonance)) *
                                    (adaptive && type == EqEight::Peak ? std::pow(2., std::abs(db) / 24.) : 1.),
                                .1, 36.);
    const double omega = 2. * std::numbers::pi * std::min(frequencyAt(at(Frequency)), rate * .475) / rate;
    using namespace dsp::surge_eq;
    if (type == EqEight::LowCut48 || type == EqEight::HighCut48) {
        result.size = result.sections.size();
        for (std::size_t i = 0; i < result.size; ++i) {
            const double butterworth = 1. / (2. * std::cos(std::numbers::pi * (2. * static_cast<double>(i) + 1.) / 16.));
            result.sections[i] = cut(omega, butterworth * (q / .70710678), type == EqEight::LowCut48);
        }
        return result;
    }
    result.size = 1;
    switch (type) {
    case EqEight::LowCut12: result.sections[0] = cut(omega, q, true); break;
    case EqEight::HighCut12: result.sections[0] = cut(omega, q, false); break;
    case EqEight::Notch: result.sections[0] = notch(omega, q); break;
    case EqEight::LowShelf:
    case EqEight::HighShelf: result.sections[0] = shelf(omega, q, db, type == EqEight::HighShelf); break;
    default:
        result.sections[0] = peak(omega, (2. * std::asinh(1. / (2. * q))) / std::log(2.),
                                  std::pow(10., db / 20.), std::pow(10., db / 40.));
        break;
    }
    return result;
}

struct Response {
    std::array<BandResponse, bands> filters;
    double rate;

    double ordinate(double position) const noexcept {
        const auto omega = 2. * std::numbers::pi * std::min(axisFrequencyAt(position), rate * .49999) / rate;
        const auto cos1 = std::cos(omega), sin1 = std::sin(omega);
        const auto cos2 = 2. * cos1 * cos1 - 1., sin2 = 2. * sin1 * cos1;
        double db = 0.;
        for (const auto &filter : filters) {
            for (std::size_t i = 0; i < filter.size; ++i) {
                const auto &section = filter.sections[i];
                const auto numerator = std::hypot(section.b0 + section.b1 * cos1 + section.b2 * cos2,
                                                  section.b1 * sin1 + section.b2 * sin2);
                const auto denominator = std::hypot(1. + section.a1 * cos1 + section.a2 * cos2,
                                                    section.a1 * sin1 + section.a2 * sin2);
                db += 20. * std::log10(std::max(numerator, 1.e-12) / std::max(denominator, 1.e-12));
            }
        }
        return .5 + db / dbSpan;
    }
};

inline Response response(const DevicePanelData &data, int curve, double rate) noexcept {
    const auto effectiveRate = std::clamp(std::isfinite(rate) ? rate : defaultRate, 8000., 384000.) *
                               (value(data, numericId(qualityId)) >= .5 ? 2. : 1.);
    const bool adaptive = value(data, numericId(adaptiveId), 1.) >= .5;
    const double scale = 4. * value(data, numericId(scaleId), .75) - 2.;
    const int audition = static_cast<int>(std::lround(8. * value(data, numericId(auditionId))));
    Response result{{}, effectiveRate};
    for (int band = 0; band < bands; ++band)
        result.filters[static_cast<std::size_t>(band)] = bandResponse(data, curve, band, effectiveRate, adaptive, scale, audition);
    return result;
}

constexpr std::array<std::string_view, bands> bandLabels{"1", "2", "3", "4", "5", "6", "7", "8"};
constexpr std::array<std::string_view, bands> bandOnIds{
    "band-on-1", "band-on-2", "band-on-3", "band-on-4", "band-on-5", "band-on-6", "band-on-7", "band-on-8"};
constexpr std::array<std::string_view, bands> bandTypeIds{
    "band-type-1", "band-type-2", "band-type-3", "band-type-4", "band-type-5", "band-type-6", "band-type-7", "band-type-8"};
constexpr std::array<std::uint32_t, bands> bandColours{
    0xffffa93a, 0xffc479ff, 0xff62d36b, 0xfff2c53d, 0xffef83a8, 0xff9c94f6, 0xff4fc3ea, 0xff4dd9b1};
constexpr std::array<std::string_view, 3> modes{"Stereo", "L / R", "M / S"};
constexpr std::array<std::string_view, 2> banks{"A", "B"};
constexpr std::array<std::string_view, 9> auditionBands{"Off", "1", "2", "3", "4", "5", "6", "7", "8"};
constexpr std::array<std::string_view, 8> filterTypes{
    "Low Cut 48 dB/oct", "Low Cut 12 dB/oct", "Low Shelf", "Peak", "Notch", "High Shelf", "High Cut 12 dB/oct", "High Cut 48 dB/oct"};

constexpr Area screen{144, 45, 692, 733};
constexpr int cellStart = screen.x, cellStride = screen.w / bands, cellY = 802, cellHeight = 97;
constexpr std::string_view selectedFreq = "band-frequency", selectedGain = "band-gain", selectedQ = "band-q";

inline constexpr auto controls = [] {
    std::array<Control, 10 + 2 * bands> result{{
        {selectedFreq, {26, 103, 103, 211}, Style::Main, "Freq"},
        {selectedGain, {26, 369, 103, 211}, Style::Main, "Gain"},
        {selectedQ, {27, 633, 101, 211}, Style::Main, "Q"},
        {"81", {850, 87, 132, 71}, Style::Choices, "Mode", modes},
        {"82", {899, 179, 83, 66}, Style::Choices, "Edit", banks},
        {"83", {850, 264, 132, 69}, Style::Switch, "Adaptive Q"},
        {"84", {850, 349, 132, 67}, Style::Field, "Scale"},
        {"85", {857, 471, 118, 216}, Style::Main, "Gain"},
        {"86", {850, 849, 132, 62}, Style::Menu, "Audition", auditionBands},
        {"87", {850, 922, 132, 62}, Style::Switch, "Hi Quality"},
    }};
    for (int band = 0; band < bands; ++band) {
        const auto i = static_cast<std::size_t>(band);
        const auto x = cellStart + band * cellStride;
        result[10 + 2 * i] = {bandOnIds[i], {x + 5, cellY + 13, 31, cellHeight - 26},
                              Style::Switch, bandLabels[i], {}, band};
        result[11 + 2 * i] = {bandTypeIds[i], {x + 39, cellY + 13, cellStride - 49, cellHeight - 26},
                              Style::Menu, " ", filterTypes, band};
    }
    return result;
}();

inline int selectedBand(const Selection &selection) noexcept {
    return std::clamp(selection.index[0], 0, bands - 1);
}

inline std::string_view resolve(std::string_view id, const DevicePanelData &data, const Selection &selection) noexcept {
    if (id.empty() || (id.front() >= '0' && id.front() <= '9')) return id;
    const auto currentBank = bank(data);
    const auto currentBand = selectedBand(selection);
    if (id == selectedFreq) return numericId(parameter(currentBank, currentBand, Frequency));
    if (id == selectedGain) return numericId(parameter(currentBank, currentBand, Gain));
    if (id == selectedQ) return numericId(parameter(currentBank, currentBand, Resonance));
    for (int band = 0; band < bands; ++band) {
        const auto i = static_cast<std::size_t>(band);
        if (id == bandOnIds[i]) return numericId(parameter(currentBank, band, On));
        if (id == bandTypeIds[i]) return numericId(parameter(currentBank, band, Type));
    }
    return {};
}

inline bool controlEnabled(std::string_view id, const DevicePanelData &data, const Selection &) noexcept {
    return id != numericId(editId) || value(data, numericId(modeId)) > .25;
}

inline std::uint32_t tint(std::string_view id, const DevicePanelData &data, const Selection &selection) noexcept {
    if (id == selectedFreq || id == selectedGain || id == selectedQ)
        return bandColours[static_cast<std::size_t>(selectedBand(selection))];
    for (std::size_t i = 0; i < bandOnIds.size(); ++i) {
        if (id == bandOnIds[i]) return bandColours[i];
    }
    // The common renderer may pass the resolved declaration rather than its logical control.
    const auto currentBank = bank(data);
    for (int band = 0; band < bands; ++band) {
        if (id == numericId(parameter(currentBank, band, On)) ||
            id == numericId(parameter(currentBank, band, Frequency)) ||
            id == numericId(parameter(currentBank, band, Gain)) ||
            id == numericId(parameter(currentBank, band, Resonance)))
            return bandColours[static_cast<std::size_t>(band)];
    }
    return 0;
}

inline void curveSamples(const DevicePanelData &data, const Selection &, double rate, std::span<float> result) noexcept {
    const auto graph = response(data, bank(data), rate);
    const auto intervals = static_cast<double>(std::max<std::size_t>(result.size(), 2) - 1);
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = static_cast<float>(std::clamp(graph.ordinate(static_cast<double>(i) / intervals), 0., 1.));
}

inline std::size_t handles(const DevicePanelData &data, const Selection &, std::span<Handle> result) noexcept {
    const auto currentBank = bank(data);
    const auto filterResponse = response(data, currentBank, defaultRate);
    std::size_t used = 0;
    for (int band = 0; band < bands && used < result.size(); ++band) {
        if (value(data, numericId(parameter(currentBank, band, On))) < .5) continue;
        const auto frequency = numericId(parameter(currentBank, band, Frequency));
        const auto gain = numericId(parameter(currentBank, band, Gain));
        const auto type = filterType(value(data, numericId(parameter(currentBank, band, Type))));
        const auto horizontal = std::clamp(axisPositionOf(frequencyAt(value(data, frequency))), 0., 1.);
        const auto vertical = std::clamp(filterResponse.ordinate(horizontal), .055, .945);
        const auto i = static_cast<std::size_t>(band);
        result[used++] = {.x = static_cast<float>(horizontal), .y = static_cast<float>(vertical),
                          .xParameter = frequency, .yParameter = hasGain(type) ? gain : std::string_view{},
                          .select = band, .colour = bandColours[i], .label = bandLabels[i], .relativeY = hasGain(type)};
    }
    return used;
}

inline double dragValue(std::string_view id, const DevicePanelData &, const Selection &,
                        double position) noexcept {
    for (int curve = 0; curve < 2; ++curve) {
        for (int band = 0; band < bands; ++band) {
            if (id == numericId(parameter(curve, band, Frequency))) {
                const auto hz = axisFrequencyAt(std::clamp(position, 0., 1.));
                return std::log(hz / lowHz) / std::log(highHz / lowHz);
            }
        }
    }
    return position;
}

inline juce::String sliderText(std::string_view id, const DevicePanelData &data, const Selection &selection) {
    static constexpr std::array<const char *, 8> shapeGlyphs{
        "\xe2\x94\x8c", "\xe2\x95\xb1", "\xe2\x95\xb1\xe2\x94\x80", "\xe2\x8c\x92", "\xe2\x8c\x84",
        "\xe2\x94\x80\xe2\x95\xb1", "\xe2\x95\xb2", "\xe2\x94\x90"};
    const auto currentBank = bank(data);
    for (int band = 0; band < bands; ++band) {
        const auto i = static_cast<std::size_t>(band);
        if (id == bandTypeIds[i] || id == numericId(parameter(currentBank, band, Type))) {
            const auto type = filterType(value(data, numericId(parameter(currentBank, band, Type))));
            return juce::String::fromUTF8(shapeGlyphs[static_cast<std::size_t>(type)]);
        }
    }
    const auto currentBand = selectedBand(selection);
    const auto frequency = numericId(parameter(currentBank, currentBand, Frequency));
    if (id == selectedFreq || id == frequency) {
        const auto hz = frequencyAt(value(data, frequency));
        return hz >= 1000. ? juce::String(hz / 1000., 2) + " kHz" : juce::String(hz, 1) + " Hz";
    }
    const auto gain = numericId(parameter(currentBank, currentBand, Gain));
    if (id == selectedGain || id == gain || id == numericId(outputId)) {
        const auto db = id == numericId(outputId) ? 48. * value(data, id, .5) - 24.
                                                   : dbSpan * (value(data, gain, .5) - .5);
        return (db > 0. ? "+" : "") + juce::String(db, 1) + " dB";
    }
    const auto q = numericId(parameter(currentBank, currentBand, Resonance));
    if (id == selectedQ || id == q) return juce::String(.1 * std::pow(180., value(data, q)), 2);
    return {};
}

inline void decorate(juce::Graphics &graphics, juce::Rectangle<float> bounds, const DevicePanelData &,
                     const Selection &selection, const engine::Snapshot *) {
    const auto area = [&](Area section) {
        const auto w = bounds.getWidth() / 1000.f, h = bounds.getHeight() / 1000.f;
        return juce::Rectangle<float>{bounds.getX() + static_cast<float>(section.x) * w,
                                      bounds.getY() + static_cast<float>(section.y) * h,
                                      static_cast<float>(section.w) * w, static_cast<float>(section.h) * h};
    };
    const auto currentBand = selectedBand(selection);
    for (int band = 0; band < bands; ++band) {
        auto cell = area({cellStart + band * cellStride, cellY, cellStride - 6, cellHeight});
        graphics.setColour(look::display);
        graphics.fillRoundedRectangle(cell, 3.f);
        graphics.setColour(band == currentBand ? look::text : look::outline);
        graphics.drawRoundedRectangle(cell, 3.f, 1.f);
    }
    graphics.setColour(look::textDim);
    graphics.setFont(look::font(8.f, true));
    graphics.drawText("BAND " + juce::String(currentBand + 1), area({32, 45, 91, 52}), juce::Justification::centred);
    graphics.drawText("MODE", area({850, 42, 132, 38}), juce::Justification::centredLeft);
    graphics.drawText("EDIT", area({850, 179, 46, 66}), juce::Justification::centredLeft);

    const auto graph = area(screen).reduced(3.f, 2.f);
    graphics.setFont(look::font(7.5f));
    static constexpr std::array<std::pair<double, const char *>, 4> frequencyLabels{{
        {20., "20"}, {100., "100"}, {1000., "1k"}, {10000., "10k"}}};
    for (const auto &[hz, label] : frequencyLabels) {
        const auto x = graph.getX() + graph.getWidth() * static_cast<float>(axisPositionOf(hz));
        graphics.drawText(label, graph.withX(x).withWidth(24.f).withTop(graph.getBottom() - 11.f),
                          juce::Justification::centredLeft);
    }
    graphics.drawText("20k", graph.withTop(graph.getBottom() - 11.f), juce::Justification::centredRight);
    static constexpr std::array<std::pair<float, const char *>, 5> levelLabels{{
        {.1f, "+12"}, {.3f, "+6"}, {.5f, "0"}, {.7f, "-6"}, {.9f, "-12"}}};
    for (const auto &[amount, label] : levelLabels) {
        const auto y = graph.getY() + graph.getHeight() * amount;
        graphics.drawText(label, graph.withY(y - 6.f).withHeight(10.f), juce::Justification::centredRight);
    }
}

} // namespace eq_card

inline constexpr Profile eq{
    .uid = "org.adidaw.builtin.eq-eight",
    .face = {.width = 554, .controls = eq_card::controls, .graph = eq_card::screen,
             .meter = {900, 701, 34, 122}, .complete = true, .decoration = {0, 0, 1000, 1000}},
    .handles = eq_card::handles,
    .resolve = eq_card::resolve,
    .dragValue = eq_card::dragValue,
    .initial = {{{2, 0, 0}}},
    .decorate = eq_card::decorate,
    .enabled = eq_card::controlEnabled,
    .tint = eq_card::tint,
    .sliderText = eq_card::sliderText,
    .curveSamples = eq_card::curveSamples,
};

} // namespace adi::ui::builtin_card
