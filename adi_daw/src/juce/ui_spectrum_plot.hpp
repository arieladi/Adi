// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <span>
#include <vector>

namespace adi::ui {
enum class SpectrumLook { Span, BluPrint, Live };

struct SpectrumAxis {
    double lowHz, highHz;
    int topDb, bottomDb, divisionDb;
    double positionForHz(double) const noexcept;
    double hzAt(double position) const noexcept;
    float positionForDb(float) const noexcept;
};
SpectrumAxis spectrumAxis(SpectrumLook) noexcept;

// Only the immutable bin coordinates and static grid are cached. The level,
// average and held comparison arrays belong to their respective readers.
class SpectrumPlot {
  public:
    void setLook(SpectrumLook);
    SpectrumLook look() const noexcept { return look_; }
    juce::Colour primaryColour() const noexcept;
    juce::Rectangle<int> grid(juce::Graphics &, juce::Rectangle<int> area);
    void trace(juce::Graphics &, juce::Rectangle<int> graph, double sampleRate, int fftSize,
               std::span<const float> bins, std::span<const float> displayOffsets,
               juce::Colour colour, bool primary);
  private:
    void rebuildGrid(int width, int height);
    void prepareBins(double sampleRate, int fftSize, std::size_t count);
    SpectrumLook look_ = SpectrumLook::Span;
    juce::Image grid_;
    juce::Rectangle<int> inner_;
    double sampleRate_ = 0;
    int fftSize_ = 0;
    std::size_t binCount_ = 0, firstBin_ = 0;
    std::vector<float> xPositions_;
};
} // namespace adi::ui
