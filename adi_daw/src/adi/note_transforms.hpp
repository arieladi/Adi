// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ops.hpp"
namespace adi::notes {
struct QuantizeSettings {
    std::int64_t gridTicks = 0, originTicks = 0;
    // Fixed-point percent: 10000 means 100.00%. Swing delays odd divisions by
    // up to half a division. Integers make the tick arithmetic ABI independent.
    int strength = 10000, swing = 0;
    bool starts = true, ends = false;
    std::int64_t alternateGridTicks = 0;
};
// Odd division within a pair of grid steps. Swing is in hundredths of a percent.
std::int64_t swungDivision(std::int64_t grid, int swing);
OpRequest quantizeRequest(std::int64_t clip, std::span<const std::uint64_t> ids, const QuantizeSettings &);
OpRequest transposeRequest(std::int64_t clip, std::span<const std::uint64_t> ids, int semitones);
std::span<const OpDescriptor> transformOps();
} // namespace adi::notes
