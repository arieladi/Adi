// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/clip_commands.hpp"
#include "adi/engine/clip_fade.hpp"

namespace adi::clip_edit {

enum class FadeRelation { SameLength, Graded, SameShare, ToPointer, ToNextClip };
enum class FadeEdge { In, Out, Both };

// Direct gestures and explicit menu choices are separate. The window feeds
// the user's Shift preference into this seam once the setting is registered.
constexpr FadeRelation fadeDragRelation(bool shift, FadeRelation shiftRelation = FadeRelation::Graded) noexcept {
    if (!shift) return FadeRelation::SameLength;
    return shiftRelation == FadeRelation::SameLength ? FadeRelation::Graded : shiftRelation;
}

[[nodiscard]] long double fadeGrade(std::int64_t at, std::int64_t first, std::int64_t last,
                                    std::size_t distinctStarts, bool reversed) noexcept;
[[nodiscard]] std::int64_t scaleFadeLength(std::int64_t length, long double factor) noexcept;

struct FadeSideEdit {
    // Distances from the clip edge to the peak and zero handles, respectively.
    // Either distance can use musical ticks (0) or nanoseconds (1).
    std::optional<TimePoint> length, start;
    std::optional<std::int64_t> curve;
    std::optional<double> tension;
    // Normalized from silence to unity on either side. Empty clears the
    // custom ramp and returns that side to the chosen legacy law.
    std::optional<engine::FadeShape> shape{};
};

// These settings are also the value saved for Repeat Fade. Targets and the
// Same Share reference clip are supplied for each use.
struct FadeChange {
    std::optional<FadeSideEdit> in, out;
    FadeRelation relation = FadeRelation::SameLength;
    std::optional<TimePoint> pointer;
    bool gradeReversed = false;
    bool onlyWithoutFades = false;
    std::optional<FadeEdge> linkLengthsFrom;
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
struct CrossfadeRange { std::int64_t beginTicks, endTicks; };
struct CrossfadePlan : PreparedEdit {
    struct Join { std::int64_t left, right, beginTicks, endTicks; };
    std::vector<Join> opened;
};
[[nodiscard]] CrossfadePlan prepareCrossfade(Store &, std::span<const std::int64_t> clips,
                                           std::optional<TimePoint> length = {}, std::int64_t curve = 1,
                                           std::optional<CrossfadeRange> range = {}, double rate = 48000,
                                           std::span<const CrossfadePlan::Join> drags = {});
[[nodiscard]] FadeClipboard copyFades(Store &, std::int64_t clip);
[[nodiscard]] PreparedEdit preparePasteFades(Store &, std::span<const std::int64_t> clips, const FadeClipboard &);
[[nodiscard]] PreparedEdit prepareRemoveFades(Store &, std::span<const std::int64_t> clips, FadeEdge);
// Delete on a chosen fade with Create Fades on Clip Edges on: that side goes back to the
// 4 ms S-curve (at most half the clip). Nothing is prepared when it already is that fade.
[[nodiscard]] PreparedEdit prepareDefaultFade(Store &, std::int64_t clip, bool in);

} // namespace adi::clip_edit
