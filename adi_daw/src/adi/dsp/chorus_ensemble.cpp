/*
 * Surge XT - a free and open source hybrid synthesizer,
 * built by Surge Synth Team
 *
 * Learn more at https://surge-synthesizer.github.io/
 *
 * Copyright 2018-2024, various authors, as described in the GitHub
 * transaction log.
 *
 * Surge XT is released under the GNU General Public Licence v3
 * or later (GPL-3.0-or-later). The license is found in the "LICENSE"
 * file in the root of this repository, or at
 * https://www.gnu.org/licenses/gpl-3.0.en.html
 *
 * Surge was a commercial product from 2004-2018, copyright and ownership
 * held by Claes Johanson at Vember Audio during that period.
 * Claes made Surge open source in September 2018.
 *
 * All source for Surge XT is available at
 * https://github.com/surge-synthesizer/surge
 */
// Scalar adaptation of ChorusEffect and BBDEnsembleEffect's modulated tap network.
// ADI uses Live's control topology and cubic digital reads, not the BBD circuit.
#include "adi/dsp/chorus_ensemble.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adi::dsp {
namespace {
double clean(double x) noexcept {
    // 1e-30 is -600 dB amplitude, far below float audio; kill recursive tails
    // before double denormals, independent of the host's floating-point mode.
    return std::abs(x) < 1e-30 ? 0 : x;
}
} // namespace
void ChorusEnsemble::prepare(double sr) {
    rate_ = std::isfinite(sr) && sr > 0 ? sr : 48000;
    for (auto &b : ring_)
        b.assign(static_cast<std::size_t>(rate_ * .1) + 8, 0);
    low_ = {};
    warm_ = {};
    feedback_ = {};
    phase_ = fastPhase_ = 0;
    write_ = left_ = 0;
    length_ = static_cast<std::size_t>(std::clamp(rate_ * .005, 1., 1920.));
    started_ = false;
}
void ChorusEnsemble::set(Param id, double v) noexcept {
    constexpr std::array<double, Count> lo{0, 0, 20, 0, 0, 1, 1, 0, 0, 0.01, 0, 0, 0, -60, 0, 0},
        hi{2, 1, 2000, 200, 1, 40, 2, 180, 100, 20, 100, 99, 1, 6, 100, 100};
    if (id < 0 || id >= Count || !std::isfinite(v))
        return;
    const auto i = static_cast<std::size_t>(id);
    target_[i] = std::clamp(v, lo[i], hi[i]);
}
double ChorusPath::read(const Ring& ring_, std::size_t c, double delay) const noexcept {
    const auto &b = ring_[c];
    const double d = std::clamp(delay, 2., static_cast<double>(b.size() - 3));
    const auto whole = static_cast<std::size_t>(d);
    const double f = d - static_cast<double>(whole);
    const auto at = (write_ + b.size() - whole) % b.size();
    const double a = b[(at + 1) % b.size()], v = b[at], w = b[(at + b.size() - 1) % b.size()],
                 z = b[(at + b.size() - 2) % b.size()];
    return v + .5 * f * (w - a + f * (2 * a - 5 * v + 4 * w - z + f * (3 * (v - w) + z - a)));
}
void ChorusEnsemble::process(const float *il, const float *ir, float *ol, float *orr,
                             std::size_t n) noexcept {
    if (ring_[0].empty()) {
        std::fill(ol, ol + n, 0.f);
        std::fill(orr, orr + n, 0.f);
        return;
    }
    // Share the delay lines. Crossfade the feedback written into them
    // as well as the outputs so the switch cannot recur one tap later.
    float a = 0, b = 0;
    while (n) {
        if (!left_ && p_ != target_) {
            if (started_) {
                old_ = static_cast<const ChorusPath&>(*this);
                left_ = length_;
            }
            p_ = target_;
        }
        started_ = true;
        const auto count = left_ ? 1 : n;
        if (left_) old_.render(il, ir, &a, &b, count, ring_, 1);
        const double t = 1 - double(left_) / double(length_);
        render(il, ir, ol, orr, count, ring_, t);
        if (left_) {
            *ol = static_cast<float>(a + t * (*ol - a));
            *orr = static_cast<float>(b + t * (*orr - b));
            --left_;
        }
        il += count;
        ir += count;
        ol += count;
        orr += count;
        n -= count;
    }
}
void ChorusPath::render(const float *il, const float *ir, float *ol, float *orr,
                        std::size_t n, Ring& ring_, double blend) noexcept {
    const int mode = static_cast<int>(std::round(p_[Mode]));
    const int taps = mode == 1 ? 3 : (mode == 2 ? 1 : static_cast<int>(std::round(p_[Taps])));
    const double amount = p_[Amount] / 100;
    // Ensemble: about 0.9 Hz and 6 Hz at the default. Give the faster
    // modulation proportionally less excursion for similar pitch depth.
    constexpr double fastRatio = 6.5;
    const double base = (mode != 0 || p_[DelayAuto] >= .5 ? 2 + 18 * amount : p_[Time]);
    const double depth = std::min(base * .9, amount * (mode == 2 ? 8 : 4));
    const double hp = 1 - std::exp(-2 * std::numbers::pi * p_[HighPass] / rate_);
    const double warmth = p_[Warmth] / 100;
    const double lp = 1 - std::exp(-2 * std::numbers::pi * (18000 - 15000 * warmth) / rate_);
    const double gain = std::pow(10., p_[Output] / 20), mix = mode == 2 ? 1 : p_[Mix] / 100;
    // DEV-22: Live 12.4's Dry/Wet is an equal-power crossfade -- at its default
    // 50 % the dry impulse comes out at 0.7071 (measured), not 0.5. The ends
    // are exact: all dry at 0, all wet at 100.
    const double dryGain = mix <= 0 ? 1 : mix >= 1 ? 0 : std::cos(mix * std::numbers::pi / 2);
    const double wetGain = mix <= 0 ? 0 : mix >= 1 ? 1 : std::sin(mix * std::numbers::pi / 2);
    for (std::size_t i = 0; i < n; ++i) {
        const std::array<double, 2> in{il[i], ir[i]};
        std::array<double, 2> wet{}, bass{};
        for (std::size_t c = 0; c < 2; ++c) {
            low_[c] = clean(low_[c] + hp * (in[c] - low_[c]));
            bass[c] = p_[HighPassOn] >= .5 ? low_[c] : 0;
            for (int t = 0; t < taps; ++t) {
                double ph = phase_ + static_cast<double>(t) / taps +
                            (c == 1 ? (mode == 2 ? p_[Offset] / 360 : .25) : 0);
                ph -= std::floor(ph);
                const double sine = std::sin(2 * std::numbers::pi * ph),
                             triangle = 1 - 4 * std::abs(ph - .5);
                double wave = sine;
                if (mode == 1) {
                    const double fast = fastPhase_ - static_cast<double>(t) / taps + (c == 1 ? .25 : 0.);
                    wave = (fastRatio * sine + std::sin(2 * std::numbers::pi * fast)) / (fastRatio + 1);
                } else if (mode == 2) {
                    wave += (triangle - sine) * p_[Shape] / 100;
                }
                wet[c] += read(ring_, c, (base + depth * wave) * rate_ / 1000) / taps;
            }
            feedback_[c] =
                mode == 2 ? 0 : wet[c] * p_[Feedback] / 100 * (p_[Invert] >= .5 ? -1 : 1);
            const double x = in[c] - bass[c] + feedback_[c];
            auto& slot = ring_[c][write_];
            const auto value = static_cast<float>(std::clamp(clean(x), -4., 4.));
            slot = blend == 1 ? value : static_cast<float>(slot + (value - slot) * blend);
            const double shaped =
                warmth > 0 ? std::tanh(wet[c] * (1 + 3 * warmth)) / (1 + 3 * warmth) : wet[c];
            warm_[c] = clean(warm_[c] + lp * (shaped - warm_[c]));
            if (warmth > 0)
                wet[c] = warm_[c];
        }
        const double mid = (wet[0] + wet[1]) * .5,
                     side = (wet[0] - wet[1]) * .5 * (mode == 2 ? 1 : p_[Width] / 100);
        ol[i] = static_cast<float>(gain * (in[0] * dryGain + (mid + side + bass[0]) * wetGain));
        orr[i] = static_cast<float>(gain * (in[1] * dryGain + (mid - side + bass[1]) * wetGain));
        write_ = (write_ + 1) % ring_[0].size();
        phase_ += p_[Rate] / rate_;
        phase_ -= std::floor(phase_);
        fastPhase_ += fastRatio * p_[Rate] / rate_;
        fastPhase_ -= std::floor(fastPhase_);
    }
}
} // namespace adi::dsp
