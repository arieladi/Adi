// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/dsp/adi_shaper_draw.hpp"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <memory>
#include <tuple>
#include <utility>

namespace adi::dsp::shaper_draw {
namespace {

using Bank = AdiShaperWaveBank;

float unit(double v) noexcept { return static_cast<float>(std::clamp(v, 0.0, 1.0)); }

std::pair<double, double> ordered(double x0, double x1) noexcept {
    x0 = std::clamp(x0, 0.0, 1.0);
    x1 = std::clamp(x1, 0.0, 1.0);
    return x0 <= x1 ? std::pair{x0, x1} : std::pair{x1, x0};
}

bool within(const Point& p, double x0, double x1) noexcept {
    return static_cast<double>(p.x) >= x0 && static_cast<double>(p.x) <= x1;
}

void place(Points& points, double x0, double x1, std::initializer_list<Point> added) {
    erase(points, x0, x1);
    points.insert(points.end(), added.begin(), added.end());
    sortPoints(points);
}

// SplitMix64: a small generator whose sequence is fixed by its seed on every platform.
struct Random {
    std::uint64_t state;
    double next() noexcept {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        return static_cast<double>(z >> 11) * 0x1p-53;
    }
    double signedNext() noexcept { return 2.0 * next() - 1.0; }
};

bool usedByOther(int addressWord, int curve) noexcept {
    const int k = Bank::curveOf(addressWord);
    return k >= 0 && k < Bank::curves && k != curve;
}

bool wholeWave(double lo, double hi) noexcept { return lo <= 0.0 && hi >= 1.0; }

// The points in range of a sorted list: one run, [first, last).
struct Run {
    std::size_t first = 0, last = 0;
};
Run selection(const Points& points, double lo, double hi) noexcept {
    Run run;
    while (run.first < points.size() && !within(points[run.first], lo, hi)) ++run.first;
    run.last = run.first;
    while (run.last < points.size() && within(points[run.last], lo, hi)) ++run.last;
    return run;
}

// The positions the selection may not pass: the points beside it, or the cycle's ends.
std::pair<double, double> room(const Points& points, Run run) noexcept {
    return {run.first > 0 ? static_cast<double>(points[run.first - 1].x) : 0.0,
            run.last < points.size() ? static_cast<double>(points[run.last].x) : 1.0};
}

} // namespace

void sortPoints(Points& points) {
    std::stable_sort(points.begin(), points.end(), [](const Point& a, const Point& b) { return a.x < b.x; });
}

void erase(Points& points, double x0, double x1) {
    const auto [lo, hi] = ordered(x0, x1);
    std::erase_if(points, [lo = lo, hi = hi](const Point& p) { return within(p, lo, hi); });
}

void line(Points& points, double x0, double y0, double x1, double y1) {
    if (x1 < x0) { std::swap(x0, x1); std::swap(y0, y1); }
    place(points, x0, x1, {{unit(x0), unit(y0), 0.f, Shape::Line}, {unit(x1), unit(y1), 0.f, Shape::Line}});
}

void arc(Points& points, double x0, double y0, double x1, double y1, double bend) {
    if (x1 < x0) { std::swap(x0, x1); std::swap(y0, y1); bend = -bend; }
    const auto b = static_cast<float>(std::clamp(bend, -1.0, 1.0));
    place(points, x0, x1, {{unit(x0), unit(y0), b, Shape::Bend}, {unit(x1), unit(y1), 0.f, Shape::Line}});
}

void sCurve(Points& points, double x0, double y0, double x1, double y1, double bend) {
    if (x1 < x0) { std::swap(x0, x1); std::swap(y0, y1); bend = -bend; }
    const auto b = static_cast<float>(std::clamp(bend, -1.0, 1.0));
    const double xm = .5 * (x0 + x1), ym = .5 * (y0 + y1);
    place(points, x0, x1, {{unit(x0), unit(y0), b, Shape::Bend}, {unit(xm), unit(ym), -b, Shape::Bend},
                           {unit(x1), unit(y1), 0.f, Shape::Line}});
}

void steps(Points& points, double x0, double x1, int count, double y0, double y1) {
    if (count < 1) return;
    const auto [lo, hi] = ordered(x0, x1);
    erase(points, lo, hi);
    const double width = (hi - lo) / count;
    for (int i = 0; i < count; ++i) {
        const double y = count == 1 ? y0 : y0 + (y1 - y0) * i / (count - 1);
        points.push_back({unit(lo + width * i), unit(y), 0.f, Shape::Hold});
    }
    sortPoints(points);
}

void ramps(Points& points, double x0, double x1, int count, double y0, double y1) {
    if (count < 1) return;
    const auto [lo, hi] = ordered(x0, x1);
    erase(points, lo, hi);
    const double width = (hi - lo) / count;
    // Each ramp's end and the next ramp's start share one x (the same
    // expression), in that order: a hard step back.
    for (int i = 0; i < count; ++i) {
        points.push_back({unit(lo + width * i), unit(y0), 0.f, Shape::Line});
        points.push_back({unit(i + 1 == count ? hi : lo + width * (i + 1)), unit(y1), 0.f, Shape::Line});
    }
    sortPoints(points);
}

void corners(Points& points, double x0, double x1, Corner corner) {
    const auto [lo, hi] = ordered(x0, x1);
    const float bend = corner == Corner::Hard ? -1.f : corner == Corner::Soft ? 1.f : 0.f;
    for (auto& p : points) {
        if (!within(p, lo, hi)) continue;
        p.shape = Shape::SourceCorner;
        p.bend = bend;
    }
}

void smooth(Points& points, double x0, double x1, double amount, int passes) {
    const auto [lo, hi] = ordered(x0, x1);
    const std::size_t n = points.size();
    if (n < 3) return;
    const auto a = std::clamp(amount, 0.0, 1.0);
    for (int pass = 0; pass < passes; ++pass) {
        const Points before = points;
        for (std::size_t i = 0; i < n; ++i) {
            if (!within(before[i], lo, hi)) continue;
            const double mean = .5 * (static_cast<double>(before[(i + n - 1) % n].y) + before[(i + 1) % n].y);
            points[i].y = unit(before[i].y + a * (mean - before[i].y));
        }
    }
}

void snap(Points& points, double x0, double x1, int divisions, bool triplet, int levels) {
    if (divisions < 1) return;
    const auto [lo, hi] = ordered(x0, x1);
    const double cells = triplet ? std::round(divisions * 1.5) : divisions;
    for (auto& p : points) {
        if (!within(p, lo, hi)) continue;
        p.x = unit(std::round(p.x * cells) / cells);
        if (levels > 0) p.y = unit(std::round(p.y * levels) / levels);
    }
    sortPoints(points);
}

void randomise(Points& points, double x0, double x1, double amount, std::uint64_t seed, bool keepRhythm) {
    const auto [lo, hi] = ordered(x0, x1);
    const auto a = std::clamp(amount, 0.0, 1.0);
    Random rng{seed};
    const Points before = points;
    for (std::size_t i = 0; i < points.size(); ++i) {
        auto& p = points[i];
        if (!within(before[i], lo, hi)) continue;
        p.y = unit(p.y + a * rng.signedNext());
        const double turn = rng.signedNext();
        if (p.shape == Shape::Bend || p.shape == Shape::SourceCorner)
            p.bend = static_cast<float>(std::clamp(p.bend + 2.0 * a * turn, -1.0, 1.0));
        const double shift = rng.signedNext();
        if (keepRhythm) continue;
        // Half the gap to each neighbour: two neighbours that move toward each other meet, never cross.
        const double previous = i == 0 ? 0.0 : before[i - 1].x;
        const double next = i + 1 == points.size() ? 1.0 : before[i + 1].x;
        const double room = shift < 0 ? before[i].x - previous : next - before[i].x;
        p.x = unit(before[i].x + a * shift * .5 * room);
    }
    sortPoints(points);
}

void repeat(Points& points, int times) {
    if (times < 2) return;
    const Points one = points;
    points.clear();
    points.reserve(one.size() * static_cast<std::size_t>(times));
    for (int k = 0; k < times; ++k)
        for (auto p : one) {
            p.x = unit((k + static_cast<double>(p.x)) / times);
            points.push_back(p);
        }
    sortPoints(points);
}

void repeatSelection(Points& points, double x0, double x1, int times) {
    if (times < 2) return;
    const auto [lo, hi] = ordered(x0, x1);
    if (wholeWave(lo, hi)) {
        repeat(points, times);
        return;
    }
    sortPoints(points);
    const Run run = selection(points, lo, hi);
    if (run.last - run.first < 2) return;
    const Points q(points.begin() + static_cast<std::ptrdiff_t>(run.first),
                   points.begin() + static_cast<std::ptrdiff_t>(run.last));
    const double a = q.front().x, width = static_cast<double>(q.back().x) - a;
    if (width <= 0.0) return;
    // One copy's end and the next copy's start are both at a + width * k / times
    // (k + 1.0 and k + 0.0 are exact), so they share one x: a hard step.
    const bool joinsLevel = q.front().y == q.back().y;
    Points out;
    out.reserve(q.size() * static_cast<std::size_t>(times));
    for (int k = 0; k < times; ++k) {
        const bool lastCopy = k + 1 == times;
        for (std::size_t j = 0; j < q.size(); ++j) {
            const bool atEnd = j + 1 == q.size();
            if (atEnd && lastCopy) {
                out.push_back(q.back()); // the curve after the selection leaves it as it did
                break;
            }
            // Where the heights meet, the next copy's first point is the join.
            if (atEnd && joinsLevel) break;
            Point p = q[j];
            const double t = atEnd ? 1.0 : (static_cast<double>(p.x) - a) / width;
            p.x = unit(a + width * (static_cast<double>(k) + t) / times);
            out.push_back(p);
        }
    }
    points.erase(points.begin() + static_cast<std::ptrdiff_t>(run.first),
                 points.begin() + static_cast<std::ptrdiff_t>(run.last));
    points.insert(points.begin() + static_cast<std::ptrdiff_t>(run.first), out.begin(), out.end());
}

void flipVertical(Points& points, double x0, double x1) {
    const auto [lo, hi] = ordered(x0, x1);
    for (auto& p : points)
        if (within(p, lo, hi)) p.y = unit(1.0 - p.y);
}

double gridStep(int divisions, bool triplet) noexcept {
    if (divisions < 1) return 0.0;
    return 1.0 / (triplet ? std::round(divisions * 1.5) : static_cast<double>(divisions));
}

void flipHorizontal(Points& points, double x0, double x1) {
    const auto [lo, hi] = ordered(x0, x1);
    sortPoints(points);
    const bool whole = wholeWave(lo, hi);
    const Run run = selection(points, lo, hi);
    const std::size_t m = run.last - run.first, n = points.size();
    if (m == 0) return;
    if (m == 1) {
        if (whole) points[run.first].x = unit(1.0 - points[run.first].x);
        return;
    }
    const Points q(points.begin() + static_cast<std::ptrdiff_t>(run.first),
                   points.begin() + static_cast<std::ptrdiff_t>(run.last));
    // x' = mirror - x: the cycle's middle for the whole wave, else the middle of the selected points.
    const double mirror = whole ? 1.0 : static_cast<double>(q.front().x) + q.back().x;

    // A mirrored segment: where it starts, the point that starts it, and the
    // height it arrives at.
    struct Mirrored {
        Point start;
        double to;
    };
    const auto mirrored = [&](std::size_t j) {
        const Point& from = q[j];
        const Point& end = q[(j + 1) % m];
        const double startHeight = from.shape == Shape::Hold ? from.y : end.y;
        Mirrored s{{unit(mirror - end.x), unit(startHeight), from.bend, from.shape}, from.y};
        if (end.shape == Shape::SourceCorner) {
            // A rounded corner is a point's own: it stays a corner at its new place.
            s.start.y = end.y;
            s.start.shape = Shape::SourceCorner;
            s.start.bend = end.bend;
        } else if (from.shape == Shape::SourceCorner) {
            // A line that ends at a rounded corner joins the corner's spline.
            s.start.shape = Shape::Line;
            s.start.bend = 0.f;
        } else if (from.shape == Shape::Bend) {
            s.start.bend = -from.bend; // a slow start becomes a slow end
        }
        return s;
    };
    // The segments in the order they now play: the whole wave's last one is the
    // one that turns the cycle.
    std::vector<std::size_t> order;
    for (std::size_t j = m - 1; j-- > 0;) order.push_back(j);
    if (whole) order.push_back(m - 1);

    bool held = false;
    double arriving = 0.0;
    if (whole) {
        const auto last = mirrored(order.back());
        held = last.start.shape == Shape::Hold;
        arriving = last.to;
    } else {
        // The curve before the selection arrives at its first point as it did.
        held = points[(run.first + n - 1) % n].shape == Shape::Hold;
        arriving = q.front().y;
    }
    Points out;
    out.reserve(2 * m + 2);
    const auto arrive = [&](float x, double height) {
        if (!held && unit(arriving) != unit(height)) out.push_back({x, unit(arriving), 0.f, Shape::Line});
    };
    for (const auto j : order) {
        const auto s = mirrored(j);
        arrive(s.start.x, s.start.y);
        out.push_back(s.start);
        held = s.start.shape == Shape::Hold;
        arriving = s.to;
    }
    if (!whole) {
        // The curve after the selection leaves its last point as it did.
        const Point& leave = q.back();
        arrive(leave.x, leave.y);
        out.push_back(leave);
    }
    points.erase(points.begin() + static_cast<std::ptrdiff_t>(run.first),
                 points.begin() + static_cast<std::ptrdiff_t>(run.last));
    points.insert(points.begin() + static_cast<std::ptrdiff_t>(run.first), out.begin(), out.end());
}

void nudge(Points& points, double x0, double x1, double dx) {
    const auto [lo, hi] = ordered(x0, x1);
    if (!wholeWave(lo, hi)) {
        moveSelection(points, lo, hi, dx, 0.0);
        return;
    }
    const double turn = dx - std::floor(dx);
    if (points.empty() || turn <= 0.0 || turn >= 1.0) return;
    sortPoints(points);
    // A point at the cycle's end is where it starts, before the points there.
    const auto ends = std::stable_partition(points.begin(), points.end(), [](const Point& p) { return p.x >= 1.f; });
    for (auto it = points.begin(); it != ends; ++it) it->x = 0.f;
    const auto wraps = std::find_if(points.begin(), points.end(),
                                    [turn](const Point& p) { return static_cast<double>(p.x) + turn >= 1.0; });
    for (auto it = points.begin(); it != points.end(); ++it) {
        const double x = static_cast<double>(it->x) + turn;
        it->x = unit(it < wraps ? x : x - 1.0);
    }
    std::rotate(points.begin(), wraps, points.end());
}

void moveSelection(Points& points, double x0, double x1, double dx, double dy) {
    const auto [lo, hi] = ordered(x0, x1);
    sortPoints(points);
    const Run run = selection(points, lo, hi);
    if (run.first == run.last) return;
    const auto [left, right] = room(points, run);
    const double d = std::clamp(dx, left - points[run.first].x, right - points[run.last - 1].x);
    for (std::size_t i = run.first; i < run.last; ++i) {
        points[i].x = unit(points[i].x + d);
        points[i].y = unit(points[i].y + dy);
    }
}

void scaleSelection(Points& points, double x0, double x1, double sx, double sy, double anchorX, double anchorY) {
    const auto [lo, hi] = ordered(x0, x1);
    sortPoints(points);
    const Run run = selection(points, lo, hi);
    const auto [left, right] = room(points, run);
    const double kx = std::max(0.0, sx), ky = std::max(0.0, sy);
    for (std::size_t i = run.first; i < run.last; ++i) {
        auto& p = points[i];
        p.x = unit(std::clamp(anchorX + kx * (p.x - anchorX), left, right));
        p.y = unit(anchorY + ky * (p.y - anchorY));
    }
}

void skewSelection(Points& points, double x0, double x1, double amount) {
    const auto [lo, hi] = ordered(x0, x1);
    sortPoints(points);
    const Run run = selection(points, lo, hi);
    if (run.first == run.last) return;
    const double a = points[run.first].x, width = points[run.last - 1].x - a;
    for (std::size_t i = run.first; i < run.last; ++i) {
        const double t = width > 0.0 ? (points[i].x - a) / width : .5;
        points[i].y = unit(points[i].y + amount * (t - .5));
    }
}

void shiftVertical(Points& points, double x0, double x1, double amount) {
    const auto [lo, hi] = ordered(x0, x1);
    const double a = std::clamp(amount, -1.0, 1.0);
    for (auto& p : points)
        if (within(p, lo, hi)) p.y = unit(p.y + a);
}

void matchHeight(Points& points, const Points& reference) {
    if (points.empty() || reference.empty()) return;
    const auto heights = [](const Points& list) {
        const auto [lowest, highest] = std::minmax_element(list.begin(), list.end(),
                                                           [](const Point& a, const Point& b) { return a.y < b.y; });
        return std::pair{static_cast<double>(lowest->y), static_cast<double>(highest->y)};
    };
    const auto [low, high] = heights(points);
    const auto [targetLow, targetHigh] = heights(reference);
    for (auto& p : points)
        p.y = unit(high > low ? targetLow + (p.y - low) * (targetHigh - targetLow) / (high - low)
                              : .5 * (targetLow + targetHigh));
}

Clip copyRange(const Points& points, double x0, double x1) {
    const auto [lo, hi] = ordered(x0, x1);
    Points sorted = points;
    sortPoints(sorted);
    Clip clip;
    const double width = hi - lo;
    for (auto p : sorted) {
        if (!within(p, lo, hi)) continue;
        p.x = width > 0.0 ? unit((p.x - lo) / width) : 0.f;
        clip.points.push_back(p);
    }
    return clip;
}

void pasteRange(Points& points, const Clip& clip, double x0, double x1, double heightScale, double heightOffset) {
    const auto [lo, hi] = ordered(x0, x1);
    erase(points, lo, hi);
    for (auto p : clip.points) {
        p.x = unit(lo + (hi - lo) * p.x);
        p.y = unit(heightOffset + heightScale * p.y);
        points.push_back(p);
    }
    sortPoints(points);
}

double heightAt(const Points& points, double x) {
    auto bank = std::make_unique<Bank>();
    std::array<int, 2 * Bank::slots> words{};
    if (!replaceCurve(words, 0, points)) return 0.0;
    for (std::size_t i = 0; i < words.size(); ++i)
        if (words[i] != 0) bank->set(Bank::firstId + static_cast<int>(i), static_cast<float>(words[i]));
    bank->prepareBlock();
    const double part = x - std::floor(x);
    const auto phase = part < 1.0 ? static_cast<std::uint64_t>(part * 0x1p64) : 0;
    return Bank::at(bank->view(0), phase);
}

bool replaceCurve(std::span<int> words, int curve, std::span<const Point> points) noexcept {
    if (curve < 0 || curve >= Bank::curves || words.size() != 2 * static_cast<std::size_t>(Bank::slots)) return false;
    std::size_t available = 0;
    for (std::size_t slot = 0; slot < static_cast<std::size_t>(Bank::slots); ++slot)
        if (!usedByOther(words[2 * slot], curve)) ++available;
    if (points.size() > available) return false;
    for (std::size_t slot = 0; slot < static_cast<std::size_t>(Bank::slots); ++slot) {
        if (Bank::curveOf(words[2 * slot]) == curve) words[2 * slot] = words[2 * slot + 1] = 0;
    }
    std::size_t slot = 0;
    for (const auto& p : points) {
        while (usedByOther(words[2 * slot], curve) || Bank::curveOf(words[2 * slot]) == curve) ++slot;
        words[2 * slot] = Bank::address(curve, p);
        words[2 * slot + 1] = Bank::value(p);
        ++slot;
    }
    return true;
}

Points readCurve(std::span<const int> words, int curve) {
    std::vector<std::pair<int, Point>> found;
    for (std::size_t slot = 0; 2 * slot + 1 < words.size(); ++slot)
        if (Bank::curveOf(words[2 * slot]) == curve)
            found.emplace_back(static_cast<int>(slot), Bank::unpack(words[2 * slot], words[2 * slot + 1]));
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return std::tuple(a.second.x, a.first) < std::tuple(b.second.x, b.first);
    });
    Points result;
    result.reserve(found.size());
    for (const auto& [slot, point] : found) result.push_back(point);
    return result;
}

} // namespace adi::dsp::shaper_draw
