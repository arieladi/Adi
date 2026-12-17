// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/engine/transport.hpp"
#include "juce/device_model.hpp"
#include "juce/builtin_host.hpp"

namespace adi::test {
// The owned fixtures transpose by an octave seven samples into a split segment.
template<class Check>
void hostedNoteOutput(device::DeviceInstance& effect, Check check) {
    using namespace engine;
    struct Instrument final : Node {
        Event received[16]{};
        int count = 0;
        EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
        void process(const NodeIo& io) noexcept override {
            for (const auto& event : io.events)
                if (count < 16) received[count++] = event;
        }
    } instrument;
    device::DeviceNode node(effect);
    Graph graph;
    const auto id = graph.addNode(node);
    const auto target = graph.addNode(instrument);
    graph.connect(id, target);
    graph.setOutput(target);
    graph.prepare(48000, 128);
    TransportInfo clock;
    clock.playing = true;
    AudioIo io;
    io.frames = 128;
    io.transport = &clock;
    auto play = [&](EventType type, int key) {
        instrument.count = 0;
        graph.pushInputEvent(id, {32, type, 0, static_cast<std::uint16_t>(key), 19, 0, .75});
        graph.process(io);
    };
    auto& note = instrument.received[0];
    play(EventType::NoteOn, 50);
    check(instrument.count == 0 && !instrument.heldNotes().any(), "SC-316: a filtered attack stays silent");
    play(EventType::NoteOff, 50);
    check(instrument.count == 0, "SC-316: a filtered release stays silent");
    play(EventType::NoteOn, 60);
    const auto voice = note.noteId;
    check(instrument.count == 1 && note.type == EventType::NoteOn && note.dim == 72 && note.frame == 39 &&
          note.channel == 2 && (note.value == .75 || note.value == 95. / 127.), "SC-316: only the generated note reaches the instrument, at sample 39");
    play(EventType::NoteOff, 60);
    check(instrument.count == 1 && note.type == EventType::NoteOff && note.dim == 72 && note.frame == 39 &&
          note.noteId == voice && !instrument.heldNotes().any(), "the next block releases the generated voice");
    graph.pushInputEvent(id, {40, EventType::Controller, 2, 0, 0, 64, 0.});
    graph.pushInputEvent(id, {41, EventType::Controller, 2, 0, 0, 1, .5});
    graph.pushInputEvent(id, {42, EventType::Controller, 2, 0, 0, 129, .75});
    graph.pushInputEvent(id, {43, EventType::NoteExpression, 2, 1, 0, 0, .25});
    play(EventType::NoteOn, 60);
    const auto& r = instrument.received;
    check(instrument.count == 5 && note.dim == 72 && r[1].frame == 40 && r[1].paramId == 64 && r[1].value == 0 &&
          r[2].frame == 41 && r[2].paramId == 1 && r[2].value == .5 &&
          r[3].frame == 42 && r[3].paramId == 129 && r[3].value == .75 &&
          r[4].frame == 43 && r[4].type == EventType::NoteExpression && r[4].dim == 1 && r[4].value == .25,
          "SC-316: sustain up, modulation, pitch and pressure reach the instrument once beside the new note");
    play(EventType::NoteOff, 60);
    const auto release = [&](Graph& active, const char* label) {
        const auto held = note.noteId;
        instrument.count = 0;
        active.process(io);
        check(instrument.count == 1 && note.type == EventType::NoteOff && note.frame == 0 &&
              note.dim == 72 && note.channel == 2 && note.noteId == held && !instrument.heldNotes().any(), label);
    };
    play(EventType::NoteOn, 60);
    node.setBypassed(true);
    release(graph, "SC-316: bypass releases the transposed note");
    play(EventType::NoteOn, 60);
    check(instrument.heldNotes().any() && note.dim == 60, "a bypassed effect lets new notes through");
    node.setBypassed(false);
    play(EventType::NoteOff, 60);
    check(!instrument.heldNotes().any(), "an off after re-enabling releases the dry voice");
    play(EventType::NoteOn, 60);
    clock.playing = false;
    release(graph, "SC-316: transport stop releases the transposed note");
    clock.playing = true;
    play(EventType::NoteOn, 60);
    Graph replacement;
    replacement.setOutput(replacement.addNode(instrument));
    replacement.prepare(48000, 128);
    release(replacement, "SC-316: removing the effect releases its voice on the surviving instrument");
    Graph delayed;
    const auto source = delayed.addNode(node, 128);
    const auto end = delayed.addNode(instrument);
    delayed.connect(source, end);
    delayed.setOutput(end);
    delayed.prepare(48000, 128);
    instrument.count = 0;
    delayed.pushInputEvent(source, {32, EventType::NoteOn, 0, 60, 21, 0, .75});
    delayed.process(io);
    check(instrument.count == 0, "a delayed note is not played early");
    node.setBypassed(true);
    delayed.process(io);
    check(instrument.count == 0 && !instrument.heldNotes().any(), "bypass cancels a queued generated onset");
    graph.release();

    // The bypassed host must own its dry route even when Pitch already owns the note.
    rows::PluginRef ref;
    ref.format = "internal";
    ref.uid = "org.adidaw.builtin.pitch";
    ref.subtype = "midi_effect";
    DeviceRequest request;
    request.ref = &ref;
    std::string error;
    auto pitch = device::makeBuiltinDevice(request, error);
    check(pitch && pitch->setParam("1", device::ParamValue::fromNormalized(133. / 256.)), "native Pitch +5");
    if (!pitch) return;
    device::DeviceNode first(*pitch);
    Graph chain;
    const auto input = chain.addNode(first), host = chain.addNode(node), synth = chain.addNode(instrument);
    chain.connect(input, host);
    chain.connect(host, synth);
    chain.setOutput(synth);
    chain.prepare(48000, 128);
    node.setBypassed(true);
    instrument.count = 0;
    chain.pushInputEvent(input, {5, EventType::NoteOn, 0, 60, 23, 0, .75});
    chain.process(io);
    check(instrument.count == 1 && note.dim == 65 && instrument.heldNotes().any(), "Pitch through a bypassed host");
    const auto dry = note.noteId;
    node.setBypassed(false);
    clock.timelineSample += io.frames;
    instrument.count = 0;
    chain.pushInputEvent(input, {7, EventType::NoteOff, 0, 60, 23, 0, 0.});
    chain.process(io);
    check(instrument.count && note.type == EventType::NoteOff && note.dim == 65 && note.noteId == dry &&
          !instrument.heldNotes().any(), "enabling the hosted effect releases Pitch's dry key 65");
    chain.release();

    // The active host survives all four transitions. Only it can turn the
    // retired Pitch note (65) into the matching release at the instrument (77).
    enum class Transition { Locate, Wrap, Bypass, Remove };
    const auto activeHostRelease = [&](Transition change, const char* label) {
        Transport transport;
        transport.loop(0, 96000);
        transport.locate(change == Transition::Wrap ? 95744 : 89600);
        transport.play();
        clock.deviceClock = &transport;
        io.frames = 256;
        const auto render = [&](Graph& active) {
            clock.timelineSample = transport.sampleAt(0);
            clock.transportRevision = transport.revision();
            instrument.count = 0;
            active.process(io);
            transport.advance(io.frames);
        };
        first.setBypassed(false);
        chain.prepare(48000, io.frames);
        chain.pushInputEvent(input, {16, EventType::NoteOn, 0, 60, 23, 0, .75});
        render(chain);
        check(instrument.count == 1 && note.type == EventType::NoteOn && note.dim == 77 &&
              note.frame == 23 && instrument.heldNotes().any(), "Pitch +5 into active host +12 sounds key 77");
        const auto held = note.noteId;
        if (change == Transition::Locate) transport.locate(92000);
        if (change == Transition::Bypass) first.setBypassed(true);
        if (change == Transition::Remove) {
            Graph withoutPitch;
            const auto next = withoutPitch.addNode(node);
            const auto output = withoutPitch.addNode(instrument);
            withoutPitch.connect(next, output);
            withoutPitch.setOutput(output);
            withoutPitch.prepare(48000, io.frames);
            withoutPitch.pushInputEvent(next, {16, EventType::NoteOn, 0, 60, 24, 0, .75});
            withoutPitch.pushInputEvent(next, {144, EventType::NoteOff, 0, 60, 24, 0, 0.});
            render(withoutPitch);
        } else {
            if (change == Transition::Bypass)
                chain.pushInputEvent(input, {144, EventType::NoteOff, 0, 60, 23, 0, 0.});
            render(chain);
        }
        check(instrument.count && note.type == EventType::NoteOff && note.dim == 77 && note.noteId == held &&
              note.frame == 7 && !instrument.heldNotes().any(), label);
        chain.release();
    };
    activeHostRelease(Transition::Locate, "active host releases key 77 on Locate");
    activeHostRelease(Transition::Wrap, "active host releases key 77 at a block-aligned wrap");
    activeHostRelease(Transition::Bypass, "active host releases key 77 when Pitch is bypassed");
    activeHostRelease(Transition::Remove, "active host releases key 77 when Pitch is removed");
}
} // namespace adi::test
