// SPDX-License-Identifier: GPL-3.0-or-later
// The free curve's drawing operations as plain functions, the shapes held
// ready and switched by notes, and restart by note with tempo sync.
// Built to the manual, not yet measured against the model.
#include "adi/dsp/adi_shaper.hpp"
#include "adi/dsp/adi_shaper_draw.hpp"
#include <array>
#include <cmath>
#include <cstdio>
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
    poolWords();
    drawnCurveIsHeard();
    emptyPoolChangesNothing();
    heldShapesSwitchByNote();
    restartByNote();
    syncIsBlockSizeFree();
    if (failures) std::fprintf(stderr, "%d failed\n", failures);
    return failures ? 1 : 0;
}
