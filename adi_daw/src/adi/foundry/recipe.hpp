// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/control/jsonrpc.hpp"
#include "adi/foundry/render.hpp"

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>

namespace adi::foundry {

struct Recipe {
    std::uint32_t version = 1;
    std::uint64_t seed = 0;
    Candidate candidate;
    std::string instrumentVersion{kInstrumentVersion};
    std::string engineBuild;
    std::string sourceBlake3;
    RenderSpec render;
    friend bool operator==(const Recipe&, const Recipe&) = default;
};

/// Refuses a source whose bytes are not the bundled original.
[[nodiscard]] Recipe makeRecipe(std::uint64_t seed, const Candidate&,
                                const std::filesystem::path& bundledSample, std::string_view engineBuild,
                                std::uint32_t sampleRate = 48000);
[[nodiscard]] control::Json recipeJson(const Recipe&);
[[nodiscard]] Recipe parseRecipe(const control::Json&);

[[nodiscard]] Pcm renderOneShot(const Recipe&, const std::filesystem::path& bundledSample,
                                std::stop_token = {});

} // namespace adi::foundry
