// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stop_token>
#include <string>

namespace adi::foundry {

struct WaveFile {
    std::uintmax_t bytes;
    std::string blake3;
};

/// Upper bound for the float PCM and its untagged WAVE header.
[[nodiscard]] std::uintmax_t waveStorageBytes(std::size_t sampleCount);

/// Close, hash, then publish a complete WAVE in the session directory.
/// Existing files are kept. Cancellation or I/O errors throw.
[[nodiscard]] WaveFile writeWave(const std::filesystem::path& destination,
                                 std::span<const float> samples, std::uint32_t rate,
                                 std::uint16_t channels, std::stop_token = {});

} // namespace adi::foundry
