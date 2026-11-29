// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstdint>

namespace adi::engine {

struct MidiNotePosition {
    std::int64_t wholeTick = 0;
    double fraction = 0.0;

    // Add the fractional tick only after subtracting the authored note origin.
    [[nodiscard]] double relativeTo(std::int64_t origin, std::int64_t noteStart = 0) const noexcept {
        const double elapsed = (wholeTick < 0) == (origin < 0) ? static_cast<double>(wholeTick - origin)
            : static_cast<double>(wholeTick) - static_cast<double>(origin);
        return (elapsed - static_cast<double>(noteStart)) + fraction;
    }
};

} // namespace adi::engine
