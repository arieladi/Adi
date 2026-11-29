// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stop_token>
#include <string>

namespace adi::foundry {

inline constexpr std::size_t kKitSounds = 12;
inline constexpr int kFirstKitKey = 36;
inline constexpr char kKitFilename[] = "Foundry Kit.adi";
inline constexpr char kKitMetadata[] = "foundry.kit";

struct KitSound {
    std::string name;
    std::filesystem::path audio, recipe; // Relative to the session directory.
    std::string audioBlake3;
};

/// Publish a fresh, editable ADI template referencing the twelve session
/// samples. Throws on invalid inputs, cancellation or I/O failure.
[[nodiscard]] std::filesystem::path writeKit(const std::filesystem::path& sessionDirectory,
    std::span<const KitSound> sounds, std::uint32_t sampleRate = 48000, std::stop_token = {});

} // namespace adi::foundry
