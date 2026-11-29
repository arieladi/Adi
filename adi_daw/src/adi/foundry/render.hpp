// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/foundry/walk.hpp"

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <vector>

namespace adi::foundry {

inline constexpr std::string_view kBundledSample = "content/starter-drums/Hits/Snare Dry.wav";
inline constexpr std::string_view kBundledSampleBlake3 =
    "cbaeabba055fe1ef91cea5e7d92018b2d0ac013ad54a68fde0b314bf591516ac";

struct Note {
    std::uint8_t key = 60;
    double velocity = 0.9;
    std::uint32_t startFrame = 0;
    std::uint32_t endFrame = 24000;
    friend bool operator==(const Note&, const Note&) = default;
};

struct RenderSpec {
    std::uint32_t sampleRate = 48000;
    std::uint16_t channels = 2;
    std::uint32_t blockFrames = 64;
    std::uint32_t frames = 48000;
    Note note;
    friend bool operator==(const RenderSpec&, const RenderSpec&) = default;
};

[[nodiscard]] RenderSpec renderSpecForRate(std::uint32_t sampleRate);

struct Pcm {
    std::uint32_t sampleRate;
    std::uint16_t channels;
    std::vector<float> interleaved;
};

class RenderCancelled : public std::runtime_error {
public:
    RenderCancelled() : std::runtime_error("Foundry render cancelled") {}
};

/// Walks no parameters and creates no output files. The production graph
/// receives the supplied patch and the one note on a fresh native OneShot.
[[nodiscard]] Pcm renderOneShot(const Candidate&, const RenderSpec&, const std::filesystem::path& bundledSample,
                                std::stop_token = {});

namespace detail {
void validateRenderSpec(const RenderSpec&);
void verifyBundledSample(const std::filesystem::path&);
}

} // namespace adi::foundry
