// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/builtin_catalog.hpp"
#include "adi/history.hpp"
#include "adi/engine/realize.hpp"
#include "adi/engine/transport.hpp"
#include <algorithm>
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include "juce/builtin_host.hpp"
#include "juce/device_model.hpp"
#include "adi/audio/io_audit.hpp"
#include "replace_operator_new.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace {
using namespace adi;
using namespace adi::engine;
using namespace adi::device;
int checks = 0, failures = 0;
std::atomic<unsigned> allocations{0};
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what);
    }
}
std::unique_ptr<DeviceInstance> load(const char* slug) {
    rows::PluginRef ref;
    ref.format = "internal";
    ref.uid = std::string("org.adidaw.builtin.") + slug;
    ref.subtype = "midi_effect";
    DeviceRequest request;
    request.ref = &ref;
    std::string error;
    auto instance = makeBuiltinDevice(request, error);
    check(instance && instance->loaded() && instance->producesNotes(), ref.uid.c_str());
    return instance;
}
void set(DeviceInstance& d, const std::string& id, double v) {
    const ParamDescriptor* p = nullptr;
    for (int i = 0; i < d.paramCount(); ++i)
        if (d.paramAt(i)->name == id) p = d.paramAt(i);
    check(p && d.setParam(p->id, ParamValue::fromNormalized((v - p->minReal) / (p->maxReal - p->minReal))), id.c_str());
}
Event note(EventType type, int frame, int key = 60, std::uint64_t id = 1, double velocity = .5) {
    return {frame, type, 0, static_cast<std::uint16_t>(key), id, 0, velocity};
}
struct Instrument final : Node {
    std::array<Event, 512> received{};
    int count = 0;
    EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
    void process(const NodeIo& io) noexcept override {
        for (auto e : io.events)
            if (count < 512) received[static_cast<std::size_t>(count++)] = e;
    }
};
struct Fixture {
    Instrument instrument;
    DeviceNode effect;
    Graph graph;
    TransportInfo clock;
    AudioIo io;
    NodeId id, target;
    explicit Fixture(DeviceInstance& instance, int capacity = 0) : effect(instance), id(graph.addNode(effect)) {
        if (capacity) graph.setEventCapacity(capacity);
        target = graph.addNode(instrument);
        graph.connect(id, target);
        graph.setOutput(target);
        graph.prepare(48000, 4096);
        clock.playing = true;
        io.transport = &clock;
    }
    void play(std::initializer_list<Event> events, int frames = 128) {
        instrument.count = 0;
        for (const auto& event : events) graph.pushInputEvent(id, event);
        io.frames = frames;
        audio::CallbackScope callback;
        graph.process(io);
        clock.timelineSample += frames;
    }
};
void reopen(const DeviceInstance& device) {
    test::TempDirectory dir{"midi_effects", "project"};
    const auto path = dir.path() / "song.adi";
    StoreError error{};
    auto store = Store::createNewProject(path, error);
    if (!store) { check(false, "create MIDI effect song"); return; }
    const auto insert = prepareBuiltinInsert(*store, device.identity().uid, 2);
    const auto result = commitBuiltinInsert(*store, insert);
    if (!insert.ok || !result.ok) {
        std::printf("%s %s\n", insert.error.c_str(), result.error.c_str());
        check(false, "insert MIDI effect in a project");
        return;
    }
    OpRequest edit;
    edit.opType = "device.setParam";
    edit.payload = {{"dev", insert.deviceId}, {"param", "1"}, {"norm", .75}};
    check(OpJournal(*store).commit(edit).ok && History(*store).undo().ok &&
          store->db().execAndGet("SELECT count(*) FROM plugin_params").getInt() == 0 &&
          History(*store).redo().ok, "one undo and redo restore the parameter");
    store.reset();
    store = Store::open(path, error);
    Session session;
    check(store && session.load(*store, withBuiltinDevices(), {2,48000,128}) && session.stats().loaded == 1,
          "open the saved MIDI effect without a plug-in scan");
    const auto* live = session.instanceFor(insert.deviceId);
    check(live && live->getParam("1").normalized == .75, "reopened session plays the edited parameter");
}
void nativeRouting(DeviceInstance& device) {
    Fixture f(device);
    // No mapping exists for this release. Empty output must stay empty.
    f.play({note(EventType::NoteOff, 7, 66, 99)});
    check(f.instrument.count == 0, "a native effect does not leak an unmatched raw release");
    if (device.identity().name == "Arpeggiator") f.clock.timelineSample = 5987;
    f.play({note(EventType::NoteOn, 13),
            {20, EventType::Controller, 0, 0, 0, 64, 0.},
            {21, EventType::Controller, 0, 0, 0, 1, .5},
            {22, EventType::Controller, 0, 0, 0, 129, .75},
            {23, EventType::NoteExpression, 0, 1, 0, 0, .25}});
    const auto& r = f.instrument.received;
    check(f.instrument.count == 5 && r[0].type == EventType::NoteOn && r[0].frame == 13 &&
          r[1].frame == 20 && r[1].paramId == 64 && r[1].value == 0 &&
          r[2].frame == 21 && r[2].paramId == 1 && r[2].value == .5 &&
          r[3].frame == 22 && r[3].paramId == 129 && r[3].value == .75 &&
          r[4].frame == 23 && r[4].type == EventType::NoteExpression && r[4].dim == 1 && r[4].value == .25,
          device.identity().name.c_str());
}
void lifetime(const char* slug) {
    auto d = load(slug);
    if (!d) return;
    reopen(*d);
    auto routing = load(slug);
    if (routing) nativeRouting(*routing);
    const auto* p = d->paramAt(0);
    check(p && p->automatable && d->setParam(p->id, ParamValue::fromNormalized(.75)), "editable automatable parameter");
    const auto saved = d->saveState("component");
    auto other = load(slug);
    check(other && other->loadState("component", saved) && other->getParam(p->id).normalized == .75,
          "component state reopens with the edit");
    check(d->setParam(p->id, p->defaultValue), "reset for playback");
    Fixture f(*d);
    auto& out = f.instrument.received[0];
    const auto on = note(EventType::NoteOn, 13);
    const auto attack = [&] {
        if (d->identity().name == "Arpeggiator") f.clock.timelineSample = 5987;
        f.play({on});
        check(f.instrument.heldNotes().any() && out.frame == 13, "attack before transition");
        return out.noteId;
    };
    const auto release = [&](std::uint64_t id) {
        f.play({});
        check(!f.instrument.heldNotes().any() && f.instrument.count && out.type == EventType::NoteOff &&
              out.noteId == id && out.frame == 0, "release original note on transition");
    };
    auto held = attack();
    f.effect.setBypassed(true);
    release(held);
    f.effect.setBypassed(false);
    held = attack();
    f.clock.timelineSample = 0;
    release(held);
    held = attack();
    f.clock.playing = false;
    release(held);
    f.clock.playing = true;
    held = attack();
    Graph replacement;
    replacement.setOutput(replacement.addNode(f.instrument));
    replacement.prepare(48000, 4096);
    f.instrument.count = 0;
    replacement.process(f.io);
    check(!f.instrument.heldNotes().any() && f.instrument.count && out.type == EventType::NoteOff &&
          out.noteId == held, "release after removing the processor");
}
void midBlockWrap() {
    auto device = load("midi-monitor");
    if (!device) return;
    Fixture f(*device);
    Transport transport;
    transport.loop(0, 96000);
    transport.play();
    f.clock.deviceClock = &transport;
    f.clock.devicePosition = [](const void*, std::int64_t sample) noexcept {
        DeviceTransport position;
        position.sample = sample;
        position.playing = true;
        return position;
    };
    // One bar at 120 BPM, 48 kHz. The second 3.75-beat note starts halfway through block 187.
    auto& out = f.instrument.received;
    for (int block = 0; block <= 363; ++block) {
        f.clock.timelineSample = transport.sampleAt(0);
        if (block == 0 || block == 187)
            f.play({note(EventType::NoteOn, block == 0 ? 0 : 256)}, 512);
        else if (block == 175 || block == 363)
            f.play({note(EventType::NoteOff, block == 175 ? 400 : 144)}, 512);
        else
            f.play({}, 512);
        if (block == 187)
            check(f.instrument.count == 1 && out[0].frame == 256 && out[0].type == EventType::NoteOn,
                  "loop head starts exactly at sample 96000");
        if (block == 188)
            check(!f.instrument.count && f.instrument.heldNotes().any(), "no false jump at 96256");
        transport.advance(512);
    }
    check(f.instrument.count == 1 && out[0].type == EventType::NoteOff && out[0].frame == 144 &&
          !f.instrument.heldNotes().any(), "second pass sustains until sample 186000");
    transport.locate(95744);
    f.clock.timelineSample = transport.position();
    f.play({note(EventType::NoteOn, 12)}, 512);
    check(f.instrument.count == 2 && out[1].type == EventType::NoteOff && out[1].frame == 256 &&
          !f.instrument.heldNotes().any(), "a voice crossing a wrap retires at the wrap itself");
}
void chainBypass() {
    auto pitchDevice = load("pitch"), chordDevice = load("chord");
    if (!pitchDevice || !chordDevice) return;
    DeviceNode first(*pitchDevice), second(*chordDevice);
    Instrument instrument;
    Graph graph;
    const auto a = graph.addNode(first), b = graph.addNode(second), c = graph.addNode(instrument);
    graph.connect(a, b);
    graph.connect(b, c);
    graph.setOutput(c);
    graph.prepare(48000, 128);
    AudioIo io;
    io.frames = 128;
    const auto play = [&] {
        instrument.count = 0;
        audio::CallbackScope callback;
        graph.process(io);
    };
    second.setBypassed(true);
    graph.pushInputEvent(a, note(EventType::NoteOn, 5));
    play();
    check(instrument.heldNotes().any(), "first effect sounds through a bypassed second effect");
    second.setBypassed(false);
    graph.pushInputEvent(a, note(EventType::NoteOff, 7));
    play();
    check(!instrument.heldNotes().any(), "enabling a second effect cannot swallow an upstream release");
    second.setBypassed(true);
    graph.pushInputEvent(a, note(EventType::NoteOn, 5, 64, 2));
    play();
    first.setBypassed(true);
    play();
    check(!instrument.heldNotes().any(), "a bypassed effect still carries upstream retirement");
}
void fullInstrument() {
    auto d = load("pitch");
    if (!d) return;
    Fixture f(*d, 1);
    f.play({note(EventType::NoteOn, 10)});
    check(f.instrument.heldNotes().any(), "instrument accepted the attack");
    f.graph.pushInputEvent(f.target, note(EventType::Controller, 0));
    f.play({note(EventType::NoteOff, 20)});
    f.graph.pushInputEvent(f.target, note(EventType::Controller, 0));
    f.play({});
    f.play({});
    check(!f.instrument.heldNotes().any(), "a full instrument input cannot lose the generated release");
}
void pitch() {
    auto d = load("pitch");
    if (!d) return;
    const auto& labels = d->paramAt(0)->choiceLabels;
    check(labels.size() == 257 && labels[128] == "0" && labels.front() == "-128" &&
          d->paramText("1", .5) == "0", "plain panel shows real semitones instead of menu indices");
    Fixture f(*d);
    set(*d, "Pitch", 12);
    f.play({note(EventType::NoteOn, 17)});
    auto& out = f.instrument.received[0];
    const auto voice = out.noteId;
    check(f.instrument.count == 1 && out.dim == 72 && out.frame == 17, "pitch exact attack");
    set(*d, "Pitch", -12);
    f.play({note(EventType::NoteOff, 29)});
    check(f.instrument.count == 1 && out.dim == 72 && out.frame == 29 && out.noteId == voice, "release retains attack mapping");
    set(*d, "Lowest", 60);
    set(*d, "Range", 12);
    set(*d, "Mode", 1);
    f.play({note(EventType::NoteOn, 3, 59)});
    check(out.dim == 71, "pitch octave fold");
    set(*d, "Mode", 2);
    f.play({note(EventType::NoteOn, 3, 20, 2)});
    check(out.dim == 60, "pitch limit");
    set(*d, "Mode", 0);
    f.play({note(EventType::NoteOn, 3, 20, 3), note(EventType::NoteOff, 4, 20, 3)});
    check(!f.instrument.count, "blocked attack and release");
    set(*d, "Lowest", 0);
    set(*d, "Range", 127);
    f.play({{11, EventType::ParamValue, 0, 0, 0, 1, 140./256.}, note(EventType::NoteOn, 27, 62, 9)});
    check(out.dim == 74 && out.frame == 27 && d->getParam("1").real == -12,
          "sample-positioned automation changes playback without overwriting the saved knob");
    set(*d, "Use Current Scale", 1);
    set(*d, "Pitch", 2);
    f.play({note(EventType::NoteOn, 5, 60, 10)});
    check(out.dim == 64, "pitch traverses scale degrees");
}
void liveScaleChange() {
    test::TempDirectory dir{"midi_effects", "live_scale"};
    StoreError error{};
    auto store = Store::createNewProject(dir.path() / "key.adi", error);
    if (!store) { check(false, "create live scale project"); return; }
    const auto insert = prepareBuiltinInsert(*store, "org.adidaw.builtin.pitch", 2);
    Session session;
    if (!commitBuiltinInsert(*store, insert).ok || !session.load(*store, withBuiltinDevices(), {2, 48000, 128})) {
        check(false, "load Pitch in a session");
        return;
    }
    auto* pitchDevice = session.instanceFor(insert.deviceId);
    if (!pitchDevice) { check(false, "live Pitch instance"); return; }
    set(*pitchDevice, "Pitch", 1);
    set(*pitchDevice, "Use Current Scale", 1);
    Fixture f(*pitchDevice);
    const auto playE = [&] {
        f.clock = *session.graph().currentTransportState()->beginBlock();
        f.play({note(EventType::NoteOn, 5, 64), note(EventType::NoteOff, 61, 64)});
        return f.instrument.count == 2 ? f.instrument.received[0].dim : -1;
    };
    check(playE() == 65, "E plus one step in C major is F");
    store->db().exec("INSERT INTO key_map(id,pos_ticks,root,scale_id,scale_mask) VALUES(1,0,2,'major',2741)");
    check(session.refresh(*store) && session.instanceFor(insert.deviceId) == pitchDevice && playE() == 66,
          "a live change to D major moves E up to F sharp without reopening Pitch");
    store->db().exec("DELETE FROM key_map WHERE id=1");
    check(session.refresh(*store) && playE() == 65, "removing the key change restores F");
}
void scaleMap() {
    auto d = load("scale");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Map 1", 0);
    set(*d, "Map 2", -1);
    f.play({note(EventType::NoteOn, 9, 61), note(EventType::NoteOn, 27, 62, 2)});
    check(f.instrument.count == 1 && f.instrument.received[0].dim == 60, "scale map and disabled note");
    set(*d, "Map 0", 11);
    set(*d, "Fold", 1);
    f.play({note(EventType::NoteOn, 7, 60, 3)});
    check(f.instrument.received[0].dim == 59, "scale nearest octave");
}
void randomReplay() {
    auto d = load("random");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Chance", 1);
    set(*d, "Keep", 1);
    const auto pass = [&] {
        f.clock.timelineSample = 0;
        std::array<int, 32> keys{};
        for (auto& key : keys) {
            f.play({note(EventType::NoteOn, 5), note(EventType::NoteOff, 61)});
            key = f.instrument.received[0].dim;
            check(f.instrument.count == 2 && f.instrument.received[1].dim == key &&
                      f.instrument.received[1].frame == 61, "random matched release");
        }
        return keys;
    };
    const auto first = pass();
    check(pass() == first, "kept random pass repeats after a loop jump");
    auto other = load("random");
    check(other->loadState("component", d->saveState("component")), "saved seeded state");
    Fixture restored(*other);
    restored.clock.timelineSample = 17 * 128;
    restored.play({note(EventType::NoteOn, 5)});
    check(restored.instrument.received[0].dim == first[17], "kept note matches from a range start");
    set(*d, "Keep", 0);
    const auto unkept = pass();
    check(pass() != unkept, "random varies across passes by default");
}
void velocityRange() {
    auto d = load("velocity");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Out Low", .2);
    set(*d, "Out Hi", .8);
    f.play({note(EventType::NoteOn, 0)});
    check(f.instrument.count == 1 && f.instrument.received[0].value == .5, "velocity normalized range");
    set(*d, "Mode", 1);
    set(*d, "Lowest", .7);
    f.play({note(EventType::NoteOn, 0, 62, 2), note(EventType::NoteOff, 1, 62, 2)});
    check(!f.instrument.count, "velocity gate suppresses both ends");
    set(*d, "Mode", 2);
    f.play({note(EventType::NoteOn, 22, 64, 3, .1)});
    check(f.instrument.received[0].value == .8 && f.instrument.received[0].frame == 22, "fixed velocity");
}
void chordVoices() {
    auto d = load("chord");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Shift 1", 7);
    set(*d, "Shift 2", 12);
    set(*d, "Shift 3", 7);
    set(*d, "Velocity 1", 2);
    f.play({note(EventType::NoteOn, 17)});
    auto& out = f.instrument.received;
    const auto second = out[1].noteId;
    check(f.instrument.count == 3 && out[1].dim == 67 && out[1].value == 1 &&
          out[2].dim == 72 && second != out[0].noteId, "chord voices, unique pitches and identities");
    f.play({note(EventType::NoteExpression, 9, 1, 1, .125)});
    check(f.instrument.count == 3 && out[1].noteId == second && out[1].value == .125,
          "chord copies expression to each voice");
    set(*d, "Shift 1", 0);
    f.play({note(EventType::NoteOff, 79)});
    check(f.instrument.count == 3 && out[1].dim == 67 && out[1].noteId == second &&
          !f.instrument.heldNotes().any(), "chord keeps original release mapping");
    set(*d, "Shift 2", 0);
    set(*d, "Strum", 10);
    f.play({note(EventType::NoteOn, 3), note(EventType::NoteOff, 39)}, 128);
    check(f.instrument.count == 2 && out[0].frame == 3 && out[1].frame == 39, "strum original immediate");
    f.play({}, 384);
    const auto strummed = out[0].noteId;
    check(f.instrument.count == 1 && out[0].frame == 355 && out[0].dim == 67, "strum attack at 483");
    f.play({}, 32);
    check(f.instrument.count == 1 && out[0].frame == 7 && out[0].noteId == strummed &&
              !f.instrument.heldNotes().any(), "strum release at 519");
    f.play({note(EventType::NoteOn, 5)});
    f.effect.setBypassed(true);
    f.play({});
    f.effect.setBypassed(false);
    f.play({}, 1024);
    check(!f.instrument.count && !f.instrument.heldNotes().any(), "bypass cancels the delayed voice");
    set(*d, "Strum", 0);
    std::array<Event, 1> tiny{};
    NoteOutput port{EventList(tiny.data(), 1), 99};
    NodeIo io;
    io.frames = 32;
    io.noteOutput = &port;
    auto send = [&](EventType type) {
        port.events.clear();
        const auto e = note(type, 0);
        io.events = {&e, 1};
        d->process(io);
    };
    send(EventType::NoteOn);
    send(EventType::NoteOff);
    int offs = 0;
    for (int i = 0; i < 4; ++i) {
        for (auto e : port.events) if (e.type == EventType::NoteOff) ++offs;
        io.events = {};
        port.events.clear();
        d->process(io);
    }
    check(offs == 2, "one-event output retries both releases");
}
void noteLength() {
    auto d = load("note-length");
    if (!d) return;
    Fixture f(*d);
    for (int size = 32; size <= 4096; ++size) {
        f.clock.timelineSample = 0;
        int ons = 0, offs = 0;
        std::uint64_t voice = 0;
        bool exact = true;
        for (int start = 0; start <= 4817; start += size) {
            if (!start) f.play({note(EventType::NoteOn, 17), note(EventType::NoteOff, 23)}, size);
            else f.play({}, size);
            for (int i = 0; i < f.instrument.count; ++i) {
                const auto& event = f.instrument.received[static_cast<std::size_t>(i)];
                if (event.type == EventType::NoteOn) {
                    exact &= start + event.frame == 17;
                    ++ons;
                    voice = event.noteId;
                } else {
                    exact &= start + event.frame == 4817 && event.noteId == voice;
                    ++offs;
                }
            }
        }
        if (!exact || ons != 1 || offs != 1) { check(false, "note length timing 32..4096"); return; }
    }
    check(true, "note length timing 32..4096");
    set(*d, "Trigger", 1);
    set(*d, "Latch", 1);
    f.play({note(EventType::NoteOn, 2), note(EventType::NoteOn, 4, 63, 2), note(EventType::NoteOff, 9)});
    check(!f.instrument.count, "off latch waits for all held keys");
    f.play({note(EventType::NoteOff, 13, 63, 2)});
    check(f.instrument.count == 2 && f.instrument.received[0].frame == 13, "off latch starts the held chord together");
    // Trigger = Note Off + Latch + 100% Release Velocity with vel-0 NoteOff must retire voices instead of leaking all 64 slots.
    set(*d, "Release Velocity", 1.0);
    for (int i = 0; i < 70; ++i) {
        const auto id = static_cast<std::uint64_t>(100 + i);
        f.play({note(EventType::NoteOn, 0, 60, id, 0.8), note(EventType::NoteOff, 4, 60, id, 0.0)});
    }
    set(*d, "Release Velocity", 0.0);
    f.play({note(EventType::NoteOn, 0, 64, 500, 0.8), note(EventType::NoteOff, 4, 64, 500, 0.0)});
    check(f.instrument.count == 1 && f.instrument.received[0].type == EventType::NoteOn &&
              f.instrument.received[0].dim == 64,
          "Note Length off-latch retires zero-velocity releases without leaking slots or firing ghost notes");
}
void unlatchNoteLength() {
    for (const bool releaseTrigger : {false, true}) {
        for (const bool automate : {false, true}) {
            auto d = load("note-length");
            if (!d) return;
            Fixture f(*d);
            set(*d, "Trigger", releaseTrigger ? 1 : 0);
            set(*d, "Latch", 1);
            set(*d, "Time", 1);
            if (releaseTrigger)
                f.play({note(EventType::NoteOn, 1), note(EventType::NoteOn, 3, 65, 2),
                        note(EventType::NoteOff, 8), note(EventType::NoteOff, 9, 65, 2)});
            else
                f.play({note(EventType::NoteOn, 1), note(EventType::NoteOff, 9)});
            const int sounding = releaseTrigger ? 2 : 1;
            const auto attacks = f.instrument.received;
            check(f.instrument.count == sounding, "SC-753: the expected notes sound before Latch is disabled");
            if (automate)
                f.play({{37, EventType::ParamValue, 0, 0, 0, 9, 0.}});
            else {
                set(*d, "Latch", 0);
                f.play({});
            }
            bool exact = f.instrument.count == sounding;
            for (int i = 0; i < sounding; ++i) {
                const auto& off = f.instrument.received[static_cast<std::size_t>(i)];
                exact &= off.type == EventType::NoteOff && off.frame == (automate ? 37 : 0) &&
                         off.noteId == attacks[static_cast<std::size_t>(i)].noteId;
            }
            check(exact, automate ? "SC-753: Latch automation releases each voice at the event frame"
                                  : "SC-753: switching Latch off releases each voice at the next block start");
            f.play({note(EventType::NoteOn, 2, 68, 3), note(EventType::NoteOff, 11, 68, 3)});
            check(f.instrument.count == 2 && f.instrument.received[0].type == EventType::NoteOn &&
                      f.instrument.received[1].type == EventType::NoteOff &&
                      f.instrument.received[1].frame == (releaseTrigger ? 59 : 50),
                  "SC-753: the next note uses its duration with no duplicate release");
        }
    }
    auto d = load("note-length");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Latch", 1);
    set(*d, "Trigger", 1);
    set(*d, "Time", 1);
    f.play({note(EventType::NoteOn, 0), note(EventType::NoteOn, 1, 65, 2), note(EventType::NoteOff, 3),
            {9, EventType::ParamValue, 0, 0, 0, 9, 0.}, note(EventType::NoteOff, 13, 65, 2)});
    check(f.instrument.count == 2 && f.instrument.received[0].dim == 65 &&
              f.instrument.received[0].frame == 13 && f.instrument.received[1].type == EventType::NoteOff &&
              f.instrument.received[1].frame == 61,
          "SC-753: a key still down at Latch off triggers a timed note without replaying earlier releases");
}
void echoRepeats() {
    auto d = load("note-echo");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Sync", 0);
    set(*d, "Time", 1);
    set(*d, "Feedback", .99);
    set(*d, "Delay Velocity", 1);
    int ons = 0, offs = 0;
    bool exact = true;
    for (int at = 0; at < 6000; at += 32) {
        if (at == 0) f.play({note(EventType::NoteOn, 0, 60, 1, 1), note(EventType::NoteOff, 5)}, 32);
        else f.play({}, std::min(32, 6000 - at));
        for (int i = 0; i < f.instrument.count; ++i) {
            const auto& e = f.instrument.received[static_cast<std::size_t>(i)];
            if (e.type == EventType::NoteOn) exact &= e.frame + at == ons++ * 48;
            if (e.type == EventType::NoteOff) exact &= e.frame + at == offs++ * 48 + 5;
        }
    }
    check(exact && ons == 125 && offs == 125, "echo repeats beyond 64 with matching releases");
    f.clock.playing = false;
    f.play({}, 256);
    check(!f.instrument.count, "cancelled echo cannot restart while stopped");
    f.clock.playing = true;
    set(*d, "Input", 1);
    set(*d, "Pitch", 7);
    set(*d, "Feedback", 0);
    f.play({note(EventType::NoteOn, 9), note(EventType::NoteOff, 19)}, 32);
    check(!f.instrument.count, "echo mute consumes the original even when the copy is not due");
    f.play({}, 128);
    check(f.instrument.count == 2 && f.instrument.received[0].dim == 67 &&
              f.instrument.received[0].frame == 25 && f.instrument.received[1].frame == 35,
          "echo preserves duration across callback boundaries");
}
void arpClock() {
    auto d = load("arpeggiator");
    if (!d) return;
    Fixture f(*d);
    for (int size = 32; size <= 4096; ++size) {
        f.clock.timelineSample = 0;
        f.clock.timelineSample = 5983;
        int events = 0;
        bool exact = true;
        for (int start = 0; start < 10000; start += size) {
            const int n = std::min(size, 10000 - start);
            if (!start) f.play({note(EventType::NoteOn, 17)}, n);
            else f.play({}, n);
            for (int i = 0; i < f.instrument.count; ++i) {
                const auto& e = f.instrument.received[static_cast<std::size_t>(i)];
                exact &= start + e.frame == 17 + events * 3000 &&
                         e.type == (events % 2 ? EventType::NoteOff : EventType::NoteOn);
                ++events;
            }
        }
        if (!exact || events != 4) { check(false, "arpeggiator timing 32..4096"); return; }
    }
    check(true, "arpeggiator timing 32..4096");
    f.clock.timelineSample = 0;
    f.play({note(EventType::NoteOn, 17)}, 4096);
    check(!f.instrument.count, "sync waits for the global grid");
    f.play({}, 2048);
    check(f.instrument.count == 1 && f.instrument.received[0].frame == 1904, "next grid step at sample 6000");
    set(*d, "Sync", 0);
    set(*d, "Time", 2);
    for (int style = 0; style < 18; ++style) {
        f.clock.timelineSample = 0;
        set(*d, "Style", style);
        f.play({note(EventType::NoteOn, 0, 64), note(EventType::NoteOn, 0, 67, 2),
                note(EventType::NoteOn, 0, 60, 3)}, 288);
        std::array<int, 16> keys{};
        std::size_t n = 0;
        for (int i = 0; i < f.instrument.count; ++i) {
            const auto& e = f.instrument.received[static_cast<std::size_t>(i)];
            if (e.type == EventType::NoteOn && n < keys.size()) keys[n++] = e.dim;
        }
        check(n == (style == 14 ? 9u : 3u), "style plays the expected count");
        if (style == 0) check(keys[0] == 60 && keys[1] == 64 && keys[2] == 67, "up order");
        if (style == 1) check(keys[0] == 67 && keys[1] == 64 && keys[2] == 60, "down order");
        if (style == 7 || style == 16 || style == 17)
            check(keys[0] != keys[1] && keys[0] != keys[2] && keys[1] != keys[2], "no skipped keys");
    }
    set(*d, "Style", 0);
    f.clock.timelineSample = 0;
    f.play({note(EventType::NoteOn, 11)}, 64);
    d->prepare(48000, 4096);
    f.play({}, 64);
    check(f.instrument.count == 1 && f.instrument.received[0].frame == 43, "idempotent prepare keeps arp phase");
    set(*d, "Hold", 1);
    f.play({note(EventType::NoteOff, 0)}, 96);
    check(f.instrument.count == 2, "hold keeps the note on the grid");
    f.play({note(EventType::NoteOn, 7, 69, 8)}, 288);
    bool replaced = false;
    for (int i = 0; i < f.instrument.count; ++i) {
        const auto& e = f.instrument.received[static_cast<std::size_t>(i)];
        if (e.type == EventType::NoteOn) { replaced = true; check(e.dim == 69, "hold replaces the old set"); }
    }
    check(replaced, "hold sounds the new set");
    set(*d, "Retrigger", 2);
    f.clock.timelineSample = 23950;
    f.play({note(EventType::NoteOn, 0, 60, 1), note(EventType::NoteOn, 0, 67, 2)}, 192);
    check(f.instrument.count == 4 && f.instrument.received[2].dim == 60,
          "Beat retrigger restarts the order at the quarter boundary");
    // Chord Trigger (Style 14) with Repeats = 2 on a 3-note chord fires 2 chords (6 attacks), not 2 * 3 = 6 chords.
    auto chordArp = load("arpeggiator");
    if (chordArp) {
        Fixture cf(*chordArp);
        set(*chordArp, "Sync", 0);
        set(*chordArp, "Time", 2);
        set(*chordArp, "Style", 14);
        set(*chordArp, "Repeats", 2);
        cf.play({note(EventType::NoteOn, 0, 60, 1), note(EventType::NoteOn, 0, 64, 2),
                 note(EventType::NoteOn, 0, 67, 3)}, 960);
        int chordOns = 0;
        for (int i = 0; i < cf.instrument.count; ++i)
            if (cf.instrument.received[static_cast<std::size_t>(i)].type == EventType::NoteOn)
                ++chordOns;
        check(chordOns == 6, "Arpeggiator Chord Trigger with Repeats=2 plays 2 chords (6 notes), not 6 chords");
    }
    {
        auto hold = load("arpeggiator");
        if (hold) {
            Fixture hf(*hold);
            set(*hold, "Sync", 0);
            set(*hold, "Time", 2);
            set(*hold, "Hold", 1);
            hf.clock.timelineSample = 0;
            // Standard non-MPE MIDI (noteId == 0): release one key of a held chord,
            // re-press and release it while another key stays down, then disable Hold.
            hf.play({note(EventType::NoteOn, 0, 60, 0), note(EventType::NoteOn, 0, 67, 0)}, 64);
            hf.play({note(EventType::NoteOff, 0, 60, 0)}, 64);
            hf.play({note(EventType::NoteOn, 0, 60, 0)}, 64);
            hf.play({note(EventType::NoteOff, 0, 60, 0), note(EventType::NoteOff, 10, 67, 0)}, 64);
            set(*hold, "Hold", 0);
            hf.play({}, 256);
            hf.play({}, 256);
            int stuckOns = 0;
            for (int i = 0; i < hf.instrument.count; ++i)
                if (hf.instrument.received[static_cast<std::size_t>(i)].type == EventType::NoteOn) ++stuckOns;
            check(stuckOns == 0, "releasing a re-pressed key under Hold does not stick after Hold is turned off");
        }
    }
}
void ccControl() {
    auto d = load("cc-control");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Mod Wheel", .7);
    f.play({});
    const auto& out = f.instrument.received;
    check(f.instrument.count == 1 && out[0].type == EventType::Controller &&
          out[0].paramId == 1 && out[0].value == .7, "message-thread CC reaches the event output");
    f.play({});
    check(f.instrument.count == 0, "unchanged CC is not retransmitted");
    f.play({{27, EventType::ParamValue, 0, 0, 0, 2, .75}, {39, EventType::ParamValue, 0, 0, 0, 3, .125}});
    check(f.instrument.count == 2 && out[0].frame == 27 && out[0].paramId == 129 && out[0].value == .75 &&
          out[1].type == EventType::NoteExpression && out[1].dim == 1 && !out[1].noteId && out[1].frame == 39,
          "sample-stamped pitch wheel and global pressure use the host's wire units");
    set(*d, "Send", 1);
    f.play({note(EventType::NoteOn, 9)});
    check(f.instrument.count == 17, "Send emits three fixed and thirteen custom controls beside the note");
    set(*d, "Learn", 1);
    f.play({{7, EventType::Controller, 0, 0, 0, 74, .2}});
    check(d->getParam("4").real == 74 && d->getParam("32").real == 0, "learn CC assignment once");
}
void monitorFreeze() {
    auto d = load("midi-monitor");
    if (!d) return;
    Fixture f(*d);
    f.play({note(EventType::NoteOn, 17, 66, 19, .75)});
    check(f.instrument.count == 1 && f.instrument.received[0].frame == 17 &&
          d->getParam("2").real == 66 && d->getParam("3").real == 95, "monitor observes the incoming note and velocity");
    set(*d, "Freeze", 1);
    f.play({note(EventType::NoteOff, 7, 66, 19), note(EventType::NoteOn, 25, 72, 20)});
    check(f.instrument.count == 2 && f.instrument.received[1].dim == 72 && d->getParam("2").real == 66,
          "monitor freeze holds only the display");
    set(*d, "Freeze", 0);
    f.play({note(EventType::NoteExpression, 3, 1, 20, .625)});
    check(d->getParam("4").normalized == .625, "monitor observes MPE pressure");
}
void mpeControl() {
    auto d = load("mpe-control");
    if (!d) return;
    Fixture f(*d);
    set(*d, "Pitch", 2);
    set(*d, "Slide Mode", 1);
    f.play({note(EventType::NoteOn, 7), note(EventType::NoteExpression, 9, 0, 1, .123456789),
            note(EventType::NoteExpression, 15, 2, 1, .875)});
    auto& out = f.instrument.received;
    const auto has = [&](int frame, int dim, double v) {
        return std::any_of(out.begin(), out.begin() + f.instrument.count, [&](const auto& e) {
            return e.type == EventType::NoteExpression && e.dim == dim && e.frame == frame &&
                   std::abs(e.value - v) < 1.e-10 && e.noteId == out[0].noteId;
        });
    };
    check(has(9, 0, .246913578), "MPE pitch scaling preserves fractional semitones");
    check(has(15, 2, .5), "relative slide starts at center");
    set(*d, "Rise", 10);
    f.play({note(EventType::NoteExpression, 0, 1, 1, 1)});
    check(f.instrument.count >= 2 && out[0].value > 0 && out[0].value < out[1].value &&
          out[1].value < 1, "pressure smoothing continues into later samples");
    f.play({note(EventType::NoteOff, 7)});
    check(!f.instrument.heldNotes().any(), "MPE release stays with its transformed identity");
    {
        auto slide = load("mpe-control");
        if (slide) {
            Fixture sf(*slide);
            set(*slide, "Slide Curve", 2);
            set(*slide, "Slide Mode", 1);
            sf.play({note(EventType::NoteOn, 0, 60, 1), note(EventType::NoteExpression, 4, 2, 1, .5)});
            double initialSlide = -1;
            for (int i = 0; i < sf.instrument.count; ++i) {
                const auto& e = sf.instrument.received[static_cast<std::size_t>(i)];
                if (e.type == EventType::NoteExpression && e.dim == 2) initialSlide = e.value;
            }
            check(std::abs(initialSlide - .5) < 1.e-10,
                  "relative slide starts at center when Slide Curve is non-linear");
            set(*slide, "Slide Mode", 2);
            sf.play({note(EventType::NoteOn, 0, 62, 2), note(EventType::NoteExpression, 4, 2, 2, .5)});
            double fixedSlide = -1;
            for (int i = 0; i < sf.instrument.count; ++i) {
                const auto& e = sf.instrument.received[static_cast<std::size_t>(i)];
                if (e.type == EventType::NoteExpression && e.dim == 2) fixedSlide = e.value;
            }
            check(std::abs(fixedSlide - .25) < 1.e-10,
                  "fixed slide applies Slide Curve to the captured onset value");
        }
    }
    {
        auto smooth = load("mpe-control");
        if (smooth) {
            Fixture sf(*smooth);
            set(*smooth, "Rise", 10);
            sf.play({note(EventType::NoteOn, 0, 60, 1), note(EventType::NoteExpression, 0, 1, 1, 1),
                     note(EventType::NoteExpression, 48, 1, 1, 1)}, 96);
            double at48 = -1;
            for (int i = 0; i < sf.instrument.count; ++i) {
                const auto& e = sf.instrument.received[static_cast<std::size_t>(i)];
                if (e.type == EventType::NoteExpression && e.dim == 1 && e.frame == 48) at48 = e.value;
            }
            const double expected = 1. - std::exp(-49. / 480.);
            check(std::abs(at48 - expected) < 1.e-6,
                  "continuous MPE updates advance Rise smoothing by elapsed samples");
        }
    }
}
void delayedReleaseSurvivesRebuild() {
    struct LatentProducer final : Node {
        explicit LatentProducer(std::int32_t delaySamples) : delay(delaySamples) { enableNoteOutput(); }
        std::int32_t delay = 0;
        bool emitOn = false;
        bool emitOff = false;
        [[nodiscard]] std::int32_t latencySamples() const noexcept override { return delay; }
        void process(const NodeIo& io) noexcept override {
            if (io.blockOffset != 0 || !io.noteOutput) return;
            if (emitOn) {
                io.noteOutput->note(0, true, 0, 60, 17, .8);
                emitOn = false;
            }
            if (emitOff) {
                io.noteOutput->note(16, false, 0, 60, 17, 0.);
                emitOff = false;
            }
        }
    };

    // A delayed release can wait on the instrument itself or on a temporary
    // track head. Removing the last producer must release exactly once.
    enum class Path { Direct, ReplacedHead, Removed };
    for (const auto route : {Path::Direct, Path::ReplacedHead, Path::Removed}) {
        LatentProducer producer(200);
        MixNode head1, head2;
        Instrument instrument;
        const auto prepare = [&](Graph& graph, MixNode& head, bool remove) {
            const NodeId ni = graph.addNode(instrument, std::nullopt, 2);
            if (!remove) {
                const NodeId np = graph.addNode(producer, std::nullopt, 1);
                if (route == Path::Direct) {
                    graph.connect(np, ni);
                } else {
                    const NodeId nh = graph.addNode(head, std::nullopt, 2);
                    graph.connect(np, nh);
                    graph.connect(nh, ni);
                }
            }
            graph.setOutput(ni);
            graph.prepare(48000., 128);
            check(graph.ok(), "prepare graph for delayed release");
        };

        Graph first;
        prepare(first, head1, false);
        TransportInfo clock;
        clock.playing = true;
        AudioIo io;
        io.frames = 128;
        io.transport = &clock;
        const auto playBlock = [&](Graph& graph) {
            audio::CallbackScope cb;
            graph.process(io);
            clock.timelineSample += io.frames;
        };
        producer.emitOn = true;
        playBlock(first);
        playBlock(first);
        check(instrument.heldNotes().any(), "delayed producer note-on reaches instrument");
        producer.emitOff = true;
        playBlock(first);
        check(instrument.heldNotes().any(), "delayed producer note-off is still in flight");

        Graph rebuilt;
        prepare(rebuilt, head2, route == Path::Removed);
        {
            audio::CallbackScope cb;
            (void)rebuilt.adoptNodeHistory(first);
            (void)rebuilt.releaseArrivedNotes(first);
        }
        playBlock(rebuilt);
        playBlock(rebuilt);
        const auto& events = instrument.received;
        const auto releases = std::count_if(events.begin(), events.begin() + instrument.count,
            [](const auto& e) { return e.type == EventType::NoteOff; });
        check(!instrument.heldNotes().any() && releases == 1,
              route == Path::Direct ? "delayed producer note-off survives graph rebuild instead of sticking forever" :
              route == Path::ReplacedHead ? "delayed note-off in replaced MixNode rehomes to the surviving instrument" :
              "removing the last producer releases once without replaying the pending note-off");
    }

    // Rehoming a legacy noteId == 0 NoteOff from a replaced Track 2 MixNode must
    // release Track 2's instrument without killing an unrelated same-key note on Track 1.
    {
        struct LegacyProducer final : Node {
            explicit LegacyProducer(std::int32_t delaySamples) : delay(delaySamples) { enableNoteOutput(); }
            std::int32_t delay = 0;
            bool emitOn = false;
            bool emitOff = false;
            [[nodiscard]] std::int32_t latencySamples() const noexcept override { return delay; }
            void process(const NodeIo& io) noexcept override {
                if (io.blockOffset != 0 || !io.noteOutput) return;
                if (emitOn) {
                    (void)io.noteOutput->events.push(
                        {io.blockOffset, EventType::NoteOn, 0, 60, 0, io.noteOutput->owner, .8});
                    emitOn = false;
                }
                if (emitOff) {
                    (void)io.noteOutput->events.push(
                        {io.blockOffset + 16, EventType::NoteOff, 0, 60, 0, io.noteOutput->owner, 0.});
                    emitOff = false;
                }
            }
        };

        LegacyProducer producer2(200);
        MixNode head1, head2;
        Instrument track1Instrument, track2Instrument;
        SumNode mainBus;
        Graph first;
        const NodeId ni1 = first.addNode(track1Instrument, std::nullopt, 1);
        const NodeId np2 = first.addNode(producer2, std::nullopt, 2);
        const NodeId nh2 = first.addNode(head1, std::nullopt, 3);
        const NodeId ni2 = first.addNode(track2Instrument, std::nullopt, 3);
        const NodeId nm = first.addNode(mainBus, std::nullopt, 9);
        first.connect(ni1, nm);
        first.connect(np2, nh2);
        first.connect(nh2, ni2);
        first.connect(ni2, nm);
        first.setOutput(nm);
        first.prepare(48000., 128);

        TransportInfo clock;
        clock.playing = true;
        AudioIo io;
        io.frames = 128;
        io.transport = &clock;

        check(first.pushInputEvent(ni1, {0, EventType::NoteOn, 0, 60, 0, 0, .8}),
              "queue unrelated noteId == 0 note-on on track 1");
        producer2.emitOn = true;
        { audio::CallbackScope cb; first.process(io); }
        clock.timelineSample += 128;
        { audio::CallbackScope cb; first.process(io); }
        clock.timelineSample += 128;
        check(track1Instrument.heldNotes().any() && track2Instrument.heldNotes().any(),
              "both instruments hold pitch 60 with noteId == 0 from distinct owners");

        producer2.emitOff = true;
        { audio::CallbackScope cb; first.process(io); }
        clock.timelineSample += 128;

        Graph rebuilt;
        const NodeId rni1 = rebuilt.addNode(track1Instrument, std::nullopt, 1);
        const NodeId rnp2 = rebuilt.addNode(producer2, std::nullopt, 2);
        const NodeId rnh2 = rebuilt.addNode(head2, std::nullopt, 3);
        const NodeId rni2 = rebuilt.addNode(track2Instrument, std::nullopt, 3);
        const NodeId rnm = rebuilt.addNode(mainBus, std::nullopt, 9);
        rebuilt.connect(rni1, rnm);
        rebuilt.connect(rnp2, rnh2);
        rebuilt.connect(rnh2, rni2);
        rebuilt.connect(rni2, rnm);
        rebuilt.setOutput(rnm);
        rebuilt.prepare(48000., 128);
        {
            audio::CallbackScope cb;
            (void)rebuilt.adoptNodeHistory(first);
            (void)rebuilt.releaseArrivedNotes(first);
            rebuilt.process(io);
        }
        clock.timelineSample += 128;
        { audio::CallbackScope cb; rebuilt.process(io); }
        check(!track2Instrument.heldNotes().any(),
              "replaced MixNode legacy noteId == 0 note-off still releases its owning track instrument");
        check(track1Instrument.heldNotes().any(),
              "rehoming a noteId == 0 note-off does not kill an unrelated track's same-key note");
    }

    // Reordering a persistent Through node past the instrument on the same track
    // must still rehome delayed producer and live releases to the surviving holder.
    for (const bool liveNote : {false, true}) {
        struct LatentThrough final : Node {
            explicit LatentThrough(std::int32_t delaySamples) : delay(delaySamples) {}
            std::int32_t delay = 0;
            [[nodiscard]] std::int32_t latencySamples() const noexcept override { return delay; }
            void process(const NodeIo&) noexcept override {}
        };
        LatentProducer producer(200);
        LatentThrough latentThrough(200);
        MixNode persistentFx;
        Instrument instrument;

        Graph first;
        const NodeId ns = first.addNode(liveNote ? static_cast<Node&>(latentThrough) : static_cast<Node&>(producer),
                                        std::nullopt, 1);
        const NodeId ne = first.addNode(persistentFx, std::nullopt, 1);
        const NodeId ni = first.addNode(instrument, std::nullopt, 1);
        first.connect(ns, ne);
        first.connect(ne, ni);
        first.setOutput(ni);
        first.prepare(48000., 128);
        check(first.ok(), "prepare graph before reordering persistent Through node");

        TransportInfo clock;
        clock.playing = true;
        AudioIo io;
        io.frames = 128;
        io.transport = &clock;
        const auto playBlock = [&](Graph& graph) {
            audio::CallbackScope cb;
            graph.process(io);
            clock.timelineSample += io.frames;
        };

        constexpr std::uint64_t liveId = kLiveNoteIdPrefix | 7u;
        if (liveNote) {
            check(first.pushInputEvent(ns, {0, EventType::NoteOn, 0, 60, liveId, 0, .8}),
                  "push delayed live note-on before persistent Through node");
        } else {
            producer.emitOn = true;
        }
        playBlock(first);
        playBlock(first);
        check(instrument.heldNotes().any(), "delayed note-on reaches instrument through persistent node");

        if (liveNote) {
            check(first.pushInputEvent(ns, {16, EventType::NoteOff, 0, 60, liveId, 0, 0.}),
                  "push delayed live note-off into persistent Through node");
        } else {
            producer.emitOff = true;
        }
        playBlock(first);
        check(instrument.heldNotes().any(), "delayed note-off waits on persistent Through node");

        Graph rebuilt;
        const NodeId rns = rebuilt.addNode(liveNote ? static_cast<Node&>(latentThrough) : static_cast<Node&>(producer),
                                           std::nullopt, 1);
        const NodeId rni = rebuilt.addNode(instrument, std::nullopt, 1);
        const NodeId rne = rebuilt.addNode(persistentFx, std::nullopt, 1);
        rebuilt.connect(rns, rni);
        rebuilt.connect(rni, rne);
        rebuilt.setOutput(rne);
        rebuilt.prepare(48000., 128);
        check(rebuilt.ok(), "prepare graph after moving persistent Through node past instrument");
        {
            audio::CallbackScope cb;
            (void)rebuilt.adoptNodeHistory(first);
            (void)rebuilt.releaseArrivedNotes(first);
        }
        playBlock(rebuilt);
        playBlock(rebuilt);
        const auto& events = instrument.received;
        const auto releases = std::count_if(events.begin(), events.begin() + instrument.count,
            [](const Event& e) { return e.type == EventType::NoteOff; });
        check(!instrument.heldNotes().any() && releases == 1,
              liveNote ? "reordering a persistent Through node past the instrument still delivers a delayed live note-off"
                       : "reordering a persistent Through node past the instrument still delivers a delayed producer note-off");
    }
}
void disarmFlushesThroughMidiEffect() {
    struct Probe final : DeviceInstance {
        DeviceIdentity id{"vst3", "test.probe", "Probe", "ADI", "1"};
        int ons = 0, offs = 0;
        std::array<int,128> held{};
        bool pedal = false;
        const DeviceIdentity& identity() const noexcept override { return id; }
        bool loaded() const noexcept override { return true; }
        EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
        void process(const NodeIo& io) noexcept override {
            for (const auto& e : io.events) {
                if (e.type == EventType::Controller && e.paramId == 64) pedal = e.value >= .5;
                if (e.dim >= held.size()) continue;
                if (e.type == EventType::NoteOn) { ++ons; ++held[e.dim]; }
                else if (e.type == EventType::NoteOff && held[e.dim] > 0) { ++offs; --held[e.dim]; }
            }
            if (io.out)
                for (std::int32_t c = 0; c < io.channels; ++c)
                    if (io.out[c])
                        for (std::int32_t i = 0; i < io.frames; ++i)
                            io.out[c][io.blockOffset + i] = 0.f;
        }
    };
    for (const char* slug : {"pitch", "arpeggiator"}) {
        test::TempDirectory dir{"midi_effects", slug};
        StoreError error{};
        auto store = Store::createNewProject(dir.path() / "song.adi", error);
        if (!store) { check(false, "create disarm test song"); return; }
        auto& db = store->db();
        db.exec("UPDATE tracks SET monitor_mode=2, record_armed=1 WHERE id=2;"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(90,'vst3','test.probe','Probe','instrument');"
                "INSERT INTO device_chains(id,track_id) VALUES(90,2);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(91,90,0,90,'Probe');");
        const auto insert = prepareBuiltinInsert(*store, std::string("org.adidaw.builtin.") + slug, 2);
        check(insert.ok && commitBuiltinInsert(*store, insert).ok, "insert MIDI effect ahead of instrument");
        const bool pitchEffect = std::string_view(slug) == "pitch";
        if (pitchEffect) {
            OpRequest transpose;
            transpose.opType = "device.setParam";
            transpose.payload = {{"dev", insert.deviceId}, {"param", "1"}, {"norm", 140. / 256.}};
            check(OpJournal(*store).commit(transpose).ok, "transpose live notes up an octave");
        } else {
            OpRequest fast;
            fast.opType = "device.setParam";
            fast.payload = {{"dev", insert.deviceId}, {"param", "2"}, {"norm", 0.0}}; // Sync off
            check(OpJournal(*store).commit(fast).ok, "turn off arpeggiator sync");
            OpRequest rate;
            rate.opType = "device.setParam";
            rate.payload = {{"dev", insert.deviceId}, {"param", "3"}, {"norm", 0.0}}; // fast free rate
            check(OpJournal(*store).commit(rate).ok, "set fast arpeggiator rate");
        }
        Probe* probe = nullptr;
        Session session;
        auto loader = withBuiltinDevices([&](const DeviceRequest&, std::string&) -> std::unique_ptr<DeviceInstance> {
            auto p = std::make_unique<Probe>();
            probe = p.get();
            return p;
        });
        check(session.load(*store, loader, {2, 48000, 128}), "load live MIDI effect session");
        if (!probe) return;
        std::array<float, 128> l{}, r{};
        float* out[]{l.data(), r.data()};
        std::int64_t sample = 0;
        const auto step = [&](int blocks) {
            for (int b = 0; b < blocks; ++b) {
                AudioIo io;
                io.out = out; io.numOut = 2; io.frames = 128; io.streamTimeSamples = sample;
                session.process(io);
                sample += 128;
            }
        };
        check(session.enqueueMidiInput(sample, {0, EventType::NoteOn, 0, 60, 1, 0, .75}), "play live key");
        check(session.enqueueMidiInput(sample, {0, EventType::Controller, 0, 0, 0, 64, 1}), "press pedal");
        step(6);
        check(probe->pedal && probe->ons >= 1 && (!pitchEffect || probe->held[72] == 1),
              "MIDI effect delivers the pedal and the processed attack to the instrument");
        // Both ways of ending monitoring must release the effect's transformed voices.
        db.exec(pitchEffect ? "UPDATE tracks SET monitor_mode=0 WHERE id=2"
                            : "UPDATE tracks SET record_armed=0 WHERE id=2");
        check(session.refresh(*store), "stop monitoring while key and pedal are held");
        step(2);
        const int onsAfterDisarm = probe->ons;
        step(16);
        check(!probe->pedal && probe->offs == probe->ons && probe->ons == onsAfterDisarm,
              "disarming flushes through the MIDI effect with no hanging note or runaway arpeggiator");
    }
}
} // namespace
void adi::test::countReplacedNew() noexcept { if (audio::onAudioThread) ++allocations; }
int main() {
    pitch();
    fullInstrument();
    midBlockWrap();
    chainBypass();
    lifetime("pitch");
    liveScaleChange();
    scaleMap();
    lifetime("scale");
    randomReplay();
    lifetime("random");
    velocityRange();
    lifetime("velocity");
    chordVoices();
    lifetime("chord");
    noteLength();
    unlatchNoteLength();
    lifetime("note-length");
    echoRepeats();
    lifetime("note-echo");
    arpClock();
    lifetime("arpeggiator");
    ccControl();
    lifetime("cc-control");
    monitorFreeze();
    lifetime("midi-monitor");
    mpeControl();
    lifetime("mpe-control");
    disarmFlushesThroughMidiEffect();
    delayedReleaseSurvivesRebuild();
    check(!allocations, "MIDI effects allocate nothing on the audio thread");
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
