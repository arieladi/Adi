// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/fade_commands.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_image.hpp"
#include "adi/edit_plan.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace adi::clip_edit {

long double fadeGrade(std::int64_t at, std::int64_t first, std::int64_t last,
                      std::size_t distinctStarts, bool reversed) noexcept {
    if (first >= last || distinctStarts < 2) return 1.L;
    const auto distance = [](std::int64_t from, std::int64_t to) {
        return static_cast<long double>(static_cast<std::uint64_t>(to) - static_cast<std::uint64_t>(from));
    };
    const auto bounded = std::clamp(at, first, last);
    const auto offset = reversed ? distance(bounded, last) : distance(first, bounded);
    const auto fraction = offset / distance(first, last);
    const auto initial = 1.L / static_cast<long double>(distinctStarts);
    return initial + (1.L - initial) * fraction;
}

std::int64_t scaleFadeLength(std::int64_t length, long double factor) noexcept {
    if (factor >= 1) return length;
    const auto scaled = std::round(static_cast<long double>(length) * std::max(0.L, factor));
    return scaled >= static_cast<long double>(length) ? length : static_cast<std::int64_t>(scaled);
}

namespace {
constexpr std::size_t musical = 0, linear = 1;
constexpr std::size_t fadeIn = 0, fadeOut = 1;
constexpr std::int64_t smoothCurve = 4, bentCurve = 5;

struct Span {
    std::int64_t begin, end;
    std::int64_t length() const noexcept { return end - begin; }
};
struct Handles {
    std::int64_t zero = 0, peak = 0;
    bool operator==(const Handles &) const = default;
};
struct Fade {
    Handles handles;
    std::int64_t curve = 1;
    std::optional<double> tension;
    engine::FadeShape shape{};
    bool operator==(const Fade &) const = default;
};
struct StoredFade {
    Fade fade;
    std::int64_t ticks;
    std::optional<Span> source;
};
using Lane = std::pair<std::int64_t, std::optional<std::int64_t>>;
struct Clip {
    std::int64_t id;
    Lane lane;
    std::array<Span, 2> placement;
    std::size_t base, sourceBase;
    std::int64_t sourceOffset;
    std::optional<Span> loop;
    std::array<StoredFade, 2> fades;
};
using Changes = std::array<std::optional<Fade>, 2>;

std::optional<std::int64_t> integer(const Payload &row, const char *key) {
    const auto found = row.find(key);
    if (found == row.end() || found->is_null()) return std::nullopt;
    return detail::signedInteger(*found);
}
std::size_t clock(TimePoint value) {
    if (value.base < 0 || value.base > 1 || value.value < 0)
        throw std::runtime_error("A fade needs a nonnegative time in ticks or nanoseconds.");
    return static_cast<std::size_t>(value.base);
}
std::int64_t toClock(const edit::TimeMap &time, std::size_t to, std::int64_t point) {
    return to == musical ? time.ticks(point) : time.nanos(point);
}
std::int64_t onClip(const Clip &clip, const edit::TimeMap &time, std::size_t from, std::size_t to,
                    std::int64_t point) {
    if (from == to) return point;
    if (point <= clip.placement[from].begin) return clip.placement[to].begin;
    if (point >= clip.placement[from].end) return clip.placement[to].end;
    const auto target = clip.placement[to];
    return std::clamp(toClock(time, to, point), target.begin, target.end);
}
std::int64_t distance(Span span, std::size_t side, std::int64_t point) {
    point = std::clamp(point, span.begin, span.end);
    return side == fadeIn ? point - span.begin : span.end - point;
}
std::int64_t position(Span span, std::size_t side, std::int64_t length) {
    length = std::clamp(length, std::int64_t{}, span.length());
    return side == fadeIn ? span.begin + length : span.end - length;
}
std::int64_t convertLength(const Clip &clip, const edit::TimeMap &time, std::size_t side, std::size_t from,
                           std::size_t to, std::int64_t length) {
    return distance(clip.placement[to], side, onClip(clip, time, from, to, position(clip.placement[from], side, length)));
}
void clampHandles(Handles &handles, std::int64_t limit) {
    handles.peak = std::clamp(handles.peak, std::int64_t{}, limit);
    handles.zero = std::clamp(handles.zero, std::int64_t{}, std::max<std::int64_t>(0, handles.peak - 1));
}
std::int64_t loopLimit(const Clip &clip, std::size_t side) {
    const auto span = clip.placement[clip.sourceBase].length();
    if (!clip.loop) return span;
    const auto [begin, end] = *clip.loop;
    const auto length = end - begin;
    const auto offset = clip.sourceOffset;
    const auto finish = edit::addTime(offset, span);
    if (side == fadeIn)
        return std::min(span, offset < begin ? begin - offset : length - (offset - begin) % length);
    if (finish > begin) return std::min(span, (finish - begin - 1) % length + 1);
    return span;
}

std::optional<Clip> readClip(Store &store, const edit::TimeMap &time, std::int64_t id) {
    auto &db = store.db();
    const auto row = detail::captureRow(db, "clips", "id", id);
    if (!row) throw std::runtime_error("A selected fade clip no longer exists.");
    if (row->at("kind") != "audio") return std::nullopt;
    const auto timeBase = detail::signedInteger(row->at("time_base"));
    if (timeBase != 0 && timeBase != 1) throw std::runtime_error("A fade needs a supported clip clock.");
    const auto base = static_cast<std::size_t>(timeBase);
    const auto begin = integer(*row, base == musical ? "pos_ticks" : "pos_ns");
    const auto length = integer(*row, base == musical ? "length_ticks" : "length_ns");
    if (!begin || *begin < 0 || !length || *length < 0)
        throw std::runtime_error("A fade needs a finite clip placement.");
    const auto play = detail::captureRow(db, "clip_playback_details", "clip_id", id).value_or(Payload{});
    SQLite::Statement audio(db, "SELECT warp_enabled FROM audio_clips WHERE clip_id=?");
    audio.bind(1, id);
    const auto sourceBase = audio.executeStep() && audio.getColumn(0).getInt() != 0 ? musical : linear;
    const auto source = sourceBase == musical
        ? detail::captureRow(db, "clip_warp_fade_domains", "clip_id", id).value_or(Payload{}) : play;
    Clip clip{id, {detail::signedInteger(row->at("track_id")), integer(*row, "lane_id")}, {}, base, sourceBase, 0, {}, {}};
    clip.placement[base] = {*begin, edit::addTime(*begin, *length)};
    const auto other = 1 - base;
    clip.placement[other] = {toClock(time, other, clip.placement[base].begin),
                             toClock(time, other, clip.placement[base].end)};
    const auto origin = clip.placement[musical].begin;
    const auto offset = detail::signedInteger(row->at("content_offset_ticks"));
    const auto nanos = [&](std::int64_t ticks) { return time.duration(origin, ticks); };
    const auto storedOffset = integer(play, "content_offset_ns");
    clip.sourceOffset = sourceBase == musical ? offset : storedOffset ? *storedOffset : nanos(offset);
    if (clip.sourceOffset < 0) throw std::runtime_error("A fade needs a nonnegative source offset.");
    if (detail::signedInteger(row->at("loop_enabled")) != 0) {
        auto loopBegin = sourceBase == linear ? integer(play, "loop_begin_ns") : std::nullopt;
        auto loopEnd = sourceBase == linear ? integer(play, "loop_end_ns") : std::nullopt;
        if (!loopBegin || !loopEnd) {
            const auto tickBegin = integer(*row, "loop_start_ticks").value_or(0);
            const auto tickLength = integer(*row, "loop_len_ticks").value_or(0);
            if (tickBegin >= 0 && tickLength > 0) {
                const auto tickEnd = edit::addTime(tickBegin, tickLength);
                loopBegin = sourceBase == musical ? tickBegin : nanos(tickBegin);
                loopEnd = sourceBase == musical ? tickEnd : nanos(tickEnd);
            }
        }
        if (loopBegin && loopEnd && *loopBegin >= 0 && *loopEnd > *loopBegin) clip.loop = Span{*loopBegin, *loopEnd};
    }
    constexpr std::array tickKeys{"fade_in_ticks", "fade_out_ticks"};
    constexpr std::array curveKeys{"fade_in_curve", "fade_out_curve"};
    constexpr std::array tensionKeys{"in_tension", "out_tension"};
    auto shapes = clip_fade_shapes::read(db, id);
    constexpr std::array beginKeys{"in_begin", "out_begin"}, endKeys{"in_end", "out_end"};
    for (std::size_t side : {fadeIn, fadeOut}) {
        auto &saved = clip.fades[side];
        saved.ticks = detail::signedInteger(row->at(tickKeys[side]));
        saved.fade.curve = detail::signedInteger(row->at(curveKeys[side]));
        saved.fade.shape = std::move(shapes[side]);
        if (const auto value = play.find(tensionKeys[side]); value != play.end() && !value->is_null())
            saved.fade.tension = value->get<double>();
        const auto suffix = sourceBase == musical ? "_ticks" : "_ns";
        const auto first = integer(source, (std::string(beginKeys[side]) + suffix).c_str());
        const auto last = integer(source, (std::string(endKeys[side]) + suffix).c_str());
        const auto span = clip.placement[sourceBase].length();
        if (first && last && *first >= 0 && *last > *first) {
            saved.source = Span{*first, *last};
            const auto fromLeft = [&](std::int64_t offsetPoint) {
                return std::clamp(offsetPoint - clip.sourceOffset, std::int64_t{}, span);
            };
            saved.fade.handles = side == fadeIn ? Handles{fromLeft(*first), fromLeft(*last)}
                                               : Handles{span - fromLeft(*last), span - fromLeft(*first)};
        } else {
            saved.fade.handles.peak = convertLength(clip, time, side, musical, sourceBase, saved.ticks);
        }
    }
    return clip;
}

std::vector<Clip> readClips(Store &store, const edit::TimeMap &time, std::span<const std::int64_t> ids) {
    std::set<std::int64_t> seen;
    std::vector<Clip> clips;
    clips.reserve(ids.size());
    for (auto id : ids) {
        if (!seen.insert(id).second) continue;
        if (auto clip = readClip(store, time, id)) clips.push_back(std::move(*clip));
    }
    if (clips.empty()) throw std::runtime_error("Select one or more audio clips to edit fades.");
    return clips;
}

template <class Plan>
PreparedEdit prepare(Store &store, Plan &&plan) {
    PreparedEdit result;
    try {
        if (store.readOnly()) throw std::runtime_error("The project is read-only.");
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(store.db().getHandle()) != 0)
            read.emplace(store.db(), SQLite::TransactionBehavior::DEFERRED);
        result.sourceFile = sqlite3_db_filename(store.db().getHandle(), "main");
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        plan(result, edit::TimeMap(store.db(), edit::TimeMap::Prelude::Playback));
        result.ok = true;
    } catch (const std::exception &error) {
        result.requests.clear();
        result.error = error.what();
    }
    return result;
}

void validateShape(std::optional<std::int64_t> curve, std::optional<double> tension) {
    if ((curve && (*curve < 0 || *curve > 5)) || (tension && (!std::isfinite(*tension) || std::abs(*tension) > 1)))
        throw std::runtime_error("Choose a valid fade curve and a finite tension in -1..1.");
}

void appendFade(PreparedEdit &result, const edit::TimeMap &time, const Clip &clip, const Changes &change,
                const char *label, std::array<bool, 2> removeHidden = {}) {
    Payload payload{{"id", clip.id}};
    for (std::size_t side : {fadeIn, fadeOut}) {
        if (!change[side]) continue;
        const auto &next = *change[side];
        const auto &old = clip.fades[side];
        const bool clear = removeHidden[side] && (old.ticks != 0 || old.source.has_value());
        if (next == old.fade && !clear) continue;
        const auto [zero, peak] = next.handles;
        auto source = old.source;
        auto ticks = old.ticks;
        if (next.handles != old.fade.handles || clear) {
            ticks = convertLength(clip, time, side, clip.sourceBase, musical, peak);
            source.reset();
            if (peak > zero) {
                const auto span = clip.placement[clip.sourceBase].length();
                const auto first = side == fadeIn ? zero : span - peak;
                const auto last = side == fadeIn ? peak : span - zero;
                source = Span{edit::addTime(clip.sourceOffset, first), edit::addTime(clip.sourceOffset, last)};
            }
        } else if (ticks > clip.placement[musical].length()) {
            ticks = convertLength(clip, time, side, clip.sourceBase, musical, peak);
        }
        Payload edit{{"ticks", ticks}, {"curve", next.curve}};
        if (source) edit["source"] = {{"base", clip.sourceBase}, {"begin", source->begin}, {"end", source->end}};
        if (next.tension != old.fade.tension)
            edit["tension"] = next.tension ? Payload(*next.tension) : Payload{};
        if (next.shape != old.fade.shape)
            edit["shape"] = clip_fade_shapes::payload(next.shape);
        payload[side == fadeIn ? "in" : "out"] = std::move(edit);
    }
    if (payload.size() == 1) return;
    OpRequest request;
    request.opType = "clip.setFades";
    request.payload = std::move(payload);
    request.targetKind = "clip";
    request.targetId = clip.id;
    request.label = label;
    result.requests.push_back(std::move(request));
}

using Starts = std::map<Lane, std::vector<std::int64_t>>;
std::optional<std::int64_t> nextStart(Store &store, const edit::TimeMap &time, const Clip &clip, Starts &cache) {
    auto [it, added] = cache.try_emplace(clip.lane);
    auto &starts = it->second;
    if (added) {
        SQLite::Statement rows(store.db(), "SELECT time_base,pos_ticks,pos_ns FROM clips WHERE track_id=? AND lane_id IS ?" +
                                               engine::excludeSlotClips(store.db(), "clips.id"));
        rows.bind(1, clip.lane.first);
        if (clip.lane.second) rows.bind(2, *clip.lane.second); else rows.bind(2);
        while (rows.executeStep()) {
            const auto base = rows.getColumn(0).getInt();
            const auto column = rows.getColumn(base == 0 ? 1 : 2);
            if ((base != 0 && base != 1) || column.isNull() || column.getInt64() < 0) continue;
            starts.push_back(base == 0 ? time.nanos(column.getInt64()) : column.getInt64());
        }
        std::sort(starts.begin(), starts.end());
    }
    const auto next = std::upper_bound(starts.begin(), starts.end(), clip.placement[linear].begin);
    if (next == starts.end()) return std::nullopt;
    return *next;
}

struct Sharing {
    FadeRelation relation;
    const Clip &anchor;
    std::optional<TimePoint> pointer;
    std::optional<std::int64_t> following;
    long double grade;
};
std::int64_t sharedLength(const Clip &clip, const edit::TimeMap &time, std::size_t side, TimePoint wanted,
                          const Sharing &sharing) {
    const auto base = clock(wanted);
    switch (sharing.relation) {
    case FadeRelation::SameLength:
        break;
    case FadeRelation::Graded:
        wanted.value = scaleFadeLength(wanted.value, sharing.grade);
        break;
    case FadeRelation::SameShare: {
        const auto span = sharing.anchor.placement[base].length();
        const auto share = span > 0 ? static_cast<long double>(wanted.value) / static_cast<long double>(span) : 0.L;
        wanted.value = scaleFadeLength(clip.placement[base].length(), share);
        break;
    }
    case FadeRelation::ToPointer: {
        const auto pointer = *sharing.pointer;
        const auto pointerBase = clock(pointer);
        return convertLength(clip, time, side, pointerBase, clip.sourceBase,
                             distance(clip.placement[pointerBase], side, pointer.value));
    }
    case FadeRelation::ToNextClip:
        return convertLength(clip, time, side, linear, clip.sourceBase,
                             distance(clip.placement[linear], side, *sharing.following));
    }
    return convertLength(clip, time, side, base, clip.sourceBase, wanted.value);
}

void fitFades(const Clip &clip, Changes &changes, const std::array<bool, 2> &moving) {
    const auto span = clip.placement[clip.sourceBase].length();
    for (std::size_t side : {fadeIn, fadeOut})
        if (moving[side]) clampHandles(changes[side]->handles, loopLimit(clip, side));
    if (moving[fadeIn] && moving[fadeOut]) {
        auto &in = changes[fadeIn]->handles;
        auto &out = changes[fadeOut]->handles;
        if (in.peak > span - out.peak) {
            const auto factor = static_cast<long double>(span) /
                (static_cast<long double>(in.peak) + static_cast<long double>(out.peak));
            clampHandles(in, scaleFadeLength(in.peak, factor));
            clampHandles(out, std::min(out.peak, span - in.peak));
        }
    } else {
        for (std::size_t side : {fadeIn, fadeOut}) {
            if (moving[side]) clampHandles(changes[side]->handles, span - clip.fades[1 - side].fade.handles.peak);
        }
    }
}

void linkFadeLengths(const Clip &clip, Changes &changes, std::size_t source) {
    const auto span = clip.placement[clip.sourceBase].length();
    const auto desired = changes[source]->handles;
    const auto width = std::max<std::int64_t>(0, desired.peak - desired.zero);
    const auto other = 1 - source;
    if (!changes[other]) changes[other] = clip.fades[other].fade;
    const auto before = changes[fadeIn]->handles.zero;
    const auto after = changes[fadeOut]->handles.zero;
    const auto limit = std::max<std::int64_t>(0, std::min({(span - before - after) / 2,
        loopLimit(clip, fadeIn) - before, loopLimit(clip, fadeOut) - after}));
    const auto common = std::min(width, limit);
    for (const auto side : {fadeIn, fadeOut}) {
        auto &handles = changes[side]->handles;
        if (common == 0) handles = {};
        else handles.peak = handles.zero + common;
    }
}

PreparedEdit applyFades(Store &store, std::span<const std::int64_t> ids, const FadeChange &change,
                        std::int64_t anchorId, const char *label) {
    return prepare(store, [&](PreparedEdit &result, const edit::TimeMap &time) {
        if (!change.in && !change.out) throw std::runtime_error("Choose a fade in or fade out to edit.");
        const auto relation = change.relation;
        const auto lengthSource = change.linkLengthsFrom == FadeEdge::In ? fadeIn : fadeOut;
        if (change.linkLengthsFrom && (*change.linkLengthsFrom == FadeEdge::Both ||
            !(lengthSource == fadeIn ? change.in : change.out)))
            throw std::runtime_error("Choose which fade controls the linked length.");
        if (relation == FadeRelation::ToPointer) {
            if (!change.pointer) throw std::runtime_error("A fade to the pointer needs its timeline position.");
            (void)clock(*change.pointer);
        }
        const auto clips = readClips(store, time, ids);
        const auto anchor = anchorId == 0 || relation != FadeRelation::SameShare ? clips.begin() :
            std::find_if(clips.begin(), clips.end(), [&](const Clip &clip) { return clip.id == anchorId; });
        if (anchor == clips.end()) throw std::runtime_error("Choose a selected audio clip as the fade reference.");
        std::set<std::int64_t> starts;
        for (const auto &clip : clips) starts.insert(clip.placement[linear].begin);
        const auto first = *starts.begin(), last = *starts.rbegin();
        const std::array edits{&change.in, &change.out};
        for (const auto* sideEdit : edits)
            if (*sideEdit && (*sideEdit)->shape) {
                clip_fade_shapes::validate(*(*sideEdit)->shape);
                if (!(*sideEdit)->shape->empty() && !tablePresent(store.db(), clip_fade_shapes::kTable))
                    throw std::runtime_error("this project schema does not support manual fade shape points");
            }
        Starts following;
        for (const auto &clip : clips) {
            if (change.onlyWithoutFades && std::ranges::any_of(clip.fades, [](const StoredFade &fade) {
                    return fade.ticks > 0 || fade.source.has_value();
                }))
                continue;
            const auto fraction = fadeGrade(clip.placement[linear].begin, first, last, starts.size(), change.gradeReversed);
            const auto next = relation == FadeRelation::ToNextClip ? nextStart(store, time, clip, following) : std::nullopt;
            const Sharing sharing{relation, *anchor, change.pointer, next, fraction};
            const bool targetsPoint = relation == FadeRelation::ToPointer || relation == FadeRelation::ToNextClip;
            Changes sides;
            std::array<bool, 2> moving{};
            std::array<bool, 2> setPeak{};
            for (std::size_t side : {fadeIn, fadeOut}) {
                if (!*edits[side]) continue;
                const auto &edit = **edits[side];
                validateShape(edit.curve, edit.tension);
                if (relation == FadeRelation::ToNextClip && !next) continue;
                const auto &old = clip.fades[side].fade;
                auto fade = old;
                setPeak[side] = edit.length.has_value() || (targetsPoint && !edit.start);
                if (setPeak[side])
                    fade.handles.peak = sharedLength(clip, time, side, edit.length.value_or(TimePoint{}), sharing);
                if (edit.start) {
                    const auto base = clock(*edit.start);
                    fade.handles.zero = targetsPoint && setPeak[side] ?
                        convertLength(clip, time, side, base, clip.sourceBase, edit.start->value) :
                        sharedLength(clip, time, side, *edit.start, sharing);
                }
                if (edit.curve || edit.tension) {
                    fade.curve = edit.curve.value_or(edit.tension ? bentCurve : smoothCurve);
                    fade.tension = edit.tension;
                    fade.shape.clear();
                }
                if (edit.shape) fade.shape = *edit.shape;
                moving[side] = fade.handles != old.handles;
                sides[side] = fade;
            }
            if (change.linkLengthsFrom && sides[lengthSource] &&
                (setPeak[lengthSource] || (**edits[lengthSource]).start)) {
                linkFadeLengths(clip, sides, lengthSource);
                setPeak.fill(true);
            } else {
                fitFades(clip, sides, moving);
            }
            std::array<bool, 2> removeHidden{};
            for (std::size_t side : {fadeIn, fadeOut}) {
                if (!sides[side]) continue;
                auto &fade = *sides[side];
                const auto &edgeEdit = *edits[side];
                const auto &old = clip.fades[side].fade;
                if ((!edgeEdit || (!edgeEdit->curve && !edgeEdit->tension && !edgeEdit->shape)) &&
                    old.handles.peak == 0 && fade.handles.peak > 0) {
                    fade.curve = smoothCurve;
                    fade.tension.reset();
                }
                removeHidden[side] = setPeak[side] && fade.handles.peak == 0;
                if (removeHidden[side]) {
                    if (!edgeEdit || !edgeEdit->shape) fade.shape.clear();
                    if (!edgeEdit || (!edgeEdit->curve && !edgeEdit->tension)) {
                        fade.curve = 1;
                        fade.tension.reset();
                    }
                }
            }
            appendFade(result, time, clip, sides, label, removeHidden);
        }
    });
}

std::int64_t boundary(const Clip &clip, const edit::TimeMap &time, std::size_t side, std::int64_t local) {
    return onClip(clip, time, clip.sourceBase, linear, position(clip.placement[clip.sourceBase], side, local));
}
// A requested join can uncover real source material. Freeze and trim the same
// images as a normal edge drag, without clearing the neighbour in the overlap.
bool openJoin(Store &store, const edit::TimeMap &time, Clip &left, Clip &right,
              std::int64_t leftIn, std::optional<TimePoint> length, std::optional<CrossfadeRange> range,
              double rate, std::map<std::int64_t, Payload> &images) {
    const auto cut = left.placement[linear].end;
    const auto endOf = [&](const Clip &clip) {
        const auto limit = audioResizeLimit(store, clip.id, time, false);
        return !limit ? std::int64_t{-1} : limit->base == 0 ? time.nanos(limit->value) : limit->value;
    };
    const auto tail = endOf(left), end = endOf(right);
    if (left.loop || right.loop || tail < cut || end <= cut) return false;
    const auto head = right.sourceBase == linear ? cut - right.sourceOffset :
        time.nanos(std::max<std::int64_t>(0, right.placement[musical].begin - right.sourceOffset));
    const auto first = std::max(head, boundary(left, time, fadeIn, leftIn));
    const auto last = std::min({tail, end, boundary(right, time, fadeOut, right.fades[fadeOut].fade.handles.peak)});
    if (first >= last) return false;
    Span window{first, last};
    if (range) {
        window.begin = std::clamp(time.nanos(range->beginTicks), first, cut);
        window.end = std::clamp(time.nanos(range->endTicks), cut, last);
    } else {
        // With no time selection use the usual 4 ms edge length. Centre the
        // request, borrowing room from the other side when one source runs out.
        const auto base = length ? clock(*length) : linear;
        const auto a = base == linear ? first : time.ticks(first);
        const auto b = base == linear ? last : time.ticks(last);
        const auto width = std::min(b - a, length ? length->value : std::int64_t{4000000});
        const auto start = std::clamp(left.placement[base].end - width / 2, a, b - width);
        window = base == linear ? Span{start, start + width} :
            Span{std::max(first, time.nanos(start)), std::min(last, time.nanos(start + width))};
    }
    if (window.end <= window.begin) return false;
    const auto extend = [&](Clip &clip, bool earlier, std::int64_t edge) {
        const auto native = clip.base == linear ? edge : time.ticks(edge);
        if (earlier ? native >= clip.placement[clip.base].begin : native <= clip.placement[clip.base].end) return;
        auto [it, added] = images.try_emplace(clip.id);
        auto &image = it->second;
        if (added) {
            OpContext context{store, store.db()};
            image = captureImage(context, clip.id);
            edit_plan::detail::freezeImage(store, image, time, rate);
        }
        if (earlier) edit_plan::detail::trimFrozenStart(image, native, time, rate);
        else edit_plan::detail::resizeFrozenEnd(image, native, time, rate);
        const auto &row = image.at("row");
        const auto begin = detail::signedInteger(row.at(clip.base == linear ? "pos_ns" : "pos_ticks"));
        const auto span = detail::signedInteger(row.at(clip.base == linear ? "length_ns" : "length_ticks"));
        clip.placement[clip.base] = {begin, edit::addTime(begin, span)};
        const auto other = 1 - clip.base;
        clip.placement[other] = {toClock(time, other, begin), toClock(time, other, clip.placement[clip.base].end)};
        clip.sourceOffset = clip.sourceBase == musical ? detail::signedInteger(row.at("content_offset_ticks")) :
            detail::signedInteger(image.at("children").at("clip_playback_details").at(0).at("content_offset_ns"));
        clip.fades[earlier ? fadeIn : fadeOut].fade.handles = {};
    };
    extend(left, false, window.end);
    extend(right, true, window.begin);
    return left.placement[linear].end > right.placement[linear].begin;
}
Fade crossfadeSide(const Clip &clip, const edit::TimeMap &time, std::size_t side, Span interval, std::int64_t curve) {
    const auto toDistance = [&](std::int64_t nanos) {
        return distance(clip.placement[clip.sourceBase], side, onClip(clip, time, linear, clip.sourceBase, nanos));
    };
    const auto first = toDistance(interval.begin), last = toDistance(interval.end);
    return {{std::min(first, last), std::max(first, last)}, curve, {}};
}
} // namespace

PreparedEdit prepareSetFades(Store &store, std::span<const std::int64_t> clips, const FadeChange &change,
                             std::int64_t anchor) {
    return applyFades(store, clips, change, anchor, "Set Fades");
}
PreparedEdit prepareRepeatFade(Store &store, std::span<const std::int64_t> clips, const FadeChange &change,
                               std::int64_t anchor) {
    return applyFades(store, clips, change, anchor, "Repeat Fade");
}
CrossfadePlan prepareCrossfade(Store &store, std::span<const std::int64_t> ids, std::optional<TimePoint> length,
                              std::int64_t curve, std::optional<CrossfadeRange> range, double rate,
                              std::span<const CrossfadePlan::Join> drags) {
    CrossfadePlan plan;
    static_cast<PreparedEdit &>(plan) = prepare(store, [&](PreparedEdit &result, const edit::TimeMap &time) {
        if (curve != 1 && curve != 3) throw std::runtime_error("Choose Equal Gain or Equal Power for a crossfade.");
        if (length) {
            (void)clock(*length);
            if (length->value == 0) throw std::runtime_error("Choose a positive crossfade length.");
        }
        auto clips = readClips(store, time, ids);
        std::sort(clips.begin(), clips.end(), [](const Clip &left, const Clip &right) {
            return std::tie(left.lane, left.placement[linear].begin, left.placement[linear].end, left.id) <
                   std::tie(right.lane, right.placement[linear].begin, right.placement[linear].end, right.id);
        });
        std::map<std::int64_t, Payload> images;
        std::vector<Changes> changes(clips.size());
        bool touching = false, overlap = false, audibleOverlap = false, fitted = false;
        // A middle clip can extend again at the next cut. Only the source limit is stable.
        std::map<std::int64_t, std::int64_t> limits;
        const auto audibleEnd = [&](const Clip &clip) {
            auto [at, inserted] = limits.try_emplace(clip.id, std::numeric_limits<std::int64_t>::max());
            if (inserted)
                if (const auto limit = audioResizeLimit(store, clip.id, time, false))
                    at->second = limit->base == 0 ? time.nanos(limit->value) : limit->value;
            return std::min(clip.placement[linear].end, at->second);
        };
        std::size_t fittedJoins = 0;
        for (std::size_t i = 1; i < clips.size(); ++i) {
            auto &left = clips[i - 1];
            auto &right = clips[i];
            if (left.lane != right.lane) continue;
            if (!drags.empty()) {
                const auto drag = std::ranges::find_if(drags, [&](const auto &j) {
                    return j.left == left.id && j.right == right.id;
                });
                if (drag == drags.end()) continue;
                range = CrossfadeRange{drag->beginTicks, drag->endTicks};
            }
            const auto inPeak = changes[i - 1][fadeIn].value_or(left.fades[fadeIn].fade).handles.peak;
            const bool join = left.placement[linear].end == right.placement[linear].begin;
            if (join) {
                touching = true;
                if (!openJoin(store, time, left, right, inPeak, length, range, rate, images)) continue;
                plan.opened.push_back({left.id, right.id, right.placement[musical].begin, left.placement[musical].end});
            }
            const auto sharedBegin = right.placement[linear].begin;
            const auto placementEnd = std::min(left.placement[linear].end, right.placement[linear].end);
            if (placementEnd <= sharedBegin) continue;
            overlap = true;
            const auto sharedEnd = std::min(audibleEnd(left), audibleEnd(right));
            if (sharedEnd <= sharedBegin) continue;
            audibleOverlap = true;
            const auto rightOut = right.fades[fadeOut].fade.handles.peak;
            const auto availableBegin = std::max({sharedBegin, boundary(left, time, fadeIn, inPeak),
                                                  boundary(left, time, fadeOut, loopLimit(left, fadeOut))});
            const auto availableEnd = std::min({sharedEnd, boundary(right, time, fadeOut, rightOut),
                                                boundary(right, time, fadeIn, loopLimit(right, fadeIn))});
            if (availableEnd <= availableBegin) continue;
            Span interval{availableBegin, availableEnd};
            if (length && length->base == 0) {
                const auto beginTick = time.ticks(availableBegin);
                const auto spanTicks = time.ticks(availableEnd) - beginTick;
                const auto width = std::min(length->value, spanTicks);
                if (width < spanTicks) {
                    const auto edge = beginTick + (spanTicks - width) / 2;
                    interval = {std::max(availableBegin, time.nanos(edge)),
                                std::min(availableEnd, time.nanos(edge + width))};
                }
            } else if (length && length->value < interval.length()) {
                const auto edge = availableBegin + (interval.length() - length->value) / 2;
                interval = {edge, edge + length->value};
            }
            if (interval.end <= interval.begin) continue;
            const auto out = crossfadeSide(left, time, fadeOut, interval, curve);
            const auto in = crossfadeSide(right, time, fadeIn, interval, curve);
            if (out.handles.peak <= out.handles.zero || in.handles.peak <= in.handles.zero) continue;
            changes[i - 1][fadeOut] = out;
            changes[i][fadeIn] = in;
            if (join) ++fittedJoins;
            fitted = true;
        }
        // Never commit an opened overlap without both ramps.
        if (!fitted || fittedJoins != plan.opened.size()) {
            if (audibleOverlap) throw std::runtime_error("Existing fades or loop boundaries leave no room to crossfade the overlap.");
            // ADR-0273 d20, reading, his to strike. The fit check is independent of the wording.
            if (overlap) throw std::runtime_error("The clips overlap, but no audio extends into that overlap to crossfade.");
            if (touching) throw std::runtime_error("The selected clips only touch. A crossfade needs overlapping audio.");
            throw std::runtime_error("Select overlapping audio clips on the same track and lane to crossfade.");
        }
        if (!images.empty()) {
            edit::RowEdits rows(store.db());
            for (const auto &[id, image] : images) {
                rows.set("clips", id, image.at("row"));
                edit_plan::detail::retainImageDetails(rows, image);
            }
            OpRequest request;
            request.opType = "arranger.splice";
            request.payload = {{"id", 0}, {"changes", rows.changes()}};
            request.label = "Create Crossfade";
            request.targetKind = "clip";
            result.requests.push_back(std::move(request));
        }
        for (std::size_t i = 0; i < clips.size(); ++i)
            appendFade(result, time, clips[i], changes[i], "Create Crossfade");
    });
    return plan;
}

FadeClipboard copyFades(Store &store, std::int64_t id) {
    FadeClipboard result;
    try {
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(store.db().getHandle()) != 0)
            read.emplace(store.db(), SQLite::TransactionBehavior::DEFERRED);
        const auto clip = readClip(store, edit::TimeMap(store.db()), id);
        if (!clip) throw std::runtime_error("Choose an audio clip to copy fades from.");
        const auto side = [&](std::size_t index) {
            const auto &saved = clip->fades[index];
            const auto base = static_cast<int>(saved.source ? clip->sourceBase : musical);
            const auto peak = saved.source ? saved.fade.handles.peak : saved.ticks;
            return FadeSideEdit{TimePoint{base, peak}, TimePoint{base, saved.fade.handles.zero},
                                saved.fade.curve, saved.fade.tension, saved.fade.shape};
        };
        result.change.in = side(fadeIn);
        result.change.out = side(fadeOut);
        result.ok = true;
    } catch (const std::exception &error) {
        result.error = error.what();
    }
    return result;
}
PreparedEdit preparePasteFades(Store &store, std::span<const std::int64_t> clips, const FadeClipboard &copy) {
    if (copy.ok) return applyFades(store, clips, copy.change, 0, "Paste Fades");
    PreparedEdit result;
    result.error = "Copy an audio clip's fades before pasting.";
    return result;
}
PreparedEdit prepareRemoveFades(Store &store, std::span<const std::int64_t> clips, FadeEdge edge) {
    FadeChange change;
    FadeSideEdit remove;
    remove.length = TimePoint{};
    remove.start = TimePoint{};
    if (edge != FadeEdge::Out) change.in = remove;
    if (edge != FadeEdge::In) change.out = remove;
    const char *label = edge == FadeEdge::In ? "Remove Fade In" : edge == FadeEdge::Out ? "Remove Fade Out" : "Remove Fades";
    return applyFades(store, clips, change, 0, label);
}
PreparedEdit prepareDefaultFade(Store &store, std::int64_t id, bool in) {
    return prepare(store, [&](PreparedEdit &result, const edit::TimeMap &time) {
        const auto clip = readClip(store, time, id);
        if (!clip) throw std::runtime_error("Select one or more audio clips to edit fades.");
        std::vector<OpRequest> fades;
        edit_plan::detail::appendEdgeFades(fades, *detail::captureRow(store.db(), "clips", "id", id), in, !in, time,
                                           "Delete Fade");
        const auto &old = clip->fades[in ? fadeIn : fadeOut];
        if (fades.empty()) {
            if (old.ticks != 0 || old.source.has_value() || old.fade.curve != 1 || old.fade.tension.has_value() ||
                !old.fade.shape.empty()) {
                OpRequest request;
                request.opType = "clip.setFades";
                const char *key = in ? "in" : "out";
                request.payload = {{"id", id}, {key, {{"ticks", 0}, {"curve", 1}, {"shape", Payload::array()}}}};
                if (old.fade.tension) request.payload[key]["tension"] = nullptr;
                request.targetKind = "clip";
                request.targetId = id;
                request.label = "Delete Fade";
                result.requests.push_back(std::move(request));
            }
            return;
        }
        const bool already = fades.front().payload.at(in ? "in" : "out").at("ticks") == old.ticks &&
                             old.fade.curve == smoothCurve && !old.fade.tension && old.fade.shape.empty() && !old.source;
        if (!already) result.requests = std::move(fades);
    });
}
} // namespace adi::clip_edit
