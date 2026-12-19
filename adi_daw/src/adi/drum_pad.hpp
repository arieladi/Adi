// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/sample_slots.hpp"
#include <span>

namespace adi {
struct PreparedBuiltinInsert;
namespace detail {
// Only for a chain that the same transaction creates or whose owner the caller verified.
[[nodiscard]] PreparedBuiltinInsert preparePadBuiltin(Store&, std::string_view uid, std::int64_t track,
    std::int64_t chain, std::int64_t retainedDeviceId);
}

[[nodiscard]] PreparedSampleAssignment prepareDrumSamples(Store&, std::int64_t track, std::int64_t rack,
    int firstKey, std::span<const std::filesystem::path> files, double rate, std::int64_t utc,
    audio::DecodeCache* = nullptr, std::int64_t retainedDeviceId = 0);
}
