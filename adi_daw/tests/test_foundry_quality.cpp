// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/quality.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numbers>
#include <vector>

namespace {

using namespace adi::foundry;
constexpr std::uint32_t rate = 48000;
constexpr std::size_t frames = 4800;
int failures = 0;

void check(bool value, const char* message) {
    if (value) return;
    ++failures;
    std::cerr << message << '\n';
}

std::vector<float> tone(double cycles, double amplitude = .30, double phase = 0) {
    std::vector<float> result(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const double position = static_cast<double>(frame) / static_cast<double>(frames - 1);
        const auto envelope = std::sin(std::numbers::pi * position);
        result[frame] = static_cast<float>(amplitude * envelope * envelope *
            std::sin(2 * std::numbers::pi * cycles * position + phase));
    }
    return result;
}

bool rejects(std::span<const float> audio, QualityRejection reason, std::uint16_t channels = 1) {
    const auto result = assessOneShot(audio, rate, channels);
    return !result && result.rejection == reason && !result.fingerprint && !qualityReason(reason).empty();
}

void rejectsBadAudio() {
    auto audio = tone(33);
    auto silence = std::vector<float>(frames, 0);
    check(rejects(silence, QualityRejection::Silence), "silence rejected with its reason");
    auto unplayablyQuiet = tone(33, .0001);
    check(rejects(unplayablyQuiet, QualityRejection::Silence), "very low signal rejected as silence");

    auto rawClip = audio;
    rawClip[frames / 2] = 1.f;
    check(rejects(rawClip, QualityRejection::Clipping), "sample clipping rejected before WAV quantization");
    const auto intersampleClip = tone(static_cast<double>(frames - 1) / 4, 1.12, std::numbers::pi / 4);
    check(std::ranges::all_of(intersampleClip, [](float sample) { return std::abs(sample) < 1.f; }) &&
              rejects(intersampleClip, QualityRejection::Clipping),
          "oversampled true peak catches a clip missed by raw sample peaks");

    auto hardBoundary = audio;
    hardBoundary.back() = -.35f;
    check(rejects(hardBoundary, QualityRejection::Click), "hard end in the file is a click against silence");
    auto isolatedImpulse = audio;
    isolatedImpulse[20] = .40f;
    check(rejects(isolatedImpulse, QualityRejection::Click), "isolated interior spike is a click");

    std::vector<float> stereo;
    stereo.reserve(frames * 2);
    for (const auto sample : audio) {
        stereo.push_back(sample + .04f);
        stereo.push_back(sample - .04f);
    }
    check(rejects(stereo, QualityRejection::DcOffset, 2), "opposite left and right DC offsets are detected separately");

    audio[30] = std::numeric_limits<float>::quiet_NaN();
    check(rejects(audio, QualityRejection::InvalidAudio), "non-finite render is invalid");
}

void comparesKeptSounds() {
    const auto first = tone(33);
    const auto second = tone(58);
    const auto keptFirst = assessOneShot(first, rate, 1);
    const auto keptSecond = assessOneShot(second, rate, 1);
    check(keptFirst && keptFirst.fingerprint && keptSecond && keptSecond.fingerprint,
          "distinct, correctly tapered sounds pass the gate and have signatures");
    if (!keptFirst.fingerprint || !keptSecond.fingerprint) return;
    const std::array kept{*keptFirst.fingerprint, *keptSecond.fingerprint};

    auto similar = second;
    for (auto& value : similar) value *= .72f;
    // The actual waveform is slightly different, and the file ends later.
    similar[frames / 2] += .001f;
    similar.resize(similar.size() + 800, 0.f);
    const auto repeated = assessOneShot(similar, rate, 1, kept);
    check(!repeated && repeated.rejection == QualityRejection::NearDuplicate && repeated.duplicateOf == 1,
          "gain change, a small waveform variation and silence padding do not make a new sound");
    check(static_cast<bool>(assessOneShot(tone(82), rate, 1, kept)),
          "a genuinely different pitched sound is admitted even with the same envelope");
    check(static_cast<bool>(assessOneShot(first, 768000, 1)), "the gate covers the engine's upper sample rate");
}

} // namespace

int main() {
    rejectsBadAudio();
    comparesKeptSounds();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
