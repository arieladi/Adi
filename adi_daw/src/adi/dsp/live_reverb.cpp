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
// ADI scalar adaptation: preset-0 delays and Householder feedback from Surge
// Reverb1. Live controls, early taps, diffusion and modulation are ADI additions.
#include "adi/dsp/live_reverb.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adi::dsp {
namespace {
// Verified in SST Reverb1::loadpreset(0); upstream uses 8 fractional bits.
constexpr std::array<int, 16> delays{1339934, 962710,  1004427, 1103966, 1198575, 1743348,
                                     1033425, 933313,  949407,  1402754, 1379894, 1225304,
                                     1135598, 1402107, 956152,  1137737};
constexpr double pi = std::numbers::pi;
// Recursive states settle on exact 0 instead of decaying into subnormals.
double clean(double x) noexcept { return std::abs(x) < 1e-30 ? 0 : x; }
} // namespace
LiveReverb::LiveReverb() {
    for (int i = 0; i < Count; ++i)
        target_[static_cast<std::size_t>(i)] = ranges[i].initial;
}
void LiveReverb::prepare(double sr) {
    rate_ = std::isfinite(sr) && sr >= 1000 ? sr : 48000;
    const auto length = static_cast<std::size_t>(rate_) + 8;
    p_ = target_;
    left_ = 0;
    taps_ = {};
    for (auto &line : history_.lines) line.assign(length, 0);
    for (auto &line : history_.predelay) line.assign(length, 0);
    for (auto &d : history_.diffusers)
        d.assign(length, 0);
    write_ = 0;
    size_ = p_[Size] / 100;
    spin_ = chorus_ = 0;
    z1_ = z2_ = {};
    started_ = false;
    dirty_ = true;
}
void LiveReverb::set(Param key, double v) noexcept {
    if (key >= 0 && key < Count && std::isfinite(v)) {
        const double clamped = std::clamp(v, ranges[key].low, ranges[key].high);
        target_[static_cast<std::size_t>(key)] = clamped;
    }
}
void ReverbPath::updateParameters() noexcept {
    const auto &p = p_;
    count_ = static_cast<std::size_t>(4 << static_cast<int>(std::round(p[Quality])));
    // Unit-length Householder normal: sparse independent echoes at
    // zero, the original equal coupling between all taps at 100%.
    density_ = p[Density] / 100;
    reflection_ = -2 / (1 + static_cast<double>(count_-1) * density_ * density_);
    const bool lo = p[LowCutOn] >= .5, hi = p[HighCutOn] >= .5;
    const double spread = std::exp2(p[Width] * .5);
    const auto omega = [this](double hz) { return 2*pi*std::min(hz / rate_, .475); };
    inputBand_ = {};
    if (lo && hi) {
        const double w = omega(p[Freq]);
        const double alpha = .5 * std::sin(w) * (spread - 1/spread);
        inputBand_ = surge_eq::normalized(1+alpha, -2*std::cos(w), 1-alpha, alpha, 0, -alpha);
    } else if (lo || hi) {
        const double edge = lo ? p[Freq] / spread : p[Freq] * spread;
        inputBand_ = surge_eq::cut(omega(edge), 1/std::numbers::sqrt2, lo);
    }
    lowShelf_ = 1 - std::exp(-2 * pi * p[LowShelfFreq] / rate_);
    highShelf_ = 1 - std::exp(-2 * pi * std::min(p[HighShelfFreq], rate_ * 0.45) / rate_);
    reflectGain_ = p[Reflect] <= -120 ? 0 : std::pow(10., p[Reflect] / 20);
    diffuseScaled_ = p[Diffuse] <= -120 ? 0 : std::pow(10., p[Diffuse] / 20) / std::sqrt(static_cast<double>(count_));
    size_ = p[Size] / 100;
    predelayFrames_ = p[Predelay] * rate_ / 1000;
    injectedDelay_ = predelayFrames_ + rate_ * 0.04 * p[Shape] / 100;
    diffusion_ = 0.7 * p[Diffusion] / 100;
    stereoScale_ = p[Stereo] / 120;
    const double shapeRate = 0.1 + 0.5 * p[Shape] / 100;
    for (int t = 0; t < 8; ++t)
        earlyGain_[static_cast<std::size_t>(t)] = std::exp(-static_cast<double>(t) * shapeRate) / 4;
    for (std::size_t t = 0; t < count_; ++t) {
        const double pan = -1 + 2 * static_cast<double>(t) / static_cast<double>(count_ - 1);
        panL_[t] = std::sqrt(0.5 - 0.495 * pan);
        panR_[t] = std::sqrt(0.5 + 0.495 * pan);
    }
    // DEV-22: Live 12.4's Dry/Wet is sin/cos. Its Reverb's dry impulse at the
    // default 55 % is 0.64945 = cos(0.55 pi/2) (measured; the square-root
    // law would give 0.6708). Exact at both ends.
    const double mix = p[Mix] / 100;
    dry_ = mix <= 0 ? 1 : mix >= 1 ? 0 : std::cos(mix * std::numbers::pi / 2);
    wet_ = mix <= 0 ? 0 : mix >= 1 ? 1 : std::sin(mix * std::numbers::pi / 2);
    dirty_ = false;
}
void ReverbPath::updateSizeCache() noexcept {
    const auto &p = p_;
    const double scaleRate = size_ * p[Scale] * rate_ / 48000;
    diffuserDelay_[0] = std::max(1., 149. * scaleRate);
    diffuserDelay_[1] = std::max(1., 211. * scaleRate);
    const double sizeRate = size_ * rate_ / 48000;
    const double decayFrames = rate_ * p[Decay];
    const bool freeze = p[Freeze] >= 0.5;
    const bool flat = freeze && p[Flat] >= 0.5;
    const bool highOn = !flat && p[HighShelfOn] >= 0.5;
    const bool lowOn = !flat && p[LowShelfOn] >= 0.5;
    const double highExp = 1 / p[HighShelfDecay] - 1;
    const double lowExp = 1 / p[LowShelfDecay] - 1;
    for (std::size_t t = 0; t < count_; ++t) {
        // Round static lengths to integer samples: no unintended interpolation
        // damping when Chorus is off. Decay gain uses this actual length.
        const double time =
            std::max(1., std::round(static_cast<double>(delays[t]) / 256 * sizeRate));
        cachedTimes_[t] = time;
        cachedHighRel_[t] = highOn ? std::pow(0.001, time / decayFrames * highExp) : 1.;
        cachedLowRel_[t] = lowOn ? std::pow(0.001, time / decayFrames * lowExp) : 1.;
        cachedDecayGain_[t] = freeze ? 1. : std::pow(0.001, time / decayFrames);
    }
}
double ReverbPath::read(const std::vector<float> &ring, double delay) const noexcept {
    const auto size = ring.size();
    delay = std::clamp(delay, 0., static_cast<double>(size - 2));
    const auto whole = static_cast<std::size_t>(delay);
    const double fraction = delay - static_cast<double>(whole);
    const auto at = write_ >= whole ? write_ - whole : write_ + size - whole;
    const auto prev = at == 0 ? size - 1 : at - 1;
    return ring[at] * (1 - fraction) + ring[prev] * fraction;
}
void LiveReverb::process(const float *inL, const float *inR, float *outL, float *outR,
                         std::size_t n) noexcept {
    if (history_.predelay[0].empty()) {
        std::fill(outL, outL + n, 0.f);
        std::fill(outR, outR + n, 0.f);
        return;
    }
    // The two sets of taps read the same history. Blend what they
    // feed back, too. Copying a second of delay lines here is unbounded
    // work on the audio thread.
    while (n) {
        if (!left_ && (dirty_ || target_ != p_)) {
            if (started_) {
                old_ = static_cast<const ReverbPath&>(*this);
                const bool resize = target_[Size] != p_[Size];
                const double seconds = !resize || target_[Smooth] < .5 ? .005 :
                                       target_[Smooth] < 1.5 ? .02 : .2;
                length_ = left_ = static_cast<std::size_t>(seconds * rate_);
                if (p_[Freq] != target_[Freq] || p_[Width] != target_[Width] ||
                    p_[LowCutOn] != target_[LowCutOn] || p_[HighCutOn] != target_[HighCutOn])
                    z1_ = z2_ = {};
            }
            p_ = target_;
            updateParameters();
            updateSizeCache();
        }
        started_ = true;
        const auto count = left_ ? 1u : n;
        float a = 0, b = 0;
        if (left_) old_.render(inL, inR, &a, &b, count, history_, 1);
        const double t = 1 - double(left_) / double(length_);
        render(inL, inR, outL, outR, count, history_, t);
        if (left_) {
            *outL = static_cast<float>(a + t * (*outL - a));
            *outR = static_cast<float>(b + t * (*outR - b));
            --left_;
        }
        inL += count;
        inR += count;
        outL += count;
        outR += count;
        n -= count;
    }
}
void ReverbPath::render(const float *inL, const float *inR, float *outL, float *outR,
                        std::size_t n, History& history, double blend) noexcept {
    auto& predelay_ = history.predelay;
    auto& diffusers_ = history.diffusers;
    const auto store = [blend](float& slot, double value) {
        slot = static_cast<float>(blend == 1 ? value : slot + blend * (value - slot));
    };
    const auto &p = p_;
    const auto count = count_;
    const auto ringSize = predelay_[0].size();
    const bool spinOn = p[SpinOn] >= 0.5;
    const bool chorusOn = p[ChorusOn] >= 0.5;
    const bool freeze = p[Freeze] >= 0.5;
    const bool freezeCut = freeze && p[Cut] >= 0.5;
    const bool flat = freeze && p[Flat] >= 0.5;
    const bool highShelfOn = !flat && p[HighShelfOn] >= 0.5;
    const bool lowShelfOn = !flat && p[LowShelfOn] >= 0.5;
    const double spinStep = p[SpinRate] / rate_;
    const double chorusStep = p[ChorusRate] / rate_;
    const double spinScale = p[SpinAmount] * rate_ / 1000;
    const double chorusScale = p[ChorusAmount] * rate_ / 1000;
    const double invCount = 1. / static_cast<double>(count);
    for (std::size_t frame = 0; frame < n; ++frame) {
        const double inputL = inL[frame], inputR = inR[frame];
        const auto &f = inputBand_;
        for (std::size_t c = 0; c < 2; ++c) {
            const double x = c == 0 ? inputL : inputR;
            const double y = f.b0 * x + z1_[c];
            z1_[c] = clean(f.b1 * x - f.a1 * y + z2_[c]);
            z2_[c] = clean(f.b2 * x - f.a2 * y);
            store(predelay_[c][write_], y);
        }
        spin_ += spinStep;
        spin_ -= std::floor(spin_);
        chorus_ += chorusStep;
        chorus_ -= std::floor(chorus_);
        double earlyL = 0, earlyR = 0;
        const double earlyStep = size_ * rate_ * 0.005;
        for (int t = 0; t < 8; ++t) {
            const double shift =
                spinOn ? spinScale * std::sin(2 * pi * (spin_ + static_cast<double>(t) / 8)) : 0;
            const double time = predelayFrames_ + earlyStep * static_cast<double>(t) + std::max(0., shift);
            const double gain = earlyGain_[static_cast<std::size_t>(t)];
            earlyL += read(predelay_[0], time) * gain * (t % 2 == 0 ? 1 : 0.3);
            earlyR += read(predelay_[1], time) * gain * (t % 2 == 0 ? 0.3 : 1);
        }
        double injected = .5 * (read(predelay_[0], injectedDelay_) + read(predelay_[1], injectedDelay_));
        for (std::size_t d = 0; d < 2; ++d) {
            const double old = read(diffusers_[d], diffuserDelay_[d]);
            const double value = injected - diffusion_ * old;
            store(diffusers_[d][write_], clean(value));
            injected = old + diffusion_ * value;
        }
        if (freezeCut)
            injected = 0;
        std::array<double, 16> out{};
        double sum = 0;
        for (std::size_t t = 0; t < count; ++t) {
            auto &tap = taps_[t];
            const double modulation =
                chorusOn ? chorusScale * std::sin(2 * pi * (chorus_ + static_cast<double>(t) * invCount)) : 0;
            double value = read(history.lines[t], std::max(1., cachedTimes_[t] + modulation));
            if (highShelfOn) {
                tap.high = clean(tap.high + (value - tap.high) * highShelf_);
                value = tap.high + (value - tap.high) * cachedHighRel_[t];
            }
            if (lowShelfOn) {
                tap.low = clean(tap.low + (value - tap.low) * lowShelf_);
                value -= tap.low * (1 - cachedLowRel_[t]);
            }
            out[t] = value;
            sum += t == 0 ? value : density_ * value;
        }
        const double reflected = reflection_ * sum;
        double lateL = 0, lateR = 0;
        for (std::size_t t = 0; t < count; ++t) {
            const double feedback = (t == 0 ? reflected : density_ * reflected) + injected * .25;
            store(history.lines[t][write_], clean((out[t] + feedback) * cachedDecayGain_[t]));
            lateL += out[t] * panL_[t];
            lateR += out[t] * panR_[t];
        }
        for (std::size_t t = count; t < taps_.size(); ++t)
            store(history.lines[t][write_], 0);
        double l = earlyL * reflectGain_ + lateL * diffuseScaled_;
        double r = earlyR * reflectGain_ + lateR * diffuseScaled_;
        const double mid = (l + r) * 0.5, side = (l - r) * 0.5 * stereoScale_;
        l = mid + side;
        r = mid - side;
        outL[frame] = static_cast<float>(inputL * dry_ + l * wet_);
        outR[frame] = static_cast<float>(inputR * dry_ + r * wet_);
        if (++write_ == ringSize)
            write_ = 0;
    }
}
} // namespace adi::dsp
