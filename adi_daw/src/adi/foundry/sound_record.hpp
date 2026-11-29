// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/foundry/recipe.hpp"
#include "adi/foundry/wave.hpp"

namespace adi::foundry {

inline constexpr std::size_t kMaxSoundRecordBytes = 64 * 1024;

struct SoundRecord {
    std::string audioName;    ///< leaf beside the recipe
    WaveFile audio;
    Recipe recipe;
};

[[nodiscard]] std::string encodeSoundRecord(const SoundRecord&);
[[nodiscard]] SoundRecord decodeSoundRecord(std::string_view);

/// Publish a complete record without replacing an existing recipe.
void writeSoundRecord(const std::filesystem::path& destination, std::string_view encoded, std::stop_token = {});

} // namespace adi::foundry
