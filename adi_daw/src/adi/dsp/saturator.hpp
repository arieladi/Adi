// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
namespace adi::dsp {
class Saturator {
  public:
    enum Param {
        CurveType,
        Drive,
        BassThreshold,
        PostClip,
        ColorOn,
        AmtLo,
        AmtHi,
        Frequency,
        Width,
        Output,
        Mix,
        ShaperDrive,
        Curve,
        Depth,
        Linear,
        Damp,
        Period,
        HiQuality,
        PreDC,
        Count
    };
    void prepare(double) noexcept;
    void set(Param, double) noexcept;
    /// Live 12.4 reports 3 samples with High Quality (its default) and 0 without.
    int latency() const noexcept { return p_[HiQuality] >= .5 ? 3 : 0; }
    /// The 4x resampling filter, minimum phase (see saturator.cpp).
    static const std::array<double, 65> &resamplingFilter() noexcept;
    void process(const float *, const float *, float *, float *, std::size_t) noexcept;

  private:
    struct Filter {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    };
    struct Lane {
        std::array<std::array<double, 2>, 4> z{};
        std::array<double, 65> up{}, down{};
        std::array<double, 65> upDry{};   ///< DF-E37 (a): the dry, upsampled beside the wet
        std::array<double, 4> dry{};
        std::size_t pos = 0, dryPos = 0;
        double dcIn = 0, dcOut = 0, low = 0, bass = 0;
    };
    // Live 12.4's default preset: Bass Shaper threshold -50 dB, Color on,
    // Waveshaper Drive 100 %, High Quality on.
    std::array<double, Count> p_{0, 0, -50, 0, 1, 0, 0, 1000, 1, 0, 100, 100, 0, 0, 50, 0, 1, 1, 0};
    struct Path {
        std::array<Lane, 2> lane_{};
        std::array<double, Count> p_{};
        std::array<Filter, 4> f_{};
        bool hq_ = true, colorOn_ = true, preDc_ = false;
        int factor_ = 4, curve_ = 0, postClip_ = 0;
        double drive_ = 1, gain_ = 1, mix_ = 1, bassThreshold_ = 1, dc_ = 0, bassPole_ = 0;
        void updateParameters(double rate) noexcept;
        double shape(double, Lane &) const noexcept;
        void render(const float *, const float *, float *, float *, std::size_t) noexcept;
    };
    Path current_{}, previous_{};
    double rate_ = 48000;
    std::size_t remaining_ = 0, fade_ = 1;
    bool dirty_ = true, started_ = false;
    static double filter(double, const Filter &, std::array<double, 2> &) noexcept;
};
} // namespace adi::dsp
