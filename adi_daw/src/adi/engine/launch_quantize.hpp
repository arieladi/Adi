// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/launch_quantization.hpp"
#include "adi/store_rows.hpp"

#include <limits>
#include <optional>
#include <span>

namespace adi::engine::launch_quantize {

/// Inclusive in ADI_PPQ. Meters are ordered by their authored tick position.
[[nodiscard]] std::optional<std::int64_t> nextGridTick(
    std::int64_t now, LaunchQuantization code, std::span<const rows::TimeSignature> meters) noexcept;

/// Find the first authored grid at or after a rounded physical sample.
/// Looking just after the preceding sample includes a grid whose musical
/// tick is already behind the continuous inverse at this sample.
template<class TickAtSample, class SampleAtTick>
[[nodiscard]] std::optional<std::int64_t> nextRoundedGridTick(
    std::int64_t sample, LaunchQuantization code, std::span<const rows::TimeSignature> meters,
    TickAtSample tickAtSample, SampleAtTick sampleAtTick) noexcept {
    constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
    if (sample < 0 || sample == maximum) return std::nullopt;
    const auto previous = sample == 0 ? -1 : tickAtSample(sample-1);
    if (previous == maximum) return std::nullopt;
    const auto first = nextGridTick(previous+1,code,meters);
    if (!first || *first == maximum || sampleAtTick(*first) >= sample) return first;
    return nextGridTick(*first+1,code,meters);
}

/// Link measures its quantum in quarters. None leaves the Link cycle intact.
[[nodiscard]] std::optional<double> quantumBeats(
    std::int64_t now, LaunchQuantization code, std::span<const rows::TimeSignature> meters) noexcept;

}  // namespace adi::engine::launch_quantize
