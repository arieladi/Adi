// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_spectrum_plot.hpp"
#include "ui_look.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace adi::ui {
SpectrumAxis spectrumAxis(SpectrumLook look) noexcept {
    switch (look) {
        case SpectrumLook::Span:    return {20., 20000., -18, -78, 6};
        case SpectrumLook::BluPrint:return {10., 30000.,   0, -100, 10};
        case SpectrumLook::Live:    return {10., 24000.,   0, -120, 12};
    }
    return spectrumAxis(SpectrumLook::Span);
}
double SpectrumAxis::positionForHz(double hz) const noexcept { return std::log(hz / lowHz) / std::log(highHz / lowHz); }
double SpectrumAxis::hzAt(double unit) const noexcept { return lowHz * std::pow(highHz / lowHz, unit); }
float SpectrumAxis::positionForDb(float db) const noexcept {
    if (!std::isfinite(db)) return 1.f;
    return std::clamp((static_cast<float>(topDb) - db) / static_cast<float>(topDb - bottomDb), 0.f, 1.f);
}
void SpectrumPlot::setLook(SpectrumLook next) {
    if (look_ == next) return;
    look_ = next; grid_ = {}; fftSize_ = 0;
}
juce::Colour SpectrumPlot::primaryColour() const noexcept {
    switch (look_) {
        case SpectrumLook::Span: return juce::Colour(0xffb2da57);
        case SpectrumLook::BluPrint: return juce::Colour(0xff719dff);
        case SpectrumLook::Live: return juce::Colour(0xff55cfeb);
    }
    return look::value;
}
juce::Rectangle<int> SpectrumPlot::grid(juce::Graphics &g, juce::Rectangle<int> area) {
    if (area.getWidth() <= 4 || area.getHeight() <= 4) return {};
    if (grid_.getBounds() != area.withZeroOrigin()) rebuildGrid(area.getWidth(), area.getHeight());
    g.drawImageAt(grid_, area.getX(), area.getY());
    return inner_.translated(area.getX(), area.getY());
}
void SpectrumPlot::rebuildGrid(int width, int height) {
    grid_ = juce::Image(juce::Image::RGB, width, height, true, juce::SoftwareImageType());
    juce::Graphics g(grid_);
    const bool live = look_ == SpectrumLook::Live, blue = look_ == SpectrumLook::BluPrint;
    const auto bg = blue ? juce::Colour(0xff192131) : live ? juce::Colour(0xff26282a) : juce::Colour(0xff222420);
    g.setGradientFill(juce::ColourGradient(bg.brighter(.1f), 0, 0, bg.darker(.22f), 0, static_cast<float>(height), false));
    g.fillAll();
    const auto axis = spectrumAxis(look_);
    const bool labels = width >= 100 && height >= 55;
    const int hLabel = labels ? 13 : 0, dbLabel = labels ? 24 : 0;
    inner_ = grid_.getBounds().reduced(1).withTrimmedBottom(live ? 0 : hLabel)
             .withTrimmedRight(live ? 0 : dbLabel);
    if (inner_.isEmpty()) return;
    const int dbStride = std::max(1, (axis.topDb - axis.bottomDb) * 14 / (axis.divisionDb * inner_.getHeight()) + 1);
    g.setFont(look::font(9.f));
    const auto labelsColour = juce::Colour(0xffbdc1c3);
    for (int db = axis.topDb, i = 0; db >= axis.bottomDb; db -= axis.divisionDb, ++i) {
        const int y = inner_.getY() + juce::roundToInt(axis.positionForDb(static_cast<float>(db)) * static_cast<float>(inner_.getHeight()-1));
        g.setColour(bg.brighter(.22f)); g.drawHorizontalLine(y, static_cast<float>(inner_.getX() + (live ? dbLabel : 0)), static_cast<float>(inner_.getRight()));
        if (labels && i % dbStride == 0) {
            g.setColour(labelsColour);
            g.drawText(juce::String(db), live ? 0 : inner_.getRight(), std::clamp(y-5, 0, height-11), dbLabel, 11,
                       live ? juce::Justification::centredLeft : juce::Justification::centredRight);
        }
    }
    int previousEnd = -100;
    for (int decade = 10; decade <= 10000; decade *= 10) {
        for (int step = 1; step <= 9; ++step) {
            const int hz = decade * step;
            if (hz < axis.lowHz || hz > axis.highHz) continue;
            const int x = inner_.getX() + juce::roundToInt(axis.positionForHz(hz) * (inner_.getWidth()-1));
            if (live && x < dbLabel) continue;
            g.setColour(bg.brighter(step == 1 ? .30f : .11f));
            g.drawVerticalLine(x, static_cast<float>(inner_.getY()), static_cast<float>(inner_.getBottom()));
            const bool tick = step == 1 || (!live && (step == 2 || (blue ? step == 5 : step == 3 || step == 4 || step == 6 || step == 8)));
            if (!labels || !tick) continue;
            const auto label = hz >= 1000 ? juce::String(hz / 1000) + "k" : juce::String(hz);
            const int textWidth = static_cast<int>(label.length()) * 6 + 2;
            const int left = std::clamp(x - textWidth / 2, 0, width - textWidth);
            if (left < previousEnd + 2) continue;
            previousEnd = left + textWidth;
            g.setColour(labelsColour);
            g.drawText(label, left, live ? 0 : height-hLabel, textWidth, hLabel, juce::Justification::centred);
        }
    }
}
void SpectrumPlot::prepareBins(double rate, int size, std::size_t count) {
    if (rate == sampleRate_ && size == fftSize_ && count == binCount_) return;
    const auto axis = spectrumAxis(look_);
    xPositions_.clear();
    sampleRate_ = rate; fftSize_ = size; binCount_ = count;
    if (!(rate > 0.) || !std::isfinite(rate) || size <= 0) return;
    const auto hzPerBin = rate / size;
    firstBin_ = static_cast<std::size_t>(std::ceil(axis.lowHz / hzPerBin));
    const auto last = std::min(count, static_cast<std::size_t>(std::floor(std::min(axis.highHz, rate / 2.) / hzPerBin)) + 1);
    if (firstBin_ >= last) return;
    xPositions_.reserve(last-firstBin_);
    for (auto i = firstBin_; i < last; ++i)
        xPositions_.push_back(static_cast<float>(axis.positionForHz(static_cast<double>(i) * hzPerBin)));
}
void SpectrumPlot::trace(juce::Graphics &g, juce::Rectangle<int> graph, double rate, int size,
                         std::span<const float> bins, std::span<const float> offsets, juce::Colour colour, bool primary) {
    if (graph.isEmpty() || (!offsets.empty() && offsets.size() != bins.size())) return;
    prepareBins(rate, size, bins.size());
    if (xPositions_.empty()) return;
    const auto bounds = graph.toFloat();
    const auto axis = spectrumAxis(look_);
    juce::Path line;
    const float w = bounds.getWidth()-1.f, h = bounds.getHeight()-1.f;
    for (std::size_t n = 0; n < xPositions_.size(); ++n) {
        const auto i = firstBin_ + n;
        const float x = bounds.getX() + w*xPositions_[n];
        const float y = bounds.getY() + h*axis.positionForDb(bins[i] + (offsets.empty() ? 0.f : offsets[i]));
        if (n == 0) line.startNewSubPath(x, y); else line.lineTo(x, y);
    }
    juce::Graphics::ScopedSaveState save(g); g.reduceClipRegion(graph);
    if (primary && look_ != SpectrumLook::Live) {
        auto fill = line;
        fill.lineTo(bounds.getX()+w*xPositions_.back(), bounds.getBottom());
        fill.lineTo(bounds.getX()+w*xPositions_.front(), bounds.getBottom()); fill.closeSubPath();
        g.setGradientFill(juce::ColourGradient(colour.withAlpha(.56f), 0, bounds.getY(), colour.withAlpha(.10f), 0, bounds.getBottom(), false));
        g.fillPath(fill);
    }
    g.setColour(colour); g.strokePath(line, juce::PathStrokeType(1.3f));
}
} // namespace adi::ui
