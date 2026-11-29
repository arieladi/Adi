// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/foundry/session.hpp"

#include <vector>

namespace adi::foundry {

struct KitRequest {
    std::filesystem::path bundledSample;
    std::uint64_t seed = 0;
    std::uint32_t sampleRate = 48000;
};

struct KitRun {
    std::filesystem::path project;
    std::size_t attempts = 0;
    std::size_t kept = 0;
    std::uintmax_t soundBytes = 0; // Retained WAVE and recipe files.
    std::vector<std::chrono::nanoseconds> renderTimes;
};

/// Runs solely in the admitted session's worker. Returns false with a reason
/// when the run stops before completing its twelve-sound kit.
[[nodiscard]] bool produceKit(Work&, const KitRequest&, KitRun&, std::string& error);

} // namespace adi::foundry
