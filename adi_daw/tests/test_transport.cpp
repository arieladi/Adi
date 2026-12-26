// SPDX-License-Identifier: GPL-3.0-or-later
//
// Transport (transport.hpp): the playhead every clip reader, strip, device and
// scope tap reads. Each answer is checked against a model that walks the
// timeline one sample at a time, so the closed-form wrap arithmetic in
// sampleAt and contiguousFrames is tested by something that cannot share its
// mistakes. Case ideas came from the drone's test-ideas pass; its expected
// values were wrong in three of eight cases, so every value here is derived
// from the model, not from that report.
#include "adi/engine/transport.hpp"
#include "adi/engine/snapshot.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

namespace {
using adi::engine::Transport;

int checks = 0, failures = 0;
void check(bool ok, const std::string& name) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL %s\n", name.c_str()); }
}

// The slow truth: where the playhead is after `steps` samples, walked one at a
// time. A position at or past Loop End cannot encounter that boundary again.
struct Model {
    std::int64_t position = 0, begin = 0, end = 0;
    bool looping = false;

    std::int64_t at(std::int64_t steps) const {
        std::int64_t p = position;
        for (std::int64_t i = 0; i < std::max<std::int64_t>(0, steps); ++i) {
            ++p;
            if (looping && p == end) p = begin;
        }
        return p;
    }
};

Transport make(const Model& m) {
    Transport t;
    t.locate(m.position);
    t.loop(m.begin, m.end, m.looping);
    return t;
}

void basics() {
    Transport t;
    check(t.position() == 0 && !t.playing(), "a new transport is stopped at 0");
    const auto r0 = t.revision();
    t.locate(-1);
    check(t.position() == 0, "locate clamps a negative sample to 0");
    t.locate(42);
    check(t.position() == 42 && t.revision() == r0 + 2, "locate sets the position and bumps the revision");
    const auto r1 = t.revision();
    t.play(false);
    check(t.revision() == r1, "play(false) while stopped changes nothing");
    t.play(true);
    check(t.playing() && t.revision() == r1 + 1, "play(true) starts and bumps the revision once");
}

void loopShapes() {
    Transport t;
    t.loop(50, 20, true);
    check(t.sampleAt(40) == 40, "end before begin is not a loop: the playhead runs straight through");
    t.loop(100, 100, true);
    check(t.sampleAt(150) == 150, "an empty loop is not a loop");
    t.loop(-5, 10, true);
    check(t.sampleAt(10) == 0, "a negative loop start clamps to 0, so the loop is 0..10");
    t.loop(0, 100, false);
    check(t.sampleAt(150) == 150, "a disabled loop does not wrap");
}

void pastTheEnd() {
    Transport t;
    t.locate(150);
    t.loop(0, 100, true);
    check(t.sampleAt(0) == 150, "SC-445: locating past Loop End keeps the chosen position");
    check(t.sampleAt(50) == 200, "SC-445: after Loop End, the offset advances linearly");
    check(t.contiguousFrames(0, 80) == 80, "SC-445: a block past Loop End stays contiguous");
    t.locate(100);
    check(t.sampleAt(1) == 101, "SC-445: a locate exactly at Loop End also continues forward");
}

void stoppedAndEmptyAdvance() {
    Transport t;
    t.locate(10);
    t.advance(64);
    check(t.position() == 10, "advance does nothing while stopped");
    t.play();
    t.advance(0);
    t.advance(-5);
    check(t.position() == 10, "advance by zero or a negative count does nothing");
    t.advance(64);
    check(t.position() == 74, "advance moves a playing transport");
}

void saturation() {
    Transport t;
    const auto max = std::numeric_limits<std::int64_t>::max();
    t.locate(max - 5);
    check(t.sampleAt(100) == max, "a position near the end of time saturates instead of overflowing");
    check(t.sampleAt(-7) == max - 5, "a negative offset is read as 0");
}

void boundedPlayback() {
    Transport t;
    t.loop(30, 60, true);
    t.locate(80);
    t.setPlaybackEnd(103);
    t.play();
    check(!t.looping() && t.sampleAt(0) == 80 && t.playbackRemaining() == 23,
          "SC-373: selection starts on the linear timeline with the loop enabled");
    t.retimeLoop(40, 70, true);
    t.advance(19);
    check(t.position() == 99 && t.playing() && t.playbackRemaining() == 4,
          "SC-373: retiming the loop preserves the selection run");
    t.advance(16);
    check(!t.playing() && t.position() == 103 && !t.looping() && t.loopBegin() == 40 && t.loopEnd() == 70,
          "SC-373: a straddling block stops at the end and retains the authored brace");
    t.locate(82);
    t.setPlaybackEnd(90);
    t.play();
    t.locate(45);
    t.advance(30);
    check(t.playing() && t.position() == 45 && t.playbackRemaining() == 0,
          "SC-373: an explicit seek cancels the selection end and resumes the normal loop");
}

// Every combination in a small box, against the walking model: begin 0..12,
// end 0..16, position 0..40, offsets and counts 0..40. Both sides of every
// boundary (at the loop end, one before, one after, far past) are inside it.
void againstTheModel() {
    long mismatches = 0, cases = 0;
    for (std::int64_t begin = 0; begin <= 12; ++begin)
        for (std::int64_t end = 0; end <= 16; ++end)
            for (int looping = 0; looping <= 1; ++looping)
                for (std::int64_t position = 0; position <= 40; ++position) {
                    Model m{position, begin, end, looping == 1 && end > begin};
                    const Transport t = make(Model{position, begin, end, looping == 1});
                    for (std::int64_t off = 0; off <= 40; off += 3) {
                        ++cases;
                        if (t.sampleAt(off) != m.at(off)) ++mismatches;
                        for (std::int64_t count = 0; count <= 40; count += 7) {
                            const std::int64_t got = t.contiguousFrames(off, count);
                            // contiguousFrames promises frames up to (not including) the wrap.
                            const std::int64_t want =
                                m.looping && m.position < end ? std::min(count, end - m.at(off)) : count;
                            if (got != want) ++mismatches;
                        }
                    }
                }
    check(mismatches == 0, "sampleAt and contiguousFrames agree with the walking model (" +
                               std::to_string(cases) + " cases, " + std::to_string(mismatches) +
                               " mismatches)");
}

// advance is sampleAt applied to the playhead: many small advances must land
// where one big one does, whatever the block sizes, loop or not.
void advanceComposes() {
    bool same = true;
    for (int looping = 0; looping <= 1; ++looping)
        for (std::int64_t start : {0, 7, 29, 95}) {
            Transport a, b;
            for (Transport* t : {&a, &b}) {
                t->locate(start);
                t->loop(10, 37, looping == 1);
                t->play();
            }
            std::int64_t total = 0;
            for (std::int32_t block : {1, 3, 64, 5, 17, 32, 2, 11}) {
                a.advance(block);
                total += block;
            }
            b.advance(static_cast<std::int32_t>(total));
            same = same && a.position() == b.position();
        }
    check(same, "advancing in blocks of any size lands where one advance does");
}
void authoredRamps() {
    using adi::engine::TempoMap;
    constexpr auto quarter = adi::textproj::kPPQ;
    struct Reading {
        double from, to, tension;
        int shape;
        double secondsAtMiddle;
        std::array<std::int64_t, 3> samples;
    };
    // Independent 60-digit integration of d(beats)/BPM over the first two quarters.
    constexpr std::array readings{
        Reading{90, 210, -1, 2, 0.708527483061580948, {31246, 34009, 68019}},
        Reading{90, 210, 1, 2, 1.289719454397736633, {56877, 61907, 123813}},
        Reading{210, 90, -1, 2, 0.974330583277056309, {42968, 46768, 93536}},
        Reading{210, 90, 1, 2, 0.580216785583741953, {25588, 27850, 55701}},
        Reading{90, 210, 0, 1, 1.021651247531981366, {45055, 49039, 98079}},
        Reading{210, 90, 0, 1, 0.672944473242425861, {29677, 32301, 64603}},
        Reading{90, 210, 0.125, 2, 1.059740297382535925, {46735, 50868, 101735}},
    };
    constexpr std::array rates{44100.0, 48000.0, 96000.0};
    for (const auto& reading : readings) {
        TempoMap map{{{0, reading.from, reading.shape, reading.tension}, {4 * quarter, reading.to, 0}}};
        const auto middle = map.ticksToSeconds(2 * quarter);
        check(std::abs(middle - reading.secondsAtMiddle) < 1e-13, "tempo ramp has the analytic midpoint");
        for (std::size_t i = 0; i < rates.size(); ++i)
            check(std::llround(middle * rates[i]) == reading.samples[i], "tempo ramp rounds to the reference sample");
        bool invertible = true;
        for (std::int64_t offset = 0; offset <= 4 * quarter; offset += quarter / 14) {
            invertible &= map.secondsToTicks(map.ticksToSeconds(offset)) == offset;
            if (offset > 0) {
                const auto before = std::midpoint(map.ticksToSeconds(offset), map.ticksToSeconds(offset - 1));
                invertible &= map.secondsToTicks(before) == offset - 1;
            }
        }
        check(invertible, "ramp inverse preserves exact ticks and floors between ticks");

        TempoMap sliced{{{0, reading.from, reading.shape, reading.tension,
                           adi::TempoRampSpan{0, 4 * quarter, reading.from, reading.to}},
                        {2 * quarter, 173, 0}}};
        check(sliced.ticksToSeconds(2 * quarter) == middle && sliced.bpmAt(2 * quarter) == 173,
              "a private tempo step keeps the integrated ramp prefix and takes effect at its boundary");
    }
}
// SC-685: an authored Loop switch or brace edit while playing (editLoop) keeps the position, the
// revision and the stream. A delayed reader then reads exactly what was played `delay` frames ago,
// across wraps before and after the edit, and its runs end where that history jumps. History from
// before an older edit that followed a wrap is forgotten: the reader is told -1 there, never a
// sample that was not played.
void authoredLoopEdits() {
    struct Edit { std::int64_t at, begin, end; bool on; };
    struct Script { const char* name; std::int64_t begin, end; bool on; std::int64_t start; std::vector<Edit> edits; };
    const std::vector<Script> scripts{
        {"Loop switched off just after a wrap", 100, 400, true, 150, {{260, 100, 400, false}}},
        {"the brace moved just after a wrap", 100, 400, true, 150, {{260, 50, 600, true}}},
        {"the brace shortened just after a wrap", 100, 400, true, 150, {{260, 100, 300, true}}},
        {"Loop switched on, then wrapping", 0, 300, false, 200, {{40, 0, 300, true}}},
        {"two edits after wraps keep both prior eras", 100, 200, true, 100,
         {{250, 100, 300, true}, {520, 100, 300, false}}},
        {"three edits after wraps keep every prior era", 100, 180, true, 100,
         {{110, 100, 220, true}, {260, 100, 260, true}, {440, 100, 260, false}}},
        {"Loop switched off on the exact wrap boundary", 100, 205, true, 100,
         {{105, 100, 205, false}}},
        {"a quick second edit before any new wrap", 100, 400, true, 150,
         {{260, 100, 500, true}, {270, 100, 450, true}}},
    };
    for (const auto& script : scripts) {
        Transport t;
        t.loop(script.begin, script.end, script.on);
        t.locate(script.start);
        t.play();
        std::vector<std::int64_t> played; // the timeline sample at each stream frame
        std::int64_t forgotten = 0;       // stream frames before this are no longer readable
        std::int64_t lastEraStart = 0;
        bool kept = true, exact = true, runs = true;
        std::size_t next = 0;
        constexpr std::int32_t block = 7;
        while (played.size() < 1200) {
            if (next < script.edits.size() && static_cast<std::int64_t>(played.size()) >= script.edits[next].at) {
                const auto& edit = script.edits[next++];
                const auto revision = t.revision();
                const auto position = t.position();
                const auto wrapped = t.looping() && std::adjacent_find(played.begin() + lastEraStart, played.end(),
                    [](std::int64_t a, std::int64_t b) { return b != a + 1; }) != played.end();
                if (wrapped) {
                    lastEraStart = static_cast<std::int64_t>(played.size());
                }
                t.editLoop(edit.begin, edit.end, edit.on);
                kept = kept && t.revision() == revision && t.position() == position &&
                       t.streamedFrames() == static_cast<std::int64_t>(played.size());
            }
            for (std::int32_t i = 0; i < block; ++i) played.push_back(t.sampleAt(i));
            t.advance(block);
            const auto streamed = static_cast<std::int64_t>(played.size());
            for (std::int32_t delay = 1; delay <= 600 && delay <= streamed; ++delay) {
                const auto index = streamed - delay;
                const auto expected = index < forgotten ? -1 : played[static_cast<std::size_t>(index)];
                exact = exact && t.delayedSample(0, delay) == expected;
                if (index < forgotten) continue;
                const auto count = t.delayedContiguousFrames(0, delay, delay);
                const auto inputCount = t.inputContiguousFrames(0, delay, delay);
                bool linear = count > 0 && inputCount == count;
                for (std::int32_t j = 1; linear && j < count; ++j)
                    linear = played[static_cast<std::size_t>(index + j)] == expected + j;
                const bool ends = count == delay || played[static_cast<std::size_t>(index + count)] != expected + count;
                runs = runs && linear && ends;
            }
        }
        check(kept, std::string("SC-685: ") + script.name + " keeps the position, the revision and the stream");
        check(exact, std::string("SC-685: ") + script.name + " leaves every delayed sample as it was played");
        check(runs, std::string("SC-685: ") + script.name + " ends each delayed run where the played history jumps");
    }
    // Ring overflow (>16 consecutive post-wrap edits): the latest 16 eras stay exact, and
    // older eras cleanly return -1 via historyFrames() instead of fabricating unplayed samples.
    {
        Transport ring;
        ring.loop(100, 140, true);
        ring.locate(100);
        ring.play();
        std::vector<std::int64_t> played;
        std::vector<std::int64_t> eraStarts;
        for (int e = 0; e < 20; ++e) {
            for (int k = 0; k < 50; ++k) {
                played.push_back(ring.sampleAt(0));
                ring.advance(1);
            }
            eraStarts.push_back(static_cast<std::int64_t>(played.size()));
            ring.editLoop(100, 140 + (e % 3) * 10, true);
        }
        for (int k = 0; k < 20; ++k) {
            played.push_back(ring.sampleAt(0));
            ring.advance(1);
        }
        const auto streamed = static_cast<std::int64_t>(played.size());
        const auto expectedForgotten = eraStarts[20 - 16 - 1]; // 4th evicted era's end
        bool ringExact = true;
        for (std::int32_t delay = 1; delay <= streamed; ++delay) {
            const auto idx = streamed - delay;
            const auto expected = idx < expectedForgotten ? -1 : played[static_cast<std::size_t>(idx)];
            if (ring.delayedSample(0, delay) != expected) {
                ringExact = false;
                break;
            }
        }
        check(ringExact && ring.historyFrames() == streamed - expectedForgotten,
              "SC-685: ring capacity keeps 16 post-wrap loop-edit eras exact and cleanly bounds older history");
    }
    Transport stopped;
    stopped.loop(0, 100);
    const auto revision = stopped.revision();
    stopped.editLoop(0, 200);
    check(stopped.revision() != revision && stopped.loopEnd() == 200,
          "SC-685: stopped, a loop edit is the plain loop() it always was");
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    basics();
    loopShapes();
    pastTheEnd();
    stoppedAndEmptyAdvance();
    saturation();
    boundedPlayback();
    againstTheModel();
    advanceComposes();
    authoredRamps();
    authoredLoopEdits();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
