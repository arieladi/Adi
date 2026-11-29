// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/dsp/sampler.hpp"
#include "adi/ops.hpp"
#include "adi/sampler_declarations.hpp"
#include "juce/pd_declarations.hpp"
#include <functional>
#include <memory>
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "replace_operator_new.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>
using namespace adi;
namespace {
int checks = 0, failures = 0;
thread_local bool audit = false;
thread_local unsigned allocations = 0;
void check(bool b, const char *s) {
    ++checks;
    if (!b) {
        ++failures;
        std::printf("FAIL %s\n", s);
    }
}
} // namespace
void adi::test::countReplacedNew() noexcept {
    if (audit)
        ++allocations;
}
namespace {
void set(device::Sampler &d, const std::string &id, double real) {
    for (int i = 0; i < d.paramCount(); ++i) {
        const auto *p = d.paramAt(i);
        if (p->id == id)
            d.setParam(id, device::ParamValue::fromNormalized((real - p->minReal) /
                                                              (p->maxReal - p->minReal)));
    }
}
int param(device::Sampler &d, const std::string &id) {
    for (int i = 0; i < d.paramCount(); ++i)
        if (d.paramAt(i)->id == id)
            return i;
    return -1;
}
std::vector<float> render(device::Sampler &d, int block, std::span<const engine::Event> input,
                          int count = 1024 + 64) {
    d.release(); // each render starts from silence; prepare() alone is idempotent
    d.prepare(48000, block);
    std::vector<float> output(static_cast<std::size_t>(count));
    std::array<float, 4096> l{}, r{};
    float *ch[]{l.data(), r.data()};
    for (int at = 0; at < count; at += block) {
        std::array<engine::Event, 32> events{};
        int n = 0;
        for (auto e : input)
            if (e.frame >= at && e.frame < std::min(count, at + block)) {
                e.frame -= at;
                events[static_cast<std::size_t>(n++)] = e;
            }
        engine::NodeIo io{};
        io.out = ch;
        io.channels = 2;
        io.frames = std::min(block, count - at);
        io.events = {events.data(), n};
        audit = true;
        d.process(io);
        audit = false;
        std::copy_n(l.begin(), io.frames, output.begin() + at);
    }
    return output;
}
engine::Event on(int frame = 0, int key = 60, double vel = 1) {
    return {frame, engine::EventType::NoteOn, 0, static_cast<std::uint16_t>(key), 1, 0, vel};
}
// After Live's 0.1 ms attack (DEV-21): the window starts 64 frames in, one
// period of every test tone here, so a bin stays exact.
double bin(const std::vector<float> &a, int k) {
    std::complex<double> sum{};
    const std::size_t n = a.size() - 64;
    for (std::size_t i = 0; i < n; ++i)
        sum += static_cast<double>(a[i + 64]) *
               std::polar(1., -6.283185307179586 * k * static_cast<double>(i) /
                                  static_cast<double>(n));
    return 2 * std::abs(sum) / static_cast<double>(n);
}
// DEV-21: slot mode, the Sampler as a built-in instrument. 32 layers, layer i
// playing slot i+1's prepared sample, borrowed per call.
using SlotArray = std::array<device::Sampler::SlotSample, device::Sampler::kSlots>;
std::vector<float> renderSlots(device::Sampler &d, int count, std::span<const engine::Event> input,
                               const std::function<void(int, SlotArray &)> &slotsAt,
                               std::vector<float> *right = nullptr, int framesPerQuarter = 0) {
    // framesPerQuarter > 0: the song plays from bar 1 in 4/4 at the tempo that
    // makes a quarter note that many frames, and each block is told where it is.
    engine::TransportInfo transport{};
    d.release();
    d.prepare(48000, 64);
    std::vector<float> output(static_cast<std::size_t>(count));
    if (right != nullptr) {
        right->assign(static_cast<std::size_t>(count), 0.f);
    }
    std::array<float, 64> l{}, r{};
    float *ch[]{l.data(), r.data()};
    SlotArray slots{};
    for (int at = 0; at < count; at += 64) {
        slotsAt(at, slots);
        std::array<engine::Event, 32> events{};
        int n = 0;
        for (auto e : input) {
            if (e.frame >= at && e.frame < at + 64) {
                e.frame -= at;
                events[static_cast<std::size_t>(n++)] = e;
            }
        }
        engine::NodeIo io{};
        io.out = ch;
        io.channels = 2;
        io.frames = std::min(64, count - at);
        io.events = {events.data(), n};
        if (framesPerQuarter > 0) {
            const double quarters = static_cast<double>(at) / framesPerQuarter;
            transport.playing = true;
            transport.bpm = 60. * 48000 / framesPerQuarter;
            transport.bar = static_cast<std::int64_t>(std::floor(quarters / 4)) + 1;
            transport.beat = static_cast<std::int64_t>(std::floor(std::fmod(quarters, 4.))) + 1;
            transport.ticksInQuarter = std::llround(std::fmod(quarters, 1.) * 5765760.);
            io.transport = &transport;
        }
        allocations = 0;
        audit = true;
        d.processSlots(io, slots);
        audit = false;
        check(allocations == 0, "slot mode processing allocates nothing");
        std::copy_n(l.begin(), io.frames, output.begin() + at);
        if (right != nullptr) {
            std::copy_n(r.begin(), io.frames, right->begin() + at);
        }
    }
    return output;
}
void midiControllers() {
    using S = device::Sampler;
    constexpr auto cc = engine::EventType::Controller;
    constexpr auto pitch = static_cast<std::uint16_t>(ExpressionDim::Pitch);
    S d(S::slotBacked);
    set(d, "attack", .1);
    set(d, "release", 1);
    set(d, "volume", 0);
    set(d, "filter_on", 0);
    set(d, "vel_to_vol", 100);
    set(d, "lfo_on", 1);
    set(d, "lfo_shape", 1);
    set(d, "lfo_pitch", 12);
    std::vector<float> ramp(4096);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 4096.f;
    const auto prepared = device::OneShot::prepareSample(ramp, 1, 48000);
    check(prepared != nullptr, "controller test's slot sample prepares");
    const engine::Event events[]{
        {0, cc, 3, 0, 0, 1, 0},
        {16, engine::EventType::NoteExpression, 3, pitch, 0, 0, 12},
        {32, cc, 3, 0, 0, 64, 1},
        {64, engine::EventType::NoteOn, 3, 60, 1, 0, 1},
        {80, cc, 3, 0, 0, 1, 1},
        {96, engine::EventType::NoteOff, 3, 60, 1, 0, 0},
        {160, cc, 3, 0, 0, 64, 0},
    };
    const auto heard = renderSlots(d, 256, events, [&](int at, SlotArray &slots) {
        if (at >= 64)
            slots[2] = {prepared.get(), 1};
    });
    check(heard[63] == 0.f && heard[79] == 30.f / 4096 && heard[81] == 36.f / 4096,
          "a filled Sampler layer inherits pitch and modulation from when the slot was empty");
    check(heard[159] == 348.f / 4096 && heard[224] == 0.f,
          "a new Sampler layer inherits sustain and releases at pedal up");
}
void slotMode() {
    using S = device::Sampler;
    const std::vector<float> dc(65536, .5f);
    const auto sample = device::OneShot::prepareSample(dc, 1, 48000);
    const auto *prepared = sample.get();
    const auto note = std::array{on(0, 60)};
    {
        S d(S::slotBacked);
        const auto silent = renderSlots(d, 512, note, [](int, SlotArray &) {});
        check(std::all_of(silent.begin(), silent.end(), [](float v) { return v == 0; }),
              "with every slot empty the Sampler is silent");
    }
    double single = 0;
    for (const int key : {0, 60, 127}) {
        S d(S::slotBacked);
        const auto keyed = std::array{on(0, key)};
        const auto out = renderSlots(d, 512, keyed, [&](int, SlotArray &slots) { slots[2] = {prepared, 1}; });
        if (key == 60) {
            single = out[400];
        }
        check(out[100] > .1f, "a filled slot plays every key at once (keys 0, 60, 127)");
    }
    {
        S d(S::slotBacked);
        const auto out = renderSlots(d, 512, note, [&](int, SlotArray &slots) {
            slots[2] = {prepared, 1};
            slots[6] = {prepared, 2};
        });
        check(std::abs(out[400] - 2 * single) < 1e-5, "two filled slots layer: the output doubles");
    }
    {
        // Slot 7 is filled while slot 3 holds a note: slot 3 plays on, untouched.
        S d(S::slotBacked);
        const auto out = renderSlots(d, 512, note, [&](int at, SlotArray &slots) {
            slots[2] = {prepared, 1};
            if (at >= 256) {
                slots[6] = {prepared, 9};
            }
        });
        check(std::abs(out[400] - single) < 1e-6, "filling another slot does not cut a sounding one");
    }
    {
        // Slot 3 is emptied while both sound: only slot 7 remains.
        S d(S::slotBacked);
        const auto out = renderSlots(d, 512, note, [&](int at, SlotArray &slots) {
            slots[6] = {prepared, 2};
            slots[2] = at < 256 ? S::SlotSample{prepared, 1} : S::SlotSample{};
        });
        check(std::abs(out[200] - 2 * single) < 1e-5 && std::abs(out[400] - single) < 1e-6,
              "emptying a slot silences that slot only");
    }
    {
        // A zone table reshapes the slots: slot 3 keeps keys 0..59, so key 60
        // plays slot 7 alone. A zone holding samples is refused, table kept.
        S d(S::slotBacked);
        std::array<S::Zone, S::kSlots> zones{};
        zones[2].key = {0, 59, 0, 0};
        check(d.publishSlotZones(zones), "a zone table without samples publishes");
        // Each refused table would also open slot 3 to every key: were it
        // published anyway, key 60 would play both slots below.
        auto refused = zones;
        refused[2].key = {0, 127, 0, 0};
        refused[4].samples.assign(1, 1.f);
        check(!d.publishSlotZones(refused), "a zone holding samples is refused");
        refused[4].samples.clear();
        refused[4].key = {80, 20, 0, 0};
        check(!d.publishSlotZones(refused), "an invalid zone is refused");
        const auto out = renderSlots(d, 512, note, [&](int, SlotArray &slots) {
            slots[2] = {prepared, 1};
            slots[6] = {prepared, 2};
        });
        check(std::abs(out[400] - single) < 1e-6,
              "a zone's key range decides which slots a note plays, and a refused table changed nothing");
    }
    {
        S bank;
        check(!bank.publishSlotZones(std::array<S::Zone, S::kSlots>{}), "a bank-mode Sampler has no slot table");
        S slots(S::slotBacked);
        check(!slots.publishZones(std::array<S::Zone, 1>{}), "a slot-mode Sampler takes no bank");
    }
}
// SC-483: what belongs to one sample (root key, tuning, level, pan, start and
// end, and the ranges that admit a note) reaches a slot through the zone table,
// and the table is a state stream of its own. The sample is a ramp, so a frame
// of the output names the position it was read at.
std::unique_ptr<device::Sampler> plainSlots() {
    auto d = std::make_unique<device::Sampler>(device::Sampler::slotBacked);
    set(*d, "volume", 0);
    set(*d, "attack", .1);
    set(*d, "release", 1);
    set(*d, "filter_on", 0);
    set(*d, "vel_to_vol", 100);
    return d;
}
void slotZoneState() {
    using S = device::Sampler;
    using Table = std::array<S::Zone, S::kSlots>;
    std::vector<float> ramp(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 8192.f;
    }
    const auto sample = device::OneShot::prepareSample(ramp, 1, 48000);
    const auto *prepared = sample.get();
    const auto fill = [&](int, SlotArray &slots) { slots[2] = {prepared, 1}; };
    const auto heard = [&](const Table &table, int key, double velocity = 1, int count = 1024,
                           bool linearFades = false) {
        const auto d = plainSlots();
        if (linearFades) {
            set(*d, "zone_fade_power", 0);
        }
        check(d->publishSlotZones(table), "the zone table publishes");
        const auto note = std::array{on(0, key, velocity)};
        return renderSlots(*d, count, note, fill);
    };
    const auto about = [](float value, double expected) {
        return std::abs(static_cast<double>(value) - expected) < 1e-6;
    };
    {
        const Table fresh{};
        check(heard(fresh, 60)[100] == 100.f / 8192, "a fresh zone plays the sample from its start at its own pitch on C3");
        auto table = fresh;
        table[2].root = 48;
        check(heard(table, 48)[100] == 100.f / 8192 && heard(table, 60)[100] == 200.f / 8192,
              "root key: the sample plays untransposed on its root and an octave up twelve keys above");
        table = fresh;
        table[2].detune = 50;
        check(about(heard(table, 60)[1000], 1000 * std::exp2(.5 / 12) / 8192),
              "tuning: +50 cents reads the sample a quarter tone faster");
        table = fresh;
        table[2].start = table[2].loopStart = .25;   // a loop starts inside the sample
        table[2].end = .5;
        const auto trimmed = heard(table, 60, 1, 2304);
        check(trimmed[100] == 2148.f / 8192 && trimmed[2047] == 4095.f / 8192 && trimmed[2048] == 0,
              "start and end: the note begins at the start point and stops at the end point");
        table = fresh;
        table[2].gainDb = -20;
        check(about(heard(table, 60)[1000], .1 * 1000 / 8192), "level: -20 dB plays the layer at a tenth");
        table = fresh;
        table[2].pan = 1;
        check(heard(table, 60)[1000] == 0, "pan: a layer panned hard right leaves the left channel silent");
        table[2].pan = -1;
        check(about(heard(table, 60)[1000], std::sqrt(2.) * 1000 / 8192), "pan: hard left carries the layer on the left");
        table = fresh;
        table[2].key = {48, 59, 0, 0};
        check(heard(table, 60)[100] == 0 && heard(table, 59)[100] != 0, "key range: a note outside it is not played");
        table = fresh;
        table[2].velocity = {64, 127, 0, 0};
        check(heard(table, 60, .3)[100] == 0 && heard(table, 60, 1)[100] != 0, "velocity range: a soft note is not played");
        table = fresh;
        table[2].key = {40, 80, 20, 0};
        // The law is the instrument's switch (parameter 52), as Live's is; it
        // was a field of each zone before.
        check(about(heard(table, 50, 1, 1024, true)[1000], .5 * 1000 * std::exp2(-10. / 12) / 8192),
              "key fade: halfway up a linear fade the layer plays at half level");
        check(about(heard(table, 50)[1000], std::sqrt(.5) * 1000 * std::exp2(-10. / 12) / 8192),
              "key fade: halfway up a constant-power fade (the default) the layer plays at sin(45 degrees)");
        table[2].constantPower = false;
        check(about(heard(table, 50)[1000], std::sqrt(.5) * 1000 * std::exp2(-10. / 12) / 8192),
              "in slot mode a zone's own law (the bank mode's field) changes nothing");
        // SC-483, Scale: the percent of a semitone each key from the root moves.
        table = fresh;
        table[2].scale = 50;
        check(about(heard(table, 72)[1000], 1000 * std::exp2(6. / 12) / 8192) &&
                  about(heard(table, 48)[1000], 1000 * std::exp2(-6. / 12) / 8192) && heard(table, 60)[100] == 100.f / 8192,
              "Scale 50 %: an octave above the root sounds a tritone up, an octave below a tritone down, the root as it is");
        table[2].scale = 0;
        check(heard(table, 84)[100] == 100.f / 8192 && heard(table, 30)[100] == 100.f / 8192,
              "Scale 0 %: every key plays the sample at its own pitch");
        table[2].scale = 200;
        check(heard(table, 66)[100] == 200.f / 8192, "Scale 200 %: six keys up sound an octave up");
        table[2].scale = 201;
        check(!plainSlots()->publishSlotZones(table), "a Scale beyond 200 % is refused");
        // The slot table's ranges are whole numbers, as PLAN DEV-02's 4-byte zones.
        table = fresh;
        table[2].key = {40, 80, 20.5, 0};
        check(!plainSlots()->publishSlotZones(table), "a range with a fade that is not a whole number of keys is refused");
    }
    {
        // The table as state: only the shaped slots are listed, and a second
        // Sampler given the stream plays the same, sample for sample.
        const auto d = plainSlots();
        const auto empty = Payload::from_cbor(d->saveSlotZones());
        check(empty.at("version") == 1 && empty.at("zones").is_array() && empty.at("zones").empty(),
              "a Sampler nobody shaped saves an empty zone list");
        Table table{};
        table[2].root = 53;
        table[2].detune = -25;
        table[2].gainDb = -6;
        table[2].pan = -.5;
        table[2].start = table[2].loopStart = .125;
        table[2].end = .75;
        table[2].key = {36, 96, 4, 8};
        table[2].velocity = {10, 120, 5, 5};
        table[2].select = {0, 100, 0, 20};
        table[29].loop = true;
        table[29].loopStart = .5;
        table[29].crossfade = .25;
        table[29].scale = 50;
        table[29].loopEnd = .75;
        table[29].pingPong = true;
        table[29].release = 2;
        table[29].releaseLoop = .625;
        table[29].releaseFade = .5;
        check(d->publishSlotZones(table), "a shaped table publishes");
        const auto saved = d->saveSlotZones();
        const auto listed = Payload::from_cbor(saved);
        check(listed.at("zones").size() == 2 && listed.at("zones")[0].at("slot") == 3 && listed.at("zones")[1].at("slot") == 30,
              "the saved table lists the two shaped slots by number");
        const auto copy = plainSlots();
        check(copy->loadSlotZones(saved) && copy->saveSlotZones() == saved, "the saved table loads into another Sampler and saves the same");
        const auto &got = copy->slotZones()[2];
        check(got.root == 53 && got.detune == -25 && got.gainDb == -6 && got.pan == -.5 && got.start == .125 && got.end == .75 &&
                  got.key.low == 36 && got.key.high == 96 && got.key.fadeLow == 4 && got.key.fadeHigh == 8 && got.velocity.low == 10 &&
                  got.select.fadeHigh == 20 && copy->slotZones()[29].loop && copy->slotZones()[29].loopStart == .5 &&
                  copy->slotZones()[29].scale == 50 && got.scale == 100,
              "every saved field comes back");
        // The ranges are written as positions, whole numbers, as Live and PLAN
        // DEV-02 write them: low, high, where the rise ends, where the fall begins.
        const auto &slot3 = listed.at("zones")[0];
        check(slot3.at("key") == Payload::array({36, 96, 40, 88}) && slot3.at("velocity") == Payload::array({10, 120, 15, 115}) &&
                  slot3.at("select") == Payload::array({0, 100, 0, 80}) && slot3.at("key")[0].is_number_integer() &&
                  !slot3.contains("power"),
              "the stream holds each range as four whole-number positions, and no zone holds a fade law");
        const auto &loops = copy->slotZones()[29];
        check(loops.loopEnd == .75 && loops.pingPong && loops.release == 2 && loops.releaseLoop == .625 && loops.releaseFade == .5 &&
                  got.loopEnd == -1 && !got.pingPong && got.release == 0,
              "the loop end, the loop's direction and the release loop come back too");
        const auto note = std::array{on(0, 65, .8)};
        const auto expected = renderSlots(*d, 1024, note, fill);
        check(expected == renderSlots(*copy, 1024, note, fill),
              "the loaded table plays exactly as the saved one");
        // Refusals keep the table that was there.
        const auto refuse = [&](Payload bad, const char *what) {
            check(!copy->loadSlotZones(Payload::to_cbor(bad)) && copy->saveSlotZones() == saved, what);
        };
        auto bad = listed;
        bad["version"] = 2;
        refuse(bad, "an unknown version is refused");
        bad = listed;
        bad["zones"][0]["slot"] = 0;
        refuse(bad, "slot 0 is refused");
        bad["zones"][0]["slot"] = 33;
        refuse(bad, "slot 33 is refused");
        bad["zones"][0]["slot"] = 3.5;
        refuse(bad, "a fractional slot identifier is refused");
        bad["zones"][0]["slot"] = 30;
        refuse(bad, "a slot listed twice is refused");
        bad = listed;
        bad["zones"][0]["key"] = std::array{80., 20., 0., 0.};
        refuse(bad, "a range that ends before it begins is refused");
        bad = listed;
        bad["zones"][0]["root"] = "C3";
        refuse(bad, "a field of the wrong type is refused");
        bad = listed;
        bad["zones"][0]["gain"] = 30;
        refuse(bad, "a level above +24 dB is refused");
        bad = listed;
        bad["zones"][0]["key"] = std::array{36., 96., 40.5, 88.};
        refuse(bad, "a position that is not a whole number is refused");
        bad = listed;
        bad["zones"][0]["key"] = std::array{36, 96, 40};
        refuse(bad, "a range with only three positions is refused");
        bad["zones"][0]["key"] = std::array{36, 96, 40, 88, 99};
        refuse(bad, "a range with five positions is refused");
        bad = listed;
        bad["zones"][0]["key"] = std::array{36., 96., 90., 88.};
        refuse(bad, "a rise that ends after the fall begins is refused");
        bad = listed;
        bad["zones"][0]["velocity"] = std::array{10., 128., 15., 115.};
        refuse(bad, "a position above 127 is refused");
        bad = listed;
        bad["zones"][0] = 3;
        refuse(bad, "a zone that is not an object is refused");
        const std::vector<std::uint8_t> garbage{1, 2, 3};
        check(!copy->loadSlotZones(garbage) && !copy->loadSlotZones({}) && copy->saveSlotZones() == saved,
              "bytes that are not a table are refused");
        check(renderSlots(*copy, 1024, note, fill) == expected,
              "refused edits leave the playing table unchanged");
        // A zone that names only some fields takes a fresh zone's for the rest.
        const Payload partial = {{"version", 1}, {"zones", Payload::array({Payload{{"slot", 5}, {"root", 72}}})}};
        check(copy->loadSlotZones(Payload::to_cbor(partial)) && copy->slotZones()[4].root == 72 && copy->slotZones()[4].end == 1 &&
                  copy->slotZones()[4].key.high == 127 && copy->slotZones()[2].root == 60,
              "a zone that names only its root is a fresh zone with that root, and the unlisted slots are fresh");
        // A field a newer build wrote, in a zone or in the table, survives a
        // load and a save here (the zone model spec, 3.4 item 3); the fields
        // this build knows are written over it.
        auto newer = listed;
        newer["zones"][0]["future"] = "kept";
        newer["zones"][0]["root"] = 50;
        newer["later"] = Payload::array({1, 2});
        newer["zones"].push_back(Payload{{"slot", 9}, {"only", true}});
        const auto keeper = plainSlots();
        check(keeper->loadSlotZones(Payload::to_cbor(newer)) && keeper->slotZones()[2].root == 50 &&
                  keeper->slotZones()[8].root == 60,
              "a table with fields this build does not know loads");
        const auto resaved = Payload::from_cbor(keeper->saveSlotZones());
        // Saved in slot order: 3, 9, 30. Slot 9 is written whole, its fresh fields beside its newer one.
        check(resaved.at("zones").size() == 3 && resaved.at("zones")[0] == newer.at("zones")[0] &&
                  resaved.at("zones")[1].at("slot") == 9 && resaved.at("zones")[1].at("only") == true &&
                  resaved.at("zones")[1].at("root") == 60 && resaved.at("zones")[2] == newer.at("zones")[1] &&
                  resaved.at("later") == newer.at("later") && resaved.at("version") == 1,
              "fields a newer build wrote survive a load and a save, a slot that holds only such a field too");
        auto edited = keeper->slotZones();
        edited[2].root = 52;
        const bool republished = keeper->publishSlotZones(edited);
        const auto after = Payload::from_cbor(keeper->saveSlotZones());
        check(republished && after.at("zones")[0].at("root") == 52 && after.at("zones")[0].at("future").get_ref<const std::string &>() == "kept" &&
                  after.at("later").size() == 2,
              "an edit of a slot keeps the newer fields beside the edited one");
        S bank;
        check(!bank.loadSlotZones(saved), "a bank-mode Sampler takes no slot table");
    }
}
// SC-483 (the zone model spec, its test 7): a new zone table before every
// block, while all 32 layers take a note each block, allocates nothing on the
// audio thread (renderSlots counts each block), and the tables published from
// the message thread are freed there.
void slotZoneSwaps() {
    using S = device::Sampler;
    std::vector<float> ramp(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 8192.f;
    }
    const auto sample = device::OneShot::prepareSample(ramp, 1, 48000);
    std::array<S::Zone, S::kSlots> plain{}, shaped{};
    for (std::size_t i = 0; i < S::kSlots; ++i) {
        shaped[i].root = 48;
        shaped[i].gainDb = -6;
        shaped[i].key = {static_cast<double>(i), 127, 0, 0};
        shaped[i].start = shaped[i].loopStart = .25;
        shaped[i].loop = true;
        shaped[i].release = 2;
        shaped[i].releaseLoop = .5;
    }
    const auto d = plainSlots();
    std::vector<engine::Event> notes;
    for (int i = 0; i < 200; ++i) {
        notes.push_back(on(i * 64, 40 + i % 40));
    }
    int published = 0;
    (void)renderSlots(*d, 200 * 64, notes, [&](int at, SlotArray &slots) {
        for (auto &slot : slots) {
            slot = {sample.get(), 1};
        }
        published += d->publishSlotZones((at / 64) % 2 != 0 ? shaped : plain) ? 1 : 0;
        d->pumpMainThread();
    });
    check(published == 200 && d->slotZones()[5].root == 48,
          "200 zone tables, one before each block of 32 sounding layers, all take effect");
}
// SC-483: Live's Sustain Mode and Release Mode for one sample, the loop fades'
// law, and Reverse. A ramp again: each frame names the position it read.
void slotLoops() {
    using S = device::Sampler;
    using Table = std::array<S::Zone, S::kSlots>;
    std::vector<float> ramp(8192), steps(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 8192.f;
        steps[i] = i < 4096 ? .2f : .6f;
    }
    const auto rampSample = device::OneShot::prepareSample(ramp, 1, 48000);
    const auto stepSample = device::OneShot::prepareSample(steps, 1, 48000);
    const auto off = [](int frame) { return engine::Event{frame, engine::EventType::NoteOff, 0, 60, 1, 0, 0}; };
    // The sustain loop of every case: frames 2048 to 4096 of 8192.
    const auto looped = [] {
        // GCC 14 drops Zone defaults when this returned array uses aggregate initialization.
        Table table;
        table[2].loop = true;
        table[2].loopStart = .25;
        table[2].loopEnd = .5;
        return table;
    };
    const auto about = [](float value, double expected) {
        return std::abs(static_cast<double>(value) - expected) < 1e-6;
    };
    // The level of a voice released at frame 5000 with a one-second release.
    const auto released = [](int frame) { return 1 - static_cast<double>(frame - 5000 + 1) / 48000; };
    const auto play = [&](const Table &table, std::span<const engine::Event> events, int count,
                          const device::OneShot::PreparedSample *sample, bool linear = false, bool reverse = false) {
        const auto d = plainSlots();
        set(*d, "release", 1000);
        set(*d, "loop_fade_power", linear ? 0 : 1);
        set(*d, "reverse", reverse ? 1 : 0);
        check(d->publishSlotZones(table), "the looped table publishes");
        return renderSlots(*d, count, events, [&](int, SlotArray &slots) { slots[2] = {sample, 1}; });
    };
    const auto held = std::array{on(0, 60)};
    const auto letGo = std::array{on(0, 60), off(5000)};
    {
        const auto out = play(looped(), held, 6400, rampSample.get());
        check(out[4095] == 4095.f / 8192 && out[4096] == 2048.f / 8192 && out[6143] == 4095.f / 8192 &&
                  out[6144] == 2048.f / 8192,
              "a loop end before the sample's end: a held note repeats the loop and never plays past it");
        auto table = looped();
        table[2].pingPong = true;
        const auto back = play(table, held, 6400, rampSample.get());
        check(back[4096] == 4096.f / 8192 && back[4097] == 4095.f / 8192 && back[5000] == 3192.f / 8192 &&
                  back[6144] == 2048.f / 8192 && back[6145] == 2049.f / 8192,
              "forward and back: the loop turns at its end, runs down to its start and turns again");
    }
    {
        const auto stays = play(looped(), letGo, 6400, rampSample.get());
        check(about(stays[6200], 2104. / 8192 * released(6200)),
              "release mode off: after note-off the voice stays in its sustain loop");
        auto table = looped();
        table[2].release = 1;
        const auto past = play(table, letGo, 6400, rampSample.get());
        check(about(past[4096], 2048. / 8192) && about(past[6200], 4152. / 8192 * released(6200)),
              "release on: the held note loops, and after note-off the sample plays on past the loop");
        table[2].release = 2;
        table[2].releaseLoop = .75;
        const auto loops = play(table, letGo, 12800, rampSample.get());
        check(about(loops[10239], 8191. / 8192 * released(10239)) && about(loops[10240], 6144. / 8192 * released(10240)) &&
                  about(loops[12288], 6144. / 8192 * released(12288)),
              "release loop: after note-off the sample plays to its end and repeats from the release loop's start");
        table[2].release = 3;
        const auto turns = play(table, letGo, 12800, rampSample.get());
        check(about(turns[10242], 8190. / 8192 * released(10242)) && about(turns[12288], 6144. / 8192 * released(12288)) &&
                  about(turns[12289], 6145. / 8192 * released(12289)),
              "release loop forward and back: it turns at the sample's end and at the release loop's start");
        // The release loop's own crossfade: half of its 2048 frames' half, 512
        // frames before the end. The sustain loop's join stays hard.
        table[2].release = 2;
        table[2].releaseFade = .5;
        const auto faded = play(table, letGo, 12800, rampSample.get());
        check(faded[4096] == 2048.f / 8192 &&
                  about(faded[9984], (7936. + 6400.) / 8192 * std::sqrt(.5) * released(9984)),
              "the release loop's crossfade blends its own join and leaves the sustain loop's alone");
    }
    {
        // Two levels at the join (0.6 before the loop's end, 0.2 after its
        // start), a crossfade over the last quarter: its midpoint by each law.
        Table table{};
        table[2].loop = true;
        table[2].loopStart = .25;
        table[2].loopEnd = .75;
        table[2].crossfade = .5;
        const double low = static_cast<double>(.2f), high = static_cast<double>(.6f);
        check(about(play(table, held, 6400, stepSample.get())[5632], (low + high) * std::sqrt(.5)),
              "loop crossfade, constant power: the midpoint carries both sides at 0.707");
        check(about(play(table, held, 6400, stepSample.get(), true)[5632], (low + high) / 2),
              "loop crossfade, linear: the midpoint carries both sides at a half");
    }
    {
        const Table fresh{};
        const auto whole = play(fresh, held, 8256, rampSample.get(), false, true);
        check(whole[100] == 8091.f / 8192 && whole[8190] == 1.f / 8192 && whole[8192] == 0,
              "Reverse: the sample plays from its end back to its start, and stops there");
        auto table = fresh;
        table[2].start = table[2].loopStart = .25;
        table[2].end = .5;
        const auto part = play(table, held, 2304, rampSample.get(), false, true);
        check(part[100] == 3995.f / 8192 && part[2047] == 2048.f / 8192 && part[2048] == 0,
              "Reverse keeps to the sample's start and end points");
        const auto through = play(looped(), held, 6400, rampSample.get(), false, true);
        check(through[100] == 8091.f / 8192 && through[6143] == 2048.f / 8192 && through[6144] == 4095.f / 8192,
              "Reverse runs back through the sustain loop: down to its start, then from its end again");
        // A note keeps the direction it started with.
        const auto d = plainSlots();
        set(*d, "reverse", 1);
        const std::array<engine::Event, 3> events{
            on(0, 60),
            engine::Event{200, engine::EventType::ParamValue, 0, 0, 0, static_cast<std::uint32_t>(param(*d, "reverse")), 0},
            on(320, 72)};
        const auto mixed = renderSlots(*d, 512, events, [&](int, SlotArray &slots) { slots[2] = {rampSample.get(), 1}; });
        check(about(mixed[300], 7891. / 8192) && about(mixed[400], (7791. + 160.) / 8192),
              "Reverse is taken at note-on: a held note keeps its direction, the next note plays forward");
    }
    {
        // What a loop may not be.
        const auto d = plainSlots();
        const auto refused = [&](const std::function<void(S::Zone &)> &change) {
            auto table = looped();
            change(table[2]);
            return !d->publishSlotZones(table);
        };
        check(refused([](S::Zone &z) { z.loopEnd = .25; }) && refused([](S::Zone &z) { z.loopEnd = .2; }),
              "a loop that ends at or before its start is refused");
        check(refused([](S::Zone &z) { z.end = .4; }), "a loop that ends after the sample's end is refused");
        check(refused([](S::Zone &z) { z.release = 4; }) && refused([](S::Zone &z) { z.release = -1; }),
              "an unknown release mode is refused");
        check(refused([](S::Zone &z) { z.release = 2; z.releaseLoop = 1; }) && refused([](S::Zone &z) { z.releaseFade = 1.5; }),
              "a release loop that starts at the sample's end, or a fade above 1, is refused");
        check(d->publishSlotZones(looped()), "and the plain looped table is taken");
    }
}
// SC-483: the rest of one sample: each loop's own Detune, Interpolation and Snap.
void slotQuality() {
    using S = device::Sampler;
    using Table = std::array<S::Zone, S::kSlots>;
    const auto about = [](float value, double expected) {
        return std::abs(static_cast<double>(value) - expected) < 1e-6;
    };
    const auto off = [](int frame) { return engine::Event{frame, engine::EventType::NoteOff, 0, 60, 1, 0, 0}; };
    const auto play = [&](const Table &table, std::span<const engine::Event> events, int count,
                          const device::OneShot::PreparedSample *sample, const std::function<void(S &)> &setUp) {
        const auto d = plainSlots();
        set(*d, "release", 1000);
        setUp(*d);
        check(d->publishSlotZones(table), "the table publishes");
        return renderSlots(*d, count, events, [&](int, SlotArray &slots) { slots[2] = {sample, 1}; });
    };
    const auto plain = [](S &) {};
    {
        // A ramp with its sustain loop on frames 2048 to 4096: a frame names
        // the position it was read at.
        std::vector<float> ramp(8192);
        for (std::size_t i = 0; i < ramp.size(); ++i) {
            ramp[i] = static_cast<float>(i) / 8192.f;
        }
        const auto sample = device::OneShot::prepareSample(ramp, 1, 48000);
        Table table{};
        table[2].loop = true;
        table[2].loopStart = .25;
        table[2].loopEnd = .5;
        table[2].loopDetune = 50;
        const auto held = std::array{on(0, 60)};
        const auto out = play(table, held, 4096, sample.get(), plain);
        const double up = std::exp2(.5 / 12);
        check(out[1000] == 1000.f / 8192 && out[2047] == 2047.f / 8192 && about(out[3000], (2048 + 952 * up) / 8192),
              "loop Detune: the attack plays at the sample's pitch, the sustain loop 50 cents higher");
        table[2].loopDetune = 0;
        table[2].release = 2;
        table[2].releaseLoop = .75;
        table[2].releaseDetune = -50;
        // Held, the voice is at 2952 when it is let go at 5000; it plays on and
        // enters the release loop (from 6144) at frame 8192.
        const auto letGo = std::array{on(0, 60), off(5000)};
        const auto tail = play(table, letGo, 9216, sample.get(), plain);
        const auto released = [](int frame) { return 1 - static_cast<double>(frame - 5000 + 1) / 48000; };
        check(about(tail[4500], 2452. / 8192) && about(tail[8000], 5952. / 8192 * released(8000)) &&
                  about(tail[9000], (6144 + 808 * std::exp2(-.5 / 12)) / 8192 * released(9000)),
              "release-loop Detune: the release loop alone plays 50 cents lower");
        // The two detunes are zone fields: saved, loaded, refused past 50 cents.
        table[2].loopDetune = 25;
        const auto d = plainSlots();
        check(d->publishSlotZones(table), "a table with both detunes publishes");
        const auto copy = plainSlots();
        check(copy->loadSlotZones(d->saveSlotZones()) && copy->slotZones()[2].loopDetune == 25 &&
                  copy->slotZones()[2].releaseDetune == -50,
              "both loop detunes come back from the saved table");
        table[2].loopDetune = 60;
        check(!d->publishSlotZones(table), "a loop detune past 50 cents is refused");
        table[2].loopDetune = 0;
        table[2].releaseDetune = -51;
        check(!d->publishSlotZones(table), "a release-loop detune past 50 cents is refused");
    }
    {
        // Interpolation: a parabola read at half speed (C2 on a root of C3),
        // so every other frame falls halfway between two of the sample's.
        std::vector<float> parabola(1024);
        for (std::size_t i = 0; i < parabola.size(); ++i) {
            parabola[i] = static_cast<float>(i * i) / 65536.f;
        }
        const auto sample = device::OneShot::prepareSample(parabola, 1, 48000);
        const auto note = std::array{on(0, 48)};
        const auto at = [&](double quality) {
            return play(Table{}, note, 512, sample.get(), [&](S &d) { set(d, "interpolation", quality); });
        };
        const auto none = at(0), normal = at(1), good = at(2);
        check(normal == play(Table{}, note, 512, sample.get(), plain), "Interpolation Normal is the Sampler's sound before it");
        check(none[400] == 40000.f / 65536 && normal[400] == 40000.f / 65536 && good[400] == 40000.f / 65536,
              "on a frame of the sample, every quality reads that frame");
        check(none[401] == 40000.f / 65536, "None: between two frames it holds the one below");
        check(about(normal[401], 40200.5 / 65536) && !about(normal[401], 40200.25 / 65536),
              "Normal: a straight line between the frames, above the curve");
        check(about(good[401], 40200.25 / 65536), "Good: the four-point cubic lands on the curve itself");
    }
    {
        // Snap: a sample whose sign turns every 100 frames, its level naming
        // its frame (frame i carries (i + 1) / 16384).
        std::vector<float> turns(8192);
        for (std::size_t i = 0; i < turns.size(); ++i) {
            turns[i] = static_cast<float>(i + 1) / 16384.f * ((i / 100) % 2 ? -1.f : 1.f);
        }
        const auto sample = device::OneShot::prepareSample(turns, 1, 48000);
        Table table{};
        table[2].start = table[2].loopStart = .25;  // frame 2048
        table[2].loop = true;
        table[2].loopEnd = .5;                      // frame 4096
        const auto held = std::array{on(0, 60)};
        const auto loose = play(table, held, 2048, sample.get(), plain);
        const auto snapped = play(table, held, 2048, sample.get(), [](S &d) { set(d, "snap", 1); });
        check(loose[10] == 2059.f / 16384 && loose[2000] == 4049.f / 16384, "Snap off: the points are where the zone puts them");
        check(snapped[10] == -2111.f / 16384, "Snap on: the start moves to the next zero crossing, frame 2100");
        check(snapped[1999] == 4100.f / 16384 && snapped[2000] == -2101.f / 16384,
              "Snap on: the loop's end moves to frame 4100 and the loop starts again at frame 2100");
    }
}
// SC-483, Live's Pitch/Osc tab: the instrument's Detune, Spread and Key Zone Shift.
void slotPitch() {
    using S = device::Sampler;
    using Table = std::array<S::Zone, S::kSlots>;
    const auto about = [](float value, double expected) {
        return std::abs(static_cast<double>(value) - expected) < 1e-6;
    };
    std::vector<float> ramp(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 8192.f;
    }
    const auto sample = device::OneShot::prepareSample(ramp, 1, 48000);
    const auto fill = [&](int, SlotArray &slots) { slots[2] = {sample.get(), 1}; };
    const auto note = std::array{on(0, 60)};
    {
        const auto d = plainSlots();
        set(*d, "detune", 25);
        check(about(renderSlots(*d, 2048, note, fill)[1000], 1000 * std::exp2(.25 / 12) / 8192),
              "Detune: +25 cents reads every zone an eighth of a tone faster");
        Table table{};
        table[2].detune = -25;
        check(d->publishSlotZones(table) && renderSlots(*d, 2048, note, fill)[1000] == 1000.f / 8192,
              "the instrument's Detune and a zone's add: +25 and -25 cents play the sample at its own pitch");
    }
    {
        const auto d = plainSlots();
        std::vector<float> right;
        const auto plainLeft = renderSlots(*d, 2048, note, fill, &right);
        check(plainLeft[1000] == 1000.f / 8192 && right[1000] == 1000.f / 8192, "Spread 0: one voice in the middle");
        set(*d, "spread", 100);
        const std::array<engine::Event, 2> held{on(0, 60), engine::Event{1500, engine::EventType::NoteOff, 0, 60, 1, 0, 0}};
        const auto left = renderSlots(*d, 2048, held, fill, &right);
        check(about(left[1000], std::sqrt(2.) * 1000 * std::exp2(-.25 / 12) / 8192) &&
                  about(right[1000], std::sqrt(2.) * 1000 * std::exp2(.25 / 12) / 8192),
              "Spread 100 %: two voices, 25 cents below on the left and 25 cents above on the right");
        check(left[1700] == 0 && right[1700] == 0, "a note-off ends both voices of the pair");
        set(*d, "spread", 50);
        renderSlots(*d, 2048, note, fill, &right);
        check(about(right[1000], std::sqrt(2.) * 1000 * std::exp2(.125 / 12) / 8192), "Spread 50 %: 12.5 cents apart from the note");
    }
    {
        // Two zones split at C3; the lower one a steady level, so a frame
        // names the zone that played.
        const std::vector<float> level(8192, .1f);
        const auto steady = device::OneShot::prepareSample(level, 1, 48000);
        const auto both = [&](int, SlotArray &slots) {
            slots[1] = {steady.get(), 1};
            slots[2] = {sample.get(), 1};
        };
        Table table{};
        table[1].key = {0, 59, 0, 0};
        table[2].key = {60, 127, 0, 0};
        const auto d = plainSlots();
        check(d->publishSlotZones(table), "two zones split at C3");
        const auto low = std::array{on(0, 50)};
        check(renderSlots(*d, 2048, low, both)[1000] == .1f, "no shift: D2 plays the zone below C3");
        set(*d, "zone_shift", 12);
        check(about(renderSlots(*d, 2048, low, both)[1000], 1000 * std::exp2(-10. / 12) / 8192),
              "Zone shift +12: D2 plays the zone above C3, at its own pitch ten semitones below the root");
        set(*d, "zone_shift", -12);
        const auto high = std::array{on(0, 65)};
        check(renderSlots(*d, 2048, high, both)[1000] == .1f, "Zone shift -12: F3 plays the zone below C3");
    }
}
// SC-483: Live's pitch envelope and filter envelope, per voice.
void slotEnvelopes() {
    using S = device::Sampler;
    const auto off = [](int frame) { return engine::Event{frame, engine::EventType::NoteOff, 0, 60, 1, 0, 0}; };
    {
        // A long ramp: the step from one frame to the next is the read speed.
        std::vector<float> ramp(32768);
        for (std::size_t i = 0; i < ramp.size(); ++i) {
            ramp[i] = static_cast<float>(i) / 32768.f;
        }
        const auto sample = device::OneShot::prepareSample(ramp, 1, 48000);
        const auto fill = [&](int, SlotArray &slots) { slots[2] = {sample.get(), 1}; };
        const auto held = std::array{on(0, 60)};
        const auto pitched = [&](const std::function<void(S &)> &setUp, std::span<const engine::Event> events, int count) {
            const auto d = plainSlots();
            set(*d, "release", 60000);  // the level hardly moves while the speed is read
            setUp(*d);
            return renderSlots(*d, count, events, fill);
        };
        const auto speed = [](const std::vector<float> &out, std::size_t k) {
            return (static_cast<double>(out[k + 1]) - static_cast<double>(out[k])) * 32768;
        };
        const auto flat = pitched([](S &) {}, held, 2048);
        check(pitched([](S &d) { set(d, "pitch_env", 1); }, held, 2048) == flat,
              "the pitch envelope on at amount 0 changes nothing");
        const auto octave = pitched(
            [](S &d) {
                set(d, "pitch_env", 1);
                set(d, "pitch_env_amount", 12);
                set(d, "pitch_env_initial", 100);
                set(d, "pitch_env_sustain", 100);
            },
            held, 2048);
        check(octave[1000] == 2000.f / 32768, "a pitch envelope held at full level, amount +12: the sample plays an octave up from the first frame");
        const std::array<engine::Event, 2> letGo{on(0, 60), off(2000)};
        const auto rise = pitched(
            [](S &d) {
                set(d, "pitch_env", 1);
                set(d, "pitch_env_amount", 12);
                set(d, "pitch_env_attack", 10);   // 480 frames from Initial 0 % to Peak 100 %
                set(d, "pitch_env_decay", 1);
                set(d, "pitch_env_sustain", 100);
                set(d, "pitch_env_release", 10);  // and back to End 0 % after note-off
            },
            letGo, 3200);
        check(std::abs(speed(rise, 10) - std::exp2(10. / 480)) < 1e-3 && std::abs(speed(rise, 240) - std::sqrt(2.)) < 1e-2 &&
                  std::abs(speed(rise, 1000) - 2) < 1e-2,
              "the attack takes the pitch from the note up an octave, a half-octave halfway");
        check(std::abs(speed(rise, 2240) - std::sqrt(2.)) < 2e-2 && std::abs(speed(rise, 3000) - 1) < 2e-2,
              "after note-off the release takes it back down to the note");
        const auto down = pitched(
            [](S &d) {
                set(d, "pitch_env", 1);
                set(d, "pitch_env_amount", -12);
                set(d, "pitch_env_initial", 100);
                set(d, "pitch_env_sustain", 100);
            },
            held, 2048);
        check(std::abs(speed(down, 1000) - .5) < 1e-3, "a negative amount moves the pitch down");
        // SC-483 round 3, Live's A, D and R Slope (row 83). Halfway through a
        // segment of slope 100 % the level has gone 92.4 % of its way, at
        // -100 % 7.6 % (OneShot::sloped, ADI's law).
        const double fastHalf = device::OneShot::sloped(.5, 1), slowHalf = device::OneShot::sloped(.5, -1);
        check(std::abs(fastHalf - .9241418) < 1e-6 && std::abs(slowHalf - (1 - fastHalf)) < 1e-12 && device::OneShot::sloped(.5, 0) == .5 &&
                  device::OneShot::sloped(0, 1) == 0 && std::abs(device::OneShot::sloped(1, -1) - 1) < 1e-12,
              "a slope bends a segment between the same two ends; a slope and its opposite are one curve turned round");
        const auto shaped = [&](const char *which, double slope) {
            return pitched(
                [&](S &d) {
                    set(d, "pitch_env", 1);
                    set(d, "pitch_env_amount", 12);
                    set(d, "pitch_env_attack", 10);
                    set(d, "pitch_env_decay", 1);
                    set(d, "pitch_env_sustain", 100);
                    set(d, "pitch_env_release", 10);
                    set(d, which, slope);
                },
                letGo, 3200);
        };
        const auto fast = shaped("pitch_env_attack_slope", 100), slow = shaped("pitch_env_attack_slope", -100);
        check(std::abs(speed(fast, 240) - std::exp2(fastHalf)) < 1e-2 && std::abs(speed(slow, 240) - std::exp2(slowHalf)) < 1e-2,
              "attack slope +100 %: halfway through the attack the pitch is 92 % of the way up; -100 %: 8 %");
        check(std::abs(speed(fast, 1000) - 2) < 1e-2 && std::abs(speed(slow, 1000) - 2) < 1e-2 &&
                  std::abs(speed(fast, 3000) - 1) < 2e-2,
              "either slope reaches the same peak, and the release still returns to the note");
        check(shaped("pitch_env_attack_slope", 0) == rise, "slope 0 is the straight attack, bit for bit");
        const auto letOut = shaped("pitch_env_release_slope", 100);
        check(std::abs(speed(letOut, 2240) - std::exp2(1 - fastHalf)) < 2e-2 && std::abs(speed(letOut, 240) - std::sqrt(2.)) < 1e-2,
              "release slope +100 %: halfway through the release the pitch is 92 % of the way down; the attack is untouched");
        const auto decaying = pitched(
            [](S &d) {
                set(d, "pitch_env", 1);
                set(d, "pitch_env_amount", 12);
                set(d, "pitch_env_initial", 100);
                set(d, "pitch_env_decay", 10);   // one frame at the peak, then 480 down to Sustain 0 %
                set(d, "pitch_env_decay_slope", -100);
            },
            held, 2048);
        check(std::abs(speed(decaying, 241) - std::exp2(1 - slowHalf)) < 1e-2 && std::abs(speed(decaying, 1000) - 1) < 1e-3,
              "decay slope -100 %: slow first, halfway through the decay still 92 % up; then at the sustain level");
    }
    {
        // A 4 kHz sine through a 24 dB low-pass at 500 Hz.
        std::vector<float> sine(9600);
        for (std::size_t i = 0; i < sine.size(); ++i) {
            sine[i] = static_cast<float>(.5 * std::sin(2 * 3.141592653589793 * static_cast<double>(i) / 12));
        }
        const auto sample = device::OneShot::prepareSample(sine, 1, 48000);
        const auto fill = [&](int, SlotArray &slots) { slots[2] = {sample.get(), 1}; };
        const auto held = std::array{on(0, 60)};
        const auto filtered = [&](const std::function<void(S &)> &setUp) {
            const auto d = plainSlots();
            set(*d, "filter_on", 1);
            set(*d, "filter_type", 0);
            set(*d, "slope", 1);
            set(*d, "cutoff", 500);
            set(*d, "resonance", 0);
            setUp(*d);
            return renderSlots(*d, 4096, held, fill);
        };
        const auto peak = [](const std::vector<float> &out, std::size_t from, std::size_t to) {
            double most = 0;
            for (std::size_t k = from; k < to; ++k) {
                most = std::max(most, std::abs(static_cast<double>(out[k])));
            }
            return most;
        };
        const auto closed = filtered([](S &) {});
        check(peak(closed, 2048, 4096) < .01, "the filter alone keeps the 4 kHz tone out");
        check(filtered([](S &d) { set(d, "filter_env", 1); }) == closed, "the filter envelope on at amount 0 changes nothing");
        const auto open = filtered([](S &d) {
            set(d, "filter_env", 1);
            set(d, "filter_env_amount", 72);
            set(d, "filter_env_initial", 100);
            set(d, "filter_env_sustain", 100);
        });
        check(peak(open, 2048, 4096) > .4, "a filter envelope held at full level, amount +72: six octaves up, the tone passes");
        const auto closing = filtered([](S &d) {
            set(d, "filter_env", 1);
            set(d, "filter_env_amount", 72);
            set(d, "filter_env_initial", 100);
            set(d, "filter_env_decay", 20);
        });
        check(peak(closing, 64, 256) > .3 && peak(closing, 3000, 4096) < .01,
              "a filter envelope that decays to Sustain 0 %: bright at the attack, closed once it has decayed");
        // SC-483 round 3: halfway through that decay (frame 480) the cutoff is
        // three octaves up, 4 kHz; at decay slope +100 % half an octave, at
        // -100 % five and a half.
        const auto closingAt = [&](double slope) {
            return filtered([slope](S &d) {
                set(d, "filter_env", 1);
                set(d, "filter_env_amount", 72);
                set(d, "filter_env_initial", 100);
                set(d, "filter_env_decay", 20);
                set(d, "filter_env_decay_slope", slope);
            });
        };
        const double straight = peak(closing, 440, 520), fastClosed = peak(closingAt(100), 440, 520),
                     slowClosed = peak(closingAt(-100), 440, 520);
        check(fastClosed < straight / 4 && slowClosed > straight && peak(closingAt(100), 3000, 4096) < .01 &&
                  closingAt(0) == closing,
              "filter decay slope +100 % closes the filter sooner, -100 % later, both to the same end; 0 is the straight decay");
    }
}
// SC-483 round 3, Live's envelope Loop modes: None, Loop, Beat, Sync, Trigger.
// The pitch envelope at amount +12 on a long ramp: the read speed at a frame
// is 2 to the envelope's level there.
void slotEnvelopeLoops() {
    using S = device::Sampler;
    std::vector<float> ramp(32768);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 32768.f;
    }
    const auto sample = device::OneShot::prepareSample(ramp, 1, 48000);
    const auto fill = [&](int, SlotArray &slots) { slots[2] = {sample.get(), 1}; };
    const auto speed = [](const std::vector<float> &out, std::size_t k) {
        return (static_cast<double>(out[k + 1]) - static_cast<double>(out[k])) * 32768;
    };
    const auto about = [](double heard, double level) { return std::abs(heard - std::exp2(level)) < 1e-2; };
    // `framesPerQuarter` > 0: the song plays at that tempo (renderSlots).
    const auto render = [&](const std::function<void(S &)> &setUp, std::span<const engine::Event> events,
                            int framesPerQuarter = 0) {
        const auto d = plainSlots();
        set(*d, "release", 60000);
        set(*d, "pitch_env", 1);
        set(*d, "pitch_env_amount", 12);
        setUp(*d);
        return renderSlots(*d, 2048, events, fill, nullptr, framesPerQuarter);
    };
    const auto held = std::array{on(0, 60)};
    {
        // Loop: up over 480 frames, down to 50 % over 480, back to 0 % over the
        // loop time (480 frames), then up again.
        const auto shape = [](S &d) {
            set(d, "pitch_env_attack", 10);
            set(d, "pitch_env_decay", 10);
            set(d, "pitch_env_sustain", 50);
        };
        const auto none = render(shape, held);
        const auto looped = render(
            [&](S &d) {
                shape(d);
                set(d, "pitch_env_loop", 2);  // None, Trigger, Loop, Beat, Sync
                set(d, "pitch_env_loop_time", 10);
            },
            held);
        check(about(speed(looped, 720), .75) && about(speed(none, 720), .75),
              "Loop: the attack and the decay as without it");
        check(about(speed(looped, 1200), .25) && about(speed(none, 1200), .5),
              "Loop: at the end of the decay, back to the initial level over the loop time, not held at the sustain");
        check(about(speed(looped, 1900), 460. / 480) && about(speed(none, 1900), .5),
              "Loop: then the attack again, while the note is held");
    }
    {
        // Beat, Repeat a quarter note, with the song at 256 frames a quarter:
        // at every quarter from the note-on the envelope goes back to its
        // initial level over the loop time (2 ms, 96 frames), then attacks again.
        const auto shape = [](S &d) {
            set(d, "pitch_env_attack", 10);
            set(d, "pitch_env_sustain", 100);
            set(d, "pitch_env_repeat", 1);
            set(d, "pitch_env_loop_time", 2);
        };
        const auto mode = [&](double loop) {
            return [&shape, loop](S &d) {
                shape(d);
                set(d, "pitch_env_loop", loop);
            };
        };
        const auto none = render(shape, held, 256);
        const auto beat = render(mode(3), held, 256);
        check(about(speed(beat, 250), 250. / 480) && about(speed(none, 304), 304. / 480),
              "Beat: the attack as without it until the first quarter note");
        check(about(speed(beat, 304), 127.5 / 480) && about(speed(beat, 400), 48. / 480) &&
                  about(speed(beat, 560), 159. / 480 * .5),
              "Beat: at frame 256 halfway back down over the loop time, the attack again from frame 352, the next repeat at 512");
        // A note at frame 100, 0.39 of a quarter into the song: Beat counts
        // its quarter from the note (frame 356), Sync from the song (frame 256).
        const auto late = std::array{on(100, 60)};
        const auto beatLate = render(mode(3), late, 256), sync = render(mode(4), late, 256);
        check(about(speed(sync, 250), 150. / 480) && about(speed(sync, 304), 155. / 480 * .5) &&
                  about(speed(sync, 400), 48. / 480),
              "Sync: the repeat on the song's quarter note, frame 256");
        check(about(speed(beatLate, 350), 250. / 480) && about(speed(beatLate, 404), 127.5 / 480),
              "Beat: the repeat a quarter after the note-on, frame 356");
        check(render(mode(4), late) == render(mode(3), late), "with the song stopped, Sync is Beat");
        // The Aux envelope has the same modes: to Pitch at 25 % (12 semitones),
        // its Beat is the pitch envelope's, bit for bit.
        const auto aux = [](S &d) {
            set(d, "pitch_env", 0);
            set(d, "aux_env", 1);
            set(d, "aux_env_attack", 10);
            set(d, "aux_env_sustain", 100);
            set(d, "aux_env_repeat", 1);
            set(d, "aux_env_loop_time", 2);
            set(d, "aux_env_loop", 3);
            set(d, "aux_env_destination_a", 1);
            set(d, "aux_env_amount_a", 25);
        };
        check(render(aux, held, 256) == beat, "the Aux envelope's Beat mode is the pitch envelope's");
    }
    {
        // Trigger: note-off is ignored, and the release follows the decay.
        // From 100 % down to 50 % over 480 frames, then to 0 % over 480.
        const auto shape = [](S &d) {
            set(d, "pitch_env_initial", 100);
            set(d, "pitch_env_decay", 10);
            set(d, "pitch_env_sustain", 50);
            set(d, "pitch_env_release", 10);
        };
        const auto trigger = [&](S &d) {
            shape(d);
            set(d, "pitch_env_loop", 1);
        };
        const auto none = render(shape, held), triggered = render(trigger, held);
        check(about(speed(triggered, 721), .25) && about(speed(triggered, 1200), 0) && about(speed(none, 1200), .5),
              "Trigger: a held note's envelope goes on from the decay to the release, not held at the sustain");
        const std::array<engine::Event, 2> letGo{on(0, 60), engine::Event{100, engine::EventType::NoteOff, 0, 60, 1, 0, 0}};
        check(about(speed(render(trigger, letGo), 241), .75) && !about(speed(render(shape, letGo), 241), .75),
              "Trigger: a note-off in the decay changes nothing; without Trigger it starts the release");
    }
}
// SC-483 round 3, Live's Shaper (rows 79, 80): its four curves on a steady
// level, and its place before or after the filter.
void slotShaper() {
    using S = device::Sampler;
    const std::vector<float> level(32768, .1f);
    const auto steady = device::OneShot::prepareSample(level, 1, 48000);
    const auto held = std::array{on(0, 60)};
    const auto render = [&](const device::OneShot::PreparedSample *sample, const std::function<void(S &)> &setUp) {
        const auto d = plainSlots();
        set(*d, "release", 60000);
        setUp(*d);
        return renderSlots(*d, 2048, held, [&](int, SlotArray &slots) { slots[2] = {sample, 1}; });
    };
    const auto curve = [&](double type, double amount) {
        return render(steady.get(), [=](S &d) {
            set(d, "shaper", 1);
            set(d, "shaper_type", type);
            set(d, "shaper_amount", amount);
        })[1000];
    };
    const auto plain = render(steady.get(), [](S &) {});
    const double x = static_cast<double>(.1f);
    check(render(steady.get(), [](S &d) {
              set(d, "shaper", 1);
              set(d, "shaper_type", 1);
          }) == plain,
          "Shaper Hard at amount 0: a level below 1 passes unchanged, bit for bit");
    check(std::abs(static_cast<double>(curve(1, 100)) - 1) < 1e-6, "Hard at 100 %: 16 times 0.1 is clipped to 1");
    check(std::abs(static_cast<double>(curve(0, 100)) - std::tanh(16 * x)) < 1e-6, "Soft at 100 %: tanh of 16 times the level");
    check(std::abs(static_cast<double>(curve(2, 100)) - std::sin(16 * x * 3.141592653589793 / 2)) < 1e-6,
          "Sine at 100 %: the sine of it, folded back above 1");
    check(std::abs(static_cast<double>(curve(3, 0)) - .125) < 1e-6, "4-bit at 0 %: 0.1 to the nearest eighth");
    // A 4 kHz tone at 0.05 through a 12 dB low-pass resonant at 4 kHz (Q 10):
    // the filter lifts it ten times. Hard at 20 % (drive 4) before the filter
    // clips nothing and the filter lifts it to 2; after it, 2 is clipped to 1.
    std::vector<float> sine(9600);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<float>(.05 * std::sin(2 * 3.141592653589793 * static_cast<double>(i) / 12));
    }
    const auto tone = device::OneShot::prepareSample(sine, 1, 48000);
    const auto peak = [&](bool after) {
        const auto out = render(tone.get(), [after](S &d) {
            set(d, "filter_on", 1);
            set(d, "filter_type", 0);
            set(d, "slope", 0);
            set(d, "cutoff", 4000);
            set(d, "resonance", 125);
            set(d, "shaper", 1);
            set(d, "shaper_type", 1);
            set(d, "shaper_amount", 20);
            set(d, "shaper_post_filter", after ? 1 : 0);
        });
        double most = 0;
        for (std::size_t k = 1024; k < out.size(); ++k) {
            most = std::max(most, std::abs(static_cast<double>(out[k])));
        }
        return most;
    };
    const double before = peak(false), afterFilter = peak(true);
    check(before > 1.5 && afterFilter <= 1 + 1e-6 && afterFilter > .9,
          "the Shaper before the filter shapes the tone the filter then lifts; after it, it clips what the filter made");
}
// SC-483 round 3, Live's Aux envelope and its two destinations (rows 90, 91).
void slotAuxEnvelope() {
    using S = device::Sampler;
    const std::vector<float> level(32768, .1f);
    const auto steady = device::OneShot::prepareSample(level, 1, 48000);
    std::vector<float> ramp(32768);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i) / 32768.f;
    }
    const auto rising = device::OneShot::prepareSample(ramp, 1, 48000);
    const auto held = std::array{on(0, 60)};
    const auto render = [&](const device::OneShot::PreparedSample *sample, const std::function<void(S &)> &setUp,
                            std::vector<float> *right = nullptr) {
        const auto d = plainSlots();
        set(*d, "release", 60000);
        setUp(*d);
        return renderSlots(*d, 2048, held, [&](int, SlotArray &slots) { slots[2] = {sample, 1}; }, right);
    };
    const auto speed = [](const std::vector<float> &out, std::size_t k) {
        return (static_cast<double>(out[k + 1]) - static_cast<double>(out[k])) * 32768;
    };
    // Full level from the first frame, unless a test sets otherwise.
    const auto full = [](S &d) {
        set(d, "aux_env", 1);
        set(d, "aux_env_initial", 100);
        set(d, "aux_env_sustain", 100);
    };
    std::vector<float> plainRight, right;
    const auto plain = render(rising.get(), [](S &) {}, &plainRight);
    check(render(rising.get(), full, &right) == plain && right == plainRight,
          "the Aux envelope on with no destination changes nothing");
    check(render(rising.get(), [&](S &d) {
              full(d);
              set(d, "aux_env_destination_a", 1);
          }) == plain,
          "a destination at amount 0 changes nothing");
    const auto up = render(rising.get(), [&](S &d) {
        full(d);
        set(d, "aux_env_destination_a", 1);
        set(d, "aux_env_amount_a", 25);
    });
    check(std::abs(speed(up, 1000) - 2) < 1e-3, "Aux to Pitch at 25 %, full level: an octave up (48 semitones at 100 %)");
    const auto rise = render(rising.get(), [&](S &d) {
        set(d, "aux_env", 1);
        set(d, "aux_env_attack", 10);
        set(d, "aux_env_sustain", 100);
        set(d, "aux_env_destination_b", 1);
        set(d, "aux_env_amount_b", 25);
        set(d, "aux_env_attack_slope", 100);
    });
    check(std::abs(speed(rise, 240) - std::exp2(device::OneShot::sloped(.5, 1))) < 1e-2 &&
              std::abs(speed(rise, 1000) - 2) < 1e-2,
          "destination B works as A does, and the Aux envelope has its own attack and slope");
    const auto volume = [&](double amount) {
        return render(steady.get(), [amount](S &d) {
            set(d, "aux_env", 1);
            set(d, "aux_env_attack", 10);  // 480 frames from 0 to full level
            set(d, "aux_env_sustain", 100);
            set(d, "aux_env_destination_a", 3);
            set(d, "aux_env_amount_a", amount);
        });
    };
    const auto louder = volume(100), quieter = volume(-100), half = volume(50);
    check(std::abs(louder[120] - .025) < 1e-4 && std::abs(louder[1000] - .1) < 1e-6,
          "Aux to Volume at 100 %: the level follows the envelope, a quarter up a quarter in");
    check(std::abs(quieter[120] - .075) < 1e-4 && std::abs(quieter[1000]) < 1e-6,
          "at -100 %: the envelope turned over, silent once it is at full level");
    check(std::abs(half[120] - .1 * (1 - .5 * .75)) < 1e-4, "at 50 %: half the depth");
    std::vector<float> panRight;
    const auto panned = render(
        steady.get(),
        [&](S &d) {
            full(d);
            set(d, "aux_env_destination_a", 4);
            set(d, "aux_env_amount_a", -100);
            set(d, "aux_env_destination_b", 1);
            set(d, "aux_env_amount_b", 25);
        },
        &panRight);
    check(std::abs(panned[1000] - .1 * std::sqrt(2.)) < 1e-6 && std::abs(panRight[1000]) < 1e-6,
          "Aux to Pan at -100 % and to Pitch at once: one envelope moves both, the voice hard left");
    // Aux to Cutoff: the filter envelope's test, with the Aux envelope.
    std::vector<float> sine(9600);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<float>(.5 * std::sin(2 * 3.141592653589793 * static_cast<double>(i) / 12));
    }
    const auto tone = device::OneShot::prepareSample(sine, 1, 48000);
    const auto filtered = [&](double amount) {
        return render(tone.get(), [&](S &d) {
            set(d, "filter_on", 1);
            set(d, "filter_type", 0);
            set(d, "slope", 1);
            set(d, "cutoff", 500);
            set(d, "resonance", 0);
            full(d);
            set(d, "aux_env_destination_a", 2);
            set(d, "aux_env_amount_a", amount);
        });
    };
    const auto most = [](const std::vector<float> &out) {
        double m = 0;
        for (std::size_t k = 1024; k < out.size(); ++k) {
            m = std::max(m, std::abs(static_cast<double>(out[k])));
        }
        return m;
    };
    check(most(filtered(0)) < .01 && most(filtered(100)) > .4,
          "Aux to Cutoff at 100 %, full level: six octaves up, the 4 kHz tone passes the 500 Hz low-pass");
}
// SC-483, Round Robin: with it on, one of the layers a note matches plays it.
// Three slots hold three steady levels, so a frame names the layer that played.
void slotRoundRobin() {
    using S = device::Sampler;
    const std::vector<float> a(8192, .1f), b(8192, .2f), c(8192, .4f);
    const auto first = device::OneShot::prepareSample(a, 1, 48000);
    const auto second = device::OneShot::prepareSample(b, 1, 48000);
    const auto third = device::OneShot::prepareSample(c, 1, 48000);
    const auto fill = [&](int, SlotArray &slots) {
        slots[1] = {first.get(), 1};
        slots[5] = {second.get(), 1};
        slots[9] = {third.get(), 1};
    };
    // `count` notes, 256 frames apart, each let go after 128 (the release is 1 ms).
    const auto notes = [](int count, int key) {
        std::vector<engine::Event> events;
        for (int i = 0; i < count; ++i) {
            events.push_back(on(i * 256, key));
            events.push_back({i * 256 + 128, engine::EventType::NoteOff, 0, static_cast<std::uint16_t>(key), 1, 0, 0});
        }
        return events;
    };
    // The level of each note, 64 frames in, as tenths: 1, 2 or 4 names a layer.
    const auto levels = [&](S &d, int count, int key = 60) {
        const auto events = notes(count, key);
        const auto out = renderSlots(d, count * 256, events, fill);
        std::vector<int> heard;
        for (int i = 0; i < count; ++i) {
            heard.push_back(static_cast<int>(std::lround(static_cast<double>(out[static_cast<std::size_t>(i * 256 + 64)]) * 10)));
        }
        return heard;
    };
    {
        const auto d = plainSlots();
        check(levels(*d, 2) == std::vector<int>{7, 7}, "Round Robin off: every matching layer plays each note");
        set(*d, "round_robin", 1);
        check(levels(*d, 4) == std::vector<int>{1, 2, 4, 1}, "Forward: the matching layers take turns in list order, and wrap");
        set(*d, "round_robin_mode", 1);
        check(levels(*d, 4) == std::vector<int>{4, 2, 1, 4}, "Backward: in the opposite order");
        // Only the layers the note matches take part: the first keeps to the keys below C3.
        std::array<S::Zone, S::kSlots> table{};
        table[1].key = {0, 59, 0, 0};
        check(d->publishSlotZones(table), "a table that keeps the first layer below C3");
        set(*d, "round_robin_mode", 0);
        check(levels(*d, 3) == std::vector<int>{2, 4, 2} && levels(*d, 3, 48) == std::vector<int>{1, 2, 4},
              "a layer the note does not match takes no turn");
    }
    {
        // SC-483, Round Robin reset (row 19): a note on every quarter note (the
        // song at the tempo that makes a quarter 256 frames).
        const auto onBeats = [&](S &d, int count, bool playing) {
            const auto events = notes(count, 60);
            const auto out = renderSlots(d, count * 256, events, fill, nullptr, playing ? 256 : 0);
            std::vector<int> heard;
            for (int i = 0; i < count; ++i) {
                heard.push_back(static_cast<int>(std::lround(static_cast<double>(out[static_cast<std::size_t>(i * 256 + 64)]) * 10)));
            }
            return heard;
        };
        const auto d = plainSlots();
        set(*d, "round_robin", 1);
        check(onBeats(*d, 8, true) == std::vector<int>{1, 2, 4, 1, 2, 4, 1, 2}, "reset Off: the cycle runs on across bars");
        set(*d, "round_robin_reset", 5);
        check(onBeats(*d, 8, true) == std::vector<int>{1, 2, 4, 1, 1, 2, 4, 1},
              "reset every bar: the first note of bar 2 plays the first layer again");
        check(onBeats(*d, 8, false) == std::vector<int>{1, 2, 4, 1, 2, 4, 1, 2}, "with the song stopped there is no grid: no reset");
        set(*d, "round_robin_reset", 4);
        check(onBeats(*d, 6, true) == std::vector<int>{1, 2, 1, 2, 1, 2}, "reset every half note: two notes a step");
        set(*d, "round_robin_reset", 3);
        check(onBeats(*d, 4, true) == std::vector<int>{1, 1, 1, 1}, "reset every quarter: each note starts the cycle");
        set(*d, "round_robin_reset", 6);
        check(onBeats(*d, 12, true) == std::vector<int>{1, 2, 4, 1, 2, 4, 1, 2, 1, 2, 4, 1}, "reset every two bars: bar 3 starts again");
        set(*d, "round_robin_mode", 1);
        set(*d, "round_robin_reset", 5);
        check(onBeats(*d, 8, true) == std::vector<int>{4, 2, 1, 4, 4, 2, 1, 4}, "Backward with a reset every bar starts from the last layer");
    }
    {
        // Two layers. Other never plays the layer it played last; Random may.
        const auto two = [&](int, SlotArray &slots) {
            slots[1] = {first.get(), 1};
            slots[5] = {second.get(), 1};
        };
        const auto drawn = [&](double mode) {
            const auto d = plainSlots();
            set(*d, "round_robin", 1);
            set(*d, "round_robin_mode", mode);
            const auto events = notes(40, 60);
            const auto out = renderSlots(*d, 40 * 256, events, two);
            int repeats = 0, ones = 0, last = 0;
            for (int i = 0; i < 40; ++i) {
                const int heard = static_cast<int>(std::lround(static_cast<double>(out[static_cast<std::size_t>(i * 256 + 64)]) * 10));
                repeats += heard == last ? 1 : 0;
                ones += heard == 1 ? 1 : 0;
                last = heard;
            }
            return std::array{repeats, ones};
        };
        const auto other = drawn(3), any = drawn(2);
        check(other[0] == 0 && other[1] == 20, "Other: forty notes on two layers never repeat a layer");
        check(any[0] > 0 && any[1] > 0 && any[1] < 40, "Random: both layers play, and a layer may play twice running");
    }
}
// The declaration text the host reads agrees with the core it hosts.
void declarations() {
    const auto parsed = device::parsePdDeclarations(device::samplerDeclarations);
    device::Sampler d(device::Sampler::slotBacked);
    check(parsed.problems.empty() && parsed.arrays.empty() && parsed.params.size() == 87 &&
              static_cast<int>(parsed.params.size()) == d.paramCount(),
          "the Sampler's declarations parse: 87 parameters");
    // SC-483: ids are fixed. The 24 of 28 November keep their places; what was
    // added since follows them.
    check(parsed.params.size() == 87 && parsed.params[0].name == "Volume" && parsed.params[23].name == "Sample select" &&
              parsed.params[24].name == "Reverse" && parsed.params[24].def == 0 && parsed.params[25].def == 1,
          "Volume is still 1 and Sample select 24; Reverse is 25, off; the loop fades' law 26, constant power");
    check(parsed.params.size() == 87 && parsed.params[26].name == "Round robin" && parsed.params[26].def == 0 &&
              parsed.params[27].items == std::vector<std::string>{"Forward", "Backward", "Random", "Other"} &&
              parsed.params[27].def == 0,
          "Round Robin is 27, off; its mode 28: Forward, Backward, Random, Other");
    check(parsed.params.size() == 87 && parsed.params[28].name == "Interpolation" &&
              parsed.params[28].items == std::vector<std::string>{"None", "Normal", "Good"} && parsed.params[28].def == 1 &&
              parsed.params[29].name == "Snap" && parsed.params[29].def == 0,
          "Interpolation is 29, Normal; Snap 30, off");
    check(parsed.params.size() == 87 && parsed.params[30].name == "Detune" && parsed.params[31].name == "Spread" &&
              parsed.params[32].name == "Zone shift" && parsed.params[30].def == 0 && parsed.params[31].def == 0 &&
              parsed.params[32].def == 0,
          "Detune is 31, Spread 32, Zone shift 33, each at 0");
    check(parsed.params.size() == 87 && parsed.params[33].name == "Pitch env" && parsed.params[33].def == 0 &&
              parsed.params[34].name == "Pitch env amount" && parsed.params[41].name == "Pitch env end" &&
              parsed.params[42].name == "Filter env" && parsed.params[42].def == 0 &&
              parsed.params[43].max == 72 && parsed.params[50].name == "Filter env end",
          "the pitch envelope is 34 to 42, the filter envelope 43 to 51, both off");
    check(parsed.params.size() == 87 && parsed.params[51].name == "Zone fade: constant power" && parsed.params[51].def == 1,
          "the zone fades' law is 52, constant power, as every zone's was");
    check(parsed.params.size() == 87 && parsed.params[52].name == "Round robin reset" && parsed.params[53].name == "Pitch env attack slope" &&
              parsed.params[55].name == "Pitch env release slope" && parsed.params[56].name == "Filter env attack slope" &&
              parsed.params[58].name == "Filter env release slope" && parsed.params[53].min == -100 && parsed.params[58].def == 0,
          "Round Robin reset is 53; the pitch envelope's slopes 54 to 56, the filter envelope's 57 to 59, each at 0");
    check(parsed.params.size() == 87 && parsed.params[59].name == "Aux env" && parsed.params[59].def == 0 &&
              parsed.params[60].name == "Aux env attack" && parsed.params[66].name == "Aux env end" &&
              parsed.params[67].name == "Aux env attack slope" && parsed.params[69].name == "Aux env release slope" &&
              parsed.params[70].items == std::vector<std::string>{"Off", "Pitch", "Cutoff", "Volume", "Pan"} &&
              parsed.params[70].def == 0 && parsed.params[71].name == "Aux env amount A" && parsed.params[72].def == 0 &&
              parsed.params[73].name == "Aux env amount B",
          "the Aux envelope is 60 to 74, off: its times and levels, its slopes, then destination A, its amount, B, its amount");
    bool loops = parsed.params.size() == 87;
    for (std::size_t first : {std::size_t{74}, std::size_t{77}, std::size_t{80}}) {
        loops = loops && parsed.params[first].items == std::vector<std::string>{"None", "Trigger", "Loop", "Beat", "Sync"} &&
                parsed.params[first].def == 0 && parsed.params[first + 1].def == 100 &&
                parsed.params[first + 2].min == .0625 && parsed.params[first + 2].max == 16 &&
                parsed.params[first + 2].def == 1;
    }
    check(loops && parsed.params[74].name == "Pitch env loop" && parsed.params[78].name == "Filter env loop time" &&
              parsed.params[82].name == "Aux env repeat",
          "each envelope's Loop mode (None, in Live's order), loop time (100 ms) and Repeat (a quarter note), as OneShot's amp envelope has them: the pitch envelope's 75 to 77, "
          "the filter envelope's 78 to 80, the Aux envelope's 81 to 83");
    check(parsed.params.size() == 87 && parsed.params[83].name == "Shaper" && parsed.params[83].def == 0 &&
              parsed.params[84].items == std::vector<std::string>{"Soft", "Hard", "Sine", "4-bit"} &&
              parsed.params[85].name == "Shaper amount" && parsed.params[85].def == 0 &&
              parsed.params[86].name == "Shaper after filter" && parsed.params[86].def == 0,
          "the Shaper is 84 to 87, off: its curve, its amount, after the filter");
    bool same = true;
    for (std::size_t i = 0; i < parsed.params.size(); ++i) {
        const auto &decl = parsed.params[i];
        const auto *p = d.paramAt(static_cast<std::int32_t>(i));
        if (decl.id != static_cast<std::int32_t>(i + 1) || p == nullptr ||
            std::abs(decl.min - p->minReal) > 1e-9 || std::abs(decl.max - p->maxReal) > 1e-9 ||
            std::abs(decl.def - p->defaultValue.real) > 1e-9) {
            std::printf("  declaration %zu (%s) differs from the core\n", i + 1, decl.name.c_str());
            same = false;
        }
    }
    check(same, "each declaration's id, range and default is the core's");
    bool slots = parsed.samples.size() == 32;
    for (std::size_t i = 0; slots && i < parsed.samples.size(); ++i) {
        slots = parsed.samples[i].id == static_cast<std::int32_t>(i + 1);
    }
    check(slots, "32 sample slots, ids 1 to 32");
}
} // namespace
int main(int argc, char **argv) {
    if (argc == 2 && std::string(argv[1]) == "--parameters") {
        device::Sampler d;
        std::puts("| Control | ADI range | ADI default | Unit / curve |\n|---|---|---|---|");
        for (int i = 0; i < d.paramCount(); ++i) {
            const auto *p = d.paramAt(i);
            std::printf("| %s | %.9g .. %.9g | %.9g | %s / %s |\n", p->name.c_str(), p->minReal,
                        p->maxReal, p->defaultValue.real, p->unit.c_str(),
                        p->stepCount ? "discrete linear" : "linear");
        }
        return 0;
    }
    slotMode();
    slotZoneState();
    slotZoneSwaps();
    slotLoops();
    slotQuality();
    slotPitch();
    slotEnvelopes();
    slotAuxEnvelope();
    slotEnvelopeLoops();
    slotShaper();
    slotRoundRobin();
    midiControllers();
    declarations();

    device::Sampler d;
    set(d, "volume", 0);
    set(d, "attack", .1);   // Live 12.4's shortest attack and release
    set(d, "release", 1);
    // Mechanics, not Live's defaults: filter off, full velocity scaling.
    set(d, "filter_on", 0);
    set(d, "vel_to_vol", 100);
    device::Sampler::Zone z;
    z.samples.resize(1024);
    for (std::size_t i = 0; i < z.samples.size(); ++i)
        z.samples[i] = static_cast<float>(
            .4 * std::sin(6.283185307179586 * 16 * static_cast<double>(i) / 1024));
    z.loop = true;
    check(d.publishZones(std::span(&z, 1)), "publish native zone");
    auto attack = on();
    auto audio = render(d, 32, std::span(&attack, 1));
    check(bin(audio, 251) < 1e-7, "far bin is at the floor before checking the peak");
    check(std::abs(bin(audio, 16) - .4) < 1e-6, "OneShot-backed zone renders actual tone");
    bool identical = true;
    for (int b = 33; b <= 4096; ++b)
        identical &= render(d, b, std::span(&attack, 1)) == audio;
    check(identical, "all integer block sizes 32..4096 identical");
    z.key = {60, 60, 0, 0};
    z.velocity = {64, 127, 0, 0};
    z.select = {0, 63, 0, 0};
    check(d.publishZones(std::span(&z, 1)), "publish key velocity select ranges");
    auto low = on(0, 59);
    check(bin(render(d, 64, std::span(&low, 1)), 16) == 0, "key outside zone silent");
    low = on(0, 60, .49);
    check(bin(render(d, 64, std::span(&low, 1)), 16) == 0, "velocity outside zone silent");
    std::array<engine::Event, 3> sequence{on(),
                                          {17, engine::EventType::ParamValue, 0, 0, 0,
                                           static_cast<std::uint32_t>(param(d, "sample_select")),
                                           1},
                                          {211, engine::EventType::NoteOff, 0, 60, 1, 0, 0}};
    auto held = render(d, 32, sequence);
    check(std::abs(held[64]) < 1e-6 && std::abs(held[65]) > .01,
          "selector change preserves sounding voice");
    check(held[211] != 0 && held[211 + 50] == 0, "release reaches old zone after selector change");
    check(bin(render(d, 64, std::span(&attack, 1)), 16) == 0, "new attack uses new sample select");
    set(d, "sample_select", 0);
    z.velocity = {0, 127, 0, 0};
    z.key = {0, 127, 0, 0};
    z.select = {0, 127, 0, 0};
    auto second = z;
    second.pan = 1;
    std::array zones{z, second};
    d.publishZones(zones);
    check(std::abs(bin(render(d, 64, std::span(&attack, 1)), 16) - .4) < 1e-6,
          "right-panned layer contributes no left audio");
    second.pan = 0;
    zones[1] = second;
    d.publishZones(zones);
    check(std::abs(bin(render(d, 64, std::span(&attack, 1)), 16) - .8) < 1e-6,
          "overlapping zones sum");
    z.select.fadeLow = 127;
    z.constantPower = false;
    set(d, "sample_select", 63.5);
    d.publishZones(std::span(&z, 1));
    check(std::abs(bin(render(d, 64, std::span(&attack, 1)), 16) - .2) < 1e-6,
          "linear selection crossfade weights note attack");
    z.constantPower = true;
    d.publishZones(std::span(&z, 1));
    check(std::abs(bin(render(d, 64, std::span(&attack, 1)), 16) - .4 / std::sqrt(2.)) < 1e-6,
          "constant-power selection crossfade");
    // DF-E37 (e): the fades again at the DEFAULT Vel > Vol (35 %). A zone's
    // weight used to scale the note's velocity, which Vel > Vol then turned
    // into 1 - a + a w: a linear fade at w 0.5 played at 0.825, not 0.5. The
    // weight is now the voice's own gain, latched at note-on.
    set(d, "vel_to_vol", 35);
    z.constantPower = false;
    d.publishZones(std::span(&z, 1));
    check(std::abs(bin(render(d, 64, std::span(&attack, 1)), 16) - .2) < 1e-6,
          "linear selection crossfade at the default Vel > Vol: 0.5 of the zone, not 0.825");
    z.constantPower = true;
    d.publishZones(std::span(&z, 1));
    check(std::abs(bin(render(d, 64, std::span(&attack, 1)), 16) - .4 / std::sqrt(2.)) < 1e-6,
          "constant-power crossfade at the default Vel > Vol: 0.707 of the zone, not 0.897");
    {
        // A key crossfade's midpoint, two zones on identical samples: they sum
        // to the constant-power 2 x 0.707, not 2 x 0.897 (+2 dB).
        auto lowZone = z, highZone = z;
        lowZone.select = highZone.select = {0, 127, 0, 0};
        lowZone.key = {0, 62, 0, 4};
        highZone.key = {58, 127, 4, 0};
        std::array keyed{lowZone, highZone};
        d.publishZones(keyed);
        auto mid = on(0, 60, 1);
        check(std::abs(bin(render(d, 64, std::span(&mid, 1)), 16) - .8 / std::sqrt(2.)) < 1e-6,
              "a key crossfade's midpoint sums constant-power at the default Vel > Vol");
        // Vel > Vol still acts on the played velocity: velocity 0.5 plays at 1 - .35 + .35 x .5.
        z.select = {0, 127, 0, 0};
        z.constantPower = false;
        d.publishZones(std::span(&z, 1));
        auto soft = on(0, 60, .5);
        check(std::abs(bin(render(d, 64, std::span(&soft, 1)), 16) - .4 * (1 - .35 + .35 * .5)) < 1e-6,
              "Vel > Vol acts on the played velocity only");
        z.select.fadeLow = 127;
        z.constantPower = true;   // as the checks below expect
    }
    set(d, "vel_to_vol", 100);
    d.publishZones(std::span(&z, 1));
    (void)render(d, 64, std::span(&attack, 1));   // saved after a render, as before
    {
        // DF-E37 (d): a looping zone keeps looping through a release longer
        // than its loop (the Sampler inherits OneShot's voice).
        device::Sampler looped;
        set(looped, "volume", 0);
        set(looped, "attack", .1);
        set(looped, "release", 1000);
        set(looped, "filter_on", 0);
        set(looped, "vel_to_vol", 100);
        auto lz = z;
        lz.key = lz.velocity = lz.select = {0, 127, 0, 0};
        lz.select.fadeLow = lz.select.fadeHigh = 0;
        lz.loop = true;
        lz.loopStart = 0.5;   // the last half: 512 samples, 8 periods
        check(looped.publishZones(std::span(&lz, 1)), "publish a looping zone");
        std::array<engine::Event, 2> pressAndRelease{on(), {4096, engine::EventType::NoteOff, 0, 60, 1, 0, 0}};
        const auto out = render(looped, 256, pressAndRelease, 4096 + 24000);
        double rms = 0;
        for (int i = 4096 + 9600; i < 4096 + 14400; ++i) rms += out[static_cast<std::size_t>(i)] * out[static_cast<std::size_t>(i)];
        rms = std::sqrt(rms / 4800);
        check(rms > .4 / std::sqrt(2.) * (1 - .3) * .9, "a looping zone sounds through a release longer than its loop");
    }
    {
        // DF-E37 (f): the Sampler's layers follow its own idempotent prepare.
        device::Sampler kept;
        set(kept, "attack", .1);
        set(kept, "filter_on", 0);
        auto kz = z;
        kz.key = kz.velocity = kz.select = {0, 127, 0, 0};
        kz.select.fadeLow = kz.select.fadeHigh = 0;
        kept.publishZones(std::span(&kz, 1));
        kept.prepare(48000, 64);
        std::array<float, 64> l{}, r{};
        float *ch[]{l.data(), r.data()};
        auto note = on();
        engine::NodeIo io{};
        io.out = ch;
        io.channels = 2;
        io.frames = 64;
        io.events = {&note, 1};
        kept.process(io);
        kept.prepare(48000, 64);
        io.events = {};
        kept.process(io);
        float peak = 0;
        for (float v : l) peak = std::max(peak, std::abs(v));
        check(peak > .1f, "a same-format prepare keeps the Sampler's sounding note");
        kept.release();
        kept.prepare(48000, 64);
        kept.process(io);
        peak = 0;
        for (float v : l) peak = std::max(peak, std::abs(v));
        check(peak == 0, "release then prepare starts its layers silent");
    }
    auto state = d.saveState("component");
    device::Sampler copy;
    check(copy.loadState("component", state), "multisample state restores");
    check(render(copy, 64, std::span(&attack, 1)) == render(d, 64, std::span(&attack, 1)),
          "state gives exact sample replay");
    {
        auto bankState = Payload::from_cbor(state);
        const std::array legacyFade{10., 127., 20.5, 0.};
        bankState.at("zones").at(0)["select"] = legacyFade;
        check(copy.loadState("component", Payload::to_cbor(bankState)),
              "legacy bank zones still accept fractional fade widths");
        set(copy, "sample_select", 20.25);
        const auto restored = Payload::from_cbor(copy.saveState("component"));
        check(restored.at("zones").at(0).at("select") == Payload(legacyFade) &&
                  std::abs(bin(render(copy, 64, std::span(&attack, 1)), 16) - .4 / std::sqrt(2.)) < 1e-6,
              "the legacy width round-trips and blends at its expected midpoint");
    }
    auto bad = z;
    bad.loopStart = 2;
    check(!d.publishZones(std::span(&bad, 1)) && d.saveState("component") == state,
          "bad zone leaves previous state intact");
    z.select.fadeLow = 0;
    z.samples.resize(256);
    for (std::size_t i = 0; i < z.samples.size(); ++i)
        z.samples[i] = static_cast<float>(i) / 256 - .5f;
    z.crossfade = 0;
    d.publishZones(std::span(&z, 1));
    auto hard = render(d, 64, std::span(&attack, 1));
    z.crossfade = .5;
    d.publishZones(std::span(&z, 1));
    auto smooth = render(d, 64, std::span(&attack, 1));
    auto step = [](const auto &a) {
        float peak = 0;
        for (std::size_t i = 6; i < a.size(); ++i)   // after the 0.1 ms attack
            peak = std::max(peak, std::abs(a[i] - a[i - 1]));
        return peak;
    };
    check(step(smooth) < step(hard) * .1f, "per-zone loop crossfade removes hard wrap");
    z.samples.assign(4096, .5f);
    z.crossfade = 0;
    d.publishZones(std::span(&z, 1));
    std::array<engine::Event, 2> mod{on(),
                                     {17, engine::EventType::ParamMod, 0, 0, 0, 0, -6. / 72.}};
    auto gain = render(d, 64, mod);
    check(std::abs(gain[16] - .5f) < 1e-6 && std::abs(gain[17] - .5 * std::pow(10., -.3)) < 1e-6,
          "mapped modulation reaches reused voice at exact frame");
    // Not ==: -36 + n * 72 need not be exactly 0 where the compiler fuses the
    // multiply-add (Apple clang on arm64 failed this check in #208's CI).
    check(std::abs(d.getParam("volume").real) < 1e-9, "modulation preserves base value");
    {
        // DEV-21 / ADR-0090 d5: prepare at the same format keeps a held note.
        z.samples.assign(4096, .5f);
        z.loop = true;
        d.publishZones(std::span(&z, 1));
        auto sustained = render(d, 64, std::span(&attack, 1), 256);
        d.prepare(48000, 64);
        std::array<float, 64> l{}, r{};
        float *ch[]{l.data(), r.data()};
        engine::NodeIo io{};
        io.out = ch;
        io.channels = 2;
        io.frames = 64;
        d.process(io);
        check(sustained[255] != 0 && std::abs(l[0]) > 0,
              "a second prepare at the same format keeps the held note sounding");
        d.prepare(48000, 128);
        d.process(io);
        check(l[0] == 0 && l[63] == 0, "a prepare at a new format resets the voices");
        set(d, "voices", 7.4);
        check(d.getParam("voices").real == 7, "a stepped control stores a whole step");
    }
    std::atomic<bool> running{true}, badAudio{false};
    d.prepare(48000, 64);
    std::thread audioThread([&] {
        std::array<float, 64> l{}, r{};
        float *ch[]{l.data(), r.data()};
        engine::NodeIo io{};
        io.out = ch;
        io.channels = 2;
        io.frames = 64;
        io.events = {&attack, 1};
        while (running.load()) {
            audit = true;
            d.process(io);
            audit = false;
            if (allocations)
                badAudio = true;
            for (float x : l)
                if (!std::isfinite(x))
                    badAudio = true;
        }
    });
    for (int i = 0; i < 50; ++i) {
        d.publishZones(std::span(&z, 1));
        d.pumpMainThread();
    }
    running = false;
    audioThread.join();
    check(!badAudio, "zone publication while rendering is finite and allocation-free");
    check(allocations == 0, "zero audio allocations");
    adi::test::TempDirectory dir("sampler", "native");
    // Real Session MIDI playback through its public loader seam. Production
    // dispatch of internal instruments (makeBuiltinDevice) is DEV-21's, with
    // the engine; until then the test injects the loader explicitly.
    StoreError error{};
    auto store = Store::create(dir.path() / "native.adi", error);
    check(store != nullptr, "create native session");
    store->db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent) "
        "VALUES(1,'midi','Sampler',0),(9,'master','Master',1);INSERT INTO mixer_strip(track_id) "
        "VALUES(1),(9);INSERT INTO plugin_refs(id,format,uid,name,subtype) "
        "VALUES(1,'internal','adi.sampler','Sampler','instrument');INSERT INTO "
        "device_chains(id,track_id) VALUES(1,1);INSERT INTO "
        "devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Sampler');INSERT INTO "
        "clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(1,1,'midi',0,0,5765760)");
    NoteRecord note{};
    note.note_id = 1;
    note.key = 60;
    note.vel_on = 127;
    note.probability = 10000;
    note.dur_ticks = 5765760;
    check(store->putEventStream(
              1, "notes", writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>{note})),
          "store native instrument MIDI clip");
    engine::Session session;
    session.graph().setFadeFrames(0);
    const engine::DeviceLoader loader = [](const engine::DeviceRequest& request,
                                           std::string& message)
        -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && request.ref->format == "internal" &&
            request.ref->uid == "adi.sampler")
            return std::make_unique<device::Sampler>();
        message = "unsupported test device";
        return nullptr;
    };
    check(session.load(*store, loader, {2, 48000, 64}),
          "Session loads Sampler through the explicit test loader");
    auto *native = dynamic_cast<device::Sampler *>(session.instanceFor(1));
    check(native != nullptr, "native device is not placeholder");
    if (native) {
        set(*native, "volume", 0);
        set(*native, "attack", .1);
        set(*native, "filter_on", 0);
        device::Sampler::Zone sample;
        sample.samples.resize(4096);
        for (std::size_t i = 0; i < sample.samples.size(); ++i)
            sample.samples[i] = static_cast<float>(
                .4 * std::sin(6.283185307179586 * 64 * static_cast<double>(i) / 4096));
        sample.loop = true;
        native->publishZones(std::span(&sample, 1));
        session.transport().play();
        std::vector<float> output(4096 + 64);
        std::array<float, 64> l{}, r{};
        float *out[]{l.data(), r.data()};
        for (int b = 0; b < 65; ++b) {
            session.process({out, nullptr, 2, 0, 64, 0});
            std::copy(l.begin(), l.end(), output.begin() + b * 64);
        }
        check(bin(output, 733) < 1e-6, "Session render far bin floor first");
        check(bin(output, 64) > .1, "native sampler makes sound through ADI Session");
        audio::WavWriter w(dir.path() / "sampler-session.wav", 48000, 1, audio::WavFormat::Float32);
        w.write(output.data(), 4096);
        w.close();
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
