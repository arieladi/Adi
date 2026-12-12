// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "surge_eq_coefficients.hpp"
#include <array>
#include <cstddef>
#include <vector>
namespace adi::dsp {
class ReverbPath {
  public:
    enum Param {
        LowCutOn,
        Freq,
        HighCutOn,
        Width,
        SpinOn,
        SpinAmount,
        SpinRate,
        Shape,
        HighShelfOn,
        HighShelfFreq,
        HighShelfDecay,
        LowShelfOn,
        LowShelfFreq,
        LowShelfDecay,
        Diffusion,
        Scale,
        ChorusOn,
        ChorusAmount,
        ChorusRate,
        Predelay,
        Smooth,
        Size,
        Decay,
        Freeze,
        Flat,
        Cut,
        Stereo,
        Quality,
        Reflect,
        Diffuse,
        Mix,
        Density,
        Count
    };
    struct Range {
        double low, high, initial;
    };
    static constexpr Range ranges[Count] = {
        // DEV-22: Live 12.4's browser default where the control means what
        // Live's does. The initial input band spans the old 100–12000 Hz edges.
        {0, 1, 1},       {20, 20000, 1095.445115},    {0, 1, 0},       {.1, 10, 6.906890596},
        {0, 1, 1},       {0, 5, 0.5},        {0.01, 10, 0.2977}, {0, 100, 50},
        {0, 1, 1},       {500, 18000, 4500}, {0.1, 1, 0.7},   {0, 1, 0},
        {20, 2000, 90},  {0.1, 1, 0.75},     {0, 100, 100},   {.1, 8, 1},
        {0, 1, 1},       {0, 4, 0.02},       {0.01, 8, 0.02}, {0, 250, 2.5},
        {0, 2, 1},       {.22, 500, 100},     {.1, 60, 1.2},  {0, 1, 0},
        {0, 1, 1},       {0, 1, 1},          {0, 120, 100},   {0, 2, 2},
        {-120, 6, 0},     {-120, 6, 0},        {0, 100, 55}, {0, 100, 100}};   // Dry/Wet: Live's default 55 %
    struct History {
        std::array<std::vector<float>, 16> lines;
        std::array<std::vector<float>, 2> diffusers, predelay;
    };
    void render(const float *, const float *, float *, float *, std::size_t, History&, double) noexcept;
    struct Tap { double low = 0, high = 0; };
    std::array<Tap, 16> taps_{};
    surge_eq::Coeff inputBand_;
    std::array<double, 2> z1_{}, z2_{};
    double density_ = 1, reflection_ = 0;
    std::array<double, Count> p_{};
    std::size_t write_ = 0;
    double rate_ = 48000, size_ = 1, spin_ = 0, chorus_ = 0;
    bool started_ = false;
    bool dirty_ = true;
    std::size_t count_ = 16;
    double lowShelf_ = 0, highShelf_ = 0;
    double reflectGain_ = 1, diffuseScaled_ = 0.25;
    double predelayFrames_ = 0, injectedDelay_ = 0, diffusion_ = 0;
    double stereoScale_ = 100.0 / 120.0, dry_ = 1, wet_ = 0;
    std::array<double, 8> earlyGain_{};
    std::array<double, 2> diffuserDelay_{};
    std::array<double, 16> panL_{}, panR_{};
    std::array<double, 16> cachedTimes_{}, cachedHighRel_{}, cachedLowRel_{}, cachedDecayGain_{};
    void updateParameters() noexcept;
    void updateSizeCache() noexcept;
    double read(const std::vector<float> &, double) const noexcept;
};
class LiveReverb : public ReverbPath {
  public:
    LiveReverb();
    void prepare(double);
    void set(Param, double) noexcept;
    void process(const float *, const float *, float *, float *, std::size_t) noexcept;

  private:
    History history_;
    ReverbPath old_;
    std::array<double, Count> target_{};
    std::size_t length_ = 1, left_ = 0;
};
} // namespace adi::dsp
