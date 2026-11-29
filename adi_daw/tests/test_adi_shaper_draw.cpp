// SPDX-License-Identifier: GPL-3.0-or-later
// The free curve's drawing operations as plain functions, the shapes held
// ready and switched by notes, and restart by note with tempo sync.
// Built to the manual, not yet measured against the model.
#include "adi/dsp/adi_shaper.hpp"
#include "adi/dsp/adi_shaper_draw.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <tuple>
#include <vector>

namespace {
using Shaper = adi::dsp::AdiShaper;
using Stage = Shaper::Stage;
using Band = Shaper::Band;
using Bank = adi::dsp::AdiShaperWaveBank;
namespace draw = adi::dsp::shaper_draw;
using draw::Points;
using draw::Shape;

int failures = 0;
void check(bool ok, const char* label) {
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", label);
    }
}
bool near(double a, double b, double tolerance = 2e-3) { return std::abs(a - b) <= tolerance; }

void lineArcAndS() {
    Points p;
    draw::line(p, .25, .2, .75, .8);
    check(p.size() == 2 && near(draw::heightAt(p, .5), .5) && near(draw::heightAt(p, .25), .2),
          "a line runs straight between its ends");
    check(near(draw::heightAt(p, 0.), .5), "after its end the curve runs on to the next point around the cycle");
    draw::line(p, .4, 1., .6, 0.);
    check(p.size() == 4 && near(draw::heightAt(p, .5), .5) && near(draw::heightAt(p, .4), 1.),
          "a line replaces only the points between its ends");

    Points a;
    draw::arc(a, 0., 0., .5, 1., 1.);
    check(near(draw::heightAt(a, .25), .25), "a positive bend starts slowly");
    draw::arc(a, 0., 0., .5, 1., -1.);
    check(near(draw::heightAt(a, .25), .75), "a negative bend starts quickly");
    draw::arc(a, .5, 1., 0., 0., 1.);
    check(near(draw::heightAt(a, .25), .75), "an arc drawn right to left keeps the bow it was drawn with");

    Points s;
    draw::sCurve(s, 0., 0., .5, 1., 1.);
    check(s.size() == 3 && near(draw::heightAt(s, .125), .125) && near(draw::heightAt(s, .25), .5)
              && near(draw::heightAt(s, .375), .875),
          "an S-curve turns once, halfway");
}

void stepsAndRamps() {
    Points p;
    draw::steps(p, 0., 1., 4, 0., .75);
    check(p.size() == 4 && near(draw::heightAt(p, .3), .25) && near(draw::heightAt(p, .55), .5)
              && near(draw::heightAt(p, .9), .75),
          "steps hold evenly spaced levels");
    check(near(draw::heightAt(p, .2499), 0.) && near(draw::heightAt(p, .2502), .25), "steps change at once");

    Points r;
    draw::ramps(r, 0., 1., 2, 0., 1.);
    check(r.size() == 4 && near(draw::heightAt(r, .25), .5) && near(draw::heightAt(r, .75), .5),
          "ramps rise across each part");
    check(draw::heightAt(r, .499) > .95 && draw::heightAt(r, .502) < .05, "each ramp ends in a hard step back");
}

void cornersAndSmoothing() {
    Points p{{0.f, 0.f, 0.f, Shape::Line}, {.5f, 1.f, 0.f, Shape::Line}};
    check(near(draw::heightAt(p, .5), 1.), "a straight peak reaches its point");
    draw::corners(p, 0., 1., draw::Corner::Soft);
    check(p[0].shape == Shape::SourceCorner && draw::heightAt(p, .5) < .9 && draw::heightAt(p, .5) > .5,
          "soft corners round the peak below its point");
    const double soft = draw::heightAt(p, .5);
    draw::corners(p, 0., 1., draw::Corner::Medium);
    const double medium = draw::heightAt(p, .5);
    draw::corners(p, 0., 1., draw::Corner::Hard);
    check(soft < medium && near(draw::heightAt(p, .5), 1.), "medium rounds less; hard passes through the point");

    Points z{{0.f, 0.f, 0.f, Shape::Hold}, {.25f, 1.f, 0.f, Shape::Hold}, {.5f, 0.f, 0.f, Shape::Hold},
             {.75f, 1.f, 0.f, Shape::Hold}};
    draw::smooth(z, 0., 1., .5);
    bool flat = true;
    for (const auto& q : z) flat = flat && near(q.y, .5, 1e-6);
    check(flat, "smoothing moves each height toward its neighbours' mean");
    Points y{{0.f, 0.f, 0.f, Shape::Hold}, {.25f, 1.f, 0.f, Shape::Hold}, {.5f, 0.f, 0.f, Shape::Hold}};
    draw::smooth(y, .2, .3, 1.);
    check(near(y[0].y, 0., 1e-6) && near(y[1].y, 0., 1e-6) && near(y[2].y, 0., 1e-6),
          "smoothing touches only the points in range");
}

void snapping() {
    Points p{{.26f, .3f, 0.f, Shape::Line}, {.49f, .6f, 0.f, Shape::Line}, {.9f, .1f, 0.f, Shape::Line}};
    Points q = p;
    draw::snap(p, 0., .5, 4);
    check(near(p[0].x, .25, 1e-6) && near(p[1].x, .5, 1e-6) && near(p[2].x, .9, 1e-6) && near(p[0].y, .3, 1e-6),
          "snapping moves points in range to the grid and keeps their heights");
    draw::snap(q, 0., 1., 4, true, 4);
    check(near(q[0].x, 1. / 3., 1e-6) && near(q[1].x, .5, 1e-6) && near(q[0].y, .25, 1e-6) && near(q[1].y, .5, 1e-6),
          "a triplet grid and height steps");
}

void randomising() {
    Points base;
    for (int i = 0; i < 16; ++i)
        base.push_back({static_cast<float>(i) / 16.f, .5f, 0.f, i % 2 ? Shape::Bend : Shape::Line});
    Points a = base, b = base, c = base, d = base;
    draw::randomise(a, 0., 1., .3, 42, false);
    draw::randomise(b, 0., 1., .3, 42, false);
    draw::randomise(c, 0., 1., .3, 43, false);
    draw::randomise(d, 0., 1., .3, 42, true);
    bool same = true, differs = false, ordered = true, bounded = true, rhythm = true;
    for (std::size_t i = 0; i < base.size(); ++i) {
        same = same && a[i].x == b[i].x && a[i].y == b[i].y && a[i].bend == b[i].bend;
        differs = differs || a[i].y != c[i].y;
        if (i > 0) ordered = ordered && a[i - 1].x <= a[i].x;
        bounded = bounded && std::abs(a[i].y - .5f) <= .3f + 1e-6f && a[i].bend >= -1.f && a[i].bend <= 1.f;
        rhythm = rhythm && d[i].x == base[i].x;
    }
    check(same && differs, "the same seed gives the same result; another seed another");
    check(ordered && bounded, "randomised points stay in order and within the amount");
    check(rhythm, "keeping the rhythm leaves every position");
    Points e = base;
    draw::randomise(e, .5, 1., 1., 7, true);
    bool outside = true;
    for (std::size_t i = 0; i < 8; ++i) outside = outside && e[i].y == .5f;
    check(outside, "randomising touches only the points in range");
}

void repeatAndFlip() {
    Points p{{0.f, 0.f, 0.f, Shape::Line}, {.5f, 1.f, 0.f, Shape::Line}};
    Points twice = p;
    draw::repeat(twice, 2);
    check(twice.size() == 4 && near(draw::heightAt(twice, .125), draw::heightAt(p, .25))
              && near(draw::heightAt(twice, .625), draw::heightAt(p, .25)),
          "double time plays the curve twice in one cycle");
    Points three = p;
    draw::repeat(three, 3);
    check(three.size() == 6 && near(draw::heightAt(three, 1. / 6.), 1.), "triple time");
    draw::flipVertical(p, 0., 1.);
    check(near(p[0].y, 1., 1e-6) && near(p[1].y, 0., 1e-6), "flipping turns heights over");
}

// A curve with a line, two bends and a held step. Samples (i + .5) / 97 come
// no nearer than 1/400 of a cycle to any of its points or their mirrors.
Points mixedCurve() {
    return {{0.f, .1f, 0.f, Shape::Line}, {.2f, .9f, .7f, Shape::Bend}, {.45f, .3f, 0.f, Shape::Hold},
            {.6f, .8f, 0.f, Shape::Line}, {.8f, .5f, -.4f, Shape::Bend}};
}
double sampleAt(int i) { return (i + .5) / 97.; }
// Does `edited` play at x what `original` plays at where(x), over the samples in (a, b)?
template <class Where>
bool playsAs(const Points& edited, const Points& original, double a, double b, Where where, double tolerance = 2e-3) {
    bool ok = true;
    for (int i = 0; i < 97; ++i) {
        const double x = sampleAt(i);
        if (x <= a || x >= b) continue;
        ok = ok && near(draw::heightAt(edited, x), draw::heightAt(original, where(x)), tolerance);
    }
    return ok;
}

void horizontalFlip() {
    const Points p = mixedCurve();
    Points f = p;
    draw::flipHorizontal(f, 0., 1.);
    check(playsAs(f, p, 0., 1., [](double x) { return 1. - x; }), "the whole wave flips left to right");
    check(f.size() == p.size() + 1, "a held step gains one point where it must end");
    draw::flipHorizontal(f, 0., 1.);
    check(playsAs(f, p, 0., 1., [](double x) { return x; }), "flipping twice plays the wave as it was");

    Points s;
    draw::steps(s, 0., 1., 4, 0., .75);
    draw::flipHorizontal(s, .2, 1.);
    check(near(draw::heightAt(s, .1), 0.) && near(draw::heightAt(s, .3), .5) && near(draw::heightAt(s, .6), .25)
              && near(draw::heightAt(s, .9), .75),
          "a selection of steps mirrors about its own points; the steps outside stay");

    const Points l{{0.f, 0.f, 0.f, Shape::Line}, {.25f, 1.f, 0.f, Shape::Line}, {.5f, 0.f, 0.f, Shape::Line},
                   {.75f, .5f, 0.f, Shape::Line}};
    Points g = l;
    draw::flipHorizontal(g, .2, .8);
    check(playsAs(g, l, .25, .75, [](double x) { return 1. - x; }), "the selected lines mirror exactly");
    check(playsAs(g, l, 0., .25, [](double x) { return x; }) && playsAs(g, l, .75, 1., [](double x) { return x; }),
          "the curve outside the selection plays as before");

    Points c{{0.f, .2f, 1.f, Shape::SourceCorner}, {.3f, .9f, 1.f, Shape::SourceCorner},
             {.55f, .4f, 1.f, Shape::SourceCorner}, {.7f, .6f, 1.f, Shape::SourceCorner}};
    const Points c0 = c;
    draw::flipHorizontal(c, 0., 1.);
    bool corners = c.size() == c0.size();
    for (const auto& q : c) corners = corners && q.shape == Shape::SourceCorner && q.bend == 1.f;
    check(corners && playsAs(c, c0, 0., 1., [](double x) { return 1. - x; }, .05),
          "rounded corners keep their weights, and the spline about them mirrors");

    Points one{{.3f, .6f, 0.f, Shape::Line}};
    draw::flipHorizontal(one, 0., 1.);
    check(near(one[0].x, .7, 1e-6) && near(one[0].y, .6, 1e-6), "one point flips to its mirror");
}

// Row 118, the selection form: double and triple time on the selected points.
void repeatingASelection() {
    // Where, in the original, a point x of the selection [a, b] played `times` times sounds from.
    const auto within = [](double a, double b, int times) {
        return [a, b, times](double x) {
            const double u = (x - a) / (b - a) * times;
            return a + (u - std::floor(u)) * (b - a);
        };
    };
    const auto unmoved = [](double x) { return x; };

    // A bend, a held step and the step out of it: the points at .2, .45 and .6.
    const Points p = mixedCurve();
    Points d = p;
    draw::repeatSelection(d, .15, .65, 2);
    check(d.size() == p.size() + 3, "double time on three points adds a copy of them");
    check(playsAs(d, p, .2, .6, within(.2, .6, 2)), "double time plays the selected part twice across it");
    check(playsAs(d, p, 0., .2, unmoved) && playsAs(d, p, .6, 1., unmoved), "the curve outside the selection plays as before");

    // Lines, the points at .25, .5 and .75; their ends differ, so each copy joins the next with a hard step.
    const Points l{{0.f, 0.f, 0.f, Shape::Line}, {.25f, 1.f, 0.f, Shape::Line}, {.5f, 0.f, 0.f, Shape::Line},
                   {.75f, .5f, 0.f, Shape::Line}};
    Points t = l;
    draw::repeatSelection(t, .2, .9, 3);
    check(t.size() == 10, "triple time on three points: three copies of three");
    check(playsAs(t, l, .25, .75, within(.25, .75, 3)), "triple time plays the selected part three times");
    check(playsAs(t, l, 0., .25, unmoved) && playsAs(t, l, .75, 1., unmoved), "and leaves the rest");
    const double join = .25 + .5 / 3.;
    check(draw::heightAt(t, join - .001) < .5 && near(draw::heightAt(t, join + 1e-4), 1., .01),
          "a hard step where one copy ends and the next starts");

    // Equal heights at the selection's ends: one copy runs into the next with no extra point.
    const Points v{{0.f, 0.f, 0.f, Shape::Line}, {.25f, 0.f, 0.f, Shape::Line}, {.5f, 1.f, 0.f, Shape::Line},
                   {.75f, 0.f, 0.f, Shape::Line}};
    Points e = v;
    draw::repeatSelection(e, .25, .75, 2);
    check(e.size() == 6 && near(draw::heightAt(e, .375), 1.) && near(draw::heightAt(e, .5), 0.)
              && near(draw::heightAt(e, .625), 1.) && near(draw::heightAt(e, .875), 0.),
          "a selection that starts and ends at one height repeats as one smooth run");

    // The whole wave is `repeat`; one point, no point or once change nothing.
    Points w = p, r = p;
    draw::repeatSelection(w, 0., 1., 2);
    draw::repeat(r, 2);
    bool whole = w.size() == r.size();
    for (std::size_t i = 0; whole && i < w.size(); ++i)
        whole = w[i].x == r[i].x && w[i].y == r[i].y && w[i].shape == r[i].shape;
    check(whole, "a selection of the whole wave is double time on the wave");
    Points o = p;
    draw::repeatSelection(o, .4, .5, 3);
    draw::repeatSelection(o, .9, .95, 2);
    draw::repeatSelection(o, .1, .9, 1);
    bool unchanged = o.size() == p.size();
    for (std::size_t i = 0; unchanged && i < o.size(); ++i) unchanged = o[i].x == p[i].x && o[i].y == p[i].y;
    check(unchanged, "one point, no point, or once: nothing changes");
}

void nudging() {
    check(draw::gridStep(4) == .25 && near(draw::gridStep(4, true), 1. / 6., 1e-12) && draw::gridStep(0) == 0.,
          "grid steps");
    const Points p = mixedCurve();
    for (const double dx : {300 * draw::fineStep, 2000 * draw::fineStep, -1500 * draw::fineStep}) {
        Points n = p;
        draw::nudge(n, 0., 1., dx);
        check(n.size() == p.size() && playsAs(n, p, 0., 1., [dx](double x) { return x - dx; }),
              "the whole wave turns around the cycle by the nudge");
    }
    Points g = p;
    draw::nudge(g, 0., 1., draw::gridStep(16));
    check(playsAs(g, p, 0., 1., [](double x) { return x - 1. / 16.; }, 4e-3), "a grid-step nudge");

    Points r;
    draw::ramps(r, 0., 1., 2, 0., 1.);
    draw::nudge(r, 0., 1., .25);
    check(draw::heightAt(r, .249) > .95 && draw::heightAt(r, .252) < .05 && near(draw::heightAt(r, .35), .2)
              && near(draw::heightAt(r, .2), .9),
          "the hard step at the cycle's turn stays a hard step after the nudge");

    Points s;
    draw::steps(s, 0., 1., 4, 0., .75);
    draw::nudge(s, .2, .3, .1);
    check(near(draw::heightAt(s, .3), 0.) && near(draw::heightAt(s, .4), .25), "a nudged selection moves");
    draw::nudge(s, .3, .4, .5);
    check(s.size() == 4 && near(s[1].x, .5, 1e-6) && s[1].y == .25f && near(draw::heightAt(s, .6), .5),
          "a nudged selection stops at the next point and never passes it");
    draw::nudge(s, .7, .8, .5);
    check(near(s[3].x, 1., 1e-6), "nor past the cycle's end");
}

void movingScalingSkewing() {
    Points s;
    draw::steps(s, 0., 1., 4, 0., .75);
    draw::moveSelection(s, .4, .6, 0., .2);
    check(near(s[2].y, .7, 1e-6) && near(s[2].x, .5, 1e-6), "moving raises the selection");
    draw::moveSelection(s, .4, .6, 0., .5);
    check(s[2].y == 1.f, "and stops it at the top");

    Points a;
    draw::steps(a, 0., 1., 4, 0., .75);
    Points b = a;
    draw::scaleSelection(a, .2, .8, .5, 2., .5, .5);
    check(near(a[1].x, .375, 1e-6) && near(a[2].x, .5, 1e-6) && near(a[3].x, .625, 1e-6) && near(a[1].y, 0., 1e-6)
              && near(a[2].y, .5, 1e-6) && near(a[3].y, 1., 1e-6) && near(a[0].x, 0., 1e-6),
          "scaling about an anchor");
    draw::scaleSelection(b, .2, .6, 3., 1., .5, .5);
    check(near(b[1].x, 0., 1e-6) && near(b[2].x, .5, 1e-6) && near(b[3].x, .75, 1e-6),
          "a scaled selection stays between the points beside it");

    Points k;
    draw::steps(k, 0., 1., 4, 0., .75);
    draw::skewSelection(k, .2, .8, .4);
    check(near(k[1].y, .05, 1e-6) && near(k[2].y, .5, 1e-6) && near(k[3].y, .95, 1e-6) && k[0].y == 0.f,
          "skewing leans the selection's heights across it");
}

void shiftingAndMatching() {
    const Points p{{0.f, .2f, 0.f, Shape::Line}, {.5f, .6f, .5f, Shape::Bend}};
    Points up = p;
    draw::shiftVertical(up, 0., 1., .3);
    check(near(draw::heightAt(up, .25), draw::heightAt(p, .25) + .3, 1e-4)
              && near(draw::heightAt(up, .8), draw::heightAt(p, .8) + .3, 1e-4),
          "the whole curve shifts up and keeps its shape");
    draw::shiftVertical(up, 0., 1., .2);
    check(up[0].y == .7f && up[1].y == 1.f, "a point that meets the top stays there");

    Points loaded{{0.f, .4f, 0.f, Shape::Line}, {.5f, .6f, 0.f, Shape::Line}, {.75f, .5f, 0.f, Shape::Line}};
    const Points shape{{0.f, 0.f, 0.f, Shape::Line}, {.5f, 1.f, 0.f, Shape::Line}};
    draw::matchHeight(loaded, shape);
    check(near(loaded[0].y, 0., 1e-6) && near(loaded[1].y, 1., 1e-6) && near(loaded[2].y, .5, 1e-6),
          "a loaded wave is height-matched to the current shape");
    Points flat{{0.f, .3f, 0.f, Shape::Hold}};
    draw::matchHeight(flat, Points{{0.f, .2f, 0.f, Shape::Line}, {.5f, .8f, 0.f, Shape::Line}});
    check(near(flat[0].y, .5, 1e-6), "a flat wave takes the middle of the range");
}

void copyAndPaste() {
    // From one band's curve to another stage's, through the pool's words.
    std::array<int, 2 * Bank::slots> words{};
    const Points p = mixedCurve();
    check(draw::replaceCurve(words, 3, p), "the source curve");
    const auto clip = draw::copyRange(draw::readCurve(words, 3), 0., 1.);
    Points pasted;
    draw::pasteRange(pasted, clip, 0., 1.);
    check(draw::replaceCurve(words, 40, pasted) && playsAs(draw::readCurve(words, 40), p, 0., 1., [](double x) { return x; }),
          "a whole wave copied to another curve plays the same");
    Points scaled;
    draw::pasteRange(scaled, clip, 0., 1., .5, .25);
    bool heights = true;
    for (int i = 0; i < 97; ++i)
        heights = heights && near(draw::heightAt(scaled, sampleAt(i)), .25 + .5 * draw::heightAt(p, sampleAt(i)));
    check(heights, "a paste can scale the heights");

    // A part pasted into a wider place is stretched to fill it.
    const auto part = draw::copyRange(p, .2, .45);
    Points other{{0.f, 0.f, 0.f, Shape::Line}, {.6f, .5f, 0.f, Shape::Line}};
    draw::pasteRange(other, part, .5, 1.);
    bool stretched = part.points.size() == 2 && other.size() == 3;
    for (int k = 0; k < 10; ++k) {
        const double t = (k + .5) / 10.;
        stretched = stretched && near(draw::heightAt(other, .5 + .5 * t), draw::heightAt(p, .2 + .25 * t));
    }
    check(stretched, "a copied part fills the place it is pasted into, and the points there make way");
}

void poolWords() {
    std::array<int, 2 * Bank::slots> words{};
    Points other;
    for (int i = 0; i < Bank::slots - 2; ++i)
        other.push_back({static_cast<float>(i) / Bank::slots, .5f, 0.f, Shape::Line});
    check(draw::replaceCurve(words, 5, other), "a curve takes 510 of the 512 slots");
    const auto before = words;
    Points three{{0.f, 0.f, 0.f, Shape::Line}, {.5f, 1.f, 0.f, Shape::Line}, {.75f, .5f, 0.f, Shape::Line}};
    check(!draw::replaceCurve(words, 7, three) && words == before, "no room: the words stay as they were");
    Points ramp;
    draw::ramps(ramp, 0., 1., 1, 0., 1.);
    check(draw::replaceCurve(words, 7, ramp), "two points fit in the two free slots");
    other.resize(100);
    check(draw::replaceCurve(words, 5, other), "a curve's own slots are released when it is replaced");
    check(draw::replaceCurve(words, 7, three), "freed slots serve another curve");
    const auto back = draw::readCurve(words, 7);
    bool round = back.size() == three.size();
    for (std::size_t i = 0; round && i < back.size(); ++i)
        round = near(back[i].x, three[i].x, 1e-3) && near(back[i].y, three[i].y, 1e-4) && back[i].shape == three[i].shape;
    check(round && draw::readCurve(words, 5).size() == 100, "the words read back in playing order");
    Points jump{{.5f, 1.f, 0.f, Shape::Line}, {.5f, 0.f, 0.f, Shape::Line}};
    check(draw::replaceCurve(words, 9, jump) && draw::readCurve(words, 9)[0].y == 1.f,
          "two points at one x keep their order in the pool");
}

std::array<float, 2> processOne(Shaper& rack, float l, float r) {
    std::array<float, 1> inL{l}, inR{r}, outL{}, outR{};
    rack.process(inL.data(), inR.data(), outL.data(), outR.data(), 1);
    return {outL[0], outR[0]};
}

void writeCurve(Shaper& rack, int curve, const Points& points) {
    std::array<int, 2 * Bank::slots> words{};
    const auto current = rack.waveWords();
    std::copy(current.begin(), current.end(), words.begin());
    if (!draw::replaceCurve(words, curve, points)) return;
    for (std::size_t i = 0; i < words.size(); ++i)
        if (words[i] != current[i])
            rack.set(static_cast<Shaper::Param>(Shaper::WaveFirst + static_cast<int>(i)), static_cast<float>(words[i]));
}

void drawnCurveIsHeard() {
    auto rack = std::make_unique<Shaper>();
    rack->prepare(48000);
    Points p;
    draw::ramps(p, 0., 1., 4, .2, 1.);
    writeCurve(*rack, Shaper::waveCurve(Stage::Volume, Band::Mid), p);
    bool heard = true;
    for (int i = 0; i < 8; ++i) {
        const double x = (i + .5) / 8.;
        rack->sync(4. * x, false); // a four-quarter cycle
        const auto out = processOne(*rack, 1.f, .5f);
        heard = heard && near(out[0], draw::heightAt(p, x), 1e-4) && near(out[1], .5 * draw::heightAt(p, x), 1e-4);
    }
    check(heard, "Volume plays the drawn ramps");

    // A flat drawn curve sounds as the same flat eight points: Pan reads its
    // heights as -1..1 (the top is full left), Width as 0..2.
    for (const auto& [stage, height, percent] : {std::tuple{Stage::Pan, .85f, 70.f}, std::tuple{Stage::Width, .75f, 150.f}}) {
        auto drawn = std::make_unique<Shaper>(), legacy = std::make_unique<Shaper>();
        drawn->prepare(48000);
        legacy->prepare(48000);
        writeCurve(*drawn, Shaper::waveCurve(stage, Band::Mid), Points{{0.f, height, 0.f, Shape::Hold}});
        for (int n = 0; n < 8; ++n)
            legacy->set(Shaper::bandParam(stage, Band::Mid, static_cast<Shaper::BandControl>(Shaper::Point1 + n)), percent);
        if (stage == Stage::Pan) {
            // Level panning only: a held eight-point tap reads whole samples of delay.
            drawn->set(Shaper::PanMidDelayBlend, 0.f);
            legacy->set(Shaper::PanMidDelayBlend, 0.f);
        }
        drawn->sync(0., false);
        legacy->sync(0., false);
        bool equal = true;
        for (int i = 0; i < 256; ++i) {
            const float l = static_cast<float>(i % 7) * .1f, r = -.05f * static_cast<float>(i % 5);
            const auto a = processOne(*drawn, l, r), b = processOne(*legacy, l, r);
            equal = equal && near(a[0], b[0], 1e-4) && near(a[1], b[1], 1e-4);
        }
        check(equal, stage == Stage::Pan ? "Pan reads the drawn curve as the eight points" : "Width reads the drawn curve as the eight points");
    }
}

// Every stage on, then a pool edit that leaves no point: the curves are
// rebuilt and every band is updated again, and not one sample may change.
void emptyPoolChangesNothing() {
    auto edited = std::make_unique<Shaper>(), plain = std::make_unique<Shaper>();
    for (auto* rack : {edited.get(), plain.get()}) {
        rack->prepare(48000);
        rack->tempo(128);
        for (const auto on : {Shaper::FilterOn, Shaper::SweepOn, Shaper::DriveOn, Shaper::CrushOn, Shaper::TimeOn,
                              Shaper::NoiseOn, Shaper::ReverbOn})
            rack->set(on, 1);
        rack->set(Shaper::bandParam(Stage::Pan, Band::Mid, Shaper::Point3), 60);
        rack->set(Shaper::bandParam(Stage::Volume, Band::Mid, Shaper::Point5), 40);
        rack->sync(3.25, true);
    }
    const auto touch = [&] {
        const Points one{{.3f, .7f, 0.f, Shape::Line}};
        writeCurve(*edited, Shaper::waveCurve(Stage::Filter, Band::Mid, 1), one);
        writeCurve(*edited, Shaper::waveCurve(Stage::Filter, Band::Mid, 1), Points{});
    };
    touch();
    std::uint32_t seed = 12345;
    bool equal = true;
    for (int b = 0; b < 32; ++b) {
        if (b == 9) touch();
        std::array<float, 128> l{}, r{};
        for (std::size_t i = 0; i < l.size(); ++i) {
            seed = seed * 1664525u + 1013904223u;
            l[i] = static_cast<float>(seed >> 8) * 0x1p-24f - .5f;
            r[i] = -.5f * l[i];
        }
        auto l2 = l, r2 = r;
        edited->process(l.data(), r.data(), l.data(), r.data(), l.size());
        plain->process(l2.data(), r2.data(), l2.data(), r2.data(), l2.size());
        equal = equal && l == l2 && r == r2;
    }
    check(equal && draw::readCurve(edited->waveWords(), 0).empty(), "a pool edit that leaves no point changes no sample");
}

// Clear Tails with a drawn return: a point at zero clears the tail though no
// sample lands on it, at any block size; a positive lowest point keeps it.
void drawnReturnClearsTails() {
    constexpr int frames = 145000;
    std::vector<float> input(frames), left(frames), right(frames);
    std::uint32_t rng = 13;
    for (auto& sample : input) {
        rng = rng * 1664525U + 1013904223U;
        sample = static_cast<float>(rng >> 8) * 0x1p-24f - .5f;
    }
    const auto render = [&](int blockSize, double bpm, float lowest, bool clear) {
        auto rack = std::make_unique<Shaper>();
        rack->prepare(48000);
        rack->tempo(bpm);
        rack->set(Shaper::ReverbOn, 1.f);
        rack->set(Shaper::modParam(Stage::Reverb, Band::Mid, Shaper::ModMix), 50.f);
        rack->set(Shaper::reverbParam(Band::Mid, Shaper::RoomClearTails), clear ? 1.f : 0.f);
        // A V: down to its lowest point at a third of the cycle, up again to the top at two thirds.
        writeCurve(*rack, Shaper::waveCurve(Stage::Reverb, Band::Mid, 1),
                   Points{{0.f, .5f, 0.f, Shape::Line}, {1.f / 3.f, lowest, 0.f, Shape::Line},
                          {2.f / 3.f, 1.f, 0.f, Shape::Line}});
        for (int pos = 0; pos < frames; pos += blockSize) {
            const auto count = static_cast<std::size_t>(std::min(blockSize, frames - pos));
            rack->sync(pos * bpm / (60. * 48000.));
            rack->process(input.data() + pos, input.data() + pos, left.data() + pos, right.data() + pos, count);
        }
        return left;
    };
    const auto rms = [](const std::vector<float>& a, const std::vector<float>& b) {
        double sum = 0;
        for (std::size_t i = 96000; i < a.size(); ++i) {
            const double d = static_cast<double>(a[i]) - b[i];
            sum += d * d;
        }
        return std::sqrt(sum / static_cast<double>(a.size() - 96000));
    };
    bool independent = true, cleared = true;
    for (const double bpm : {120., 119.73}) {
        const auto smaller = render(256, bpm, 0.f, true);
        const auto larger = render(2048, bpm, 0.f, true);
        const auto retained = render(256, bpm, 0.f, false);
        independent = independent && rms(smaller, larger) < 2e-7;
        cleared = cleared && rms(smaller, retained) > 1e-4;
    }
    check(independent, "a drawn zero clears the tail at the same frame at any block size");
    check(cleared, "a drawn zero between two samples clears the tail");
    check(render(256, 120., 1e-4f, true) == render(256, 120., 1e-4f, false), "a positive lowest point keeps the tail");
}

// Crush: a drawn hold curve whose points share one height is as flat as eight
// equal points, and takes the same flat capture (at the top it passes every frame).
// Only the top is compared: the flat capture differs from the moving one only
// there, and a lower drawn height is kept in 16 bits (0.5 plays as 0.5000076),
// which moves the hold clock and so the held frames; eight points keep 0.5.
void drawnFlatHoldIsFlat() {
    bool equal = true;
    for (const float height : {1.f}) {
        auto drawn = std::make_unique<Shaper>(), legacy = std::make_unique<Shaper>();
        for (auto* rack : {drawn.get(), legacy.get()}) {
            rack->prepare(48000);
            rack->set(Shaper::CrushOn, 1.f);
            for (int n = 0; n < 8; ++n)
                rack->set(Shaper::modParam(Stage::Crush, Band::Mid, static_cast<Shaper::ModControl>(Shaper::Primary1 + n)),
                          60.f);
            rack->sync(0., false);
        }
        for (int n = 0; n < 8; ++n)
            legacy->set(Shaper::modParam(Stage::Crush, Band::Mid, static_cast<Shaper::ModControl>(Shaper::Secondary1 + n)),
                        100.f * height);
        writeCurve(*drawn, Shaper::waveCurve(Stage::Crush, Band::Mid, 1),
                   Points{{0.f, height, 0.f, Shape::Line}, {.5f, height, 0.f, Shape::Hold}});
        std::uint32_t seed = 7;
        bool reported = false;
        for (int b = 0; b < 16; ++b) {
            std::array<float, 128> l{}, r{};
            for (std::size_t i = 0; i < l.size(); ++i) {
                seed = seed * 1664525u + 1013904223u;
                l[i] = static_cast<float>(seed >> 8) * 0x1p-24f - .5f;
                r[i] = .25f * l[i];
            }
            auto l2 = l, r2 = r;
            drawn->process(l.data(), r.data(), l.data(), r.data(), l.size());
            legacy->process(l2.data(), r2.data(), l2.data(), r2.data(), l2.size());
            for (std::size_t i = 0; i < l.size(); ++i) {
                const bool match = near(l[i], l2[i], 1e-6) && near(r[i], r2[i], 1e-6);
                if (!match && !reported)
                    std::fprintf(stderr, "flat hold %.2f: block %d frame %zu drawn %.9g %.9g, eight points %.9g %.9g\n",
                                 static_cast<double>(height), b, i, static_cast<double>(l[i]), static_cast<double>(r[i]),
                                 static_cast<double>(l2[i]), static_cast<double>(r2[i]));
                reported = reported || !match;
                equal = equal && match;
            }
        }
    }
    check(equal, "a flat drawn hold sounds as eight equal points");
}

void heldShapesSwitchByNote() {
    auto rack = std::make_unique<Shaper>();
    rack->prepare(48000);
    rack->sync(0., false);
    const int curve = Shaper::waveCurve(Stage::Volume, Band::Mid);
    const Points quiet{{0.f, .25f, 0.f, Shape::Hold}}, loud{{0.f, .75f, 0.f, Shape::Hold}};
    check(rack->storeWave(0, curve, quiet) && rack->storeWave(1, curve, loud), "two shapes held ready");
    check(!rack->storeWave(9, curve, quiet) && !rack->storeWave(0, Bank::curves, quiet), "nine slots, real curves only");
    check(processOne(*rack, 1.f, 1.f)[0] == 1.f, "holding a shape changes nothing heard");
    rack->noteOn(61, 100); // C#: still off
    check(processOne(*rack, 1.f, 1.f)[0] == 1.f, "notes switch nothing until wave notes are on");
    rack->useWaveNotes(true);
    rack->noteOn(61, 100);
    check(near(processOne(*rack, 1.f, 1.f)[0], .25, 1e-4), "C# switches slot 1 onto its curve");
    rack->noteOn(62 + 12, 90);
    check(near(processOne(*rack, 1.f, 1.f)[0], .75, 1e-4), "D in any octave switches slot 2");
    rack->noteOn(60, 90);
    rack->noteOn(70, 90);
    rack->noteOn(63, 90); // slot 3 is empty
    check(near(processOne(*rack, 1.f, 1.f)[0], .75, 1e-4), "C, A# and an empty slot leave the shape");
    check(draw::readCurve(rack->waveWords(), curve).size() == 1, "the playing words hold the recalled shape");
    rack->clearWave(1);
    check(!rack->recallWave(1) && rack->recallWave(0), "a cleared slot recalls nothing");
}

// Width is stateless, so two racks can be compared sample for sample.
std::unique_ptr<Shaper> widthRack(bool hertz) {
    auto rack = std::make_unique<Shaper>();
    rack->prepare(48000);
    rack->tempo(120);
    for (int n = 0; n < 8; ++n)
        rack->set(Shaper::bandParam(Stage::Width, Band::Mid, static_cast<Shaper::BandControl>(Shaper::Point1 + n)),
                  25.f * static_cast<float>(n));
    rack->set(Shaper::bandParam(Stage::Width, Band::Mid, Shaper::Curve), 1);
    rack->set(Shaper::bandParam(Stage::Width, Band::Mid, Shaper::Clock), hertz ? 1.f : 0.f);
    rack->set(Shaper::bandParam(Stage::Width, Band::Mid, Shaper::Rate), 3.f);
    return rack;
}

std::vector<float> block(Shaper& rack, std::size_t frames) {
    std::vector<float> l(frames, 1.f), r(frames, 0.f);
    rack.process(l.data(), r.data(), l.data(), r.data(), frames);
    l.insert(l.end(), r.begin(), r.end());
    return l;
}

bool same(const std::vector<float>& a, const std::vector<float>& b, float tolerance) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::abs(a[i] - b[i]) > tolerance) return false;
    return true;
}

void restartByNote() {
    constexpr double perBlock = 64. * 120. / (60. * 48000.); // quarter notes in 64 frames
    auto noted = widthRack(false), fresh = widthRack(false), plain = widthRack(false);
    noted->useNotes(Stage::Width, Band::Mid, true);
    noted->sync(1., true);
    plain->sync(1., true);
    check(same(block(*noted, 64), block(*plain, 64), 0.f), "no note: a band taking notes plays as before");
    noted->noteOn(60, 100);
    fresh->sync(0., true);
    check(same(block(*noted, 64), block(*fresh, 64), 1e-6f), "a note restarts the contour");
    bool locked = true;
    for (int k = 1; k < 40; ++k) {
        noted->sync(1. + perBlock * (k + 1), true);
        fresh->sync(perBlock * k, true);
        locked = locked && same(block(*noted, 64), block(*fresh, 64), 1e-5f);
    }
    check(locked, "after the note the contour stays locked to the song from the note");
    noted->useNotes(Stage::Width, Band::Mid, false);
    plain->sync(1. + perBlock * 41, true);
    noted->sync(1. + perBlock * 41, true);
    check(same(block(*noted, 64), block(*plain, 64), 0.f), "taking notes off returns the band to the song's grid");

    auto hz = widthRack(true), hzFresh = widthRack(true);
    hz->useNotes(Stage::Width, Band::Mid, true);
    for (int k = 0; k < 10; ++k) (void)block(*hz, 64);
    hz->noteOn(10, 1);
    check(same(block(*hz, 64), block(*hzFresh, 64), 0.f), "a free-running band restarts from the cycle's start");
}

// The note's grid holds through what a song does: a loop jump back past the
// note or far ahead, a stopped transport that starts again, and a note that
// lands inside a host block (the host splits the block there).
void noteGridHolds() {
    constexpr double perFrame = 120. / (60. * 48000.); // quarter notes in one frame
    auto noted = widthRack(false), fresh = widthRack(false);
    noted->useNotes(Stage::Width, Band::Mid, true);
    noted->sync(1., true);
    noted->noteOn(60, 100);
    (void)block(*noted, 64);
    bool jumps = true;
    for (const double to : {.25, 0., 37., 2.5}) {
        // From the note at 1.0 the song is `to - 1` quarter notes on, the same
        // expression a fresh rack reads.
        noted->sync(to, true);
        fresh->sync(to - 1., true);
        jumps = jumps && same(block(*noted, 64), block(*fresh, 64), 0.f);
    }
    check(jumps, "a loop jump, back past the note or far ahead, keeps the note's grid");

    auto stopped = widthRack(false), still = widthRack(false);
    stopped->useNotes(Stage::Width, Band::Mid, true);
    stopped->sync(5., false);
    still->sync(0., false);
    stopped->noteOn(60, 100);
    bool idle = true;
    for (int k = 0; k < 3; ++k) idle = idle && same(block(*stopped, 64), block(*still, 64), 0.f);
    stopped->sync(5.5, true);
    still->sync(.5, true);
    check(idle && same(block(*stopped, 256), block(*still, 256), 0.f),
          "a note while the song is stopped restarts the contour, and its grid holds when the song starts");

    auto split = widthRack(false), plain = widthRack(false), restarted = widthRack(false);
    split->useNotes(Stage::Width, Band::Mid, true);
    split->sync(2., true);
    plain->sync(2., true);
    const bool before = same(block(*split, 100), block(*plain, 100), 0.f);
    split->noteOn(60, 100); // at frame 100 of a 256-frame host block
    restarted->sync(0., true);
    const bool from = same(block(*split, 156), block(*restarted, 156), 1e-6f);
    split->sync(2. + 256. * perFrame, true);
    restarted->sync(156. * perFrame, true);
    check(before && from && same(block(*split, 256), block(*restarted, 256), 1e-5f),
          "a note inside a host block restarts at its own frame and the next block keeps it");
}

void syncIsBlockSizeFree() {
    // One long call and 64-frame calls, each told the exact song position.
    constexpr double perBlock = 64. * 120. / (60. * 48000.);
    auto whole = widthRack(false), parts = widthRack(false);
    whole->sync(2.5, true);
    const auto one = block(*whole, 4096);
    std::vector<float> l, r;
    for (int k = 0; k < 64; ++k) {
        parts->sync(2.5 + perBlock * k, true);
        const auto b = block(*parts, 64);
        l.insert(l.end(), b.begin(), b.begin() + 64);
        r.insert(r.end(), b.begin() + 64, b.end());
    }
    l.insert(l.end(), r.begin(), r.end());
    check(same(one, l, 1e-5f), "a synced contour does not depend on the block size");
    whole->tempo(90);
    parts->tempo(90);
    whole->sync(2.5 + perBlock * 64, true);
    parts->sync(2.5 + perBlock * 64, true);
    check(same(block(*whole, 256), block(*parts, 256), 0.f), "a tempo change keeps both on the song position");
}

} // namespace

int main() {
    lineArcAndS();
    stepsAndRamps();
    cornersAndSmoothing();
    snapping();
    randomising();
    repeatAndFlip();
    horizontalFlip();
    repeatingASelection();
    nudging();
    movingScalingSkewing();
    shiftingAndMatching();
    copyAndPaste();
    poolWords();
    drawnCurveIsHeard();
    emptyPoolChangesNothing();
    drawnReturnClearsTails();
    drawnFlatHoldIsFlat();
    heldShapesSwitchByNote();
    restartByNote();
    noteGridHolds();
    syncIsBlockSizeFree();
    if (failures) std::fprintf(stderr, "%d failed\n", failures);
    return failures ? 1 : 0;
}
