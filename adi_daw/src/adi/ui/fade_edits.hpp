// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/clip_fade_shapes.hpp"
#include "adi/fade_commands.hpp"
#include "adi/ui/track_edits.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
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
    std::optional<clip_edit::CrossfadeRange> crossfadeRange;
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
            if (earlier.laneId != later.laneId || later.posTicks > earlierEnd)
                continue;
            if (picked.empty() && (earlier.posTicks >= from || from > later.posTicks ||
                std::min(earlierEnd, laterEnd) > to || to >= std::max(earlierEnd, laterEnd) ||
                later.posTicks >= to || from >= earlierEnd))
                continue;
            edit.crossfade = true;
            if (picked.empty()) edit.crossfadeRange = clip_edit::CrossfadeRange{from, to};
            for (const auto clipId : {earlier.id, later.id})
                if (std::ranges::find(edit.crossfadeClips, clipId) == edit.crossfadeClips.end())
                    edit.crossfadeClips.push_back(clipId);
        }
    }
    if (edit.crossfade) return edit;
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
    const auto hasFade = [](const engine::ClipNode &clip) {
        return clip.fadeInTicks != 0 || clip.fadeOutTicks != 0 ||
               clip.fadeInHandles.peakTicks > 0 || clip.fadeOutHandles.peakTicks > 0 ||
               clip.fadeClockNs[0].has_value() || clip.fadeClockNs[2].has_value() ||
               clip.fadeClockTicks[0].has_value() || clip.fadeClockTicks[2].has_value();
    };
    for (const auto &t : tracks)
        if (t)
            for (const auto &c : t->clips)
                if (c && fade_edits_detail::isAudio(*c) &&
                    std::find(clips.begin(), clips.end(), c->id) != clips.end() &&
                    hasFade(*c))
                    edit.ops.push_back(fade_edits_detail::setFades(c->id, 0, 0, "Delete Fades"));
    if (edit.ops.empty())
        edit.refusal = "The selected clips have no fades to delete.";
    return edit;
}
// Where a clip starts in the song's time, for grading across a selection by place in time (ADR-0276 d2,
// ADR-0273 d2): a linear clip's own nanoseconds, a musical clip's ticks through the tempo map.
inline std::int64_t fadeTimelineStart(const engine::Snapshot &snapshot, const engine::ClipNode &clip) {
    if (clip.timeBase == 1 && clip.posNs) return *clip.posNs;
    if (!snapshot.tempo) return clip.posTicks;
    const auto ns = std::round(static_cast<long double>(snapshot.tempo->ticksToSeconds(clip.posTicks)) * 1e9L);
    constexpr auto upper = std::numeric_limits<std::int64_t>::max();
    return ns >= static_cast<long double>(upper) ? upper : static_cast<std::int64_t>(ns);
}
struct FadeDragTarget {
    std::int64_t clip;
    engine::ClipFadeHandles handles;
    engine::FadeShape bentShape{};
};

// Preview and release share the same plan, so a clamped or unchanged clip
// never shows a move that the batch would leave out.
inline std::vector<FadeDragTarget> planFadeDrag(const engine::Snapshot &snapshot,
        std::span<const std::int64_t> selected, std::int64_t anchorId, bool in, bool start,
        std::int64_t length, std::int64_t pointer, clip_edit::FadeRelation relation, bool reversed,
        std::optional<double> tension, double bendDelta, std::vector<clip_edit::CrossfadePlan::Join> &joins) {
    struct Target {
        const engine::ClipNode &clip;
        const engine::TrackNode &track;
        std::int64_t at;
    };
    std::vector<Target> targets;
    std::set<std::int64_t> starts;
    for (const auto &track : snapshot.tracks) {
        if (!track) continue;
        for (const auto &clip : track->clips) {
            if (clip && clip->audio && clip->lengthTicks > 0 && std::ranges::find(selected, clip->id) != selected.end()) {
                const auto at = fadeTimelineStart(snapshot, *clip);
                targets.push_back({*clip, *track, at});
                starts.insert(at);
            }
        }
    }
    const auto anchor = std::ranges::find_if(targets, [anchorId](const Target &target) { return target.clip.id == anchorId; });
    if (anchor == targets.end()) return {};
    const auto cut = anchor->clip.posTicks + (in ? 0 : anchor->clip.lengthTicks);
    const auto across = in ? cut - pointer : pointer - cut;
    if (across > 0 && !tension) length = across;
    const auto share = static_cast<long double>(length) / static_cast<long double>(anchor->clip.lengthTicks);
    std::vector<FadeDragTarget> result;
    for (const auto &target : targets) {
        const auto &clip = target.clip;
        const auto old = fadeHandles(clip, in);
        if (tension) {
            if (old.peakTicks <= old.zeroTicks) continue;
            if (clip.manualFadeShapes) {
                auto shape = (*clip.manualFadeShapes)[in ? 0 : 1];
                if (shape.size() >= 2) {
                    const auto right = std::ranges::upper_bound(shape, 0.5, {}, &engine::FadeShapePoint::position);
                    auto &segment = right[-1];
                    const auto bent = std::clamp(segment.tension + bendDelta, -1., 1.);
                    if (bent != segment.tension) {
                        segment.tension = bent;
                        result.push_back({clip.id, old, std::move(shape)});
                    }
                    continue;
                }
            }
            const auto current = in ? clip.fadeInTension : clip.fadeOutTension;
            if (current.value_or(0.) != *tension) result.push_back({clip.id, old});
            continue;
        }
        std::int64_t requested = length;
        using clip_edit::FadeRelation;
        switch (relation) {
        case FadeRelation::SameLength: break;
        case FadeRelation::Graded:
            requested = clip_edit::scaleFadeLength(length,
                clip_edit::fadeGrade(target.at, *starts.begin(), *starts.rbegin(), starts.size(), reversed));
            break;
        case FadeRelation::SameShare:
            requested = clip_edit::scaleFadeLength(clip.lengthTicks, share);
            break;
        case FadeRelation::ToNextClip: {
            const engine::ClipNode *following = nullptr;
            for (const auto &candidate : target.track.clips) {
                if (candidate && candidate->laneId == clip.laneId && candidate->posTicks > clip.posTicks &&
                    (!following || candidate->posTicks < following->posTicks)) following = candidate.get();
            }
            if (!following) continue;
            requested = std::clamp(following->posTicks - clip.posTicks, std::int64_t{0}, clip.lengthTicks);
            if (!in) requested = clip.lengthTicks - requested;
            break;
        }
        case FadeRelation::ToPointer:
            requested = std::clamp(pointer - clip.posTicks, std::int64_t{0}, clip.lengthTicks);
            if (!in) requested = clip.lengthTicks - requested;
            break;
        }
        if (across > 0 && !start) {
            const auto edge = clip.posTicks + (in ? 0 : clip.lengthTicks);
            for (const auto &other : target.track.clips) {
                if (!other || !other->audio || other->laneId != clip.laneId || other->id == clip.id ||
                    other->posTicks + (in ? other->lengthTicks : 0) != edge) continue;
                if (relation == FadeRelation::ToPointer) requested = in ? edge - pointer : pointer - edge;
                requested = std::min(requested, other->lengthTicks);
                if (requested > 0)
                    joins.push_back(in ? clip_edit::CrossfadePlan::Join{other->id, clip.id, edge - requested, edge}
                                       : clip_edit::CrossfadePlan::Join{clip.id, other->id, edge, edge + requested});
                break;
            }
        }
        // A valid join takes precedence on release. Otherwise clamp at the
        // edge, including when the neighbour has no hidden source audio.
        const auto next = movedFadeHandle(clip, in, start, across > 0 ? 0 : requested);
        if (next != old) result.push_back({clip.id, next});
    }
    return result;
}

inline FadeEdit commitFadeDrag(std::span<const FadeDragTarget> targets, bool in, bool start,
                               std::optional<double> tension) {
    FadeEdit edit;
    for (const auto &target : targets) {
        const auto [zeroTicks, peakTicks] = target.handles;
        const auto peak = !tension || zeroTicks > 0 ? std::optional{peakTicks} : std::nullopt;
        const auto zero = start || zeroTicks > 0 ? std::optional{zeroTicks} : std::nullopt;
        const char *label = tension ? "Change Fade Curve" : "Change Fade";
        auto request = in ? fade_edits_detail::setFades(target.clip, peak, std::nullopt, label, tension, {}, zero)
                          : fade_edits_detail::setFades(target.clip, std::nullopt, peak, label, {}, tension, {}, zero);
        if (!target.bentShape.empty()) {
            request.payload[in ? "in" : "out"] = {{"shape", clip_fade_shapes::payload(target.bentShape)}};
        }
        edit.ops.push_back(std::move(request));
    }
    return edit;
}

// Delete on the selected handle uses the same single-side request.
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
