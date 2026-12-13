// SPDX-License-Identifier: GPL-3.0-or-later
// Original ADI partitioned convolution. Algorithm stage reuses the GPL-3 Surge
// Reverb1 scalar adaptation in live_reverb.cpp, retaining that source's headers.
#include "hybrid_reverb.hpp"
#include <algorithm>
#include <cmath>
#include <new>
#include <numbers>
#include <stdexcept>
namespace adi::dsp {
namespace {
// Recursive states settle on exact 0 instead of decaying into subnormals.
double clean(double x) noexcept { return std::abs(x) < 1e-30 ? 0 : x; }
} // namespace
HybridImpulse prepareHybridImpulse(std::span<const float> samples, int channels, double rate,
                                   HybridImpulseOptions options) {
    if (channels < 1 || channels > 2 || samples.empty() ||
        samples.size() % static_cast<std::size_t>(channels) || !std::isfinite(rate) ||
        rate < 1000 || rate > 768000 || !std::isfinite(options.size) || options.size < .25 ||
        options.size > 4 || !std::isfinite(options.attackSeconds) || options.attackSeconds < 0 ||
        options.attackSeconds > 20 || !std::isfinite(options.decaySeconds) ||
        options.decaySeconds < 0 || options.decaySeconds > 60)
        throw std::invalid_argument("invalid Hybrid Reverb impulse");
    for (float v : samples)
        if (!std::isfinite(v))
            throw std::invalid_argument("nonfinite impulse");
    const auto sourceFrames = samples.size() / static_cast<std::size_t>(channels);
    const double length = static_cast<double>(sourceFrames) * options.size;
    if (length > HybridImpulse::maxFrames)
        throw std::invalid_argument("Hybrid Reverb impulse exceeds 262144 frames");
    HybridImpulse ir;
    ir.sampleRate = rate;
    ir.frames = std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(length)));
    RealFft transform(static_cast<std::int32_t>(HybridImpulse::fftSize));
    if (!transform.valid()) throw std::bad_alloc();
    std::array<float, HybridImpulse::fftSize> frame{};
    for (std::size_t c = 0; c < 2; ++c) {
        auto &spectra = ir.spectra[c];
        spectra.resize((ir.frames - 1) / HybridImpulse::partition);
        for (std::size_t i = 0; i < ir.frames; ++i) {
            const double pos = static_cast<double>(i) / options.size;
            const auto a = std::min(sourceFrames - 1, static_cast<std::size_t>(pos)),
                       b = std::min(a + 1, sourceFrames - 1);
            const auto channel = std::min(c, static_cast<std::size_t>(channels - 1));
            const auto stride = static_cast<std::size_t>(channels);
            double value = samples[a * stride + channel] +
                           (samples[b * stride + channel] - samples[a * stride + channel]) *
                               (pos - static_cast<double>(a));
            if (options.attackSeconds > 0)
                value *= std::min(1., static_cast<double>(i) / (options.attackSeconds * rate));
            if (options.decaySeconds > 0)
                value *= std::exp(-std::log(1000.) * static_cast<double>(i) /
                                  (options.decaySeconds * rate));
            if (i < HybridImpulse::partition)
                ir.first[c][i] = static_cast<float>(value);
            else
                spectra[i / HybridImpulse::partition - 1][i % HybridImpulse::partition] = static_cast<float>(value);
        }
        for (auto &spectrum : spectra) {
            // The first partition samples temporarily hold the shaped IR.
            // The second half of frame stays zero for overlap-add padding.
            for (std::size_t i = 0; i < HybridImpulse::partition; ++i)
                frame[i] = spectrum[i].real();
            transform.forward(frame, spectrum);
        }
    }
    return ir;
}
HybridReverb::HybridReverb() : fft_(static_cast<std::int32_t>(HybridImpulse::fftSize)) {
    if (!fft_.valid()) throw std::bad_alloc();
    for (int i = 0; i < Count; ++i)
        p_[static_cast<std::size_t>(i)] = ranges[i].initial;
}
void HybridReverb::set(Param p, double v) noexcept {
    if (p >= 0 && p < Count && std::isfinite(v)) {
        const double clamped = std::clamp(v, ranges[p].low, ranges[p].high);
        if (clamped != p_[static_cast<std::size_t>(p)]) {
            p_[static_cast<std::size_t>(p)] = clamped;
            dirty_ = true;
        }
    }
}
void HybridReverb::tempo(double v) noexcept {
    if (std::isfinite(v)) {
        const double clamped = std::clamp(v, 20., 999.);
        if (clamped != bpm_) {
            bpm_ = clamped;
            dirty_ = true;
        }
    }
}
void HybridReverb::updateParameters() noexcept {
    algorithm_.set(LiveReverb::Decay, p_[Decay]);
    algorithm_.set(LiveReverb::Size, p_[Size]);
    algorithm_.set(LiveReverb::Predelay, p_[AlgoDelay]);
    algorithm_.set(LiveReverb::Freeze, p_[Freeze]);
    algorithm_.set(LiveReverb::Cut, p_[FreezeIn] > .5 ? 0 : 1);
    route_ = static_cast<int>(std::round(p_[Route]));
    send_ = std::pow(10., p_[Send] / 20);
    widthScale_ = p_[Width] / 100;
    delay_ =
        std::min(predelay_[0].size() - 1,
                 static_cast<std::size_t>(std::llround(
                     (p_[Sync] > .5 ? 60 / bpm_ * p_[Beats] : p_[Predelay] * .001) * rate_)));
    dirty_ = false;
}
void HybridReverb::prepare(double rate) {
    rate_ = std::isfinite(rate) && rate >= 1000 && rate <= 768000 ? rate : 48000;
    algorithm_.prepare(rate_);
    algorithm_.set(LiveReverb::Mix, 100);
    algorithm_.set(LiveReverb::Predelay, 0);
    for (auto &h : history_)
        h.resize(HybridImpulse::maxFrames / 256);
    for (auto &p : predelay_)
        p.assign(static_cast<std::size_t>(std::ceil(rate_ * 12)) + 2, 0);
    input_ = {};
    output_ = {};
    overlap_ = {};
    cursor_ = head_ = used_ = delayAt_ = 0;
    pending_ = {};
    pendingDone_ = pendingParts_ = 0;
    pendingIr_ = nullptr;
    mix_ = p_[Mix] / 100;
    blend_ = p_[Blend] / 100;
    smoothing_ = 1 - std::exp(-1 / (.005 * rate_));
    cachedMix_ = -1;
    dirty_ = true;
}
void HybridReverb::accumulatePartition(std::size_t p) noexcept {
    // Partition p (from 1) of the NEXT block: the block p blocks before the
    // one that block will write at head_.
    const auto capacity = history_[0].size();
    for (std::size_t c = 0; c < 2; ++c) {
        if (p >= pendingIr_->spectra[c].size())
            continue;
        const auto &prior = history_[c][(head_ + capacity - p) % capacity];
        const auto &kernel = pendingIr_->spectra[c][p];
        auto &sum = pending_[c];
        // The complex product written out: std::complex's operator* recovers
        // infinities (Annex G) at a cost paid on every bin of every partition,
        // and neither factor can hold one (a finite FFT of finite samples).
        for (std::size_t k = 0; k < sum.size(); ++k) {
            const double ar = prior[k].real(), ai = prior[k].imag();
            const double br = kernel[k].real(), bi = kernel[k].imag();
            sum[k] = {sum[k].real() + (ar * br - ai * bi), sum[k].imag() + (ar * bi + ai * br)};
        }
    }
}

void HybridReverb::accumulate(std::size_t position, const HybridImpulse *ir) noexcept {
    // Only the impulse this call was given is alive for it (the sample slot's
    // rule); a new one is summed afresh at the boundary instead.
    if (pendingIr_ == nullptr || pendingParts_ == 0 || ir != pendingIr_)
        return;
    // By sample `position` of 256, that share of the partitions is done. The
    // schedule depends on the position alone, never on the callback's size,
    // so any blocking renders the same bits.
    const auto target = (pendingParts_ * position + 255) / 256;
    while (pendingDone_ < target)
        accumulatePartition(1 + pendingDone_++);
}

void HybridReverb::partition(const HybridImpulse *ir) noexcept {
    const auto capacity = history_[0].size();
    used_ = std::min(used_ + 1, capacity);
    const bool usable = ir && ir->sampleRate == rate_;
    if (pendingIr_ != (usable ? ir : nullptr)) {
        // The impulse changed during the block (a new sample published): the
        // older partitions are summed again from the new one, here, once.
        for (auto &sum : pending_)
            sum.fill({});
        pendingIr_ = usable ? ir : nullptr;
        pendingDone_ = 0;
        pendingParts_ = 0;
        if (pendingIr_) {
            const auto parts = std::min(used_, std::max(ir->spectra[0].size(), ir->spectra[1].size()));
            pendingParts_ = parts > 0 ? parts - 1 : 0;
        }
    }
    accumulate(256, pendingIr_);   // anything left undone, from the impulse this call was given
    for (std::size_t c = 0; c < 2; ++c) {
        auto &newest = history_[c][head_];
        std::array<float, HybridImpulse::fftSize> frame{};
        for (std::size_t i = 0; i < 256; ++i)
            frame[i] = static_cast<float>(input_[c][i]);
        fft_.forward(frame, newest);
        // Accumulated in double (the older partitions, then the newest), then
        // rounded once before the float inverse: a long IR's error does not
        // grow with float additions.
        auto &accumulated = pending_[c];
        if (pendingIr_ && !pendingIr_->spectra[c].empty()) {
            const auto &kernel = pendingIr_->spectra[c][0];
            for (std::size_t k = 0; k < accumulated.size(); ++k) {
                const double ar = newest[k].real(), ai = newest[k].imag();
                const double br = kernel[k].real(), bi = kernel[k].imag();
                accumulated[k] = {accumulated[k].real() + (ar * br - ai * bi),
                                  accumulated[k].imag() + (ar * bi + ai * br)};
            }
        }
        HybridImpulse::Spectrum sum{};
        for (std::size_t k = 0; k < sum.size(); ++k)
            sum[k] = static_cast<std::complex<float>>(accumulated[k]);
        fft_.inverse(sum, frame);
        for (std::size_t i = 0; i < 256; ++i) {
            output_[c][i] = static_cast<double>(frame[i]) + overlap_[c][i];
            overlap_[c][i] = frame[i + 256];
        }
        accumulated.fill({});
    }
    head_ = (head_ + 1) % capacity;
    // The next block: its older partitions are p = 1 to parts - 1, summed
    // over the 256 samples to come from blocks already transformed.
    pendingIr_ = usable ? ir : nullptr;
    pendingDone_ = 0;
    pendingParts_ = 0;
    if (pendingIr_) {
        const auto next = std::min(used_ + 1, capacity);
        const auto parts = std::min(next, std::max(ir->spectra[0].size(), ir->spectra[1].size()));
        pendingParts_ = parts > 0 ? parts - 1 : 0;
    }
}
void HybridReverb::process(const float *left, const float *right, float *outL, float *outR,
                           std::size_t frames, const HybridImpulse *ir) noexcept {
    if (history_[0].empty()) {
        std::fill_n(outL, frames, 0.f);
        std::fill_n(outR, frames, 0.f);
        return;
    }
    if (dirty_)
        updateParameters();
    const auto route = route_;
    const auto firstTaps = ir && ir->sampleRate == rate_ ? std::min(ir->frames, HybridImpulse::partition) : 0;
    const double send = send_, smoothing = smoothing_, feedback = p_[Feedback], widthScale = widthScale_;
    const auto delay = delay_;
    const auto predelaySize = predelay_[0].size();
    const bool freezeNoIn = p_[Freeze] > .5 && p_[FreezeIn] < .5;
    const double targetMix = p_[Mix] / 100, targetBlend = p_[Blend] / 100;
    std::array<float, 256> algoInL{}, algoInR{}, algoOutL{}, algoOutR{};
    std::array<std::array<double, 256>, 2> convBuf{}, dryBuf{};
    for (std::size_t base = 0; base < frames;) {
        const auto chunk = std::min(frames - base, std::size_t{256} - cursor_);
        for (std::size_t j = 0; j < chunk; ++j) {
            const auto pos = cursor_ + j;
            const double in[2]{left ? left[base + j] : 0, right ? right[base + j] : 0};
            const auto position = delayAt_ >= delay ? delayAt_ - delay : delayAt_ + predelaySize - delay;
            for (std::size_t c = 0; c < 2; ++c) {
                dryBuf[c][j] = in[c];
                const double old = predelay_[c][position];
                const double drive = in[c] * send + (delay ? old * feedback : 0);
                predelay_[c][delayAt_] = static_cast<float>(clean(drive));
                const double wet = delay ? old : drive;
                double conv = output_[c][pos];
                input_[c][pos] = wet;
                for (std::size_t tap = 0; tap < firstTaps; ++tap) {
                    const auto at = (pos + HybridImpulse::partition - tap) & (HybridImpulse::partition - 1);
                    conv += input_[c][at] * ir->first[c][tap];
                }
                convBuf[c][j] = conv;
                const float algoSample = freezeNoIn ? 0.f : static_cast<float>(route == 0 ? conv : wet);
                (c == 0 ? algoInL : algoInR)[j] = algoSample;
            }
            if (++delayAt_ == predelaySize)
                delayAt_ = 0;
        }
        algorithm_.process(algoInL.data(), algoInR.data(), algoOutL.data(), algoOutR.data(), chunk);
        for (std::size_t j = 0; j < chunk; ++j) {
            if (mix_ != targetMix) {
                mix_ += (targetMix - mix_) * smoothing;
                if (std::abs(targetMix - mix_) < 1e-12)
                    mix_ = targetMix;
            }
            if (blend_ != targetBlend) {
                blend_ += (targetBlend - blend_) * smoothing;
                if (std::abs(targetBlend - blend_) < 1e-12)
                    blend_ = targetBlend;
            }
            if (mix_ != cachedMix_) {
                cachedMix_ = mix_;
                // DEV-22: sin/cos, as Live 12.4 measures (dry 0.7071 at its 50 % default).
                dryGain_ = mix_ <= 0 ? 1 : mix_ >= 1 ? 0 : std::cos(mix_ * std::numbers::pi / 2);
                wetGain_ = mix_ <= 0 ? 0 : mix_ >= 1 ? 1 : std::sin(mix_ * std::numbers::pi / 2);
            }
            const double algo[2]{algoOutL[j], algoOutR[j]};
            double wet[2]{};
            for (std::size_t c = 0; c < 2; ++c)
                wet[c] = route == 2   ? algo[c]
                         : route == 3 ? convBuf[c][j]
                                      : (1 - blend_) * convBuf[c][j] + blend_ * algo[c];
            const double mid = (wet[0] + wet[1]) * .5, side = (wet[0] - wet[1]) * .5 * widthScale;
            outL[base + j] = static_cast<float>(dryBuf[0][j] * dryGain_ + (mid + side) * wetGain_);
            outR[base + j] = static_cast<float>(dryBuf[1][j] * dryGain_ + (mid - side) * wetGain_);
        }
        cursor_ += chunk;
        accumulate(cursor_, ir);
        if (cursor_ == 256) {
            partition(ir);
            cursor_ = 0;
        }
        base += chunk;
    }
}
} // namespace adi::dsp
