// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/smooth_comp_edges.hpp"
#include "adi/audio/progressive_decode.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/clip_volume.hpp"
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

struct EdgeRamp {
    std::int64_t begin, end;
    bool incoming;
};

struct CompClip {
    std::int64_t id, track, begin, end, audibleBegin, audibleEnd;
    std::int64_t originTick, offsetTick, offsetNanos = 0;
    double firstFrame = 0, sourceFrames = 0, rate = 0;
    bool reversed = false, authoredIn = false, authoredOut = false;
    std::vector<WarpMarker> warp{};
    std::vector<EdgeRamp> ramps{};

    double frame(std::int64_t position, const edit::TimeMap &time) const {
        if (warp.empty()) {
            const auto phase = (static_cast<double>(position - begin) + static_cast<double>(offsetNanos)) * rate * 1e-9;
            return firstFrame + std::clamp(reversed ? sourceFrames - 1.0 - phase : phase, 0.0, sourceFrames);
        }
        const auto phase = edit::addTime(time.ticks(position) - originTick, offsetTick);
        const auto tick = reversed ? warp.back().tick - phase : phase;
        const auto next = std::upper_bound(warp.begin() + 1, warp.end(), tick,
            [](auto at, const WarpMarker &marker) { return at < marker.tick; });
        const auto right = next == warp.end() ? next - 1 : next;
        const auto &left = right[-1];
        const double progress = static_cast<double>(tick - left.tick) / static_cast<double>(right->tick - left.tick);
        const auto frameAtTick = std::lerp(static_cast<double>(left.sourceFrame), static_cast<double>(right->sourceFrame),
                                           std::clamp(progress, 0.0, 1.0));
        return firstFrame + std::clamp(frameAtTick - (reversed ? 1.0 : 0.0), 0.0, sourceFrames);
    }
};

double compSourceRate(Store &store, const rows::Model &model, const rows::AudioClip &source) {
    const auto mediaRow = std::ranges::find(model.media, source.mediaId, &rows::Media::id);
    if (mediaRow == model.media.end()) throw std::runtime_error("A comp clip has no source media.");
    auto rate = mediaRow->sampleRate.value_or(0);
    if (rate <= 0) {
        std::string error;
        const auto path = media::resolveMedia(media::projectFolder(store), media::mediaRow(store.db(), source.mediaId), error);
        if (path.empty()) throw std::runtime_error(error.empty() ? "A comp clip's sample rate is unavailable." : error);
        rate = audio::inspectPcm(path).sampleRate;
    }
    const auto pitched = audio::pitchedSampleRate(static_cast<double>(rate), source.transposeSemis);
    if (!std::isfinite(pitched) || pitched <= 0) throw std::runtime_error("A comp clip has an invalid source rate.");
    return pitched;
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

    const bool musical = clip->timeBase == 0;
    const auto position = musical ? clip->posTicks.value_or(0) : clip->posNs.value_or(0);
    const auto length = musical ? clip->lengthTicks.value_or(0) : clip->lengthNs.value_or(0);
    if (position < 0 || length <= 0) throw std::runtime_error("A comp clip has an invalid placement.");
    const auto last = edit::addTime(position, length);
    const auto begin = musical ? time.nanos(position) : position;
    const auto end = musical ? time.nanos(last) : last;
    CompClip result{.id = id, .track = clip->trackId, .begin = begin, .end = end, .audibleBegin = begin, .audibleEnd = end,
                    .originTick = musical ? position : time.ticks(position), .offsetTick = clip->contentOffsetTicks,
                    .firstFrame = static_cast<double>(source->srcStartFrames),
                    .sourceFrames = static_cast<double>(source->srcLenFrames), .reversed = source->reverse,
                    .authoredIn = clip->fadeInTicks > 0 || clip->fadeClockNs[0].has_value() || clip->fadeClockTicks[0].has_value(),
                    .authoredOut = clip->fadeOutTicks > 0 || clip->fadeClockNs[2].has_value() || clip->fadeClockTicks[2].has_value()};
    if (source->warpEnabled) {
        if (!source->warpMarkers || result.offsetTick < 0) throw std::runtime_error("A comp clip's Warp map is unavailable.");
        auto map = audio::readWarpMap(*source->warpMarkers, static_cast<std::uint64_t>(source->srcLenFrames));
        if (!map) throw std::runtime_error("A comp clip's Warp map is invalid.");
        const auto tail = std::min(map.markers.back().tick, clip->endMarkerTicks.value_or(map.markers.back().tick));
        result.audibleEnd = std::min(end, time.nanos(edit::addTime(result.originTick, std::max<std::int64_t>(0, tail - result.offsetTick))));
        result.warp = std::move(map.markers);
    } else {
        result.rate = compSourceRate(store, model, *source);
        result.offsetNanos = clip->contentOffsetNs ? *clip->contentOffsetNs : time.duration(result.originTick, result.offsetTick);
        auto tail = edit::nanosFromSeconds(result.sourceFrames / result.rate);
        if (clip->sourceEndNs) tail = std::min(tail, *clip->sourceEndNs);
        else if (clip->endMarkerTicks) tail = std::min(tail, time.duration(result.originTick, *clip->endMarkerTicks));
        const auto consumed = result.offsetNanos;
        if (consumed == std::numeric_limits<std::int64_t>::min()) throw std::runtime_error("A comp clip's source offset is out of range.");
        if (consumed < 0) result.audibleBegin = edit::addTime(begin, -consumed);
        result.audibleEnd = std::min(end, edit::addTime(begin, edit::addTime(tail, -consumed)));
    }
    return result;
}

double rampLevel(const EdgeRamp &ramp, std::int64_t at) noexcept {
    const auto progress = std::clamp(static_cast<double>(at - ramp.begin) / static_cast<double>(ramp.end - ramp.begin), 0.0, 1.0);
    const auto power = ramp.incoming ? progress : 1.0 - progress;
    return power <= 0.0 ? clip_volume::kMinDb : 10.0 * std::log10(power);
}

void overlayRamp(clip_volume::Envelope &points, const CompClip &clip, const EdgeRamp &ramp, const edit::TimeMap &time) {
    const auto altered = ramp.incoming ? clip.audibleBegin : clip.audibleEnd;
    const auto unchanged = ramp.incoming ? ramp.end : ramp.begin;
    const auto edgeFrame = clip.frame(altered, time);
    const auto joinFrame = clip.frame(unchanged, time);
    if (edgeFrame == joinFrame || clip_volume::decibels(points, edgeFrame) <= clip_volume::kMinDb) return;

    // Keep authored curves outside the ramp, including hidden source material.
    const auto direction = edgeFrame < joinFrame ? -1.0 : 1.0;
    const auto border = std::clamp(edgeFrame + direction, clip.firstFrame, clip.firstFrame + clip.sourceFrames);
    const auto original = points;
    const auto lower = std::min(edgeFrame, joinFrame);
    const auto upper = std::max(edgeFrame, joinFrame);
    auto makePoint = [&](double frame) {
        if (points.empty()) points.push_back({frame, 0.0});
        else (void)clip_volume::subdivide(points, frame);
    };
    makePoint(border);
    makePoint(joinFrame);
    makePoint(edgeFrame);
    const auto rampFrames = std::abs(clip.frame(ramp.end, time) - clip.frame(ramp.begin, time));
    const auto intervals = static_cast<std::int64_t>(std::clamp(std::floor(rampFrames), 1.0, 32.0));
    for (std::int64_t index = 0; index <= intervals; ++index) {
        const auto at = ramp.begin + (ramp.end - ramp.begin) * index / intervals;
        makePoint(clip.frame(at, time));
    }
    // Read the law in timeline time at these source points. Source maps are
    // monotone for a nonrepeating clip, including reversed audio.
    auto first = std::lower_bound(points.begin(), points.end(), lower,
        [](const auto &point, double at) { return point.sourceFrame < at; });
    auto last = std::upper_bound(first, points.end(), upper,
        [](double at, const auto &point) { return at < point.sourceFrame; });
    if (first == last) return;
    const auto firstTime = std::min(altered, unchanged);
    const auto lastTime = std::max(altered, unchanged);
    const bool increasing = clip.frame(firstTime, time) < clip.frame(lastTime, time);
    for (auto point = first; point != last; ++point) {
        if (point->sourceFrame == joinFrame) continue;
        auto left = firstTime;
        auto right = lastTime;
        while (left < right) {
            const auto middle = left + (right - left) / 2;
            const auto frame = clip.frame(middle, time);
            if (increasing ? frame < point->sourceFrame : frame > point->sourceFrame) left = middle + 1;
            else right = middle;
        }
        const auto gainDb = point->sourceFrame == edgeFrame ? clip_volume::kMinDb : rampLevel(ramp, left);
        point->db = gainDb <= clip_volume::kMinDb ? clip_volume::kMinDb
            : std::max(clip_volume::kMinDb, clip_volume::decibels(original, point->sourceFrame) + gainDb);
        point->tension = 0.0;
        point->curveSlice.reset();
    }
    if (first != points.begin() && first->sourceFrame != joinFrame) first[-1].curveSlice.reset();
    if (last != points.begin() && last[-1].sourceFrame != joinFrame) last[-1].curveSlice.reset();
    if (joinFrame == lower && first != last) {
        first->curveSlice.reset();
        first->tension = 0.0;
    }
}

void addFallback(CompClip &clip, bool incoming) {
    if (incoming ? clip.authoredIn : clip.authoredOut) return;
    const auto width = std::min(smoothingNanos, (clip.audibleEnd - clip.audibleBegin) / 2);
    if (width <= 0) return;
    if (incoming) clip.ramps.push_back({clip.audibleBegin, clip.audibleBegin + width, true});
    else clip.ramps.push_back({clip.audibleEnd - width, clip.audibleEnd, false});
}
} // namespace

SmoothCompEdges prepareSmoothCompEdges(Store &store, std::span<const std::int64_t> clipIds) {
    SmoothCompEdges result;
    try {
        auto &db = store.db();
        if (!db.tableExists(clip_volume::kTable)) throw std::runtime_error("Smooth Comp Edges requires the new project format.");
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
            } else if (!outgoing.authoredOut && !incoming.authoredIn) {
                const auto width = std::min(smoothingNanos, end - begin);
                const auto center = begin + (end - begin - width) / 2;
                outgoing.ramps.push_back({center, center + width, false});
                incoming.ramps.push_back({center, center + width, true});
                ++result.crossfades;
            }
        }

        if (result.crossfades == 0 && result.cutsWithoutOverlap == 0)
            throw std::runtime_error("Select adjoining audio comp clips on the same track, with room to smooth their cuts.");
        for (const auto &clip : clips) {
            if (clip.ramps.empty()) continue;
            const auto original = clip_volume::read(store, clip.id);
            auto points = original;
            for (const auto &ramp : clip.ramps) overlayRamp(points, clip, ramp, time);
            if (points == original) continue;
            auto request = clip_volume::set(clip.id, points);
            request.label = "Smooth Comp Edges";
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
