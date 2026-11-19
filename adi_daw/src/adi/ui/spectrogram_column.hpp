// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace adi::ui {

// Groups consecutive windows from one spectral stream. Reset when the source
// or transport epoch changes, even if the next stamp follows the previous one.
class SpectrogramColumnAccumulator {
  public:
    struct Column {
        std::int64_t firstWindowStart, lastWindowStart;
        std::span<const float> binsDbfs;
    };

    // An invalid configuration leaves the previous configuration intact.
    bool prepare(std::size_t binCount, std::size_t groupSize, std::int64_t hop) noexcept {
        return binCount != 0 && groupSize != 0 && hop > 0;
    }
    void reset() noexcept {}

    // A wrong bin count or non-finite input breaks the group and skips that window.
    // Any other nonconsecutive start begins a new group. On completion, the
    // returned bins stay valid until the next append, prepare or destruction.
    std::optional<Column> append(std::int64_t, std::span<const float>) noexcept { return {}; }
};

} // namespace adi::ui
