// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/ui/midi_tools.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace adi;
using namespace adi::ui::midi_tools;
constexpr auto beat = textproj::kPPQ;
int checks = 0;
void check(bool ok, const char* reason) {
    ++checks;
    if (!ok) throw std::runtime_error(reason);
}

void tools() {
    test::TempDirectory temp{"midi_tools", "preview"};
    StoreError error{};
    auto store = Store::createEmpty(temp.path() / "preview.adi", error);
    check(store != nullptr, "SC-243 project");
    store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Notes',0);"
                     "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(1,1,'midi',0,5765760,23063040)");
    const auto read = [&] { return engine::readClipDetails(*store, 1, true, true).clip.value(); };
    auto clip = read();
    Euclidean pattern;
    const auto opened = preview(*store, clip, generate(clip, pattern, {}, beat));
    check(opened.image && opened.image->notes.size() == 32, "SC-243: four voices play eight notes apiece");
    for (int v = 0; v < 4; ++v) {
        const auto& part = pattern.voices[static_cast<std::size_t>(v)];
        check(part.key == 39 - v, "SC-243: voices open at D#1, D1, C#1 and C1");
        for (int step = 0; step < 16; ++step) {
            check(hit(pattern, v, step) == (step % 2 == 0), "SC-243: all rings strike the same odd-numbered steps");
            if (step % 2) continue;
            bool found = false;
            for (const auto& n : opened.image->notes)
                if (n.key == part.key && n.startTicks == step * (beat / 4))
                    found = n.velocity == 100 && n.durationTicks == beat / 4;
            check(found, "SC-243: a sixteenth at velocity 100 on each hit");
        }
    }
    Euclidean dense;
    dense.steps = 6;
    dense.density = 16;
    const auto crowded = preview(*store, clip, generate(clip, dense, {}, beat));
    check(crowded.image && crowded.image->notes.size() == 64, "SC-243: Density 16 on six steps fills all four voices");
    Euclidean ten;
    ten.steps = 10;
    ten.density = 3;
    const auto sparse = preview(*store, clip, generate(clip, ten, {}, beat));
    check(sparse.image && sparse.image->notes.size() == 20, "SC-243: ten steps and Density 3 yield five hits per voice");
    for (int v = 0; v < 4; ++v) {
        for (int step = 0; step < 16; ++step) {
            const auto hasHit = [&](const auto& image) {
                for (const auto& n : image->notes)
                    if (n.key == 39 - v && n.startTicks == step * (beat / 4))
                        return n.velocity == 100 && n.durationTicks == beat / 4;
                return false;
            };
            check(hasHit(crowded.image), "SC-243: every sixteenth plays on every voice at 6/16");
            const bool expected = step == 0 || step == 3 || step == 6 || step == 10 || step == 13;
            check(hit(ten, v, step) == expected && hasHit(sparse.image) == expected,
                  "SC-243: both the ring and the notes repeat hits 1, 4, 7, 11, 14 at 10/3");
        }
    }
    Euclidean triplets;
    triplets.division = 24;
    const auto triplet = preview(*store, clip, generate(clip, triplets, {}, beat));
    check(triplet.image && triplet.image->notes.front().durationTicks == beat / 6,
          "SC-243: a sixteenth triplet lasts one sixth of a beat");
    for (auto& voice : pattern.voices) voice.on = false;
    check(generate(clip, pattern, {}, beat).ops.empty(), "disabled voices are silent");
    pattern.voices[0] = {true, 60, 88, 0};
    auto previewed = preview(*store, clip, generate(clip, pattern, {}, beat));
    check(previewed.diff.ok, previewed.diff.error.c_str());
    check(previewed.image && previewed.image->notes.size() == 8 && previewed.image->notes.back().startTicks == 7 * beat / 2,
          "8 pulses over 16 steps fill a bar");
    check(read().notes.empty() && !History(*store).head(), "preview rolled back stream creation and wrote no history");
    check(notes::commitDiff(*store, previewed.diff).ok && History(*store).nextUndo()->opCount == 1, "one applyDiff creates a stream");
    clip = read();
    const auto head = History(*store).head();
    Shaper shaper;
    shaper.points = {{0., 0.}, {1., 1.}};
    shaper.low = 20;
    shaper.high = 100;
    shaper.loops = 2;
    shaper.division = 0;
    shaper.rotate = 1;
    const auto transform = [&](const std::vector<std::uint64_t>& selected, Selection span = {}) {
        return preview(*store, clip, shape(clip, shaper, selected, span, beat / 2));
    };
    const auto shaped = transform({});
    check(shaped.image && shaped.image->notes[0].velocity == 80 && shaped.image->notes[1].velocity == 20 &&
          shaped.image->notes[5].velocity == 20, "Loop and Rotate wrap the envelope by one grid division");
    shaper.low = shaper.high = 77;
    const auto limited = transform({clip.notes[2].id});
    check(limited.image && limited.image->notes[2].velocity == 77 && limited.image->notes[0].velocity == 88,
          "select just one note and repreview from the original");
    const auto both = transform({clip.notes[0].id}, std::pair{beat, 2 * beat});
    check(both.image && both.image->notes[0].velocity == 77 && both.image->notes[1].velocity == 88 &&
          both.image->notes[2].velocity == 88,
          "SC-774: an explicit note selection limits Velocity Shaper inside a wider time selection");
    const auto timed = transform({}, std::pair{beat, 2 * beat});
    check(timed.image && timed.image->notes[0].velocity == 77 && timed.image->notes[2].velocity == 88,
          "time selection uses clip source time and an exclusive end");
    check(History(*store).head() == head && read().notes[2].velocity == 88, "previews leave the song untouched");
    check(notes::commitDiff(*store, limited.diff).ok && !notes::commitDiff(*store, shaped.diff).ok,
          "a stale preview cannot overwrite a later edit");
    check(History(*store).undo().ok && read().notes[2].velocity == 88 &&
          History(*store).redo().ok && read().notes[2].velocity == 77, "Undo and Redo retain exact note values");
    clip = read();
    pattern.voices[0].velocity = 46;
    pattern.voices[1] = {true, 65, 50, 1};
    pattern.steps = 4;
    pattern.density = 2;
    const auto mixed = preview(*store, clip, generate(clip, pattern, std::pair{beat, 2 * beat}, beat));
    check(mixed.image && mixed.image->notes.size() == 10 && mixed.image->notes[0].velocity == 46 &&
          mixed.image->notes[1].key == 65 && mixed.image->notes[1].startTicks == beat / 4 &&
          mixed.image->notes[3].key == 65 && mixed.image->notes[3].startTicks == 3 * beat / 4 &&
          mixed.image->notes[4].velocity == 77, "replace collisions only and rotate both hits of the second voice");
    clip.scale.local = true;
    clip.scale.mask = 2741;
    check(nextKey(clip, 60, 1) == 62 && nextKey(clip, 60, -1) == 59, "move in scale degrees");
    clip.loopEnabled = true;
    clip.loopStartTicks = beat;
    clip.loopLengthTicks = beat * 2;
    const auto looped = preview(*store, clip, generate(clip, pattern, {}, beat));
    check(looped.image && looped.image->notes.size() == 12 && looped.image->notes[0].velocity == 88,
          "repeat in the loop and leave the lead-in alone");
}
} // namespace

int main() {
    try { tools(); }
    catch (const std::exception& ex) { std::printf("FAIL %d: %s\n", checks, ex.what()); return 1; }
    std::printf("PASS %d MIDI Tool checks\n", checks);
    return 0;
}
