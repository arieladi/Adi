// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ui/track_edits.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <vector>
namespace adi::ui {
// Live's audio clip fades (Live 12 manual 6.8; E4, N17; PLAN ED-10). A fade is a property of its
// clip: a fade in from the clip's start and a fade out to its end, each a length in ticks and a
// curve, written by `clip.setFades` (a plain op: one batch, one undo step). The two fades of a clip
// never overlap: their lengths together are at most the clip's. Only audio clips have fades.
// The curve a fade bent by its handle takes: the engine's Bezier, which tension bends either way.
inline constexpr std::int64_t kBentFadeCurve = 5;
namespace fade_edits_detail {
inline bool isAudio(const engine::ClipNode &c) { return c.audio.has_value(); }
// One clip's fades set, either side or both; a side left out keeps what it has.
inline OpRequest setFades(std::int64_t clip, std::optional<std::int64_t> in, std::optional<std::int64_t> out,
                          const char *label, std::optional<double> inTension = std::nullopt,
                          std::optional<double> outTension = std::nullopt,
                          std::optional<std::int64_t> inStart = std::nullopt,
                          std::optional<std::int64_t> outStart = std::nullopt) {
    Payload payload = {{"id", clip}};
    if (in || inTension || inStart) {
        Payload side = Payload::object();
        if (in)
            side["ticks"] = *in;
        if (inStart)
            side["startTicks"] = *inStart;
        if (inTension) {
            // A bent fade is the engine's Bezier curve (`curves.hpp`): the linear curve ignores tension.
            side["tension"] = *inTension;
            side["curve"] = kBentFadeCurve;
        }
        payload["in"] = side;
    }
    if (out || outTension || outStart) {
        Payload side = Payload::object();
        if (out)
            side["ticks"] = *out;
        if (outStart)
            side["startTicks"] = *outStart;
        if (outTension) {
            side["tension"] = *outTension;
            side["curve"] = kBentFadeCurve;
        }
        payload["out"] = side;
    }
    auto r = track_edits_detail::op("clip.setFades", std::move(payload), label);
    r.targetKind = "clip";
    r.targetId = clip;
    return r;
}
} // namespace fade_edits_detail
// A fade's length kept inside its clip: never negative, never past the other fade.
inline engine::ClipFadeHandles fadeHandles(const engine::ClipNode &c, bool in) noexcept {
    const auto handles = in ? c.fadeInHandles : c.fadeOutHandles;
    const auto peak = std::clamp(handles.peakTicks, std::int64_t{0}, std::max(c.lengthTicks, std::int64_t{0}));
    return {std::clamp(handles.zeroTicks, std::int64_t{0}, peak), peak};
}
inline std::int64_t fadePeakLimit(const engine::ClipNode &c, bool in) noexcept {
    auto limit = std::max<std::int64_t>(0, c.lengthTicks - fadeHandles(c, !in).peakTicks);
    const auto begin = c.loopStartTicks, loop = c.loopLengthTicks.value_or(0);
    const auto offset = c.contentOffsetTicks;
    if (!c.loopEnabled || begin < 0 || loop <= 0 || offset < 0 ||
        c.lengthTicks > std::numeric_limits<std::int64_t>::max() - offset)
        return limit;
    if (in) {
        const auto distance = offset < begin ? begin - offset : loop - (offset - begin) % loop;
        limit = std::min(limit, distance);
    } else if (const auto end = offset + c.lengthTicks; end > begin) {
        const auto distance = (end - begin - 1) % loop + 1;
        limit = std::min(limit, distance);
    }
    return limit;
}
inline std::int64_t fadeLimit(const engine::ClipNode &c, bool in, std::int64_t ticks) noexcept {
    return std::clamp(ticks, std::int64_t{0}, fadePeakLimit(c, in));
}
inline engine::ClipFadeHandles movedFadeHandle(const engine::ClipNode &c, bool in, bool start, std::int64_t ticks) noexcept {
    auto value = fadeHandles(c, in);
    if (start) {
        value.zeroTicks = std::clamp(ticks, std::int64_t{0}, std::max<std::int64_t>(0, value.peakTicks - 1));
    } else {
        value.peakTicks = fadeLimit(c, in, ticks);
        value.zeroTicks = std::min(value.zeroTicks, std::max<std::int64_t>(0, value.peakTicks - 1));
    }
    return value;
}
struct FadeEdit {
    std::vector<OpRequest> ops;
    std::string refusal;
    bool crossfade = false;
    bool touchingJoin = false;
    std::vector<std::int64_t> crossfadeClips;
};
// Classify the time selection before building single-edge edits. A selection
// around a join requests a crossfade, and the engine verifies its real overlap.
inline FadeEdit createFades(const SnapshotTracks &tracks, const std::vector<std::int64_t> &selected,
                            std::int64_t start, std::int64_t end, std::span<const std::int64_t> picked = {}) {
    FadeEdit edit;
    const auto from = std::min(start, end), to = std::max(start, end);
    if (from == to && picked.empty()) {
        edit.refusal = "Select the time to fade first: over an audio clip's start or end, or two clips' boundary.";
        return edit;
    }
    const auto valid = [](const auto &clip) {
        return clip && fade_edits_detail::isAudio(*clip) && clip->lengthTicks > 0 &&
               clip->posTicks >= 0 && clip->posTicks <= std::numeric_limits<std::int64_t>::max() - clip->lengthTicks;
    };
    for (const auto &track : tracks) {
        if (!track || (picked.empty() && std::ranges::find(selected, track->id) == selected.end()))
            continue;
        std::vector<const engine::ClipNode *> audioClips;
        for (const auto &clip : track->clips)
            if (valid(clip) && (picked.empty() || std::ranges::find(picked, clip->id) != picked.end()))
                audioClips.push_back(clip.get());
        std::ranges::sort(audioClips, {}, [](const auto *clip) {
            return std::tuple{clip->posTicks, clip->lengthTicks, clip->id};
        });
        for (std::size_t index = 1; index < audioClips.size(); ++index) {
            const auto &earlier = *audioClips[index - 1];
            const auto &later = *audioClips[index];
            const auto earlierEnd = earlier.posTicks + earlier.lengthTicks;
            const auto laterEnd = later.posTicks + later.lengthTicks;
            if (later.posTicks > earlierEnd)
                continue;
            if (picked.empty() && (earlier.posTicks >= from || from > later.posTicks ||
                std::min(earlierEnd, laterEnd) > to || to >= std::max(earlierEnd, laterEnd) ||
                later.posTicks >= to || from >= earlierEnd))
                continue;
            edit.crossfade = true;
            if (later.posTicks == earlierEnd) {
                edit.touchingJoin = true;
                continue;
            }
            for (const auto clipId : {earlier.id, later.id})
                if (std::ranges::find(edit.crossfadeClips, clipId) == edit.crossfadeClips.end())
                    edit.crossfadeClips.push_back(clipId);
        }
    }
    if (edit.crossfade) {
        if (edit.crossfadeClips.empty())
            edit.refusal = "Clips that only touch cannot crossfade. Select overlapping audio.";
        return edit;
    }
    // A fade the selection gives the length it already has, playing as a plain fade of that length, is
    // no change, and no op: one the limit clamped to where it was would otherwise make an empty undo
    // step (DF-W30 c). A fade whose clock an edit pinned (a move, a split; it plays at another length
    // once the tempo changes) still takes the op, which puts it back on its ticks.
    bool unchanged = false;
    for (const auto id : selected) {
        const auto *t = track_edits_detail::find(tracks, id);
        if (t == nullptr)
            continue;
        for (const auto &c : t->clips) {
            if (!valid(c))
                continue;
            const auto a = c->posTicks, b = c->posTicks + c->lengthTicks;
            const bool holdsStart = a >= from && a < to && to < b;
            const bool holdsEnd = b > from && b <= to && from > a;
            std::optional<std::int64_t> in, out;
            if (holdsStart)
                in = fadeLimit(*c, true, to - a);
            if (holdsEnd)
                out = fadeLimit(*c, false, b - from);
            if (in && *in == c->fadeInTicks && c->fadeInHandles == engine::ClipFadeHandles{0, *in}) {
                in.reset();
                unchanged = true;
            }
            if (out && *out == c->fadeOutTicks && c->fadeOutHandles == engine::ClipFadeHandles{0, *out}) {
                out.reset();
                unchanged = true;
            }
            if (!in && !out)
                continue;
            edit.ops.push_back(fade_edits_detail::setFades(c->id, in, out, "Create Fade"));
        }
    }
    if (edit.ops.empty()) {
        edit.refusal = unchanged ? "The fades are already that long."
                                 : "The selection holds no audio clip's start or end: select from before a clip's "
                                   "start, or past its end.";
        return edit;
    }
    return edit;
}
// Delete Fades/Crossfades (Ctrl/Cmd+Alt+Backspace): both fades of each given audio clip back to none.
// Create Fades on Clip Edges stays off (ADR-0132 d6), so a fade goes to nothing, not to 4 ms.
inline FadeEdit deleteFades(const SnapshotTracks &tracks, const std::vector<std::int64_t> &clips) {
    FadeEdit edit;
    for (const auto &t : tracks)
        if (t)
            for (const auto &c : t->clips)
                if (c && fade_edits_detail::isAudio(*c) &&
                    std::find(clips.begin(), clips.end(), c->id) != clips.end() &&
                    (c->fadeInTicks != 0 || c->fadeOutTicks != 0))
                    edit.ops.push_back(fade_edits_detail::setFades(c->id, 0, 0, "Delete Fades"));
    if (edit.ops.empty())
        edit.refusal = "The selected clips have no fades to delete.";
    return edit;
}
// One fade dragged by its handle (manual 6.8): the same length, or the same curve, on the dragged
// clip and every other selected audio clip, each kept inside its clip. One batch.
inline FadeEdit dragFades(const SnapshotTracks &tracks, const std::vector<std::int64_t> &clips, bool in,
                          std::optional<std::int64_t> ticks, std::optional<double> tension, bool start = false) {
    FadeEdit edit;
    for (const auto &t : tracks)
        if (t)
            for (const auto &c : t->clips)
                if (c && fade_edits_detail::isAudio(*c) && std::find(clips.begin(), clips.end(), c->id) != clips.end()) {
                    const auto original = fadeHandles(*c, in);
                    const auto next = ticks ? movedFadeHandle(*c, in, start, *ticks) : original;
                    if (start && (next.peakTicks == 0 || next == original))
                        continue;
                    const auto peak = ticks || next.zeroTicks > 0 ? std::optional{next.peakTicks} : std::nullopt;
                    const auto zero = start || next.zeroTicks > 0 ? std::optional{next.zeroTicks} : std::nullopt;
                    const char *label = tension ? "Change Fade Curve" : "Change Fade";
                    edit.ops.push_back(in ? fade_edits_detail::setFades(c->id, peak, std::nullopt, label, tension, {}, zero)
                                          : fade_edits_detail::setFades(c->id, std::nullopt, peak, label, {}, tension, {}, zero));
                }
    return edit;
}
} // namespace adi::ui
