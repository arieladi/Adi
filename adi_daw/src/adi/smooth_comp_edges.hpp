// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/clip_commands.hpp"

namespace adi::clip_edit {
struct SmoothCompEdges {
    PreparedEdit edit;
    std::size_t crossfades = 0;
    std::size_t cutsWithoutOverlap = 0;
};

/// Smooth adjoining, selected main-lane audio on each track. A real overlap
/// gets one complementary crossfade; a touching cut gets two short edge ramps.
/// Changed volume envelopes are committed together, with no clip repositioning.
[[nodiscard]] SmoothCompEdges prepareSmoothCompEdges(Store &, std::span<const std::int64_t> clipIds);
} // namespace adi::clip_edit
