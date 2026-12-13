/*
 * sst-effects - an open source library of audio effects
 * built by Surge Synth Team.
 *
 * Copyright 2018-2023, various authors, as described in the GitHub
 * transaction log.
 *
 * sst-effects is released under the GNU General Public Licence v3
 * or later (GPL-3.0-or-later). The license is found in the "LICENSE"
 * file in the root of this repository, or at
 * https://www.gnu.org/licenses/gpl-3.0.en.html
 *
 * The majority of these effects at initiation were factored from
 * Surge XT, and so git history prior to April 2023 is found in the
 * surge repo, https://github.com/surge-synthesizer/surge
 *
 * All source in sst-effects available at
 * https://github.com/surge-synthesizer/sst-effects
 */
// Scalar ADI adaptation: Surge Phaser's serial APF feedback and Flanger's comb.
#include "adi/dsp/phaser_flanger.hpp"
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
double readDelay(const std::vector<float> &ring, std::size_t write, double delay) noexcept {
    // Catmull-Rom cubic reads newer = at+1 and oldest = at-2. Clamping delay to
    // [2, size - 3] ensures neither tap ever lands on the unwritten ring[write] slot.
    delay = std::clamp(delay, 2., static_cast<double>(ring.size() - 3));
    const auto whole = static_cast<std::size_t>(delay);
    const double fraction = delay - static_cast<double>(whole);
    const auto size = ring.size();
    const auto at = (write + size - whole) % size;
    const double newer = ring[(at + 1) % size], current = ring[at],
                 older = ring[(at + size - 1) % size],
                 oldest = ring[(at + size - 2) % size];
    return current + .5 * fraction *
                          (older - newer +
                           fraction * (2 * newer - 5 * current + 4 * older - oldest +
                                       fraction * (3 * (current - older) + oldest - newer)));
}
} // namespace
void PhaserFlanger::snapAll() noexcept {
    centerLog_.snap(std::log(p_[Center]));
    spread_.snap(p_[Spread] / 100.);
    blend_.snap(p_[Blend]);
    time_.snap(p_[Time]);
    amount_.snap(p_[Amount] / 100.);
    fb_.snap(p_[Feedback] / 100. * (p_[Invert] >= .5 ? -1. : 1.));
    envAmt_.snap(p_[EnvOn] >= .5 ? p_[EnvAmount] / 100. : 0.);
    lfo2Mix_.snap(p_[Lfo2Mix] / 100.);
    duty_.snap(p_[Duty]);
    phase_.snap(p_[Phase]);
    spin_.snap(p_[Spin]);
    lfoOffset_.snap(p_[LfoOffset]);
    safeBassOn_.snap(p_[SafeBassOn] >= .5 ? 1. : 0.);
    safeBassLog_.snap(std::log(p_[SafeBass]));
    gain_.snap(std::pow(10., p_[Output] / 20.));
    warmth_.snap(p_[Warmth] / 100.);
    mix_.snap(p_[Mix] / 100.);
    modeFrom_ = modeTo_ = modePending_ = static_cast<int>(std::round(p_[Mode]));
    modeFade_ = 1.;
    notchesFrom_ = notchesTo_ = notchesPending_ = static_cast<int>(std::round(p_[Notches]));
    notchesFade_ = 1.;
}
void PhaserFlanger::startModeFade(int target) noexcept {
    modeFrom_ = modeTo_;
    modeTo_ = target;
    modeFade_ = 0.;
    if (target == 0) {
        for (auto &l : lane_) {
            l.ap = {};
            l.apPrev = {};
            l.feedback = 0;
            l.feedbackPrev = 0;
        }
        notchesFrom_ = notchesTo_ = notchesPending_;
        notchesFade_ = 1.;
    }
}
void PhaserFlanger::startNotchesFade(int target) noexcept {
    for (auto &l : lane_) {
        l.apPrev = l.ap;
        l.feedbackPrev = l.feedback;
        l.ap = {};
        l.feedback = 0;
    }
    notchesFrom_ = notchesTo_;
    notchesTo_ = target;
    notchesFade_ = 0.;
}
double PhaserFlanger::runPhaser(std::array<std::array<double, 2>, 42> &ap, double &feedback,
                                int stages, double x, double fb, double center, double spread,
                                double blend, double mod) const noexcept {
    constexpr double pi = std::numbers::pi;
    double wet = std::clamp(x + feedback * fb, -32., 32.);
    for (int j = 0; j < stages; ++j) {
        const double centered = static_cast<double>(j) - static_cast<double>(stages - 1) / 2;
        const double freq = std::clamp(
            center * std::exp2(centered * spread + mod * 2 * (1 - blend)), 5., rate_ * .45);
        const double q = std::clamp(.5 + 4 * spread + mod * blend * 2, .2, 8.);
        const double omega = 2 * pi * freq / rate_, alpha = std::sin(omega) / (2 * q),
                     a0 = 1 + alpha, b0 = (1 - alpha) / a0, b1 = -2 * std::cos(omega) / a0;
        auto &z = ap[static_cast<std::size_t>(j)];
        const double y = b0 * wet + z[0];
        z[0] = clean(b1 * wet - b1 * y + z[1]);
        z[1] = clean(wet - b0 * y);
        wet = y;
    }
    feedback = clean(wet);
    // DEV-22: the phaser's wet is the classic sum, input plus the
    // all-pass chain, halved -- that is where the notches are. Live
    // 12.4 notches at its default 100 % wet (-8.5 dB at 997 Hz in the
    // research's render); the bare chain is all-pass and would not.
    return .5 * (x + wet);
}
void PhaserFlanger::prepare(double sr) {
    rate_ = std::isfinite(sr) && sr > 0 ? sr : 48000;
    write_ = 0;
    primed_ = false;
    rampSamples_ = static_cast<std::size_t>(std::max<long>(1L, std::lround(rate_ * .005)));
    timeRampSamples_ = static_cast<std::size_t>(std::max<long>(1L, std::lround(rate_ * .015)));
    for (std::size_t c = 0; c < 2; ++c) {
        lane_[c] = Lane{};
        lane_[c].random = 0x12345678u + static_cast<std::uint32_t>(c);
        lane_[c].ring.assign(std::max<std::size_t>(6, static_cast<std::size_t>(rate_ * .3) + 4), 0.f);
    }
    snapAll();
}
void PhaserFlanger::tempo(double v) noexcept {
    if (std::isfinite(v))
        bpm_ = std::clamp(v, 20., 999.);
}
void PhaserFlanger::set(Param id, double v) noexcept {
    constexpr std::array<double, Count> lo{0, 1, 20,   0,    0, 0.1, 0,    0.01,   0.0625, 0,
                                           0, 0, -50,  -100, 0, 0,   0.01, 0.0625, 0,      0,
                                           0, 0, -100, 0.1,  1, 0,   5,    -60,    0,      0,
                                           0},
        hi{2, 42, 18000, 100, 1,  100, 1, 40,  16,   9,    1, 360,  50, 100, 100,
           1, 40, 16,    100, 99, 1,   1, 100, 1000, 5000, 1, 3000, 12, 100, 100, 360};
    if (id < 0 || id >= Count || !std::isfinite(v))
        return;
    const auto i = static_cast<std::size_t>(id);
    p_[i] = std::clamp(v, lo[i], hi[i]);
    switch (id) {
    case Mode: {
        const int target = static_cast<int>(std::round(p_[Mode]));
        modePending_ = target;
        if (!primed_) {
            modeFrom_ = modeTo_ = target;
            modeFade_ = 1.;
        } else if (modeFade_ >= 1. && target != modeTo_) {
            startModeFade(target);
        }
        break;
    }
    case Notches: {
        const int target = static_cast<int>(std::round(p_[Notches]));
        notchesPending_ = target;
        if (!primed_ || (modeFrom_ != 0 && modeTo_ != 0)) {
            notchesFrom_ = notchesTo_ = target;
            notchesFade_ = 1.;
        } else if (notchesFade_ >= 1. && target != notchesTo_) {
            startNotchesFade(target);
        }
        break;
    }
    case Center:
        centerLog_.retarget(std::log(p_[Center]), rampSamples_, primed_);
        break;
    case Spread:
        spread_.retarget(p_[Spread] / 100., rampSamples_, primed_);
        break;
    case Blend:
        blend_.retarget(p_[Blend], rampSamples_, primed_);
        break;
    case Time:
        time_.retarget(p_[Time], timeRampSamples_, primed_);
        break;
    case Amount:
        amount_.retarget(p_[Amount] / 100., rampSamples_, primed_);
        break;
    case Feedback:
    case Invert:
        fb_.retarget(p_[Feedback] / 100. * (p_[Invert] >= .5 ? -1. : 1.), rampSamples_, primed_);
        break;
    case EnvOn:
    case EnvAmount:
        envAmt_.retarget(p_[EnvOn] >= .5 ? p_[EnvAmount] / 100. : 0., rampSamples_, primed_);
        break;
    case Lfo2Mix:
        lfo2Mix_.retarget(p_[Lfo2Mix] / 100., rampSamples_, primed_);
        break;
    case Duty:
        duty_.retarget(p_[Duty], rampSamples_, primed_);
        break;
    case Phase:
        phase_.retarget(p_[Phase], rampSamples_, primed_);
        break;
    case Spin:
        spin_.retarget(p_[Spin], rampSamples_, primed_);
        break;
    case LfoOffset:
        lfoOffset_.retarget(p_[LfoOffset], rampSamples_, primed_);
        break;
    case SafeBassOn:
        safeBassOn_.retarget(p_[SafeBassOn] >= .5 ? 1. : 0., rampSamples_, primed_);
        break;
    case SafeBass:
        safeBassLog_.retarget(std::log(p_[SafeBass]), rampSamples_, primed_);
        break;
    case Output:
        gain_.retarget(std::pow(10., p_[Output] / 20.), rampSamples_, primed_);
        break;
    case Warmth:
        warmth_.retarget(p_[Warmth] / 100., rampSamples_, primed_);
        break;
    case Mix:
        mix_.retarget(p_[Mix] / 100., rampSamples_, primed_);
        break;
    default:
        break;
    }
}
void PhaserFlanger::process(const float *il, const float *ir, float *ol, float *orr,
                            std::size_t n) noexcept {
    if (lane_[0].ring.empty()) {
        std::fill(ol, ol + n, 0.f);
        std::fill(orr, orr + n, 0.f);
        return;
    }
    constexpr double pi = std::numbers::pi;
    const int requestedWave = static_cast<int>(std::round(p_[Wave]));
    const bool requestedSpin = p_[StereoMode] >= .5;
    if (!primed_) {
        wave_ = requestedWave;
        spinMode_ = requestedSpin;
        lfoFade_.snap(1.);
        spinWeight_.snap(spinMode_ && wave_ < 8 ? 1. : 0.);
        primed_ = n > 0;
    }
    const double hz = p_[Sync] >= .5 ? bpm_ / (60 * p_[Beats]) : p_[Rate],
                 hz2 = p_[Sync2] >= .5 ? bpm_ / (60 * p_[Beats2]) : p_[Rate2];
    const double steadyHp = 1 - std::exp(-2 * pi * p_[SafeBass] / rate_);
    const double fadeStep = 1. / static_cast<double>(std::max<std::size_t>(1, rampSamples_));
    const double maxDelay = static_cast<double>(lane_[0].ring.size() - 3);
    for (std::size_t i = 0; i < n; ++i) {
        // Hold the outgoing modulation for the fade. Wait for the current
        // pair of taps to finish before starting another switch.
        if (!lfoFade_.left && (requestedWave != wave_ || requestedSpin != spinMode_)) {
            for (auto &l : lane_)
                l.heldLfo = l.lastLfo;
            wave_ = requestedWave;
            spinMode_ = requestedSpin;
            spinWeight_.retarget(spinMode_ && wave_ < 8 ? 1. : 0., rampSamples_, true);
            lfoFade_.snap(0.);
            lfoFade_.retarget(1., rampSamples_, true);
        }
        const int wave = wave_;
        const double spinWeight = spinWeight_.next(), lfoFade = lfoFade_.next();
        const double center = centerLog_.left > 0 ? std::exp(centerLog_.next()) : p_[Center];
        const double spread = spread_.next();
        const double blend = blend_.next();
        const double timeMs = time_.next();
        const double amount = amount_.next();
        const double fb = fb_.next();
        const double envAmt = envAmt_.next();
        const double lfo2Mix = lfo2Mix_.next();
        const double dutyParam = duty_.next();
        const double phaseDeg = phase_.next();
        const double spinPct = spin_.next();
        const double lfoOffsetDeg = lfoOffset_.next();
        const double safeBassOn = safeBassOn_.next();
        const double hp = safeBassLog_.left > 0
                              ? 1 - std::exp(-2 * pi * std::exp(safeBassLog_.next()) / rate_)
                              : steadyHp;
        const double gain = gain_.next();
        const double warmth = warmth_.next();
        const double mix = mix_.next();

        if (modeFade_ < 1.) {
            modeFade_ = std::min(1., modeFade_ + fadeStep);
        } else if (modePending_ != modeTo_) {
            startModeFade(modePending_);
            modeFade_ = std::min(1., fadeStep);
        }
        const double mFade = modeFade_;
        const bool needPhaser = modeFrom_ == 0 || modeTo_ == 0;
        const bool needFlanger = modeFrom_ == 1 || modeTo_ == 1;
        const bool needDoubler = modeFrom_ == 2 || modeTo_ == 2;
        if (notchesFade_ < 1.) {
            notchesFade_ = std::min(1., notchesFade_ + fadeStep);
        } else if (notchesPending_ != notchesTo_) {
            if (needPhaser) {
                startNotchesFade(notchesPending_);
                notchesFade_ = std::min(1., fadeStep);
            } else {
                notchesFrom_ = notchesTo_ = notchesPending_;
            }
        }
        const double nFade = notchesFade_;

        const std::array<double, 2> in{il[i], ir[i]};
        std::array<double, 2> out{};
        for (std::size_t c = 0; c < 2; ++c) {
            auto &l = lane_[c];
            l.phase += hz / rate_ *
                       (c == 1 ? 1 + spinWeight * spinPct / 100 : 1);
            if (l.phase >= 1) {
                l.phase -= std::floor(l.phase);
                l.randomFrom = l.randomTo;
                l.random ^= l.random << 13;
                l.random ^= l.random >> 17;
                l.random ^= l.random << 5;
                l.randomTo = 2 * static_cast<double>(l.random) / 4294967295. - 1;
            }
            l.phase2 += hz2 / rate_;
            l.phase2 -= std::floor(l.phase2);
            double phase = l.phase + (c == 1 && !spinMode_ ? phaseDeg / 360 : 0);
            phase -= std::floor(phase);
            if (wave < 8) {
                const double duty = .5 + dutyParam * .0049;
                phase = phase < duty ? phase / (2 * duty) : .5 + (phase - duty) / (2 * (1 - duty));
            }
            phase += lfoOffsetDeg / 360;
            phase -= std::floor(phase);
            const double triangle = 1 - 4 * std::abs(phase - .5);
            double mod = std::sin(2 * pi * phase);
            if (wave == 1)
                mod = triangle;
            if (wave == 2) {
                l.analog +=
                    (phase < .5 ? 1 - l.analog : -1 - l.analog) * (1 - std::exp(-8 * hz / rate_));
                mod = l.analog;
            }
            if (wave == 3 || wave == 4) {
                const double steps = wave == 3 ? 8 : 16;
                mod = std::round(triangle * steps) / steps;
            }
            if (wave == 5)
                mod = 2 * phase - 1;
            if (wave == 6)
                mod = 1 - 2 * phase;
            if (wave == 7)
                mod = phase < .5 ? 1 : -1;
            if (wave == 8)
                mod = l.randomFrom + (l.randomTo - l.randomFrom) * phase;
            if (wave == 9)
                mod = l.randomTo;
            l.lastLfo = mod;
            const double envTarget = std::abs(in[c]),
                         ms = envTarget > l.env ? p_[Attack] : p_[Release];
            l.env = clean(l.env + (envTarget - l.env) * (1 - std::exp(-1000 / (rate_ * ms))));
            const auto modulation = [&](double v) {
                v += (1 - 4 * std::abs(l.phase2 - .5) - v) * lfo2Mix;
                return std::clamp(v * amount + l.env * envAmt, -1., 1.);
            };
            const double next = modulation(mod);
            const double prior = lfoFade < 1 ? modulation(l.heldLfo) : next;
            mod = prior + (next - prior) * lfoFade;
            l.low = clean(l.low + hp * (in[c] - l.low));
            const double bass = safeBassOn * l.low, x = in[c] - bass;

            double wetPhaser = 0, wetFlanger = 0, wetDoubler = 0;
            if (needPhaser) {
                wetPhaser = runPhaser(l.ap, l.feedback, notchesTo_, x, fb, center, spread, blend, mod);
                if (nFade < 1.) {
                    const double prev = runPhaser(l.apPrev, l.feedbackPrev, notchesFrom_, x, fb,
                                                  center, spread, blend, mod);
                    wetPhaser = prev + (wetPhaser - prev) * nFade;
                }
            }
            // Fade between reads rather than sweeping through intervening samples.
            const auto tap = [&](bool doubler) {
                const auto at = [&](double v) {
                    const double factor = doubler ? 1 + .8 * v : 1 - .9 * (v + amount) * .5;
                    return readDelay(l.ring, write_, std::clamp(timeMs * factor * rate_ / 1000, 2., maxDelay));
                };
                return lfoFade < 1 ? at(prior) * (1 - lfoFade) + at(next) * lfoFade : at(next);
            };
            if (needFlanger)
                wetFlanger = tap(false);
            if (needDoubler)
                wetDoubler = tap(true);
            const auto modeWet = [&](int m) noexcept -> double {
                return m == 0 ? wetPhaser : (m == 1 ? wetFlanger : wetDoubler);
            };
            const double wFrom = 1. - mFade;
            const double wetBase = mFade < 1. ? wFrom * modeWet(modeFrom_) + mFade * modeWet(modeTo_)
                                              : modeWet(modeTo_);
            const double flangerWeight = (mFade < 1. && modeFrom_ == 1 ? wFrom : 0.) +
                                         (modeTo_ == 1 ? mFade : 0.);
            // Always keep the delay ring warm with clean input so live switches from
            // Phaser into Flanger/Doubler never suffer a dropout or stale burst.
            l.ring[write_] =
                static_cast<float>(std::clamp(clean(x + wetFlanger * fb * flangerWeight), -4., 4.));

            double wet = wetBase;
            if (warmth > 0) {
                const double shaped = std::tanh(wet * (1 + 3 * warmth)) / (1 + 3 * warmth);
                const double lp = 1 - std::exp(-2 * pi * (18000 - 15000 * warmth) / rate_);
                l.warm = clean(l.warm + (shaped - l.warm) * lp);
                wet = l.warm;
            } else {
                l.warm = clean(wet);
            }
            out[c] = gain * (in[c] * (1 - mix) + (wet + bass) * mix);
        }
        ol[i] = static_cast<float>(out[0]);
        orr[i] = static_cast<float>(out[1]);
        write_ = (write_ + 1) % lane_[0].ring.size();
        if (modeFade_ >= 1.)
            modeFrom_ = modeTo_;
        if (notchesFade_ >= 1.)
            notchesFrom_ = notchesTo_;
    }
}
} // namespace adi::dsp
