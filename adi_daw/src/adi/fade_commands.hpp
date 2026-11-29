// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/clip_commands.hpp"

namespace adi::clip_edit {

enum class FadeRelation { SameLength, Graded, SameShare, ToPointer, ToNextClip };
enum class FadeEdge { In, Out, Both };

struct FadeSideEdit {
    // Distances from the clip edge to the peak and zero handles, respectively.
    // Either distance can use musical ticks (0) or nanoseconds (1).
    std::optional<TimePoint> length, start;
    std::optional<std::int64_t> curve;
    std::optional<double> tension;
};

// These settings are also the value saved for Repeat Fade. Targets and the
// Same Share reference clip are supplied for each use.
struct FadeChange {
    std::optional<FadeSideEdit> in, out;
    FadeRelation relation = FadeRelation::SameLength;
    std::optional<TimePoint> pointer;
    bool shift = false;
    bool onlyWithoutFades = false;
};

struct FadeClipboard {
    bool ok = false;
    std::string error;
    FadeChange change;
};

[[nodiscard]] PreparedEdit prepareSetFades(Store &, std::span<const std::int64_t> clips,
                                          const FadeChange &, std::int64_t anchor = 0);
[[nodiscard]] PreparedEdit prepareRepeatFade(Store &, std::span<const std::int64_t> clips,
                                            const FadeChange &, std::int64_t anchor = 0);
[[nodiscard]] PreparedEdit prepareCrossfade(Store &, std::span<const std::int64_t> clips,
                                           std::optional<TimePoint> length = {}, std::int64_t curve = 3);
[[nodiscard]] FadeClipboard copyFades(Store &, std::int64_t clip);
[[nodiscard]] PreparedEdit preparePasteFades(Store &, std::span<const std::int64_t> clips, const FadeClipboard &);
[[nodiscard]] PreparedEdit prepareRemoveFades(Store &, std::span<const std::int64_t> clips, FadeEdge);

} // namespace adi::clip_edit
