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
        p_[static_cast<std::size_t>(i)] = ranges[i].initial;
}
void LiveReverb::prepare(double sr) {
    rate_ = std::isfinite(sr) && sr >= 1000 ? sr : 48000;
    const auto length = static_cast<std::size_t>(rate_) + 8;
    for (auto &t : taps_) {
        t.ring.assign(length, 0);
        t.low = t.high = 0;
    }
    predelay_.assign(length, 0);
    for (auto &d : diffusers_)
        d.assign(length, 0);
    write_ = 0;
    size_ = p_[Size] / 100;
    spin_ = chorus_ = low_ = high_ = 0;
    started_ = false;
    dirty_ = true;
    sizeDirty_ = true;
    cachedSize_ = -1;
}
void LiveReverb::set(Param key, double v) noexcept {
    if (key >= 0 && key < Count && std::isfinite(v)) {
        const double clamped = std::clamp(v, ranges[key].low, ranges[key].high);
        if (clamped != p_[static_cast<std::size_t>(key)]) {
            p_[static_cast<std::size_t>(key)] = clamped;
            dirty_ = true;
        }
    }
}
void LiveReverb::updateParameters() noexcept {
    const auto &p = p_;
    count_ = static_cast<std::size_t>(4 << static_cast<int>(std::round(p[Density])));
    lowCoefficient_ = 1 - std::exp(-2 * pi * p[LowCut] / rate_);
    highCoefficient_ = 1 - std::exp(-2 * pi * std::min(p[HighCut], rate_ * 0.45) / rate_);
    lowShelf_ = 1 - std::exp(-2 * pi * p[LowShelfFreq] / rate_);
    highShelf_ = 1 - std::exp(-2 * pi * std::min(p[HighShelfFreq], rate_ * 0.45) / rate_);
    reflectGain_ = std::pow(10., p[Reflect] / 20);
    diffuseScaled_ = std::pow(10., p[Diffuse] / 20) / std::sqrt(static_cast<double>(count_));
    smooth_ = static_cast<int>(std::round(p[Smooth]));
    targetSize_ = p[Size] / 100;
    smoothAlpha_ = smooth_ == 0 ? 1. : 1 - std::exp(-1 / (rate_ * (smooth_ == 1 ? 0.02 : 0.2)));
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
    sizeDirty_ = true;
}
void LiveReverb::updateSizeCache() noexcept {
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
    cachedSize_ = size_;
    sizeDirty_ = false;
}
double LiveReverb::read(const std::vector<float> &ring, double delay) const noexcept {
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
    if (predelay_.empty()) {
        std::fill(outL, outL + n, 0.f);
        std::fill(outR, outR + n, 0.f);
        return;
    }
    if (dirty_)
        updateParameters();
    const auto &p = p_;
    const auto count = count_;
    const auto ringSize = predelay_.size();
    const bool lowCutOn = p[LowCutOn] >= 0.5;
    const bool highCutOn = p[HighCutOn] >= 0.5;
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
        double input = 0.5 * (inputL + inputR);
        low_ = clean(low_ + (input - low_) * lowCoefficient_);
        if (lowCutOn)
            input -= low_;
        high_ = clean(high_ + (input - high_) * highCoefficient_);
        if (highCutOn)
            input = high_;
        predelay_[write_] = static_cast<float>(input);
        if (!started_ || smooth_ == 0)
            size_ = targetSize_;
        else if (size_ != targetSize_)
            size_ += (targetSize_ - size_) * smoothAlpha_;
        started_ = true;
        if (sizeDirty_ || size_ != cachedSize_)
            updateSizeCache();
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
            const double echo = read(predelay_, time) * earlyGain_[static_cast<std::size_t>(t)];
            earlyL += echo * (t % 2 == 0 ? 1 : 0.3);
            earlyR += echo * (t % 2 == 0 ? 0.3 : 1);
        }
        double injected = read(predelay_, injectedDelay_);
        for (std::size_t d = 0; d < 2; ++d) {
            const double old = read(diffusers_[d], diffuserDelay_[d]);
            const double value = injected - diffusion_ * old;
            diffusers_[d][write_] = static_cast<float>(clean(value));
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
            double value = read(tap.ring, cachedTimes_[t] + modulation);
            if (highShelfOn) {
                tap.high = clean(tap.high + (value - tap.high) * highShelf_);
                value = tap.high + (value - tap.high) * cachedHighRel_[t];
            }
            if (lowShelfOn) {
                tap.low = clean(tap.low + (value - tap.low) * lowShelf_);
                value -= tap.low * (1 - cachedLowRel_[t]);
            }
            out[t] = value;
            sum += value;
        }
        // Surge's unitary Householder reflection, -2/N times the tap sum.
        const double feedback = -2 * sum * invCount + injected * 0.25;
        double lateL = 0, lateR = 0;
        for (std::size_t t = 0; t < count; ++t) {
            taps_[t].ring[write_] = static_cast<float>(clean((out[t] + feedback) * cachedDecayGain_[t]));
            lateL += out[t] * panL_[t];
            lateR += out[t] * panR_[t];
        }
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
