// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/clip_commands.hpp"

namespace adi::rows { struct Model; }

namespace adi::clip_edit {
struct SmoothCompEdges {
    PreparedEdit edit;
    std::size_t crossfades = 0;
    std::size_t cutsWithoutOverlap = 0;
    std::size_t cutsWithProtectedFades = 0;
};

/// Smooth adjoining, selected main-lane audio on each track. A real overlap
/// gets one complementary crossfade; a touching cut gets two short edge ramps.
/// Changed fade sides are committed together, with no clip repositioning.
[[nodiscard]] SmoothCompEdges prepareSmoothCompEdges(Store &, std::span<const std::int64_t> clipIds);

namespace detail {
// Main-lane source bounds shared by explicit smoothing and recording punch.
[[nodiscard]] std::optional<std::pair<std::int64_t, std::int64_t>> playableCompSpan(
    Store &, const rows::Model &, std::int64_t clip, const edit::TimeMap &);
}
} // namespace adi::clip_edit
