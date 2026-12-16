// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "juce/device_model.hpp"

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
    check(instrument.count == 1 && note.dim == 50 && note.frame == 32, "no output passes the input through");
    play(EventType::NoteOff, 50);
    play(EventType::NoteOn, 60);
    const auto voice = note.noteId;
    check(instrument.count == 1 && note.type == EventType::NoteOn && note.dim == 72 && note.frame == 39 &&
          note.channel == 2 && (note.value == .75 || note.value == 95. / 127.), "SC-316: only the generated note reaches the instrument, at sample 39");
    play(EventType::NoteOff, 60);
    check(instrument.count == 1 && note.type == EventType::NoteOff && note.dim == 72 && note.frame == 39 &&
          note.noteId == voice && !instrument.heldNotes().any(), "the next block releases the generated voice");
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
}
} // namespace adi::test
