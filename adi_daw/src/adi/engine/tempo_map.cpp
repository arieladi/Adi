// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/snapshot.hpp"

#include "adi/engine/curves.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/store_rows.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace adi::engine {
namespace {
constexpr double ticksPerQuarter = static_cast<double>(textproj::kPPQ);
constexpr auto highestTick = std::numeric_limits<std::int64_t>::max();

TempoRampSpan spanFor(const TempoEvent& left, const TempoEvent& right) noexcept {
    return left.rampSpan.value_or(TempoRampSpan{left.posTicks, right.posTicks, left.bpm, right.bpm});
}

bool isRamp(const TempoEvent& left, const TempoEvent& right) noexcept {
    const auto span = spanFor(left, right);
    return (left.curve == 1 || left.curve == 2) && span.firstBpm != span.lastBpm;
}

bool continuesHeldTempo(const TempoEvent& left, const TempoEvent& right) noexcept {
    return left.bpm == right.bpm && !isRamp(left,right);
}

long double fraction(const TempoRampSpan& span, long double tick) noexcept {
    return (tick - static_cast<long double>(span.firstTick)) /
           static_cast<long double>(span.lastTick - span.firstTick);
}

double tensionOf(const TempoEvent& event) noexcept {
    return event.curve == 2 && std::isfinite(event.tension) ? std::clamp(event.tension, -1.0, 1.0) : 0.0;
}

struct TempoBezierProgress {
    long double parameter, remaining;
};

TempoBezierProgress bezierProgress(long double shape, long double x, long double remainingX) noexcept {
    const auto edge = 1 + shape;
    const auto opposite = 1 - shape;
    const auto discriminant = shape > 0 ? opposite * opposite + 4 * shape * remainingX
                                        : edge * edge - 4 * shape * x;
    const auto root = std::sqrt(std::max(0.0L,discriminant));
    return {2 * x / (edge + root), remainingX > 0 ? 2 * remainingX / (opposite + root) : 0};
}

long double tempoBpm(long double start, long double finish, long double shape,
                     long double x, long double remainingX) noexcept {
    if (x <= 0) return start;
    if (remainingX <= 0) return finish;
    if (finish < start / 2 && x > .5L) {
        // Interpolate from the small endpoint so a falling curve stays
        // positive even when its forward progress rounds to one.
        const auto remainingS = shape == 0 ? remainingX : bezierProgress(shape,x,remainingX).remaining;
        const auto remainingY = remainingS * (1 + shape - shape * remainingS);
        return std::lerp(finish,start,remainingY);
    }
    return curveValue(static_cast<double>(start),static_cast<double>(finish),
        static_cast<double>(x),static_cast<std::uint8_t>(CurveShape::Bezier),static_cast<double>(shape));
}

long double integral(long double start, long double finish, long double change,
                     long double shape, long double x, long double remainingX) noexcept {
    if (x <= 0) return 0;
    if (shape == 0) {
        const auto relativeChange = change * x / start;
        if (relativeChange >= -.5L && std::isfinite(relativeChange)) return std::log1p(relativeChange) / change;
        // Use the two endpoints if the ratio overflowed or lost a small end BPM.
        const auto bpm = remainingX * start + x * finish;
        return (std::log(bpm) - std::log(start)) / change;
    }

    // Solve the same quadratic Bézier as curveShape in both directions.
    // The complementary root preserves 1-s near the right endpoint.
    const auto edge = 1 + shape;
    const auto opposite = 1 - shape;
    const auto [s,remainingS] = bezierProgress(shape,x,remainingX);

    // P(s) is BPM. x'(s)/P(s) equals 2/P(s) - P'(s)/(change*P(s)).
    // Use both saved BPMs in the quadratic terms so positive P survives
    // even when the falling difference rounds to the negated start BPM.
    const auto determinant = change * (start * edge * edge - finish * opposite * opposite);
    const auto centre = start * (edge + opposite * remainingS) + finish * opposite * s;
    const auto remainingY = remainingS * (edge - shape * remainingS);
    const auto bpm = start * remainingY + finish * (1 - remainingY);
    const auto delta = change * s * (opposite + shape * s) / start;
    const auto logBpmRatio = delta >= -.5L ? std::log1p(delta) : std::log(bpm) - std::log(start);
    long double reciprocal = 0;
    if (determinant > 0) {
        const auto determinantRoot = std::sqrt(determinant);
        reciprocal = 2 * std::atan2(s * determinantRoot, centre) / determinantRoot;
    } else if (determinant < 0) {
        const auto determinantRoot = std::sqrt(-determinant);
        const auto at = s * determinantRoot;
        const auto low = centre - at;
        // (centre-at)(centre+at) = 4*start*P(s). Use that identity when
        // subtracting the two quadratic terms would lose a small BPM.
        const auto logRatio = at <= centre / 2
            ? std::log1p(2 * at / low)
            : 2 * std::log(centre + at) - std::log(4 * start) - std::log(bpm);
        reciprocal = logRatio / determinantRoot;
    } else {
        reciprocal = 2 * s / centre;
    }
    return 2 * reciprocal - logBpmRatio / change;
}

long double rampSeconds(const TempoEvent& left, const TempoEvent& right, long double tick) noexcept {
    const auto span = spanFor(left, right);
    const auto ticks = static_cast<long double>(span.lastTick - span.firstTick);
    const long double change = static_cast<long double>(span.lastBpm) - span.firstBpm;
    const auto tension = tensionOf(left);
    const auto elapsed = [&](long double at) noexcept {
        const auto remaining = (static_cast<long double>(span.lastTick) - at) / ticks;
        return integral(span.firstBpm,span.lastBpm,change,tension,fraction(span,at),remaining);
    };
    return 60 * (ticks / ticksPerQuarter) * (elapsed(tick) - elapsed(static_cast<long double>(left.posTicks)));
}

template<class Float>
Float linearRampTickAdvance(Float bpm, Float slope, Float elapsed) noexcept {
    // A representable BPM difference can still underflow when scaled per tick.
    if (slope == 0) return elapsed / 60 * static_cast<Float>(ticksPerQuarter) * bpm;
    const auto exponent = slope * elapsed * static_cast<Float>(ticksPerQuarter) / 60;
    // A large growth factor can overflow before multiplying by the small
    // initial BPM. Add its logarithm before exponentiating in that case.
    constexpr auto safeExponent = std::numeric_limits<Float>::max_exponent10 * static_cast<Float>(2.3);
    if (exponent > safeExponent) return (std::exp(std::log(bpm) + exponent) - bpm) / slope;
    return bpm / slope * std::expm1(exponent);
}

double segmentSeconds(const TempoEvent& left, const TempoEvent& right, std::int64_t tick) noexcept {
    if (tick <= left.posTicks) return 0.0;
    if (!isRamp(left, right))
        return static_cast<double>(tick - left.posTicks) / ticksPerQuarter * 60.0 / left.bpm;
    return static_cast<double>(rampSeconds(left, right, static_cast<long double>(tick)));
}

double segmentBpm(const TempoEvent& left, const TempoEvent& right, long double tick) noexcept {
    if (!isRamp(left, right)) return left.bpm;
    const auto span = spanFor(left, right);
    const auto remaining = (static_cast<long double>(span.lastTick) - tick) /
        static_cast<long double>(span.lastTick - span.firstTick);
    return static_cast<double>(tempoBpm(span.firstBpm,span.lastBpm,tensionOf(left),fraction(span,tick),remaining));
}

std::int64_t stepTick(const TempoEvent& left, double elapsed, double seconds) noexcept {
    const double offset = (seconds - elapsed) * left.bpm / 60.0 * ticksPerQuarter;
    if (!(offset > 0.0)) return left.posTicks;
    if (offset >= static_cast<double>(highestTick - left.posTicks)) return highestTick;
    const auto whole = static_cast<std::int64_t>(offset);
    // Absorb the representational noise from subtraction at segment boundaries.
    const double noise = std::min(0.125, 4.0 * std::numeric_limits<double>::epsilon() *
                                           seconds * left.bpm / 60.0 * ticksPerQuarter);
    const auto next = whole + 1;
    return left.posTicks + (static_cast<double>(next) - offset <= noise ? next : whole);
}

std::int64_t segmentTick(const TempoEvent& left, const TempoEvent& right,
                         double elapsed, double seconds) noexcept {
    if (!isRamp(left, right)) return std::min(right.posTicks, stepTick(left, elapsed, seconds));
    const auto noise = std::min(4 * std::numeric_limits<double>::epsilon() * seconds,
        0.125 * 60.0 / (std::max(left.bpm, right.bpm) * ticksPerQuarter));
    auto low = left.posTicks;
    auto high = right.posTicks;
    while (low < high) {
        const auto middle = high - (high - low) / 2;
        if (elapsed + segmentSeconds(left, right, middle) <= seconds + noise) low = middle;
        else high = middle - 1;
    }
    return low;
}

std::int64_t recoverStoredTick(std::int64_t nanos, const auto& clock) noexcept {
    if (nanos < 0) return 0;
    const auto floor = clock.secondsToTicks(static_cast<double>(nanos) * 1e-9);
    if (floor == highestTick) return floor;
    const auto following = static_cast<long double>(clock.ticksToSeconds(floor + 1)) * 1e9L;
    const auto requested = static_cast<long double>(nanos);
    return following >= requested - 0.5L && following < requested + 0.5L ? floor + 1 : floor;
}

long double interpolateTickSeconds(long double ticks, const auto& secondsAtTick) noexcept {
    if (!std::isfinite(ticks) || ticks >= static_cast<long double>(highestTick))
        return secondsAtTick(highestTick);
    const auto anchor = static_cast<std::int64_t>(ticks);
    const auto start = static_cast<long double>(secondsAtTick(anchor));
    if (ticks == static_cast<long double>(anchor)) return start;
    const auto finish = static_cast<long double>(secondsAtTick(anchor + 1));
    return std::lerp(start, finish, ticks - static_cast<long double>(anchor));
}

long double interpolateSecondsPosition(long double seconds, const auto& ticksAtSeconds,
                                       const auto& secondsAtTick) noexcept {
    const auto anchor = ticksAtSeconds(static_cast<double>(seconds));
    if (anchor == highestTick) return static_cast<long double>(anchor);
    const auto start = static_cast<long double>(secondsAtTick(anchor));
    const auto finish = static_cast<long double>(secondsAtTick(anchor + 1));
    if (finish <= start) return static_cast<long double>(anchor);
    return static_cast<long double>(anchor) + std::clamp((seconds - start) / (finish - start), 0.0L, 1.0L);
}
std::optional<std::int64_t> projectRampCeiling(double seconds, double sampleRate) noexcept {
    const auto frame = seconds * sampleRate;
    if (!(frame >= 0 && frame <= 0x1p63)) return std::nullopt;
    const auto ceiling = std::ceil(frame);
    if (frame < 0x1p52 && ceiling != frame) return static_cast<std::int64_t>(ceiling);

    // A rounded whole frame can hide a genuine fraction after it.
    const auto anchor = std::min(frame,0x1.fffffffffffffp62);
    const auto correction = static_cast<std::int64_t>(std::ceil(std::fma(seconds,sampleRate,-anchor)));
    const auto whole = static_cast<std::int64_t>(anchor);
    if (correction >= std::numeric_limits<std::int64_t>::max() - whole) return std::nullopt;
    return whole + correction;
}

using FixedTempoRatio = std::pair<std::int64_t,std::int64_t>;
std::optional<FixedTempoRatio> fixedTempoRatio(double rate, double bpm) noexcept {
    if (!(rate >= 1 && rate <= 768000 && rate == std::trunc(rate)) ||
        !(bpm >= 1 && bpm < 1000 && bpm == std::trunc(bpm))) return std::nullopt;
    return FixedTempoRatio{static_cast<std::int64_t>(rate)*60,textproj::kPPQ*static_cast<std::int64_t>(bpm)};
}

constexpr auto fixedSampleLimit = std::int64_t{1} << 50;

struct FixedFrameParts {
    std::int64_t whole, remainder, denominator;

    [[nodiscard]] std::int64_t rounded() const noexcept {
        return whole + (remainder >= denominator - remainder ? 1 : 0);
    }

    [[nodiscard]] std::int64_t ceiling() const noexcept {
        return whole + (remainder != 0 ? 1 : 0);
    }

    [[nodiscard]] FixedFrameParts reduced() const noexcept {
        const auto divisor = std::gcd(remainder,denominator);
        return {whole,remainder/divisor,denominator/divisor};
    }
};

std::optional<FixedFrameParts> fixedFrameParts(std::int64_t ticks, FixedTempoRatio ratio,
                                             std::int64_t limit) noexcept {
    if (ticks < 0) return std::nullopt;
    const auto [numerator,denominator] = ratio;
    // Bound the integer quotient before multiplying. The remainder product
    // fits for every admitted rate and BPM.
    const auto whole = ticks / denominator;
    if (whole > limit / numerator) return std::nullopt;
    static_assert(textproj::kPPQ*999*60*768000 < std::numeric_limits<std::int64_t>::max());
    const auto fraction = (ticks % denominator) * numerator;
    const auto floor = whole * numerator + fraction / denominator;
    const auto remainder = fraction % denominator;
    if (floor > limit || (floor == limit && remainder != 0)) return std::nullopt;
    return FixedFrameParts{floor,remainder,denominator};
}

struct ExactHeldPhase {
    FixedFrameParts anchor;
    FixedTempoRatio slope;
    std::int64_t localScale;

    [[nodiscard]] std::optional<FixedFrameParts> at(std::int64_t ticks) const noexcept {
        const auto local = fixedFrameParts(ticks,slope,fixedSampleLimit-anchor.whole);
        if (!local) return std::nullopt;
        // Both scaled residues are smaller than the common denominator.
        // Subtract before carrying so their sum never overflows.
        const auto remainder = local->remainder * localScale;
        const auto untilCarry = anchor.denominator - remainder;
        const bool carry = anchor.remainder >= untilCarry;
        const auto combined = carry ? anchor.remainder-untilCarry : anchor.remainder+remainder;
        const auto whole = anchor.whole + local->whole + (carry ? 1 : 0);
        if (whole > fixedSampleLimit || (whole == fixedSampleLimit && combined != 0))
            return std::nullopt;
        return FixedFrameParts{whole,combined,anchor.denominator};
    }
};

std::optional<ExactHeldPhase> prepareHeldPhase(FixedFrameParts anchor, double rate, double bpm) noexcept {
    auto ratio = fixedTempoRatio(rate,bpm);
    if (!ratio) return std::nullopt;
    const auto divisor = std::gcd(ratio->first,ratio->second);
    ratio->first /= divisor;
    ratio->second /= divisor;
    const auto shared = std::gcd(anchor.denominator,ratio->second);
    const auto localScale = anchor.denominator/shared;
    if (localScale > std::numeric_limits<std::int64_t>::max()/ratio->second)
        return std::nullopt;
    anchor.remainder *= ratio->second/shared;
    anchor.denominator = localScale*ratio->second;
    return ExactHeldPhase{anchor,*ratio,localScale};
}
}  // namespace

std::optional<TempoFrameProjection> projectFixedTempoFrame(std::int64_t ticks, double rate, double bpm) noexcept {
    const auto ratio = fixedTempoRatio(rate,bpm);
    if (!ratio) return std::nullopt;
    const auto frames = fixedFrameParts(ticks,*ratio,fixedSampleLimit);
    if (!frames) return std::nullopt;
    const auto unrounded = static_cast<double>(frames->whole) +
        static_cast<double>(frames->remainder) / static_cast<double>(frames->denominator);
    return TempoFrameProjection{unrounded,frames->rounded()};
}

TempoMap TempoMap::fromRows(std::span<const rows::TempoEvent> rows) {
    TempoMap result;
    result.events.reserve(rows.size() + 1);
    if (rows.empty()) result.events.push_back({});
    else if (rows.front().posTicks != 0) {
        // Keep the playback lead-in for old projects without a tick-zero row.
        // The first event's outgoing curve still begins at its authored tick.
        result.events.push_back({0, rows.front().bpm, 0, 0});
    }
    for (const auto& row : rows) {
        result.events.push_back({row.posTicks, row.bpm, static_cast<int>(row.curve), row.tension, row.rampSpan});
    }
    return result;
}

std::int64_t heldTempoPrefixEnd(const TempoMap& tempo) noexcept {
    const auto bpm = tempo.events.empty() ? 120.0 : tempo.events.front().bpm;
    auto left = TempoEvent{0,bpm};
    for (const auto& right : tempo.events) {
        if (right.posTicks > left.posTicks && (left.bpm != bpm || isRamp(left,right)))
            return left.posTicks;
        left = right;
    }
    return left.bpm == bpm ? highestTick : left.posTicks;
}

double TempoMap::bpmAt(std::int64_t ticks) const noexcept {
    if (events.empty()) return 120.0;
    auto left = TempoEvent{0, events.front().bpm, 0, 0};
    // The driver reads these conversions. MSVC Debug vector iterators lock
    // their ownership proxy, so traverse the immutable events by index.
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& right = events[i];
        if (right.posTicks > ticks) return segmentBpm(left, right, static_cast<long double>(ticks));
        left = right;
    }
    return left.bpm;
}

bool TempoMap::heldThroughEvent(std::size_t index) const noexcept {
    if (index >= events.size()) return false;
    const auto& point = events[index];
    if (index != 0) {
        const auto& before = events[index - 1];
        if (!continuesHeldTempo(before,point)) return false;
    }
    return index + 1 == events.size() || !isRamp(point,events[index + 1]);
}

double TempoMap::fixedBpmForInterval(std::int64_t firstTick, std::int64_t endTick) const noexcept {
    if (events.empty()) return 0;
    if (endTick <= 0) return bpmAt(0);
    const auto* first = events.data();
    const auto* last = first + events.size();
    auto* next = std::upper_bound(first, last, std::max(std::int64_t{0}, firstTick),
        [](std::int64_t tick, const TempoEvent& event) { return tick < event.posTicks; });
    const TempoEvent leadIn{0,first->bpm};
    auto* left = next == first ? &leadIn : next-1;
    for (; next != last && next->posTicks < endTick; ++next) {
        if (!continuesHeldTempo(*left,*next)) return 0;
        left = next;
    }
    return next != last && isRamp(*left,*next) ? 0 : left->bpm;
}

double TempoMap::ticksToSeconds(std::int64_t ticks) const noexcept {
    if (ticks <= 0 || events.empty()) return 0.0;
    auto left = TempoEvent{0, events.front().bpm, 0, 0};
    double seconds = 0.0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& right = events[i];
        if (right.posTicks >= ticks) return seconds + segmentSeconds(left, right, ticks);
        seconds += segmentSeconds(left, right, right.posTicks);
        left = right;
    }
    return seconds + static_cast<double>(ticks - left.posTicks) / ticksPerQuarter * 60.0 / left.bpm;
}

std::optional<std::int64_t> TempoMap::rampCeilingSampleAtTick(std::int64_t tick,
                                                                    double sampleRate) const noexcept {
    for (std::size_t i=1; i<events.size() && events[i-1].posTicks<tick; ++i)
        if (isRamp(events[i-1],events[i])) return projectRampCeiling(ticksToSeconds(tick),sampleRate);
    return std::nullopt;
}

std::int64_t TempoMap::secondsToTicks(double seconds) const noexcept {
    if (!(seconds > 0.0) || !std::isfinite(seconds) || events.empty()) return 0;
    auto left = TempoEvent{0, events.front().bpm, 0, 0};
    double elapsed = 0.0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& right = events[i];
        const auto duration = segmentSeconds(left, right, right.posTicks);
        if (elapsed + duration >= seconds) return segmentTick(left,right,elapsed,seconds);
        elapsed += duration;
        left = right;
    }
    return stepTick(left, elapsed, seconds);
}

std::int64_t TempoMap::storedNanosecondsToTicks(std::int64_t nanos) const noexcept {
    return events.empty() ? 0 : recoverStoredTick(nanos,*this);
}

long double TempoMap::secondsAtPosition(long double ticks) const noexcept {
    if (ticks < 0) return ticks * 60 / (ticksPerQuarter * bpmAt(0));
    if (!std::isfinite(ticks) || ticks >= static_cast<long double>(highestTick)) return ticksToSeconds(highestTick);
    const auto whole = static_cast<std::int64_t>(ticks);
    if (ticks == static_cast<long double>(whole) || events.empty()) return ticksToSeconds(whole);
    auto left = TempoEvent{0,events.front().bpm};
    double elapsed = 0;
    for (std::size_t i=0; i<events.size(); ++i) {
        const auto& right = events[i];
        if (right.posTicks > whole) {
            if (!isRamp(left,right)) break;
            // Preserve the rounded integer anchors so projection cannot
            // reverse order between an integer tick and its neighbors.
            const auto first = static_cast<long double>(elapsed + segmentSeconds(left,right,whole));
            const auto last = static_cast<long double>(elapsed + segmentSeconds(left,right,whole+1));
            return std::clamp(elapsed + rampSeconds(left,right,ticks),first,std::max(first,last));
        }
        elapsed += segmentSeconds(left,right,right.posTicks);
        left = right;
    }
    const auto heldSeconds = [&](std::int64_t tick) {
        return static_cast<long double>(elapsed + static_cast<double>(tick-left.posTicks) / ticksPerQuarter * 60 / left.bpm);
    };
    return std::lerp(heldSeconds(whole),heldSeconds(whole+1),ticks-static_cast<long double>(whole));
}

long double TempoMap::positionAtSeconds(long double seconds) const noexcept {
    if (seconds < 0) return seconds * (ticksPerQuarter * bpmAt(0)) / 60;
    if (!(seconds > 0) || !std::isfinite(seconds) || events.empty()) return 0;
    auto left = TempoEvent{0,events.front().bpm};
    double elapsed = 0;
    const auto heldPosition = [&] {
        return static_cast<long double>(left.posTicks) + (seconds-elapsed) * (ticksPerQuarter * left.bpm) / 60;
    };
    for (std::size_t i=0; i<events.size(); ++i) {
        const auto& right = events[i];
        const auto end = elapsed + segmentSeconds(left,right,right.posTicks);
        if (end >= seconds) {
            auto low = static_cast<long double>(left.posTicks);
            auto high = static_cast<long double>(right.posTicks);
            if (seconds == end) return high;
            if (!isRamp(left,right)) return std::min(high,heldPosition());
            const auto localSeconds = seconds-elapsed;
            const auto firstBpm = static_cast<long double>(segmentBpm(left,right,low));
            if (tensionOf(left) == 0) {
                const auto span = spanFor(left,right);
                const auto slope = (static_cast<long double>(span.lastBpm)-span.firstBpm) /
                    static_cast<long double>(span.lastTick-span.firstTick);
                return std::clamp(low+linearRampTickAdvance(firstBpm,slope,localSeconds),low,high);
            }
            // Either endpoint rate bounds the traveled ticks of a monotone
            // ramp. This also keeps a short elapsed time on a long ramp local.
            const auto lastBpm = static_cast<long double>(segmentBpm(left,right,high));
            const auto [slow,fast] = std::minmax(firstBpm,lastBpm);
            const auto distance = localSeconds / 60 * ticksPerQuarter;
            const auto tangent = low+distance*firstBpm;
            const auto earlier = std::nextafter(low+distance*slow,low);
            const auto later = std::nextafter(low+distance*fast,high);
            low = std::clamp(earlier,low,high);
            high = std::clamp(later,low,high);
            auto tick = std::clamp(tangent,low,high);
            const auto tolerance = 8 * std::numeric_limits<long double>::epsilon() * localSeconds;
            for (int iteration=0; iteration<64; ++iteration) {
                const auto error = rampSeconds(left,right,tick)-localSeconds;
                if (std::abs(error) <= tolerance) break;
                if (error < 0) low = tick;
                else high = tick;
                const auto slope = segmentBpm(left,right,tick);
                const auto refined = tick-error / 60 * ticksPerQuarter * slope;
                const auto next = refined > low && refined < high ? refined : std::midpoint(low,high);
                if (next == tick) break;
                tick = next;
            }
            return tick;
        }
        elapsed = end;
        left = right;
    }
    return std::min(static_cast<long double>(highestTick),heldPosition());
}

struct WarpArrangementClock::Segment {
    TempoEvent left, right;
    double startSeconds, startFrame, endFrame;
    std::int64_t heldEndTick = -1;
    std::int64_t exactBeginSample = -1, exactBeginCeiling = -1;
    bool rampBefore = false;
    std::optional<ExactHeldPhase> exactHeld{};

    [[nodiscard]] long double secondsAtTick(long double tick) const noexcept {
        if (isRamp(left, right)) return rampSeconds(left, right, tick);
        return (tick - static_cast<long double>(left.posTicks)) * 60 / (ticksPerQuarter * left.bpm);
    }
};

WarpArrangementClock::WarpArrangementClock(std::span<const rows::TempoEvent> rows, double sampleRate)
    : WarpArrangementClock(TempoMap::fromRows(rows), sampleRate) {}

WarpArrangementClock::WarpArrangementClock(const TempoMap& tempo, double sampleRate)
    : sampleRate_(sampleRate), leadInBpm_(tempo.events.empty() ? 120.0 : tempo.events.front().bpm),
      minimumBpm_(tempo.bpmAt(0)), maximumBpm_(minimumBpm_),
      heldPrefixEnd_(heldTempoPrefixEnd(tempo)) {
    segments_.reserve(tempo.events.size() + 1);
    auto left = TempoEvent{0, leadInBpm_, 0, 0};
    double seconds = 0;
    bool rampBefore = false;
    for (const auto& right : tempo.events) {
        if (right.posTicks > left.posTicks) {
            const double duration = segmentSeconds(left, right, right.posTicks);
            const double first = segmentBpm(left, right, static_cast<long double>(left.posTicks));
            const double last = segmentBpm(left, right, static_cast<long double>(right.posTicks));
            minimumBpm_ = std::min({minimumBpm_, first, last});
            maximumBpm_ = std::max({maximumBpm_, first, last});
            segments_.push_back({left, right, seconds, seconds * sampleRate_, (seconds + duration) * sampleRate_});
            segments_.back().rampBefore = rampBefore;
            rampBefore |= isRamp(left,right);
            seconds += duration;
        }
        left = right;
    }
    minimumBpm_ = std::min(minimumBpm_, left.bpm);
    maximumBpm_ = std::max(maximumBpm_, left.bpm);
    // The final point holds its BPM. Discard any performance-only curve span
    // on that point since it has no outgoing destination.
    left.curve = 0;
    segments_.push_back({left, left, seconds, seconds * sampleRate_, std::numeric_limits<double>::infinity(), highestTick});
    segments_.back().rampBefore = rampBefore;
    // Each held interval may close at the next real step or ramp start.
    // Propagate its closing tick back through equal steps once on the owner.
    for (auto index = segments_.size()-1; index > 0; --index) {
        auto& segment = segments_[index-1];
        const auto& following = segments_[index];
        if (isRamp(segment.left,segment.right)) continue;
        segment.heldEndTick = following.heldEndTick >= 0 && continuesHeldTempo(segment.left,following.left)
            ? following.heldEndTick : segment.right.posTicks;
    }
    prepareExactSampleAnchors();
}

void WarpArrangementClock::prepareExactSampleAnchors() noexcept {
    FixedFrameParts anchor{0,0,1};
    std::int64_t nextTick = 0;
    for (auto& segment : segments_) {
        if (segment.left.posTicks != nextTick) break;
        // The previous interval can prove its closing edge even if the
        // new interval is a ramp or cannot use a bounded exact ratio.
        if (nextTick != 0) {
            segment.exactBeginSample = anchor.rounded();
            segment.exactBeginCeiling = anchor.ceiling();
        }
        if (isRamp(segment.left,segment.right)) break;
        segment.exactHeld = prepareHeldPhase(anchor,sampleRate_,segment.left.bpm);
        if (!segment.exactHeld) break;
        const auto end = segment.exactHeld->at(segment.right.posTicks-nextTick);
        if (!end) break;
        anchor = end->reduced();
        nextTick = segment.right.posTicks;
    }
}

WarpArrangementClock::~WarpArrangementClock() = default;

const WarpArrangementClock::Segment& WarpArrangementClock::segmentAtTick(double tick) const noexcept {
    const auto* first = segments_.data();
    const auto* next = std::upper_bound(first, first + segments_.size(), tick,
        [](double value, const Segment& segment) { return value < static_cast<double>(segment.left.posTicks); });
    return next == first ? *first : *(next - 1);
}

const WarpArrangementClock::Segment& WarpArrangementClock::segmentAtFrame(double frame) const noexcept {
    const auto* first = segments_.data();
    const auto* next = std::upper_bound(first, first + segments_.size(), frame,
        [](double value, const Segment& segment) { return value < segment.startFrame; });
    return next == first ? *first : *(next - 1);
}

const WarpArrangementClock::Segment& WarpArrangementClock::segmentAtExactTick(std::int64_t tick) const noexcept {
    const auto* first = segments_.data();
    const auto* next = std::upper_bound(first,first + segments_.size(),tick,
        [](std::int64_t value, const Segment& segment) { return value < segment.left.posTicks; });
    return next == first ? *first : *(next - 1);
}

double WarpArrangementClock::ticksToSeconds(std::int64_t tick) const noexcept {
    if (tick <= 0) return 0;
    const auto& segment = segmentAtExactTick(tick);
    return segment.startSeconds + segmentSeconds(segment.left,segment.right,tick);
}

std::int64_t WarpArrangementClock::secondsToTicks(double seconds) const noexcept {
    if (!(seconds > 0) || !std::isfinite(seconds)) return 0;
    const auto* first = segments_.data();
    const auto* end = first + segments_.size();
    const auto* boundary = std::lower_bound(first+1,end,seconds,
        [](const Segment& segment, double value) { return segment.startSeconds < value; });
    const auto& segment = *(boundary - 1);
    if (boundary == end) return stepTick(segment.left,segment.startSeconds,seconds);
    return segmentTick(segment.left,segment.right,segment.startSeconds,seconds);
}

std::int64_t WarpArrangementClock::storedNanosecondsToTicks(std::int64_t nanos) const noexcept {
    return recoverStoredTick(nanos,*this);
}

double WarpArrangementClock::bpmAt(std::int64_t tick) const noexcept {
    if (tick < 0) return leadInBpm_;
    const auto& segment = segmentAtExactTick(tick);
    return segmentBpm(segment.left,segment.right,static_cast<long double>(tick));
}

double WarpArrangementClock::bpmAtPosition(double tick) const noexcept {
    if (tick < 0) return leadInBpm_;
    const auto& segment = segmentAtTick(tick);
    return segmentBpm(segment.left,segment.right,tick);
}

long double WarpArrangementClock::secondsAtPosition(long double ticks) const noexcept {
    if (ticks < 0) return ticks * 60 / (ticksPerQuarter * bpmAt(0));
    return interpolateTickSeconds(ticks,[this](std::int64_t tick) { return ticksToSeconds(tick); });
}

long double WarpArrangementClock::integratedSecondsAtPosition(long double ticks) const noexcept {
    if (ticks < 0 || !std::isfinite(ticks) || ticks >= static_cast<long double>(highestTick))
        return secondsAtPosition(ticks);
    const auto whole = static_cast<std::int64_t>(ticks);
    if (ticks == static_cast<long double>(whole)) return ticksToSeconds(whole);
    const auto& segment = segmentAtExactTick(whole);
    return static_cast<long double>(segment.startSeconds) + segment.secondsAtTick(ticks);
}

long double WarpArrangementClock::positionAtSeconds(long double seconds) const noexcept {
    if (seconds < 0) return seconds * (ticksPerQuarter * bpmAt(0)) / 60;
    return interpolateSecondsPosition(seconds,[this](double value) { return secondsToTicks(value); },
        [this](std::int64_t tick) { return ticksToSeconds(tick); });
}

std::optional<std::int64_t> WarpArrangementClock::exactPrefixSample(std::int64_t tick) const noexcept {
    if (tick < 0 || tick > heldPrefixEnd_) return std::nullopt;
    const auto bpm = tick == 0 ? bpmAt(0) : leadInBpm_;
    const auto ratio = fixedTempoRatio(sampleRate_,bpm);
    if (!ratio) return std::nullopt;
    const auto [numerator,denominator] = *ratio;
    const auto half = denominator/2;
    constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
    // The single-division form uses a bounded intermediate. Its quotient is
    // below the PCM precision limit for the minimum supported denominator.
    static_assert(maximum/textproj::kPPQ < (std::int64_t{1} << 50));
    if (tick <= (maximum-half)/numerator)
        return (tick*numerator+half)/denominator;
    if (const auto frame = projectFixedTempoFrame(tick,sampleRate_,bpm))
        return frame->rounded;
    return std::nullopt;
}

std::optional<std::int64_t> WarpArrangementClock::exactSampleAtTick(std::int64_t tick) const noexcept {
    if (const auto prefix = exactPrefixSample(tick)) return prefix;
    return exactHeldSampleAtTick(tick,false);
}

std::optional<std::int64_t> WarpArrangementClock::nearestSampleAtTick(std::int64_t tick,
                                                                      std::int64_t limit) const noexcept {
    if (const auto held = exactSampleAtTick(tick)) return *held <= limit ? held : std::nullopt;
    const auto seconds = ticksToSeconds(tick);
    const auto frame = seconds * sampleRate_;
    constexpr double overflow = 0x1p63;
    if (!std::isfinite(frame) || frame < 0 || frame > overflow || frame > static_cast<double>(limit))
        return std::nullopt;
    if (frame >= 0x1p52) {
        // At distant transport locates even a whole frame can disappear from
        // the product. Recover it before adding to a safe integer anchor.
        const auto anchor = std::min(frame,0x1.fffffffffffffp62);
        const auto residual = std::fma(seconds,sampleRate_,-anchor);
        const auto floor = std::floor(residual);
        const auto adjustment = static_cast<std::int64_t>(floor) + (residual - floor >= 0.5 ? 1 : 0);
        const auto whole = static_cast<std::int64_t>(anchor);
        if (adjustment > limit - whole) return std::nullopt;
        return whole + adjustment;
    }
    auto rounded = static_cast<std::int64_t>(std::llround(frame));
    // Only a represented half frame can have crossed the rounding boundary.
    // A single residual recovers its side even when long double is binary64.
    if (frame - std::floor(frame) == 0.5 && std::fma(seconds,sampleRate_,-frame) < 0)
        --rounded;
    if (rounded > limit) return std::nullopt;
    return rounded;
}

std::optional<std::int64_t> WarpArrangementClock::exactCeilingSampleAtTick(std::int64_t tick) const noexcept {
    return exactHeldSampleAtTick(tick,true);
}

std::optional<std::int64_t> WarpArrangementClock::firstSampleAtTick(std::int64_t tick) const noexcept {
    if (tick < 0) return std::nullopt;
    if (const auto held = exactCeilingSampleAtTick(tick)) return held;
    const auto& segment = segmentAtExactTick(tick);
    if (!segment.rampBefore && (tick == segment.left.posTicks || !isRamp(segment.left,segment.right)))
        return std::nullopt;

    const auto seconds = segment.startSeconds + segmentSeconds(segment.left,segment.right,tick);
    return projectRampCeiling(seconds,sampleRate_);
}

std::optional<std::int64_t> WarpArrangementClock::exactHeldSampleAtTick(std::int64_t tick, bool ceil) const noexcept {
    if (tick < 0) return std::nullopt;
    const auto& segment = segmentAtExactTick(tick);
    if (tick == segment.left.posTicks && segment.exactBeginSample >= 0)
        return ceil ? segment.exactBeginCeiling : segment.exactBeginSample;
    if (segment.exactHeld) {
        if (const auto sample = segment.exactHeld->at(tick-segment.left.posTicks))
            return ceil ? sample->ceiling() : sample->rounded();
    }
    return std::nullopt;
}

std::optional<std::int64_t> WarpArrangementClock::exactSampleDistance(std::int64_t first,
                                                                      std::int64_t last) const noexcept {
    if (first < 0 || last < first) return std::nullopt;
    if (first == 0) return exactSampleAtTick(last);
    const auto phaseAt = [&](std::int64_t tick) -> std::optional<FixedFrameParts> {
        const auto* segment = &segmentAtExactTick(tick);
        if (segment->exactHeld) return segment->exactHeld->at(tick-segment->left.posTicks);
        if (tick != segment->left.posTicks || segment == segments_.data()) return std::nullopt;
        // A held interval still certifies its closing edge when an unsupported interval begins.
        --segment;
        if (segment->exactHeld) return segment->exactHeld->at(tick-segment->left.posTicks);
        return std::nullopt;
    };
    const auto begin = phaseAt(first);
    const auto end = phaseAt(last);
    if (!begin || !end) return std::nullopt;

    const auto left = begin->reduced();
    const auto right = end->reduced();
    const auto shared = std::gcd(left.denominator,right.denominator);
    const auto endScale = left.denominator/shared;
    if (endScale > std::numeric_limits<std::int64_t>::max()/right.denominator)
        return std::nullopt;
    const auto denominator = endScale*right.denominator;
    const auto earlier = left.remainder*(right.denominator/shared);
    const auto later = right.remainder*endScale;
    const auto whole = right.whole-left.whole;
    if (later >= earlier) {
        const auto difference = later-earlier;
        return whole + (difference >= denominator-difference ? 1 : 0);
    }
    const auto difference = earlier-later;
    return whole - (difference > denominator-difference ? 1 : 0);
}

std::optional<std::int64_t> WarpArrangementClock::nearestRampSampleDistance(std::int64_t first,
                                                                             std::int64_t last) const noexcept {
    if (first < 0 || last < first) return std::nullopt;
    const auto& leading = segmentAtExactTick(first);
    const auto leadingEnd = std::min(last,leading.right.posTicks);
    const auto* tail = last > leadingEnd ? &leading+1 : nullptr;
    const auto* end = segments_.data()+segments_.size();
    // The final held segment has no outgoing tempo event.
    if (tail && (tail == end || (tail+1 != end && last > tail->right.posTicks))) return std::nullopt;
    const bool leadingRamp = isRamp(leading.left,leading.right);
    const bool tailRamp = tail && isRamp(tail->left,tail->right);
    if (!leadingRamp && !tailRamp) return std::nullopt;

    const auto localSeconds = [](const Segment& segment, std::int64_t begin, std::int64_t finish,
                                 bool ramp) -> std::optional<long double> {
        if (!ramp) return static_cast<long double>(finish-begin) * 60 / ticksPerQuarter / segment.left.bpm;
        const auto span = spanFor(segment.left,segment.right);
        if (span.firstTick < 0 || begin < span.firstTick || finish > span.lastTick) return std::nullopt;

        // Preserve the authored curve while removing the elapsed song prefix.
        auto left = segment.left;
        left.posTicks = begin-span.firstTick;
        left.rampSpan = TempoRampSpan{0,span.lastTick-span.firstTick,span.firstBpm,span.lastBpm};
        return rampSeconds(left,segment.right,static_cast<long double>(finish-span.firstTick));
    };

    auto seconds = localSeconds(leading,first,leadingEnd,leadingRamp);
    if (!seconds) return std::nullopt;
    if (tail) {
        const auto remainder = localSeconds(*tail,leadingEnd,last,tailRamp);
        if (!remainder) return std::nullopt;
        *seconds += *remainder;
    }
    const auto frames = *seconds * sampleRate_;
    if (!(frames >= 0 && frames <= fixedSampleLimit)) return std::nullopt;
    return static_cast<std::int64_t>(std::llround(frames));
}

double WarpArrangementClock::frameAtTick(double tick) const noexcept {
    if (tick < 0) return tick * framesPerTickAt(0);
    const auto& segment = segmentAtTick(tick);
    const long double frame = segment.startFrame + segment.secondsAtTick(tick) * sampleRate_;
    return static_cast<double>(frame);
}

double WarpArrangementClock::tickAtFrame(double frame) const noexcept {
    if (frame < 0) return frame / framesPerTickAt(0);
    const auto& segment = segmentAtFrame(frame);
    if (isRamp(segment.left, segment.right)) return rampTickAtFrame(segment, frame);
    const double elapsed = (frame - segment.startFrame) / sampleRate_;
    return static_cast<double>(segment.left.posTicks) + elapsed * segment.left.bpm * ticksPerQuarter / 60;
}

std::optional<double> WarpArrangementClock::rampTickAtFrame(double frame) const noexcept {
    if (frame < 0 || segments_.size() == 1) return std::nullopt;
    const auto& segment = segmentAtFrame(frame);
    if (!isRamp(segment.left, segment.right)) return std::nullopt;
    return rampTickAtFrame(segment, frame);
}

double WarpArrangementClock::rampTickAtFrame(const Segment& segment, double frame) const noexcept {
    const auto& left = segment.left;
    const auto& right = segment.right;
    const double startTick = static_cast<double>(left.posTicks);
    const double elapsed = (frame - segment.startFrame) / sampleRate_;

    const auto span = spanFor(left, right);
    const double tension = tensionOf(left);
    const double firstBpm = segmentBpm(left, right, static_cast<long double>(left.posTicks));
    if (tension == 0) {
        const double slope = (span.lastBpm - span.firstBpm) / static_cast<double>(span.lastTick - span.firstTick);
        return startTick + linearRampTickAdvance(firstBpm,slope,elapsed);
    }

    // Newton steps use the derivative of the same integral as placement.
    // Keep a bracket so even the steep endpoint of a full-tension curve
    // converges without unbounded callback work or per-sample state.
    double low = startTick;
    double high = static_cast<double>(right.posTicks);
    double tick = std::lerp(low, high, (frame - segment.startFrame) / (segment.endFrame - segment.startFrame));
    for (int i = 0; i < 48; ++i) {
        const double error = static_cast<double>(segment.secondsAtTick(tick)) - elapsed;
        if (std::abs(error * sampleRate_) < 1.0e-8) break;
        if (error > 0) high = tick;
        else low = tick;
        const double bpm = segmentBpm(left, right, tick);
        const double next = tick - error * bpm * ticksPerQuarter / 60;
        const auto candidate = next > low && next < high ? next : std::midpoint(low, high);
        if (candidate == tick) break;
        tick = candidate;
    }
    return tick;
}

TempoTickPosition WarpArrangementClock::positionAtFrameExact(std::int64_t frame) const noexcept {
    const auto seconds = static_cast<double>(frame) / sampleRate_;
    if (frame <= 0) return {0, seconds * bpmAt(0) * ticksPerQuarter / 60.0};

    // Above the exact integer range of double, a frame rounded up to the
    // next segment must still be compared on the correct side of its boundary.
    const auto& segment = [&]() -> const Segment& {
        if (frame <= (std::int64_t{1} << 53)) return segmentAtFrame(static_cast<double>(frame));
        const auto* first = segments_.data();
        const auto* after = std::upper_bound(first + 1, first + segments_.size(), frame,
            [](std::int64_t position, const Segment& candidate) noexcept {
                return candidate.startFrame >= 0x1p63 ||
                    position < static_cast<std::int64_t>(std::ceil(candidate.startFrame));
            });
        return *(after - 1);
    }();
    const auto& left = segment.left;
    const auto& right = segment.right;
    if (!isRamp(left, right)) {
        // Session capture and replay already rely on the held clock's rounding.
        const auto heldPosition = [&](std::int64_t tick, const Segment& at) noexcept -> TempoTickPosition {
            const double tickSeconds = tick <= 0 ? 0 : at.startSeconds + segmentSeconds(at.left,at.right,tick);
            return {tick, (seconds - tickSeconds) * segmentBpm(at.left,at.right,static_cast<long double>(tick)) *
                    ticksPerQuarter / 60.0};
        };
        const auto* after = &segment + 1;
        const auto* end = segments_.data() + segments_.size();
        if (seconds > segment.startSeconds && (after == end || seconds < after->startSeconds)) {
            const auto whole = stepTick(left,segment.startSeconds,seconds);
            if (after == end || whole < after->left.posTicks) return heldPosition(whole,segment);
        }
        // Rounded boundary ties use the original integer/seconds convention.
        const auto whole = secondsToTicks(seconds);
        return heldPosition(whole,segmentAtExactTick(whole));
    }

    const auto firstFrame = static_cast<std::int64_t>(segment.startFrame);
    const auto elapsed = (static_cast<long double>(frame - firstFrame) -
        (static_cast<long double>(segment.startFrame) - static_cast<long double>(firstFrame))) / sampleRate_;
    const auto length = right.posTicks - left.posTicks;
    const auto span = spanFor(left,right);
    const auto spanLength = span.lastTick - span.firstTick;
    const auto spanFromLeft = left.posTicks - span.firstTick;
    const auto normalized = [&](long double offset) noexcept {
        return (static_cast<long double>(spanFromLeft) + offset) / static_cast<long double>(spanLength);
    };
    const auto startBpm = static_cast<long double>(span.firstBpm);
    const auto change = static_cast<long double>(span.lastBpm) - startBpm;
    const auto tension = tensionOf(left);
    long double offset;
    if (tension == 0) {
        const auto slope = change / static_cast<long double>(spanLength);
        const auto bpm = startBpm + change * normalized(0);
        offset = linearRampTickAdvance(bpm,slope,elapsed);
    } else {
        const auto scale = 60.0L * static_cast<long double>(spanLength) / ticksPerQuarter;
        const auto remaining = [&](long double candidate) noexcept {
            return (static_cast<long double>(span.lastTick - left.posTicks) - candidate) /
                static_cast<long double>(spanLength);
        };
        const auto integralAt = [&](long double candidate) noexcept {
            return integral(startBpm,span.lastBpm,change,tension,normalized(candidate),remaining(candidate));
        };
        const auto begin = integralAt(0);
        const auto duration = scale * (integralAt(static_cast<long double>(length)) - begin);
        if (!(duration > 0) || elapsed >= duration) return {right.posTicks,0};
        long double low = 0, high = static_cast<long double>(length);
        offset = std::clamp(elapsed / duration,0.0L,1.0L) * high;
        for (int i = 0; i < 48; ++i) {
            const auto error = scale * (integralAt(offset) - begin) - elapsed;
            if (std::abs(error * sampleRate_) < 1e-11L) break;
            if (error > 0) high = offset;
            else low = offset;
            const auto bpm = tempoBpm(startBpm,span.lastBpm,tension,normalized(offset),remaining(offset));
            const auto next = offset - error * bpm * ticksPerQuarter / 60;
            const auto candidate = next > low && next < high ? next : std::midpoint(low,high);
            if (candidate == offset) break;
            offset = candidate;
        }
    }
    if (!(offset > 0)) return {left.posTicks,0};
    if (offset >= static_cast<long double>(length)) return {right.posTicks,0};
    const auto whole = static_cast<std::int64_t>(offset);
    return {left.posTicks + whole, static_cast<double>(offset - static_cast<long double>(whole))};
}

double WarpArrangementClock::framesPerTickAt(double tick) const noexcept {
    const auto& segment = segmentAtTick(tick);
    const double bpm = segmentBpm(segment.left, segment.right, tick);
    return sampleRate_ * 60 / (ticksPerQuarter * bpm);
}

std::pair<double, double> WarpArrangementClock::framesPerTickRange(double firstTick, double endTick) const noexcept {
    double minimum = framesPerTickAt(firstTick), maximum = minimum;
    const auto* end = segments_.data() + segments_.size();
    for (const auto* segment = &segmentAtTick(firstTick); segment != end; ++segment) {
        const auto first = std::max(firstTick, static_cast<double>(segment->left.posTicks));
        if (first >= endTick) break;
        const auto next = segment + 1;
        const auto last = next == end ? endTick : std::min(endTick, static_cast<double>(next->left.posTicks));
        // The shared linear and Bezier tempo curves are monotone on each
        // segment, so the clipped endpoints bound every intermediate rate.
        for (const auto tick : {first, last}) {
            const auto bpm = segmentBpm(segment->left, segment->right, tick);
            const auto framesPerTick = sampleRate_ * 60 / (ticksPerQuarter * bpm);
            minimum = std::min(minimum, framesPerTick);
            maximum = std::max(maximum, framesPerTick);
        }
    }
    return {minimum, maximum};
}

double WarpArrangementClock::constantFramesPerTick() const noexcept {
    return minimumBpm_ == maximumBpm_ ? framesPerTickAt(0) : 0;
}

bool WarpArrangementClock::matchesFixedTempo(std::uint32_t bpm, std::uint32_t rate) const noexcept {
    return bpm != 0 && sampleRate_ == rate && segments_.size() == 1 &&
        segments_.data()->left.posTicks == 0 && segments_.data()->left.bpm == bpm;
}

double WarpArrangementClock::fixedBpmForInterval(std::int64_t firstTick, std::int64_t endTick) const noexcept {
    if (endTick <= 0) return bpmAt(0);
    const auto& segment = segmentAtExactTick(std::max(std::int64_t{0}, firstTick));
    return endTick <= segment.heldEndTick ? segment.left.bpm : 0;
}

double WarpArrangementClock::maxTicksPerFrame() const noexcept {
    return maximumBpm_ * ticksPerQuarter / (sampleRate_ * 60);
}

double WarpArrangementClock::minTicksPerFrame() const noexcept {
    return minimumBpm_ * ticksPerQuarter / (sampleRate_ * 60);
}

}  // namespace adi::engine
