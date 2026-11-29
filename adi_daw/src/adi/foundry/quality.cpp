// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/quality.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/dsp/true_peak.hpp"

#include <algorithm>
#include <cmath>

namespace adi::foundry {
namespace {

constexpr std::size_t kChannels = 8;
constexpr std::size_t kPeakBlock = 256;
constexpr double kSilencePeak = .001;  // -60 dBFS peak even for a very short hit.
constexpr double kSilenceRms = .0001;  // -80 dBFS RMS over the rendered duration.

struct ChannelMeasure {
    double peak = 0, sum = 0, squares = 0;
};

bool clipsAtTruePeak(std::span<const float> pcm, std::size_t frames, std::uint16_t channels, std::uint32_t rate) {
    dsp::TruePeakMeter meter;
    meter.prepare(rate, channels);
    std::array<std::array<float, kPeakBlock>, kChannels> block;
    std::array<const float*, kChannels> pointers{};
    for (std::size_t channel = 0; channel < channels; ++channel) pointers[channel] = block[channel].data();
    for (std::size_t base = 0; base < frames; base += kPeakBlock) {
        const auto count = std::min(kPeakBlock, frames - base);
        for (std::size_t offset = 0; offset < count; ++offset) {
            for (std::size_t channel = 0; channel < channels; ++channel)
                block[channel][offset] = pcm[(base + offset) * channels + channel];
        }
        meter.process(pointers.data(), channels, static_cast<int>(count));
        if (meter.peak() >= 1.0) return true;
    }
    for (auto& channel : block) channel.fill(0.f);
    meter.process(pointers.data(), channels, dsp::TruePeakMeter::kTapsPerPhase);
    return meter.peak() >= 1.0;
}

bool clicks(std::span<const float> pcm, std::size_t frames, std::uint16_t channels,
            const std::array<ChannelMeasure, kChannels>& measurements) {
    for (std::size_t channel = 0; channel < channels; ++channel) {
        const auto at = [&](std::size_t frame) { return pcm[frame * channels + channel]; };
        // Playback joins the file to zero. Judge that jump separately from
        // the attack inside the file, which can legitimately be abrupt.
        const auto edge = std::max(.02, .12 * measurements[channel].peak);
        if (std::abs(at(0)) > edge || std::abs(at(frames - 1)) > edge) return true;
        for (std::size_t frame = 4; frame + 4 < frames; ++frame) {
            const auto previous = at(frame - 1), next = at(frame + 1);
            const auto impulse = std::abs(at(frame) - (previous + next) * .5f);
            if (impulse < .16f || std::abs(previous - next) > .02f) continue;
            // A one-sample outlier must be surrounded by a quiet slope on
            // both sides. This leaves fast oscillations and drum attacks in.
            bool isolated = true;
            for (std::size_t distance = 2; distance <= 4; ++distance) {
                if (std::abs(at(frame - distance) - previous) > .02f ||
                    std::abs(at(frame + distance) - next) > .02f) {
                    isolated = false;
                    break;
                }
            }
            if (isolated) return true;
        }
    }
    return false;
}

QualityFingerprint signature(std::span<const float> pcm, std::size_t frames, std::uint16_t channels,
                             std::uint32_t rate, std::size_t strongest, const ChannelMeasure& measure) {
    const auto sample = [&](std::size_t frame) { return pcm[frame * channels + strongest]; };
    const auto active = measure.peak * .02; // Ignore inaudible padding on either side of the hit.
    std::size_t first = 0, last = frames;
    while (std::abs(sample(first)) < active) ++first;
    while (std::abs(sample(last - 1)) < active) --last;
    const auto count = last - first;
    QualityFingerprint print;
    print.audibleSeconds = static_cast<double>(count) / rate;

    // One deterministic, staggered tap in each time bin. Sampling only bin
    // boundaries can alias a periodic signal into silence or a constant.
    for (std::size_t i = 0; i < print.waveform.size(); ++i) {
        const auto start = static_cast<std::size_t>(static_cast<std::uint64_t>(count) * i / print.waveform.size());
        const auto finish = static_cast<std::size_t>(static_cast<std::uint64_t>(count) * (i + 1) / print.waveform.size());
        const auto offset = static_cast<std::size_t>((i * 2654435761ULL) % std::max<std::size_t>(1, finish - start));
        print.waveform[i] = static_cast<float>(sample(first + start + offset) / measure.peak);
    }

    std::array<double, 16> energy{};
    double total = 0;
    for (std::size_t frame = first; frame < last; ++frame) {
        double frameEnergy = 0;
        for (std::size_t channel = 0; channel < channels; ++channel) {
            const double value = pcm[frame * channels + channel];
            frameEnergy += value * value;
        }
        energy[(frame - first) * energy.size() / count] += frameEnergy;
        total += frameEnergy;
    }
    for (std::size_t i = 0; i < energy.size(); ++i) print.envelope[i] = static_cast<float>(energy[i] / total);
    return print;
}

bool nearDuplicate(const QualityFingerprint& first, const QualityFingerprint& other) {
    if (std::abs(first.audibleSeconds - other.audibleSeconds) > .002) return false;
    double envelopeDistance = 0;
    for (std::size_t i = 0; i < first.envelope.size(); ++i)
        envelopeDistance += std::abs(first.envelope[i] - other.envelope[i]);
    if (envelopeDistance > .035) return false;

    double dot = 0, powerFirst = 0, powerOther = 0;
    for (std::size_t i = 0; i < first.waveform.size(); ++i) {
        const double a = first.waveform[i], b = other.waveform[i];
        dot += a * b;
        powerFirst += a * a;
        powerOther += b * b;
    }
    constexpr double kCorrelation = .998;
    return powerFirst > 0 && powerOther > 0 &&
           dot * dot >= kCorrelation * kCorrelation * powerFirst * powerOther;
}

} // namespace

std::string_view qualityReason(QualityRejection reason) noexcept {
    switch (reason) {
        case QualityRejection::None: return "kept";
        case QualityRejection::InvalidAudio: return "invalid one-shot audio";
        case QualityRejection::Silence: return "silent or below the one-shot level floor";
        case QualityRejection::Clipping: return "clips at sample or true peak";
        case QualityRejection::Click: return "has a hard boundary or an isolated click";
        case QualityRejection::DcOffset: return "has excessive DC offset";
        case QualityRejection::NearDuplicate: return "too similar to a kept sound";
    }
    return "invalid one-shot audio";
}

QualityResult assessOneShot(std::span<const float> interleaved, std::uint32_t sampleRate,
                            std::uint16_t channels, std::span<const QualityFingerprint> kept) {
    if (audio::onAudioThread || sampleRate < 8000 || sampleRate > 768000 || channels == 0 ||
        channels > kChannels || interleaved.empty() || interleaved.size() % channels != 0 || kept.size() > 128)
        return {};
    const auto frames = interleaved.size() / channels;
    if (frames > 8 * sampleRate) return {};

    std::array<ChannelMeasure, kChannels> measures{};
    for (std::size_t frame = 0; frame < frames; ++frame) {
        for (std::size_t channel = 0; channel < channels; ++channel) {
            const double value = interleaved[frame * channels + channel];
            if (!std::isfinite(value)) return {};
            auto& measure = measures[channel];
            measure.sum += value;
            measure.squares += value * value;
            measure.peak = std::max(measure.peak, std::abs(value));
        }
    }
    const auto used = std::span(measures).first(channels);
    const auto strongest = std::ranges::max_element(used, {}, &ChannelMeasure::squares);
    const auto maximum = std::ranges::max_element(used, {}, &ChannelMeasure::peak);
    const auto frameCount = static_cast<double>(frames);
    if (maximum->peak >= 1) return {QualityRejection::Clipping, {}, {}};
    if (maximum->peak < kSilencePeak || strongest->squares < kSilenceRms * kSilenceRms * frameCount)
        return {QualityRejection::Silence, {}, {}};
    for (const auto& channel : used) {
        const auto dc = std::abs(channel.sum / frameCount);
        const auto rms = std::sqrt(channel.squares / frameCount);
        if (dc >= .02 || (dc >= .003 && dc >= .18 * rms)) return {QualityRejection::DcOffset, {}, {}};
    }
    if (clipsAtTruePeak(interleaved, frames, channels, sampleRate)) return {QualityRejection::Clipping, {}, {}};
    if (clicks(interleaved, frames, channels, measures)) return {QualityRejection::Click, {}, {}};

    const auto print = signature(interleaved, frames, channels, sampleRate,
                                 static_cast<std::size_t>(strongest - used.begin()), *strongest);
    for (std::size_t i = 0; i < kept.size(); ++i) {
        if (nearDuplicate(print, kept[i])) return {QualityRejection::NearDuplicate, {}, i};
    }
    return {QualityRejection::None, print, {}};
}

} // namespace adi::foundry
