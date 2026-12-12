// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <vector>
namespace adi::dsp {
class ChorusPath {
  public:
    enum Param {
        Mode,
        HighPassOn,
        HighPass,
        Width,
        DelayAuto,
        Time,
        Taps,
        Offset,
        Shape,
        Rate,
        Amount,
        Feedback,
        Invert,
        Output,
        Warmth,
        Mix,
        Count
    };
    using Ring = std::array<std::vector<float>, 2>;
    void render(const float *, const float *, float *, float *, std::size_t, Ring&, double) noexcept;
    // Live 12.4's default (DEV-22): High-Pass 50 Hz, Rate 0.9 Hz, Amount 50 %.
    std::array<double, Count> p_{0, 0, 50, 100, 1, 10, 2, 0, 0, .9, 50, 0, 0, 0, 0, 50};
    std::array<double, 2> low_{}, warm_{}, feedback_{};
    std::size_t write_ = 0;
    double rate_ = 48000, phase_ = 0, fastPhase_ = 0;
    double read(const Ring&, std::size_t, double) const noexcept;
};
class ChorusEnsemble : public ChorusPath {
  public:
    void prepare(double);
    void set(Param, double) noexcept;
    void process(const float *, const float *, float *, float *, std::size_t) noexcept;

  private:
    Ring ring_;
    ChorusPath old_;
    std::array<double, Count> target_ = p_;
    std::size_t length_ = 1, left_ = 0;
    bool started_ = false;
};
} // namespace adi::dsp
