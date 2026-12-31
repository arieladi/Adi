// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/textproj.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>
namespace adi::ui {
// Bars, beats and sixteenths in the project's meters (Live 12 manual 6.1, 6.2): the numbers the
// ruler, the control bar and the Status Bar show. The snapshot's meters (#299) are sorted, with
// an implicit 4/4 at zero; an empty list is 4/4 throughout.
//
// Bars accumulate across signature changes as the text projection counts them
// (textproj::renderPosition): a change part-way through a bar starts a new bar, and the short bar
// before it still counts. A beat is the signature's denominator (an eighth in 6/8); a sixteenth is
// a sixteenth note, so a beat of an eighth holds two.
struct BarPosition {
    std::int64_t bar = 1, beat = 1, sixteenth = 1; // each from 1
    bool operator==(const BarPosition &) const = default;
};
namespace meters_detail {
inline const textproj::Meter &defaultMeter() noexcept {
    static const textproj::Meter m{};
    return m;
}
// The meter in force at `tick`, the tick its segment starts at, and the bars before that.
struct Segment {
    const textproj::Meter *meter;
    std::int64_t start, barsBefore;
};
inline Segment segmentAt(std::int64_t tick, const std::vector<textproj::Meter> &meters) noexcept {
    Segment s{!meters.empty() && meters.front().start_ticks <= 0 ? &meters.front() : &defaultMeter(), 0, 0};
    for (std::size_t i = 0; i < meters.size(); ++i) {
        const auto &m = meters[i];
        if (m.start_ticks > tick)
            break;
        if (i > 0) {
            const auto bt = s.meter->barTicks();
            if (bt > 0) {
                const auto span = m.start_ticks - s.start;
                s.barsBefore += span / bt + (span % bt != 0 ? 1 : 0);
            }
        }
        s.meter = &m;
        s.start = m.start_ticks;
    }
    return s;
}
} // namespace meters_detail
// Where `tick` falls: bar, beat and sixteenth, each from 1. A tick before zero counts back.
inline BarPosition barPosition(std::int64_t tick, const std::vector<textproj::Meter> &meters) noexcept {
    const auto s = meters_detail::segmentAt(tick, meters);
    const auto barTicks = s.meter->barTicks();
    if (barTicks <= 0 || s.meter->denominator == 0)
        return {};
    const auto into = tick - s.start;
    auto bar = s.barsBefore + into / barTicks;
    auto rem = into % barTicks;
    if (rem < 0) {
        --bar;
        rem += barTicks;
    }
    const auto beatTicks = textproj::kWhole / static_cast<std::int64_t>(s.meter->denominator);
    const auto sixteenthTicks = textproj::kWhole / 16;
    const auto beat = beatTicks > 0 ? rem / beatTicks : 0;
    const auto within = beatTicks > 0 ? rem % beatTicks : rem;
    return {bar + 1, beat + 1, sixteenthTicks > 0 ? within / sixteenthTicks + 1 : 1};
}
// A length from `start`, as Live's Status Bar shows one: whole bars, beats and sixteenths of the
// meter in force at `start`, each from 0.
inline BarPosition barSpan(std::int64_t start, std::int64_t length, const std::vector<textproj::Meter> &meters) noexcept {
    const auto &m = *meters_detail::segmentAt(start, meters).meter;
    const auto barTicks = m.barTicks();
    if (barTicks <= 0 || m.denominator == 0 || length < 0)
        return {0, 0, 0};
    const auto beatTicks = textproj::kWhole / static_cast<std::int64_t>(m.denominator);
    const auto sixteenthTicks = textproj::kWhole / 16;
    const auto rem = length % barTicks;
    return {length / barTicks, beatTicks > 0 ? rem / beatTicks : 0,
            beatTicks > 0 && sixteenthTicks > 0 ? rem % beatTicks / sixteenthTicks : 0};
}
// The meter in force at `tick`.
inline const textproj::Meter &meterAt(std::int64_t tick, const std::vector<textproj::Meter> &meters) noexcept {
    return *meters_detail::segmentAt(tick, meters).meter;
}
// Every bar line from `from` up to `to`, with its number from 1: `visit(tick, bar)`. Bars that
// start before `max(minTick, from)` are skipped; a signature change starts a new bar where it falls.
template <class Visit>
void forEachBar(std::int64_t from, std::int64_t to, const std::vector<textproj::Meter> &meters, Visit &&visit,
                std::int64_t minTick = 0) {
    const auto lower = std::max(minTick, from);
    if (lower > to)
        return;
    if (lower < 0) {
        const auto &m = *meters_detail::segmentAt(-1, meters).meter;
        const auto barTicks = m.barTicks();
        if (barTicks <= 0)
            return;
        // Negative division truncates towards zero, the first bar at or after the bound.
        const auto k = lower / barTicks;
        auto t = k * barTicks;
        auto bar = k + 1;
        for (; t < 0 && t <= to; t += barTicks, ++bar)
            visit(t, bar);
        if (to < 0)
            return;
    }
    const auto first = meters_detail::segmentAt(std::max<std::int64_t>(0, lower), meters);
    std::int64_t start = first.start, bars = first.barsBefore;
    const textproj::Meter *meter = first.meter;
    std::size_t next = 0;
    while (next < meters.size() && meters[next].start_ticks <= start)
        ++next;
    while (start <= to) {
        const auto barTicks = meter->barTicks();
        if (barTicks <= 0)
            return;
        const bool hasNext = next < meters.size() && meters[next].start_ticks <= to;
        const auto limit = hasNext ? meters[next].start_ticks - 1 : to;
        const auto advance = lower > start ? lower - start : std::int64_t{0};
        const auto skip = advance / barTicks + (advance % barTicks != 0 ? 1 : 0);
        if (skip <= (limit - start) / barTicks) {
            std::int64_t t = start + skip * barTicks;
            std::int64_t bar = bars + skip;
            for (;;) {
                visit(t, bar + 1);
                if (barTicks > limit - t)
                    break;
                t += barTicks;
                ++bar;
            }
        }
        if (!hasNext)
            return;
        const auto span = meters[next].start_ticks - start;
        bars += span / barTicks + (span % barTicks != 0 ? 1 : 0);
        start = meters[next].start_ticks;
        meter = &meters[next];
        ++next;
    }
}
// Where a bar, beat and sixteenth falls (the inverse of barPosition), or none when that bar has no
// such beat or sixteenth: past its signature's beats, past a beat's sixteenths, or past the change
// that cuts a fragmentary bar short.
inline std::optional<std::int64_t> tickOf(const BarPosition &at, const std::vector<textproj::Meter> &meters) {
    if (at.bar < 1 || at.beat < 1 || at.sixteenth < 1)
        return std::nullopt;
    const textproj::Meter *meter = meters.empty() ? &meters_detail::defaultMeter() : &meters[0];
    std::int64_t start = 0, barsBefore = 0;
    std::size_t next = 1;
    for (; next < meters.size(); ++next) {
        const auto barTicks = meter->barTicks();
        if (barTicks <= 0)
            return std::nullopt;
        const auto span = meters[next].start_ticks - start;
        const auto bars = span / barTicks + (span % barTicks != 0 ? 1 : 0);
        if (at.bar - 1 < barsBefore + bars)
            break;
        barsBefore += bars;
        start = meters[next].start_ticks;
        meter = &meters[next];
    }
    if (meter->denominator == 0 || meter->barTicks() <= 0)
        return std::nullopt;
    const auto beatTicks = textproj::kWhole / static_cast<std::int64_t>(meter->denominator);
    const auto sixteenthTicks = textproj::kWhole / 16;
    const auto perBeat = std::max<std::int64_t>(1, beatTicks / sixteenthTicks);
    if (at.beat > meter->numerator || at.sixteenth > perBeat)
        return std::nullopt;
    const auto tick = start + (at.bar - 1 - barsBefore) * meter->barTicks() + (at.beat - 1) * beatTicks +
                      (at.sixteenth - 1) * sixteenthTicks;
    if (next < meters.size() && tick >= meters[next].start_ticks)
        return std::nullopt;
    return tick;
}
// A position typed in Live's Arrangement Position fields (manual 6.1): bar, beat and sixteenth, the
// later ones 1 when left out, separated by a point, a comma, a colon or spaces.
inline std::optional<BarPosition> parsePosition(std::string_view text, bool allowPickup = false) {
    BarPosition out;
    std::int64_t *parts[] = {&out.bar, &out.beat, &out.sixteenth};
    std::size_t i = 0, n = 0;
    const auto space = [&] { return i < text.size() && std::isspace(static_cast<unsigned char>(text[i])); };
    while (space())
        ++i;
    while (i < text.size()) {
        if (n == 3)
            return std::nullopt;
        const bool signedBar = allowPickup && n == 0;
        const bool negative = signedBar && text[i] == '-';
        if (negative)
            ++i;
        std::int64_t value = 0;
        const auto from = i;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])) && i - from < 5)
            value = value * 10 + (text[i++] - '0');
        if (i == from || (!signedBar && value < 1) || (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))))
            return std::nullopt;
        *parts[n++] = negative ? -value : value;
        const auto beforeGap = i;
        while (space())
            ++i;
        if (i < text.size() && (text[i] == '.' || text[i] == ',' || text[i] == ':')) {
            ++i;
            while (space())
                ++i;
            if (i == text.size())
                return std::nullopt; // a delimiter with nothing after it
        } else if (i < text.size() && i == beforeGap) {
            return std::nullopt;
        }
    }
    if (n == 0)
        return std::nullopt;
    return out;
}
// Live's fragmentary bars (Live 12 manual 6.5): a change placed before the previous bar is complete
// cuts that bar short, "represented in the scrub area by a crosshatched region". `visit(start, end)`
// for each, from the bar line before the change to the change, in order.
template <class Visit>
void forEachFragmentaryBar(const std::vector<textproj::Meter> &meters, Visit &&visit) {
    for (std::size_t i = 1; i < meters.size(); ++i) {
        const auto &before = meters[i - 1];
        const auto barTicks = before.barTicks();
        if (barTicks <= 0 || meters[i].start_ticks <= before.start_ticks)
            continue;
        if (const auto into = (meters[i].start_ticks - before.start_ticks) % barTicks; into != 0)
            visit(meters[i].start_ticks - into, meters[i].start_ticks);
    }
}
// The fragmentary bar holding `tick`, as {start, end}; {-1, -1} when it falls in none.
inline std::pair<std::int64_t, std::int64_t> fragmentAt(std::int64_t tick, const std::vector<textproj::Meter> &meters) {
    std::pair<std::int64_t, std::int64_t> found{-1, -1};
    forEachFragmentaryBar(meters, [&](std::int64_t start, std::int64_t end) {
        if (tick >= start && tick < end)
            found = {start, end};
    });
    return found;
}
} // namespace adi::ui
