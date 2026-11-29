// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace adi::engine {

// Callers validate nonnegative nanoseconds and supported positive integer rates.
[[nodiscard]] constexpr std::int64_t nearestSampleAtNanoseconds(std::int64_t ns, std::int64_t rate) noexcept {
    constexpr std::int64_t second = 1'000'000'000;
    return (ns/second)*rate + ((ns%second)*rate + second/2)/second;
}

} // namespace adi::engine
