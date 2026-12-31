// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/smooth_comp_edges.hpp"
#include "adi/audio/progressive_decode.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/edit_time.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>

namespace adi::clip_edit {
namespace {
constexpr std::int64_t smoothingNanos = 5'000'000;

struct Interval {
    std::int64_t begin, end;
};

struct CompClip {
    std::int64_t id, track, begin, end, audibleBegin, audibleEnd;
    std::int64_t originTick, offsetTick, offsetNanos = 0;
    std::int64_t fadeInPeak = 0, fadeOutPeak = 0;
    bool warped = false, authoredIn = false, authoredOut = false;
    std::optional<Interval> rampIn, rampOut;
};

double compSourceRate(const rows::Model &model, const rows::AudioClip &source, const std::filesystem::path &path) {
    const auto mediaRow = std::ranges::find(model.media, source.mediaId, &rows::Media::id);
    if (mediaRow == model.media.end()) throw std::runtime_error("A comp clip has no source media.");
    auto rate = mediaRow->sampleRate.value_or(0);
    if (rate <= 0) rate = audio::inspectPcm(path).sampleRate;
    const auto pitched = audio::pitchedSampleRate(static_cast<double>(rate), source.transposeSemis);
    if (!std::isfinite(pitched) || pitched <= 0) throw std::runtime_error("A comp clip has an invalid source rate.");
    return pitched;
}

std::int64_t fadePeak(const CompClip &comp, const rows::Clip &clip, const edit::TimeMap &time, bool incoming) {
    const auto side = incoming ? 1u : 2u;
    if (comp.warped && clip.fadeClockTicks[side]) {
        const auto tick = edit::addTime(comp.originTick, *clip.fadeClockTicks[side] - comp.offsetTick);
        return std::clamp(tick <= comp.originTick ? comp.begin : time.nanos(tick), comp.begin, comp.end);
    }
    if (!comp.warped && clip.fadeClockNs[side]) {
        const auto sourceOffset = comp.offsetNanos;
        const auto position = edit::addTime(comp.begin, edit::addTime(*clip.fadeClockNs[side], -sourceOffset));
        return std::clamp(position, comp.begin, comp.end);
    }
    const auto endTick = time.ticks(comp.end);
    const auto width = std::clamp(incoming ? clip.fadeInTicks : clip.fadeOutTicks,
                                  std::int64_t{}, std::max<std::int64_t>(0, endTick - comp.originTick));
    if (width == 0) return incoming ? comp.begin : comp.end;
    return std::clamp(time.nanos(incoming ? comp.originTick + width : endTick - width), comp.begin, comp.end);
}

CompClip captureCompClip(Store &store, const rows::Model &model, std::int64_t id, const edit::TimeMap &time) {
    const auto clip = std::ranges::find(model.clips, id, &rows::Clip::id);
    if (clip == model.clips.end() || clip->kind != "audio" || clip->laneId || clip->aliasOf || clip->muted)
        throw std::runtime_error("Smooth Comp Edges needs active, independent main-lane audio clips.");
    const auto owner = std::ranges::find(model.tracks, clip->trackId, &rows::Track::id);
    if (owner == model.tracks.end() || owner->locked)
        throw std::runtime_error("A selected comp track is no longer editable.");
    const auto source = std::ranges::find(model.audioClips, id, &rows::AudioClip::clipId);
    if (source == model.audioClips.end() || source->srcStartFrames < 0 || source->srcLenFrames <= 0)
        throw std::runtime_error("A selected comp clip has no audio source.");
    if (clip->loopEnabled)
        throw std::runtime_error("Unroll a looping clip before smoothing its comp edges.");
    std::string mediaError;
    const auto mediaRecord = media::mediaRow(store.db(), source->mediaId);
    const auto storedPath = [&](const char *field) {
        const auto &value = mediaRecord.at(field);
        return value.is_null() ? std::filesystem::path{} : media::pathFromUtf8(value.get<std::string>());
    };
    const auto mediaPath = media::resolvePlaybackMedia(media::projectFolder(store), storedPath("rel_path"),
        storedPath("abs_path_hint"), mediaRecord.at("orig_name").get<std::string>(),
        mediaRecord.at("hash_blake3").get<std::string>(), mediaError);
    if (mediaPath.empty()) throw std::runtime_error("A selected comp clip's source is unavailable.");

    const bool musical = clip->timeBase == 0;
    const auto position = musical ? clip->posTicks.value_or(0) : clip->posNs.value_or(0);
    const auto length = musical ? clip->lengthTicks.value_or(0) : clip->lengthNs.value_or(0);
    if (position < 0 || length <= 0) throw std::runtime_error("A comp clip has an invalid placement.");
    const auto last = edit::addTime(position, length);
    const auto begin = musical ? time.nanos(position) : position;
    const auto end = musical ? time.nanos(last) : last;
    CompClip result{.id = id, .track = clip->trackId, .begin = begin, .end = end, .audibleBegin = begin, .audibleEnd = end,
                    .originTick = musical ? position : time.ticks(position), .offsetTick = clip->contentOffsetTicks,
                    .warped = source->warpEnabled,
                    .authoredIn = clip->fadeInTicks > 0,
                    .authoredOut = clip->fadeOutTicks > 0,
                    .rampIn = {}, .rampOut = {}};
    if (source->warpEnabled) {
        if (!source->warpMarkers || result.offsetTick < 0) throw std::runtime_error("A comp clip's Warp map is unavailable.");
        const auto map = audio::readWarpMap(*source->warpMarkers, static_cast<std::uint64_t>(source->srcLenFrames));
        if (!map) throw std::runtime_error("A comp clip's Warp map is invalid.");
        const auto tail = std::min(map.markers.back().tick, clip->endMarkerTicks.value_or(map.markers.back().tick));
        result.audibleEnd = std::min(end, time.nanos(edit::addTime(result.originTick, std::max<std::int64_t>(0, tail - result.offsetTick))));
        const auto spanTicks = musical ? length : std::max<std::int64_t>(0, time.ticks(end) - result.originTick);
        const auto visibleEnd = edit::addTime(result.offsetTick, spanTicks);
        result.authoredIn = result.authoredIn || (clip->fadeClockTicks[1] && *clip->fadeClockTicks[1] > result.offsetTick);
        result.authoredOut = result.authoredOut || (clip->fadeClockTicks[2] && *clip->fadeClockTicks[2] < visibleEnd);
    } else {
        const auto rate = compSourceRate(model, *source, mediaPath);
        result.offsetNanos = clip->contentOffsetNs ? *clip->contentOffsetNs : time.duration(result.originTick, result.offsetTick);
        const auto consumed = result.offsetNanos;
        if (consumed == std::numeric_limits<std::int64_t>::min()) throw std::runtime_error("A comp clip's source offset is out of range.");
        auto tail = edit::nanosFromSeconds(static_cast<double>(source->srcLenFrames) / rate);
        if (clip->sourceEndNs) tail = std::min(tail, *clip->sourceEndNs);
        else if (clip->endMarkerTicks) tail = std::min(tail, time.duration(result.originTick, *clip->endMarkerTicks));
        if (consumed < 0) result.audibleBegin = edit::addTime(begin, -consumed);
        result.audibleEnd = std::min(end, edit::addTime(begin, edit::addTime(tail, -consumed)));
        const auto visibleEnd = edit::addTime(result.offsetNanos, end - begin);
        result.authoredIn = result.authoredIn || (clip->fadeClockNs[1] && *clip->fadeClockNs[1] > result.offsetNanos);
        result.authoredOut = result.authoredOut || (clip->fadeClockNs[2] && *clip->fadeClockNs[2] < visibleEnd);
    }
    result.fadeInPeak = fadePeak(result, *clip, time, true);
    result.fadeOutPeak = fadePeak(result, *clip, time, false);
    return result;
}

std::int64_t outgoingFloor(const CompClip &clip) {
    return std::max(clip.audibleBegin, clip.rampIn ? clip.rampIn->end : clip.fadeInPeak);
}

std::int64_t incomingCeiling(const CompClip &clip) {
    return std::min(clip.audibleEnd, clip.rampOut ? clip.rampOut->begin : clip.fadeOutPeak);
}

void addFallback(CompClip &clip, bool incoming) {
    if (incoming ? clip.authoredIn : clip.authoredOut) return;
    const auto room = incoming ? incomingCeiling(clip) - clip.audibleBegin : clip.audibleEnd - outgoingFloor(clip);
    const auto width = std::min({smoothingNanos, room, (clip.audibleEnd - clip.audibleBegin) / 2});
    if (width <= 0) throw std::runtime_error("A comp edge has no room for a short fade without changing another fade.");
    if (incoming) clip.rampIn = Interval{clip.audibleBegin, clip.audibleBegin + width};
    else clip.rampOut = Interval{clip.audibleEnd - width, clip.audibleEnd};
}

Payload fadeSide(const CompClip &clip, const edit::TimeMap &time, Interval interval, bool incoming) {
    const auto beginTick = time.ticks(interval.begin);
    const auto endTick = time.ticks(interval.end);
    const auto source = [&](std::int64_t nanos, std::int64_t tick) {
        return clip.warped ? edit::addTime(clip.offsetTick, tick - clip.originTick)
                           : edit::addTime(clip.offsetNanos, nanos - clip.begin);
    };
    const auto first = source(interval.begin, beginTick);
    const auto last = source(interval.end, endTick);
    if (first < 0 || last <= first)
        throw std::runtime_error("The comp ramp cannot be represented in the clip's source clock.");
    const auto peak = incoming ? endTick - clip.originTick : time.ticks(clip.end) - beginTick;
    return {{"ticks", peak}, {"curve", 3}, {"tension", nullptr}, {"shape", Payload::array()},
            {"source", {{"base", clip.warped ? 0 : 1}, {"begin", first}, {"end", last}}}};
}
} // namespace

std::optional<std::pair<std::int64_t, std::int64_t>> detail::playableCompSpan(
    Store &store, const rows::Model &model, std::int64_t id, const edit::TimeMap &time) {
    try {
        const auto clip = captureCompClip(store, model, id, time);
        if (clip.audibleBegin >= clip.audibleEnd) return {};
        return std::pair{clip.audibleBegin, clip.audibleEnd};
    } catch (const std::exception &) {
        return {};
    }
}

SmoothCompEdges prepareSmoothCompEdges(Store &store, std::span<const std::int64_t> clipIds) {
    SmoothCompEdges result;
    try {
        auto &db = store.db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0) read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        const auto *filename = sqlite3_db_filename(db.getHandle(), "main");
        if (!filename) throw std::runtime_error("Smooth Comp Edges needs an open project file.");
        result.edit.sourceFile = filename;
        result.edit.options.expectHead.emplace(OpJournal(store).headSeq());
        const edit::TimeMap time(db);
        const auto model = rows::readModel(store);
        const std::set<std::int64_t> distinct(clipIds.begin(), clipIds.end());
        std::vector<CompClip> clips;
        clips.reserve(distinct.size());
        for (const auto id : distinct) clips.push_back(captureCompClip(store, model, id, time));
        std::sort(clips.begin(), clips.end(), [](const auto &left, const auto &right) {
            return std::tie(left.track, left.begin, left.end, left.id) < std::tie(right.track, right.begin, right.end, right.id);
        });

        for (std::size_t index = 1; index < clips.size(); ++index) {
            auto &outgoing = clips[index - 1];
            auto &incoming = clips[index];
            if (outgoing.track != incoming.track || outgoing.begin >= incoming.begin ||
                outgoing.end > incoming.end || outgoing.end < incoming.begin) continue;
            const auto begin = std::max(outgoing.audibleBegin, incoming.audibleBegin);
            const auto end = std::min(outgoing.audibleEnd, incoming.audibleEnd);
            if (end <= begin) {
                ++result.cutsWithoutOverlap;
                addFallback(outgoing, false);
                addFallback(incoming, true);
            } else if (outgoing.authoredOut || incoming.authoredIn) {
                ++result.cutsWithProtectedFades;
                addFallback(outgoing, false);
                addFallback(incoming, true);
            } else {
                const auto availableBegin = std::max(begin, outgoingFloor(outgoing));
                const auto availableEnd = std::min(end, incomingCeiling(incoming));
                if (availableEnd <= availableBegin)
                    throw std::runtime_error("The comp overlap has no shared fade room without changing another fade.");
                const auto width = std::min(smoothingNanos, availableEnd - availableBegin);
                const auto center = availableBegin + (availableEnd - availableBegin - width) / 2;
                outgoing.rampOut = incoming.rampIn = Interval{center, center + width};
                ++result.crossfades;
            }
        }

        if (result.crossfades == 0 && result.cutsWithoutOverlap == 0 && result.cutsWithProtectedFades == 0)
            throw std::runtime_error("Select adjoining audio comp clips on the same track, with room to smooth their cuts.");
        for (const auto &clip : clips) {
            if (!clip.rampIn && !clip.rampOut) continue;
            OpRequest request;
            request.opType = "clip.setFades";
            request.label = "Smooth Comp Edges";
            request.targetKind = "clip";
            request.targetId = clip.id;
            request.payload = {{"id", clip.id}};
            if (clip.rampIn) request.payload["in"] = fadeSide(clip, time, *clip.rampIn, true);
            if (clip.rampOut) request.payload["out"] = fadeSide(clip, time, *clip.rampOut, false);
            result.edit.requests.push_back(std::move(request));
        }
        result.edit.ok = true;
    } catch (const std::exception &error) {
        result = {};
        result.edit.error = error.what();
    }
    return result;
}
} // namespace adi::clip_edit
