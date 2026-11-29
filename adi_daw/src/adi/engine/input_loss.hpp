// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <span>

namespace adi::engine {

enum class InputLoss : std::uint8_t { None, Missing, Unmeasured };

// One mark per delivered frame, on the original device stream. Sliced
// callbacks keep this borrowed view and change their own stream position.
struct InputLossView {
    std::span<const InputLoss> frames;
    std::int64_t streamStart = 0;

    [[nodiscard]] InputLoss at(std::int64_t sample) const noexcept {
        if (streamStart < 0 || sample < streamStart)
            return InputLoss::None;
        const auto offset = static_cast<std::uint64_t>(sample - streamStart);
        return offset < frames.size() ? frames[static_cast<std::size_t>(offset)] : InputLoss::None;
    }
};

} // namespace adi::engine
