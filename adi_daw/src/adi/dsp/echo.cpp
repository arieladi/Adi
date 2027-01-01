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
// ADI scalar adaptation of Delay and FloatyDelay read/feedback/write and correlated warp.
#include "adi/dsp/echo.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adi::dsp {
namespace {
// Smooth unity-linear limiter: bit-exact for |x| <= knee, smoothly saturates toward ceiling.
double softLimit(double x, double knee, double ceiling) noexcept {
    const double magnitude = std::abs(x);
    if (magnitude <= knee)
        return x;
    const double limited =
        knee + (ceiling - knee) * std::tanh((magnitude - knee) / (ceiling - knee));
    return std::copysign(limited, x);
}
// Only the feedback path is limited. The input's own +39 dB range must reach
// the delay line, while the loop can sustain at 150 % without running away.
double softFeedback(double x) noexcept { return softLimit(x, 1., 1.8); }
} // namespace
void Echo::prepare(double sr) {
    rate_ = std::isfinite(sr) && sr > 0 ? sr : 48000;
    write_ = 0;
    started_ = false;
    phase_ = wobble_ = env_ = gate_ = 0;
    duck_ = 1;
    constexpr std::array<double, 4> ms{17, 23, 31, 43};
    for (std::size_t c = 0; c < 2; ++c) {
        auto &l = lanes_[c];
        l = Lane{};
        l.random = 0x12345678u + static_cast<std::uint32_t>(c);
        l.noiseTo = random(l);
        l.lfoTo = random(l);
        l.ring.assign(static_cast<std::size_t>(rate_ * 26) + 8, 0.f);
        for (std::size_t j = 0; j < 4; ++j)
            l.room[j].assign(static_cast<std::size_t>(rate_ * ms[j] / 1000) + 1, 0.f);
    }
}
void Echo::tempo(double v) noexcept {
    if (std::isfinite(v))
        bpm_ = std::clamp(v, 20., 999.);
}
void Echo::set(Param id, double v) noexcept {
    constexpr std::array<double, Count> lo{
        0,   1, 1,   0, 0, 0.0625, 0.0625, 0,      0, 0, -33, -33, -100, 0,   0,   0, 0,
        20,  0, 100, 0, 0, 0,      0.01,   0.0625, 0, 0, 0,   0,   0,   0,   -80, 1, 0,
        -80, 1, 0,   0, 0, 0,      0,      0,      0, 0, 0,   0.1, 0,   -60, 0,   0},
        hi{2,     8000, 8000,  1,   1,   4, 4,   3,   3,   1,   33, 33,  39,  1,  150, 1,    1,
           10000, 100,  20000, 100, 5,   1, 40,  16,  360, 100, 1,  100, 100, 1,  0,   5000, 1,
           0,     5000, 1,     100, 100, 1, 100, 100, 1,   100, 2,  20,  200, 12, 100, 1};
    if (id < 0 || id >= Count || !std::isfinite(v))
        return;
    const auto i = static_cast<std::size_t>(id);
    p_[i] = std::clamp(v, lo[i], hi[i]);
    // Keep both stored values for unlink. A live edit leads its pair until
    // Link is sent again, last in a snapshot, restoring the left side as leader.
    if (id == TimeL)
        timeFromRight_ = false;
    else if (id == TimeR && p_[Link] >= .5)
        timeFromRight_ = true;
    else if (id == SyncL)
        syncFromRight_ = false;
    else if (id == SyncR && p_[Link] >= .5)
        syncFromRight_ = true;
    else if (id == BeatsL)
        beatsFromRight_ = false;
    else if (id == BeatsR && p_[Link] >= .5)
        beatsFromRight_ = true;
    else if (id == SyncModeL)
        syncModeFromRight_ = false;
    else if (id == SyncModeR && p_[Link] >= .5)
        syncModeFromRight_ = true;
    else if (id == Link)
        timeFromRight_ = syncFromRight_ = beatsFromRight_ = syncModeFromRight_ = false;
}
double Echo::delay(std::size_t c) const noexcept {
    const bool right = c == 1;
    const bool linked = p_[Link] >= .5;
    const bool rightTime = linked ? timeFromRight_ : right;
    const bool rightSync = linked ? syncFromRight_ : right;
    const bool rightBeats = linked ? beatsFromRight_ : right;
    const bool rightMode = linked ? syncModeFromRight_ : right;
    double sec = p_[rightTime ? TimeR : TimeL] / 1000;
    if (p_[rightSync ? SyncR : SyncL] >= .5) {
        constexpr std::array<double, 4> scales{1, 2. / 3, 1.5, .25};
        const auto mode = static_cast<std::size_t>(std::round(p_[rightMode ? SyncModeR : SyncModeL]));
        sec = 60 / bpm_ * p_[rightBeats ? BeatsR : BeatsL] * scales[mode];
    }
    return sec * (1 + p_[right ? OffsetR : OffsetL] / 100) * rate_;
}
double Echo::random(Lane &l) noexcept {
    l.random ^= l.random << 13;
    l.random ^= l.random >> 17;
    l.random ^= l.random << 5;
    return 2 * static_cast<double>(l.random) / 4294967295. - 1;
}
double Echo::read(const Lane &l, double d) const noexcept {
    d = std::clamp(d, 2., static_cast<double>(l.ring.size() - 3));
    const auto whole = static_cast<std::size_t>(d);
    const double f = d - static_cast<double>(whole);
    const auto at = (write_ + l.ring.size() - whole) % l.ring.size();
    const auto size = l.ring.size();
    const double a = l.ring[(at + 1) % size], b = l.ring[at], c = l.ring[(at + size - 1) % size],
                 e = l.ring[(at + size - 2) % size];
    return b + .5 * f * (c - a + f * (2 * a - 5 * b + 4 * c - e + f * (3 * (b - c) + e - a)));
}
double Echo::room(Lane &l, double input) noexcept {
    std::array<double, 4> y{};
    double sum = 0;
    for (std::size_t j = 0; j < 4; ++j) {
        y[j] = l.room[j][l.roomPos[j]];
        sum += y[j];
    }
    for (std::size_t j = 0; j < 4; ++j) {
        const double gain =
            std::pow(.001, static_cast<double>(l.room[j].size()) / (rate_ * p_[Decay]));
        // Snapped before the float store, as the main ring: the room's 4-line
        // tank decays through float's subnormals otherwise (a found gap).
        const double stored = (y[j] - .5 * sum + input * .5) * gain;
        l.room[j][l.roomPos[j]] = static_cast<float>(std::abs(stored) < 1e-30 ? 0 : stored);
        l.roomPos[j] = (l.roomPos[j] + 1) % l.room[j].size();
    }
    return sum * .25;
}
void Echo::process(const float *il, const float *ir, float *ol, float *orr,
                   std::size_t n) noexcept {
    if (lanes_[0].ring.empty()) {
        std::fill(ol, ol + n, 0.f);
        std::fill(orr, orr + n, 0.f);
        return;
    }
    constexpr double pi = std::numbers::pi;
    auto clean = [](double v) noexcept { return std::abs(v) < 1e-30 ? 0. : v; };
    const int mode = std::clamp(static_cast<int>(std::round(p_[Mode])), 0, 2),
              wave = static_cast<int>(std::round(p_[Wave])),
              location = std::clamp(static_cast<int>(std::round(p_[ReverbLocation])), 0, 2);
    const bool repitch = p_[Repitch] >= .5;
    const double inputGainTarget = p_[Input] <= -100 ? 0. : std::pow(10., p_[Input] / 20),
                 outputTarget = std::pow(10., p_[Output] / 20),
                 mixTarget = p_[Mix] / 100, eqLoudTarget = p_[EqualLoudness] >= .5 ? 1. : 0.,
                 reverbTarget = p_[Reverb] / 100,
                 fbTarget = p_[Feedback] / 100 * (p_[Invert] >= .5 ? -1 : 1),
                 distortTarget = p_[Distort] >= .5 ? 1. : 0.,
                 gateOnTarget = p_[GateOn] >= .5 ? 1. : 0.,
                 duckOnTarget = p_[DuckOn] >= .5 ? 1. : 0.,
                 filterOnTarget = p_[FilterOn] >= .5 ? 1. : 0.,
                 widthTarget = p_[Width] / 100,
                 noiseGainTarget = p_[NoiseOn] >= .5 ? p_[NoiseAmount] / 100 * .02 : 0.,
                 noiseMorphTarget = p_[NoiseMorph] / 100,
                 wobbleAmtTarget = p_[WobbleOn] >= .5 ? p_[WobbleAmount] / 100 : 0.,
                 wobbleMorphTarget = p_[WobbleMorph] / 100,
                 modDelayTarget = p_[ModDelay] / 100 * (p_[ModX4] >= .5 ? 4 : 1),
                 modFilterTarget = p_[ModFilter] / 100,
                 envMixTarget = p_[EnvMix] / 100;
    const double gateThreshold = std::pow(10., p_[GateThreshold] / 20),
                 duckThreshold = std::pow(10., p_[DuckThreshold] / 20),
                 gateAttack = 1 - std::exp(-1 / (rate_ * .002)),
                 gateRelease = std::exp(-1000 / (rate_ * p_[GateRelease])),
                 duckAttack = 1 - std::exp(-1 / (rate_ * .005)),
                 duckRelease = std::exp(-1000 / (rate_ * p_[DuckRelease])),
                 filterSmoothing = 1 - std::exp(-1 / (rate_ * .010)),
                 repitchAlpha = 1 - std::exp(-1 / (rate_ * .020)),
                 fbLpAlpha = 1 - std::exp(-2 * pi * 1200 / rate_);
    const double lfoHz = p_[LfoSync] >= .5 ? bpm_ / (60 * p_[LfoBeats]) : p_[LfoRate];
    const auto rampSamples =
        static_cast<std::size_t>(std::max(1L, std::lround(rate_ * .010)));
    auto updateRamp = [&](Ramp &r, double v) noexcept {
        if (!started_)
            r.snap(v);
        else
            r.set(v, rampSamples);
    };
    updateRamp(smInput_, inputGainTarget);
    updateRamp(smOutput_, outputTarget);
    updateRamp(smMix_, mixTarget);
    updateRamp(smEqLoud_, eqLoudTarget);
    updateRamp(smFeedback_, fbTarget);
    updateRamp(smDistort_, distortTarget);
    updateRamp(smGateOn_, gateOnTarget);
    updateRamp(smDuckOn_, duckOnTarget);
    updateRamp(smFilterOn_, filterOnTarget);
    updateRamp(smReverb_, reverbTarget);
    updateRamp(smWidth_, widthTarget);
    updateRamp(smNoiseGain_, noiseGainTarget);
    updateRamp(smNoiseMorph_, noiseMorphTarget);
    updateRamp(smWobbleAmt_, wobbleAmtTarget);
    updateRamp(smWobbleMorph_, wobbleMorphTarget);
    updateRamp(smModDelay_, modDelayTarget);
    updateRamp(smModFilter_, modFilterTarget);
    updateRamp(smEnvMix_, envMixTarget);
    for (int k = 0; k < 3; ++k) {
        updateRamp(smMode_[static_cast<std::size_t>(k)], mode == k ? 1. : 0.);
        updateRamp(smReverbLoc_[static_cast<std::size_t>(k)], location == k ? 1. : 0.);
    }
    for (std::size_t c = 0; c < 2; ++c) {
        auto &l = lanes_[c];
        const double target = delay(c);
        if (!started_) {
            l.time = l.oldTime = l.target = target;
            l.fade = 1;
        } else if (target != l.target || (wasRepitch_ && !repitch && l.time != l.target)) {
            l.oldTime = l.time;
            l.target = target;
            l.fade = 0;
        }
    }
    const Lfo requested{wave, p_[Phase] / 360};
    if (!started_) {
        oldLfo_ = lfo_ = requested;
        lfoFade_.snap(1.);
    }
    wasRepitch_ = repitch;
    started_ = true;
    for (std::size_t i = 0; i < n; ++i) {
        // Finish both tap reads before accepting a newer target. Even rapid
        // automation then starts the next fade at the audible position.
        if (!lfoFade_.left && (requested.wave != lfo_.wave || requested.offset != lfo_.offset)) {
            oldLfo_ = lfo_;
            lfo_ = requested;
            lfoFade_.snap(0.);
            lfoFade_.set(1., std::max<std::size_t>(1, rampSamples / 2));
        }
        const double blend = lfoFade_.next();
        const double inputGain = smInput_.next(), output = smOutput_.next(), mix = smMix_.next(),
                     eqLoud = smEqLoud_.next(), fb = smFeedback_.next(),
                     distort = smDistort_.next(), gateOn = smGateOn_.next(),
                     duckOn = smDuckOn_.next(), filterOn = smFilterOn_.next(),
                     reverb = smReverb_.next(), width = smWidth_.next(),
                     noiseGain = smNoiseGain_.next(), noiseMorph = smNoiseMorph_.next(),
                     wobbleAmt = smWobbleAmt_.next(), wobbleMorph = smWobbleMorph_.next(),
                     modDelay = smModDelay_.next(), modFilter = smModFilter_.next(),
                     envMix = smEnvMix_.next();
        const double m0 = smMode_[0].next(), m1 = smMode_[1].next(), m2 = smMode_[2].next();
        const double loc0 = smReverbLoc_[0].next(), loc1 = smReverbLoc_[1].next(),
                     loc2 = smReverbLoc_[2].next();
        std::array<double, 2> dry{il[i] * inputGain, ir[i] * inputGain};
        if (distort > 0)
            for (auto &v : dry)
                v += distort * (std::tanh(v) - v);
        const double level = std::max(std::abs(dry[0]), std::abs(dry[1]));
        env_ += (level - env_) * (1 - std::exp(-1 / (rate_ * (level > env_ ? .01 : .1))));
        if (env_ < 1e-30) {
            env_ = 0;
        }
        const double gateTarget = env_ >= gateThreshold ? 1. : 0.;
        gate_ += (gateTarget - gate_) * (gateTarget > gate_ ? gateAttack : 1 - gateRelease);
        if (gate_ < 1e-30) {
            gate_ = 0;
        }
        const double duckTarget = env_ > duckThreshold ? duckThreshold / std::max(env_, 1e-12) : 1;
        if (duckTarget < duck_)
            duck_ += (duckTarget - duck_) * duckAttack;
        else
            duck_ += (1 - duck_) * (1 - duckRelease);
        std::array<double, 2> input = dry;
        if (gateOn > 0) {
            const double g = 1 + gateOn * (gate_ - 1);
            input[0] *= g;
            input[1] *= g;
        }
        // Stereo passes L/R; Ping Pong sums input to mono into Left only;
        // Mid/Side encodes (L+R)/2 and (L-R)/2. Crossfaded via smMode_.
        {
            const double inL = input[0], inR = input[1];
            const double midIn = (inL + inR) * .5, sideIn = (inL - inR) * .5;
            input = {m0 * inL + (m1 + m2) * midIn, m0 * inR + m2 * sideIn};
        }
        phase_ += lfoHz / rate_;
        if (phase_ >= 1) {
            phase_ -= std::floor(phase_);
            for (auto &l : lanes_) {
                l.lfoFrom = l.lfoTo;
                l.lfoTo = random(l);
            }
        }
        wobble_ += .5 / rate_;
        if (wobble_ >= 1) {
            wobble_ -= 1;
            for (auto &l : lanes_) {
                l.noiseFrom = l.noiseTo;
                l.noiseTo = random(l);
            }
        }
        const double commonNoise =
            lanes_[0].noiseFrom + (lanes_[0].noiseTo - lanes_[0].noiseFrom) * wobble_;
        // `looped` is what goes back into the line: the wet before a Post
        // reverb, which colours only the output (a found defect: Post fed its
        // room back, and a default Echo with Reverb raised ran away near
        // +23 dB). Only the Feedback location puts the room in the loop.
        std::array<double, 2> wet{}, roomFeedback{}, looped{};
        for (std::size_t c = 0; c < 2; ++c) {
            auto &l = lanes_[c];
            const auto sampleLfo = [&](Lfo shape) {
                double ph = phase_ + (c == 1 ? shape.offset : 0);
                ph -= std::floor(ph);
                double v = 0;
                switch (shape.wave) {
                case 1: v = 1 - 4 * std::abs(ph - .5); break;
                case 2: v = 2 * ph - 1; break;
                case 3: v = 1 - 2 * ph; break;
                case 4: v = ph < .5 ? 1 : -1; break;
                case 5: v = l.lfoFrom + (l.lfoTo - l.lfoFrom) * ph; break;
                default: v = std::sin(2 * pi * ph); break;
                }
                return std::clamp(v + (env_ - v) * envMix, -1., 1.);
            };
            const double next = sampleLfo(lfo_), prior = blend < 1 ? sampleLfo(oldLfo_) : next;
            const double mod = prior + (next - prior) * blend;
            const double localNoise = l.noiseFrom + (l.noiseTo - l.noiseFrom) * wobble_;
            const double warp = std::sin(2 * pi * wobble_) * (1 - wobbleMorph) +
                                (commonNoise + localNoise) * .5 * wobbleMorph;
            const auto tap = [&](double time) {
                const auto at = [&](double v) {
                    const double offset = v * modDelay * .01 * l.target + wobbleAmt * warp * .01 * l.target;
                    return read(l, time + offset);
                };
                return blend < 1 ? at(prior) * (1 - blend) + at(next) * blend : at(next);
            };
            if (repitch) {
                const double diff = l.target - l.time;
                if (std::abs(diff) < 1e-6)
                    l.time = l.target;
                else
                    l.time += std::clamp(diff * repitchAlpha, -2.5, 3.5);
                wet[c] = tap(l.time);
                l.fade = 1;
            } else {
                l.fade = std::min(1., l.fade + 1 / (rate_ * .01));
                wet[c] = tap(l.oldTime) * (1 - l.fade) +
                         tap(l.target) * l.fade;
                l.time = l.oldTime + (l.target - l.oldTime) * l.fade;
            }
            if (filterOn > 0) {
                double filtered = wet[c];
                for (std::size_t j = 0; j < 2; ++j) {
                    const double targetCutoff = std::clamp(
                                     p_[j == 0 ? HP : LP] * std::exp2(mod * modFilter * 2),
                                     5., rate_ * .45),
                                 targetLog = std::log(targetCutoff),
                                 targetQ = .5 + p_[j == 0 ? HPRes : LPRes] * .095;
                    auto &logCutoff = l.filterCutoff[j];
                    auto &q = l.filterQ[j];
                    if (logCutoff <= 0)
                        logCutoff = targetLog;
                    else
                        logCutoff += (targetLog - logCutoff) * filterSmoothing;
                    if (q <= 0)
                        q = targetQ;
                    else
                        q += (targetQ - q) * filterSmoothing;
                    // Time-varying-stable TPT state-variable filter (Cytomic SVF)
                    // with exact bilinear steady-state equivalence to the card plot.
                    const double g = std::tan(pi * std::exp(logCutoff) / rate_);
                    const double k = 1. / q;
                    const double a1 = 1. / (1. + g * (g + k));
                    const double a2 = g * a1;
                    const double a3 = g * a2;
                    auto &s = l.filter[j];
                    const double v3 = filtered - s[1];
                    const double v1 = a1 * s[0] + a2 * v3;
                    const double v2 = s[1] + a2 * s[0] + a3 * v3;
                    // Saturate resonant tank states above 1.5 (linear below) so
                    // high-Q feedback resonance stays bounded like an analog filter.
                    s[0] = clean(softLimit(2. * v1 - s[0], 1.5, 3.));
                    s[1] = clean(softLimit(2. * v2 - s[1], 1.5, 3.));
                    filtered = j == 0 ? (filtered - k * v1 - v2) : v2;
                }
                wet[c] += filterOn * (filtered - wet[c]);
            } else if (smFilterOn_.left == 0) {
                l.filter = {};
                l.filterCutoff = {0, 0};
                l.filterQ = {0, 0};
            }
            looped[c] = wet[c];
            if (reverb > 0) {
                const double roomIn = loc0 * input[c] + (1. - loc0) * wet[c];
                const double rev = room(l, roomIn);
                if (loc0 > 0)
                    input[c] += reverb * loc0 * (rev - input[c]);
                if (loc1 > 0)
                    wet[c] += reverb * loc1 * (rev - wet[c]);
                if (loc2 > 0)
                    roomFeedback[c] = reverb * loc2 * (rev - wet[c]);
            }
        }
        const std::array<double, 2> fbLoop{looped[0] + roomFeedback[0],
                                           looped[1] + roomFeedback[1]};
        const std::array<double, 2> fbSrc{(1. - m1) * fbLoop[0] + m1 * fbLoop[1],
                                          (1. - m1) * fbLoop[1] + m1 * fbLoop[0]};
        const double fbDamp = std::clamp((std::abs(fb) - .95) * 4., 0., 1.);
        for (std::size_t c = 0; c < 2; ++c) {
            auto &l = lanes_[c];
            const double white = random(l);
            l.brown += .01 * (white - l.brown);
            const double noise =
                noiseGain > 0 ? noiseGain * (white + (l.brown * 10 - white) * noiseMorph) : 0;
            double feedback = softFeedback(fb * fbSrc[c]);
            if (fbDamp > 0) {
                l.fbLP = clean(l.fbLP + (feedback - l.fbLP) * fbLpAlpha);
                feedback += fbDamp * (l.fbLP - feedback);
            } else {
                l.fbLP = clean(feedback);
            }
            const double y = input[c] + feedback + noise;
            l.ring[write_] = static_cast<float>(clean(y));
        }
        {
            const double wL = wet[0], wR = wet[1];
            wet = {wL + m2 * wR, (1. - m2) * wR + m2 * (wL - wR)};
        }
        const double mid = (wet[0] + wet[1]) * .5, side = (wet[0] - wet[1]) * .5 * width;
        wet = {mid + side, mid - side};
        const double linDw = 1 - mix, linWw = mix;
        const double eqDw = std::cos(mix * pi * .5), eqWw = std::sin(mix * pi * .5);
        const double dw = linDw + eqLoud * (eqDw - linDw);
        const double ww = linWw + eqLoud * (eqWw - linWw);
        const double d = 1 + duckOn * (duck_ - 1);
        ol[i] = static_cast<float>(output * (dry[0] * dw + wet[0] * ww * d));
        orr[i] = static_cast<float>(output * (dry[1] * dw + wet[1] * ww * d));
        write_ = (write_ + 1) % lanes_[0].ring.size();
    }
}
} // namespace adi::dsp
