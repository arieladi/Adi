// SPDX-License-Identifier: MIT
#include "adi/dsp/utility.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adi::dsp {
double Utility::FilterState::step(const Biquad &c, double input) noexcept {
    const double output = c.b0 * input + z1;
    z1 = c.b1 * input - c.a1 * output + z2;
    z2 = c.b2 * input - c.a2 * output;
    if (std::abs(z1) < 1e-30) z1 = 0;
    if (std::abs(z2) < 1e-30) z2 = 0;
    return output;
}
void Utility::prepare(double rate) noexcept {
    rate_ = std::isfinite(rate) && rate > 0 ? rate : 48000;
    bassState_ = sideState_ = {};
    dcIn_ = {};
    dcOut_ = {};
    started_ = false;
    dc_ = std::exp(-2 * std::numbers::pi * 5 / rate_);
    set(BassFreq, p_[BassFreq]);
    balance_ = p_[Balance] / 100;
}
void Utility::set(Param id, double value) noexcept {
    constexpr std::array<double, Count> lo{0, 0, 0, 0, 0, -100, 0, 0, 50, 0, -120, -100, 0, 0};
    constexpr std::array<double, Count> hi{1, 1, 3, 400, 1, 100, 1, 1, 500, 1, 35, 100, 1, 1};
    if (id < 0 || id >= Count || !std::isfinite(value))
        return;
    const auto i = static_cast<std::size_t>(id);
    p_[i] = std::clamp(value, lo[i], hi[i]);
    if (id == BassFreq) {
        bassLow_ = lowPass(rate_, p_[BassFreq], 1 / std::numbers::sqrt2);
        sideHigh_ = highPass(rate_, p_[BassFreq], 1 / std::numbers::sqrt2);
    }
}
void Utility::process(const float *il, const float *ir, float *ol, float *orr,
                      std::size_t n) noexcept {
    const double target = p_[Mute] >= .5 || p_[Gain] <= -120 ? 0 : std::pow(10., p_[Gain] / 20),
                 pan = p_[Balance] / 100;
    const int mode = static_cast<int>(std::round(p_[Channel]));
    const bool mono = p_[Mono] >= .5, stereo = mode == 1 || mode == 3;
    const bool ms = stereo && !mono && p_[MidSideMode] >= .5;
    const bool bass = !mono && p_[BassMono] >= .5;
    const bool listen = bass && p_[BassAudition] >= .5;
    const double left = p_[PhaseL] >= .5 ? -1 : 1, right = p_[PhaseR] >= .5 ? -1 : 1;
    const double m = ms ? 1 - std::max(0., p_[MidSide] / 100) : 1;
    const double width = ms ? 1 + std::min(0., p_[MidSide] / 100) : p_[Width] / 100;
    const double s = stereo ? width * (mode == 3 ? -.5 : .5) : 0;
    const std::array<double, 7> next{
        left * (stereo ? .5 * m : double(mode == 0)), right * (stereo ? .5 * m : double(mode == 2)),
        left * s, -right * s, double(stereo && !mono && !bass), double(stereo && bass && !listen), double(listen)};
    if (next != destination_) {
        destination_ = next;
        remaining_ = static_cast<int>(std::clamp(std::round(rate_ * .005), 1., 3840.));
    }
    if (!started_) {
        route_ = destination_;
        remaining_ = 0;
        gain_ = target;
        balance_ = pan;
        started_ = true;
    }
    const double ramp = 1 - std::exp(-1 / (rate_ * 0.005));
    for (std::size_t i = 0; i < n; ++i) {
        if (remaining_ > 0) {
            for (std::size_t j = 0; j < route_.size(); ++j)
                route_[j] += (destination_[j] - route_[j]) / remaining_;
            --remaining_;
        }
        // Pd may reuse the input buffers. Keep both crossover paths warm.
        double mid = il[i] * route_[0] + ir[i] * route_[1];
        double side = il[i] * route_[2] + ir[i] * route_[3];
        const double low = bassState_.step(bassLow_, mid);
        const double high = sideState_.step(sideHigh_, side);
        mid += (low - mid) * route_[6];
        side = side * route_[4] + high * route_[5];
        std::array<double, 2> values{mid + side, mid - side};
        gain_ += (target - gain_) * ramp;
        balance_ += (pan - balance_) * ramp;
        if (std::abs(target - gain_) < 1e-12)
            gain_ = target;
        if (std::abs(pan - balance_) < 1e-12) {
            balance_ = pan;
        }
        for (std::size_t c = 0; c < 2; ++c) {
            const double x = values[c];
            const double filtered = x - dcIn_[c] + dc_ * dcOut_[c];
            dcIn_[c] = x;
            dcOut_[c] = std::abs(filtered) < 1e-30 ? 0 : filtered;
            if (p_[DC] >= 0.5)
                values[c] = filtered;
        }
        ol[i] = static_cast<float>(values[0] * gain_ * (1 - std::max(0., balance_)));
        orr[i] = static_cast<float>(values[1] * gain_ * (1 + std::min(0., balance_)));
    }
}
} // namespace adi::dsp
