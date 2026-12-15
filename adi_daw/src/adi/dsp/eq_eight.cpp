// SPDX-License-Identifier: GPL-3.0-or-later
#include "eq_eight.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <limits>
// A band at 0 dB (Live's default curve, or Scale 0) must be bit-exact unity:
// x*b1 - a1*y cancels only when both products round alike, so no fused
// multiply-adds (cmake/devices/eq_eight.cmake also passes -ffp-contract=off,
// because GCC ignores this pragma).
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif
namespace adi::dsp {
EqEight::EqEight() noexcept {
    // DEV-22: Live 12.4's browser default, per curve (A, B) and band: on, type,
    // frequency; every gain 0 dB, every Q 0.7071. Curve B serves L/R and M/S.
    struct Default { int on; Type type; double hz; };
    constexpr Default live[2][8] = {
        {{1, LowShelf, 30}, {1, Peak, 200}, {1, Peak, 1000}, {1, HighShelf, 5000},
         {0, Peak, 100}, {0, Peak, 10000}, {0, Peak, 5000}, {0, HighCut12, 18000}},
        {{0, LowCut12, 40}, {0, LowShelf, 200}, {1, Peak, 100}, {1, Peak, 500},
         {1, Peak, 2000}, {1, Peak, 10000}, {0, HighShelf, 5000}, {0, HighCut12, 18000}},
    };
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t b = 0; b < 8; ++b) {
            const auto n = c * 40 + b * 5;
            p_[n] = live[c][b].on;
            p_[n + 1] = live[c][b].type;
            p_[n + 2] = live[c][b].hz;
            p_[n + 3] = 0;
            p_[n + 4] = .70710678;
        }
    p_[AdaptiveQ] = 1;
    p_[Scale] = 100;
}
void EqEight::set(Param id, double v) noexcept {
    const auto n = static_cast<std::size_t>(id);
    if (n >= p_.size() || !std::isfinite(v))
        return;
    if (n < 80) {
        constexpr double lo[] = {0, 0, 10, -15, .1}, hi[] = {1, 7, 22000, 15, 18};
        v = std::clamp(v, lo[n % 5], hi[n % 5]);
        if (n % 5 < 2)
            v = std::round(v);
    } else {
        constexpr double lo[] = {0, 0, 0, -200, -24, 0, 0}, hi[] = {2, 1, 1, 200, 24, 8, 1};
        v = std::clamp(v, lo[n - 80], hi[n - 80]);
        if (n != Scale && n != Output)
            v = std::round(v);
    }
    p_[n] = v;
    dirty_ = true;
}
void EqEight::prepare(double rate) noexcept {
    rate_ = std::isfinite(rate) ? std::clamp(rate, 8000., 384000.) : 48000.;
    current_ = {};
    history_ = {};
    cursor_ = 0;
    // Windowed sinc at half-band. The even phase is a pure delay.
    // Store just the interstitial phase, normalized to unity DC.
    double sum = 0;
    for (std::size_t i = 0; i < delay; ++i) {
        const double t = (2 * double(i) + 1 - delay) * std::numbers::pi / 2;
        const double a = 2 * t / delay;
        const double window = .35875 + .48829 * std::cos(a) +
                              .14128 * std::cos(2*a) + .01168 * std::cos(3*a);
        half_[i] = window * std::sin(t) / t;
        sum += half_[i];
    }
    for (double& tap : half_) tap /= sum;
    fade_ = 1;
    update(true);
}
std::size_t EqEight::auditionedBand() const noexcept {
    if (p_[Audition] == 0)
        return p_.size();
    const std::size_t curve = p_[Mode] != 0 && p_[Edit] != 0 ? 40 : 0;
    const auto selected = curve + (static_cast<std::size_t>(p_[Audition]) - 1) * 5;
    return p_[selected] != 0 ? selected : p_.size();
}
int EqEight::latency() const noexcept {
    return static_cast<int>(delay);
}
void EqEight::update(bool instant) noexcept {
    const bool hq = p_[HiQuality] != 0;
    const int mode = static_cast<int>(p_[Mode]);
    const auto audition = auditionedBand();
    const bool listening = audition != p_.size();
    const int solo = listening && mode != 0 ? static_cast<int>(p_[Edit]) : -1;
    // Only a change of signal path needs a second bank. Keep the existing
    // path running through the fade, including its resonant filter tails.
    const bool reroute = current_.hq != hq || current_.mode != mode ||
                         current_.solo != solo || current_.listening != listening;
    // Moving three live biquads to identity collapses their poles. Fade
    // between the two cascades instead, retaining unrelated bands' history.
    const auto steep = [&](std::size_t n) {
        const auto type = static_cast<int>(p_[n + 1]);
        return !listening && (type == LowCut48 || type == HighCut48);
    };
    bool topology = false;
    if (!instant && !reroute && !listening)
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t b = 0; b < 8; ++b) {
                const auto &band = current_.bands[c][b];
                if (band.wet > 0 && band.steep != steep((mode == 0 ? 0 : c * 40) + b * 5))
                    topology = true;
            }
    if (!instant && (reroute || topology)) {
        // A second edit can arrive before either bank is free. Leave
        // dirty_ set and apply the latest settings when this fade ends.
        if (fade_ < 1) return;
        previous_ = current_;
        if (reroute) current_ = {};
        // In HQ the decimator still holds half a latency of the old bank.
        // Start the blend when the new sections reach its centre tap.
        fade_ = topology && hq ? -double(delay / 2) / (.005 * rate_) : 0.;
    }
    current_.mode = mode;
    current_.solo = solo;
    current_.hq = hq;
    current_.listening = listening;
    const double fs = rate_ * (hq ? 2 : 1);
    current_.smooth = std::exp(-1. / (.005 * fs));
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t b = 0; b < 8; ++b) {
            const auto n = listening ? audition : (p_[Mode] == 0 ? 0 : c * 40) + b * 5;
            auto &band = current_.bands[c][b];
            const bool changed = band.steep != steep(n);
            if (changed) band = {};
            band.steep = steep(n);
            band.targetWet = listening ? static_cast<double>(b == (audition % 40) / 5) : p_[n];
            const auto type = static_cast<int>(p_[n + 1]);
            const double gain = p_[n + 3] * p_[Scale] / 100;
            if (!listening && hasGain(static_cast<Type>(type)) && gain == 0)
                band.targetWet = 0; // exact dry after settling, including any residual roundoff
            const double q = std::clamp(p_[n + 4] * (p_[AdaptiveQ] >= .5 && type == Peak
                                                         ? std::pow(2., std::abs(gain) / 24)
                                                         : 1),
                                        .1, 36.);
            const double w = 2 * std::numbers::pi * std::min(p_[n + 2], fs * .475) / fs;
            for (std::size_t k = 0; k < 4; ++k) {
                surge_eq::Coeff coeff;
                if (listening) {
                    if (k == 0 && band.targetWet != 0) {
                        const double alpha = std::sin(w) / (2 * p_[n + 4]);
                        coeff = surge_eq::normalized(1 + alpha, -2 * std::cos(w), 1 - alpha,
                                                     alpha, 0, -alpha);
                    }
                } else if (type == LowCut48 || type == HighCut48) {
                    const double butter =
                        1 /
                        (2 * std::cos(std::numbers::pi * (2 * static_cast<double>(k) + 1) / 16));
                    coeff = surge_eq::cut(w, butter * (q / .70710678), type == LowCut48);
                } else if (k == 0) {
                    switch (type) {
                    case LowCut12:
                        coeff = surge_eq::cut(w, q, true);
                        break;
                    case HighCut12:
                        coeff = surge_eq::cut(w, q, false);
                        break;
                    case Notch:
                        coeff = surge_eq::notch(w, q);
                        break;
                    case LowShelf:
                    case HighShelf:
                        coeff = surge_eq::shelf(w, q, gain, type == HighShelf);
                        break;
                    default:
                        coeff = surge_eq::peak(w, 2 * std::asinh(1 / (2 * q)) / std::log(2.),
                                               std::pow(10., gain / 20), std::pow(10., gain / 40));
                        break;
                    }
                }
                // Approach unity with the same poles. Interpolating a resonant
                // peak directly to the identity coefficients collapses its poles
                // at the zero crossing and abruptly drops the stored energy.
                if (!listening && k == 0 && type == Peak && gain == 0 && !instant && !reroute && !changed) {
                    const auto &old = band.section[k].target;
                    coeff = {1, old.a1, old.a2, old.a1, old.a2};
                }
                band.section[k].target = coeff;
                if (instant || reroute || changed)
                    band.section[k].now = coeff;
            }
            if (instant || reroute || (changed && topology))
                band.wet = band.targetWet;
        }
    if (instant)
        gain_ = std::pow(10., p_[Output] / 20);
    dirty_ = false;
}
double EqEight::Path::channel(double x, std::size_t c) noexcept {
    for (auto &band : bands[c]) {
        band.wet = band.targetWet + smooth * (band.wet - band.targetWet);
        if (band.targetWet == 0 && band.wet < 1e-12) {
            band.wet = 0;
            continue;
        }
        const double dry = x;
        for (auto &s : band.section) {
            auto blend = [&](double &a, double b) {
                a = b + smooth * (a - b);
                if (std::abs(a - b) < 1e-12) {
                    a = b;
                }
            };
            blend(s.now.b0, s.target.b0);
            blend(s.now.b1, s.target.b1);
            blend(s.now.b2, s.target.b2);
            blend(s.now.a1, s.target.a1);
            blend(s.now.a2, s.target.a2);
            const double y = x * s.now.b0 + s.z1;
            s.z1 = x * s.now.b1 - s.now.a1 * y + s.z2;
            s.z2 = x * s.now.b2 - s.now.a2 * y;
            if (std::abs(s.z1) < 1e-30) {
                s.z1 = 0;
            }
            if (std::abs(s.z2) < 1e-30) {
                s.z2 = 0;
            }
            x = y;
        }
        x = dry + band.wet * (x - dry);
    }
    return x;
}
std::array<double, 2> EqEight::Path::tick(std::array<double, 2> x) noexcept {
    if (mode == 2) x = {(x[0]+x[1])*.5, (x[0]-x[1])*.5};
    x[0] = solo == 1 ? 0 : channel(x[0], 0);
    x[1] = solo == 0 ? 0 : channel(x[1], 1);
    if (mode == 2) x = {x[0]+x[1], x[0]-x[1]};
    return x;
}
void EqEight::process(const float *l, const float *r, float *ol, float *orr,
                      std::size_t n) noexcept {
    if (dirty_) update(false);
    const double targetGain = std::pow(10., p_[Output] / 20);
    const double smooth = std::exp(-1. / (.005 * rate_));
    for (std::size_t i = 0; i < n; ++i) {
        const std::array<double,2> input{l && std::isfinite(l[i]) ? l[i] : 0,
                                        r && std::isfinite(r[i]) ? r[i] : 0};
        const Frame dry = history_[cursor_];
        history_[cursor_] = input;
        const auto run = [&](Path &path) {
            if (!path.hq) return path.tick(dry);
            // Polyphase interpolation and decimation. Filter the EQ
            // difference so a flat bank nulls exactly against delayed dry.
            const auto middle = (cursor_ + delay / 2) % delay;
            const Frame even = history_[middle];
            Frame odd{}, result = path.listening ? Frame{} : dry;
            for (std::size_t k = 0; k < delay; ++k) {
                const auto at = (cursor_ + delay - k) % delay;
                const auto prev = (at + delay - 1) % delay;
                for (std::size_t c = 0; c < 2; ++c) {
                    odd[c] += half_[k] * history_[at][c];
                    result[c] += .5 * half_[k] * path.odd[prev][c];
                }
            }
            const auto y0 = path.tick(even);
            const auto y1 = path.tick(odd);
            for (std::size_t c = 0; c < 2; ++c) {
                result[c] += .5 * path.even[middle][c];
                path.even[cursor_][c] = path.listening ? y0[c] : y0[c] - even[c];
                path.odd[cursor_][c] = path.listening ? y1[c] : y1[c] - odd[c];
            }
            return result;
        };
        auto out = run(current_);
        if (fade_ < 1) {
            const auto old = run(previous_);
            fade_ = std::min(1., fade_ + 1 / (.005 * rate_));
            for (std::size_t c=0; c<2; ++c)
                out[c] = old[c] + std::max(0., fade_) * (out[c]-old[c]);
            if (fade_ == 1 && dirty_) update(false);
        }
        cursor_ = (cursor_ + 1) % delay;
        gain_ = targetGain + smooth * (gain_ - targetGain);
        // Eight coincident 48 dB cuts at maximum Q can exceed the
        // float wire range even for finite input. Narrow only in range.
        constexpr double limit = std::numeric_limits<float>::max();
        ol[i] = static_cast<float>(std::clamp(out[0] * gain_, -limit, limit));
        orr[i] = static_cast<float>(std::clamp(out[1] * gain_, -limit, limit));
    }
}
} // namespace adi::dsp
