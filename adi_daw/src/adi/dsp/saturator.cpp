/*
 * sst-waveshaper - an open source library of waveshaper algorithms
 * by the Surge Synth Team
 *
 * Copyright 2018-2025, various authors, as described in the GitHub
 * transaction log.
 *
 * sst-jucegui is released under the GNU General Public License 3 or later
 * as found in LICENSE.md in this repository.
 *
 * All source in sst-waveshapers available at
 * https://github.com/surge-synthesizer/sst-waveshapers
 */
// Scalar CLIP/TANH adaptation and Distortion-style pre/post shaper architecture.
// Other curves and oversampling are ADI implementations, not Live's private DSP.
#include "adi/dsp/saturator.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adi::dsp {
namespace {
double analog(double x, double threshold = .5) {
    const double a = std::abs(x);
    if (a <= threshold)
        return x;
    if (threshold >= 1)
        return std::clamp(x, -1., 1.);
    return std::copysign(
        threshold + (1 - threshold) * (1 - std::exp(-(a - threshold) / (1 - threshold))), x);
}
} // namespace
// High Quality's 4x resampling filter (DEV-22). Live 12.4 reports 3 samples
// for Saturator's default preset, which has High Quality on; the linear-phase
// 65-tap windowed sinc ADI used (cutoff 0.1125 of the 4x rate, Hann window,
// unity DC gain) delays 16 samples. This is that filter's minimum-phase
// version (real cepstrum, 65 536 points, truncated to 65 taps, renormalised
// to unity DC gain): the same magnitude, a low-frequency group delay of 7.12
// taps per pass, so 3.56 samples for the two passes at the base rate.
// Saturator reports Live's 3; the 0.56-sample remainder is stated, not hidden.
// test_saturator.cpp checks the table's properties.
const std::array<double, 65> &Saturator::resamplingFilter() noexcept {
    static constexpr std::array<double, 65> kMinimumPhase{
    0.0003293405348762169, 0.002176673440947512, 0.007911771045729179,
    0.020780631086244287, 0.0437213033832084, 0.07751952759266591,
    0.11905104515739558, 0.16063017245122582, 0.1912555678892358,
    0.19980219867352123, 0.17923421109096663, 0.13017873534186808,
    0.062140243222746895, -0.008595934842104575, -0.06397484847983334,
    -0.09035610338629377, -0.08343334258186878, -0.04980036303461106,
    -0.0043892673418461856, 0.035264070545582595, 0.055604149026011775,
    0.05179887286997291, 0.02876747200506284, -0.0017473371726911655,
    -0.026603853966077846, -0.03673099126302919, -0.03033284307825303,
    -0.012678575836145962, 0.0070783195151236334, 0.02033909447007628,
    0.022661868537916945, 0.0150388927342886, 0.002587498975775022,
    -0.008395448717446352, -0.013438791293596476, -0.011575026636660497,
    -0.005124455605031215, 0.0020025173153397713, 0.006431769127551455,
    0.006791690704173281, 0.003933381382309, 3.211050588102245e-05,
    -0.002770060573948034, -0.0034113391674449353, -0.0021807502805149407,
    -0.0002367458547505455, 0.001212951985304903, 0.001560688949378694,
    0.0009653382023900397, 5.5264163424560754e-05, -0.0005566934738829543,
    -0.0006223185518011642, -0.0002979883152396614, 7.324316724193997e-05,
    0.00023742769969847656, 0.0001697409881901787, 1.7135364022133357e-05,
    -6.759826665203861e-05, -4.913766292709773e-05, 9.392767549838501e-07,
    1.3169777278025054e-05, 7.742155280719074e-07, 1.2179299303154722e-08,
    6.618539050511837e-10, 1.2658897518109293e-10,
    };
    return kMinimumPhase;
}
void Saturator::prepare(double sr) noexcept {
    rate_ = std::isfinite(sr) && sr > 0 ? sr : 48000;
    current_ = {};
    remaining_ = 0;
    fade_ = static_cast<std::size_t>(std::clamp(.005 * rate_, 1., 1920.));
    started_ = false;
    (void)resamplingFilter();
    dirty_ = true;
}
void Saturator::set(Param id, double v) noexcept {
    // Live 12.4's ranges where ADI's control means the same (its shipped
    // default preset): Amt Lo +-36 dB, Frequency 30..18500 Hz, Output -36..0 dB.
    constexpr std::array<double, Count> lo{0, -36, -50,  0, 0, -36, -24, 30, 0.1, -36,
                                           0, 0,   -100, 0, 0, 0,   0.1, 0,  0},
        hi{7, 36, 0, 2, 1, 36, 24, 18500, 4, 0, 100, 100, 100, 100, 100, 100, 20, 1, 1};
    if (id < 0 || id >= Count || !std::isfinite(v))
        return;
    const auto i = static_cast<std::size_t>(id);
    const double clamped = std::clamp(v, lo[i], hi[i]);
    if (clamped != p_[i]) {
        p_[i] = clamped;
        dirty_ = true;
    }
}
void Saturator::Path::updateParameters(double rate) noexcept {
    constexpr double pi = std::numbers::pi;
    hq_ = p_[HiQuality] >= .5;
    colorOn_ = p_[ColorOn] >= .5;
    preDc_ = p_[PreDC] >= .5;
    factor_ = hq_ ? 4 : 1;
    curve_ = static_cast<int>(std::round(p_[CurveType]));
    postClip_ = p_[PostClip] >= 1.5 ? 2 : (p_[PostClip] >= .5 ? 1 : 0);
    const double sr = rate * factor_;
    drive_ = std::pow(10., p_[Drive] / 20);
    gain_ = std::pow(10., p_[Output] / 20);
    mix_ = p_[Mix] / 100;
    bassThreshold_ = std::pow(10., p_[BassThreshold] / 20);
    const double pole = std::exp(-2 * pi * 200 / sr), g = std::pow(10., p_[AmtLo] / 20);
    f_[0] = {1 + (g - 1) * (1 - pole), -pole, 0, -pole, 0};
    const double a = std::pow(10., p_[AmtHi] / 40),
                 w = 2 * pi * std::min(p_[Frequency], sr * .45) / sr,
                 alpha = std::sin(w) *
                         std::sinh(std::log(2.) * .5 * p_[Width] * w / std::max(1e-9, std::sin(w))),
                 den = 1 + alpha / a;
    f_[1] = {(1 + alpha * a) / den, -2 * std::cos(w) / den, (1 - alpha * a) / den,
             -2 * std::cos(w) / den, (1 - alpha / a) / den};
    const auto inverse = [](Filter c) {
        return Filter{1 / c.b0, c.a1 / c.b0, c.a2 / c.b0, c.b1 / c.b0, c.b2 / c.b0};
    };
    f_[2] = inverse(f_[1]);
    f_[3] = inverse(f_[0]);
    dc_ = std::exp(-2 * pi * 5 / rate);
    bassPole_ = std::exp(-2 * pi * 500 / sr);
}
double Saturator::Path::shape(double x, Lane &lane) const noexcept {
    switch (curve_) {
    case 0:
        return analog(x);
    case 1:
        // sin(atan(x)) approaches the crest with no hard knee.
        return x / std::sqrt(1 + x * x);
    case 2: {
        // Shape only the excess in the low band, leaving its complement
        // and everything below threshold untouched.
        lane.low += (1 - bassPole_) * (x - lane.low);
        lane.bass += (1 - bassPole_) * (lane.low - lane.bass);
        const double excess = std::max(0., std::abs(lane.bass) - bassThreshold_);
        // Parallel soft knee: retain half the excess even at high drive.
        const double correction = excess * (excess / (.125 + 2 * excess));
        return analog(x - std::copysign(correction, lane.bass), std::max(.9, bassThreshold_));
    }
    case 3: {
        const double xx = x * x;
        return std::clamp(x * (27 + xx) / (27 + 9 * xx), -1., 1.);
    }
    case 4: {
        const double z = std::clamp(x, -1., 1.);
        return 1.5 * z - .5 * z * z * z;
    }
    case 5: {
        // Keep the first fold intact, then ease the phase into the last
        // crest. Large peaks cannot sweep through ever more cycles.
        const double a = std::abs(x);
        const double phase = a <= 1.5 ? a : 1.5 + std::tanh(a - 1.5);
        return std::sin(std::numbers::pi * std::copysign(phase, x));
    }
    case 6:
        return std::clamp(x, -1., 1.);
    default: {
        const double damp = p_[Damp] / 100;
        const double z = std::copysign(std::max(0., std::abs(x) - damp), x);
        const double shaped = z * (.5 + p_[Linear] / 100) +
                              p_[Curve] / 100 * z * z * z / (1 + z * z) +
                              p_[Depth] / 100 * std::sin(std::numbers::pi * p_[Period] * z);
        return x + (shaped - x) * p_[ShaperDrive] / 100;
    }
    }
}
double Saturator::filter(double x, const Filter &c, std::array<double, 2> &z) noexcept {
    const double y = c.b0 * x + z[0];
    z[0] = c.b1 * x - c.a1 * y + z[1];
    z[1] = c.b2 * x - c.a2 * y;
    if (std::abs(z[0]) < 1e-30) {
        z[0] = 0;
    }
    if (std::abs(z[1]) < 1e-30) {
        z[1] = 0;
    }
    return y;
}
void Saturator::process(const float *il, const float *ir, float *ol, float *orr,
                        std::size_t n) noexcept {
    // Crossfade complete paths so discrete changes (including the sample
    // rate of the filters) never splice two unrelated outputs. During a
    // fade keep the latest target for the next transition.
    std::array<float, 64> left{}, right{};
    while (n) {
        if (dirty_ && !remaining_) {
            if (started_ && current_.p_ != p_) {
                previous_ = current_;
                remaining_ = fade_;
                const bool rateChange = current_.hq_ != (p_[HiQuality] >= .5);
                for (auto &lane : current_.lane_) {
                    if (rateChange) {
                        lane.up = lane.upDry = lane.down = {};
                        lane.pos = 0;
                    }
                    // The old transposed filter histories belong to the
                    // old coefficients. Fade in fresh states after a retune.
                    if (rateChange || !current_.colorOn_ || current_.p_[Frequency] != p_[Frequency] ||
                        current_.p_[Width] != p_[Width] || current_.p_[AmtHi] != p_[AmtHi] ||
                        current_.p_[AmtLo] != p_[AmtLo])
                        lane.z = {};
                    if (current_.curve_ != 2)
                        lane.low = lane.bass = 0;
                }
            }
            current_.p_ = p_;
            current_.updateParameters(rate_);
            dirty_ = false;
        }
        started_ = true;
        const auto count = remaining_ ? std::min({n, remaining_, left.size()}) : n;
        if (remaining_)
            previous_.render(il, ir, left.data(), right.data(), count);
        current_.render(il, ir, ol, orr, count);
        if (remaining_) {
            for (std::size_t i = 0; i < count; ++i) {
                const double t = static_cast<double>(--remaining_) / static_cast<double>(fade_);
                ol[i] = static_cast<float>(ol[i] + (left[i] - ol[i]) * t);
                orr[i] = static_cast<float>(orr[i] + (right[i] - orr[i]) * t);
            }
        }
        il += count;
        ir += count;
        ol += count;
        orr += count;
        n -= count;
    }
}
void Saturator::Path::render(const float *il, const float *ir, float *ol, float *orr,
                             std::size_t n) noexcept {
    const auto &fir_ = resamplingFilter();
    const bool hq = hq_, colorOn = colorOn_, preDc = preDc_;
    const int factor = factor_, postClip = postClip_;
    const double drive = drive_, gain = gain_, mix = mix_, dc = dc_;
    // DF-E37 (a): at a partial Dry/Wet with High Quality on, the dry is
    // upsampled beside the wet and mixed BEFORE the down-sampling filter,
    // so both pass the same two minimum-phase filters and share one phase
    // response. A plain 3-sample dry against them comb-filtered (-13.9 dB
    // at 18 kHz at 50 %). At 0 % the dry stays the exact 3-sample delay;
    // at 100 % there is no dry.
    const bool inLoop = hq && mix > 0 && mix < 1;
    for (std::size_t i = 0; i < n; ++i) {
        const std::array<double, 2> in{il[i], ir[i]};
        std::array<double, 2> out{};
        for (std::size_t c = 0; c < 2; ++c) {
            auto &l = lane_[c];
            double input = in[c];
            const double hp = input - l.dcIn + dc * l.dcOut;
            l.dcIn = input;
            l.dcOut = hp;
            if (std::abs(l.dcOut) < 1e-30) {
                l.dcOut = 0;
            }
            if (preDc)
                input = hp;
            l.dry[l.dryPos] = in[c];
            const double dry = hq ? l.dry[(l.dryPos + 1) & 3] : in[c];   // 3 samples, the reported latency
            l.dryPos = (l.dryPos + 1) & 3;
            double wet = 0;
            for (int k = 0; k < factor; ++k) {
                double x = input, xd = 0;
                if (hq) {
                    l.up[l.pos] = k == 0 ? input * 4 : 0;
                    l.upDry[l.pos] = k == 0 ? in[c] * 4 : 0;
                    x = 0;
                    // Only every 4th entry in the zero-stuffed buffers is nonzero (j == k mod 4).
                    for (std::size_t j = static_cast<std::size_t>(k); j < 65; j += 4) {
                        const std::size_t idx = l.pos >= j ? l.pos - j : l.pos + 65 - j;
                        x += fir_[j] * l.up[idx];
                    }
                    if (inLoop) {
                        for (std::size_t j = static_cast<std::size_t>(k); j < 65; j += 4) {
                            const std::size_t idx = l.pos >= j ? l.pos - j : l.pos + 65 - j;
                            xd += fir_[j] * l.upDry[idx];
                        }
                    }
                }
                if (colorOn) {
                    x = filter(x, f_[0], l.z[0]);
                    x = filter(x, f_[1], l.z[1]);
                }
                x = shape(x * drive, l);
                if (colorOn) {
                    x = filter(x, f_[2], l.z[2]);
                    x = filter(x, f_[3], l.z[3]);
                }
                if (hq) {
                    l.down[l.pos] = inLoop ? xd + (x - xd) * mix : x;
                    if (k == 0) {
                        double y = 0;
                        for (std::size_t j = 0; j < 65; ++j) {
                            const std::size_t idx = l.pos >= j ? l.pos - j : l.pos + 65 - j;
                            y += fir_[j] * l.down[idx];
                        }
                        wet = y;
                    }
                    if (++l.pos == 65)
                        l.pos = 0;
                } else
                    wet = x;
            }
            double combined = inLoop ? wet : dry + (wet - dry) * mix;
            if (postClip == 2)
                combined = std::clamp(combined, -1., 1.);
            else if (postClip == 1)
                combined = analog(combined);
            out[c] = gain * combined;
        }
        ol[i] = static_cast<float>(out[0]);
        orr[i] = static_cast<float>(out[1]);
    }
}
} // namespace adi::dsp
