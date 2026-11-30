// SPDX-License-Identifier: GPL-3.0-or-later
//
// VST3 hosting, exercised in the one CI job that has a plugin SDK.
//
// Split deliberately in two, because most of what is worth asserting needs no
// plugin installed and CI has none:
//
//   ALWAYS      the format manager carries VST3 and nothing else (ADR-0041);
//               a description that resolves to nothing produces a bypassed
//               placeholder rather than a null (ADR-0011); the note-expression
//               capability reports honestly (ADR-0054).
//   IF PRESENT  scan, instantiate, read parameters, round-trip state.
//
// A test that needs a plugin installed is a test that does not run, so the
// first group is the one that has to carry the weight. `--require-plugin`
// turns the second group from a skip into a failure, for a machine that is
// supposed to have one.

#include "juce/vst3_events.hpp"
#include "juce/device_bridge.hpp"
#include "juce/probe_audio.hpp"
#include "juce/probe_surge.hpp"
#include "juce/vst3_host.hpp"
#include "adi/engine/param_ops.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/digest.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/project_document.hpp"
#include "../../tests/plugin_window_undo_fixture.hpp"
#include "../../tests/temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <thread>
#include <string>
#include <cstddef>
#include <vector>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    std::printf("  %-5s %s\n", cond ? "ok" : "FAIL", what.c_str());
    if (!cond) ++g_failures;
}

}  // namespace

namespace {

/// Measure a REAL plugin changing its latency at runtime.
///
/// ADR-0082's coalescer has a 50 ms quiet period and a 500 ms ceiling, and
/// win's own note says those are guesses from synthetic fixtures. This is the
/// measurement that replaces them: drive a plugin that genuinely moves its
/// latency -- a linear-phase EQ mode switch is the canonical case -- and
/// record how many reports arrive and over what span.
/// The plugin a name means: an exact match, else an INSTRUMENT containing it,
/// else anything containing it. Substring-first picked "Surge XT Effects" for
/// "Surge XT", the same trap as 'Serum 2 FX' below -- an effect handed no
/// input is silent and proves nothing.
bool pickPlugin(const juce::KnownPluginList& list, const juce::String& want,
                juce::PluginDescription& out) {
    const auto types = list.getTypes();
    for (const auto& d : types) if (d.name.equalsIgnoreCase(want)) { out = d; return true; }
    for (const auto& d : types)
        if (d.isInstrument && d.name.containsIgnoreCase(want)) { out = d; return true; }
    for (const auto& d : types) if (d.name.containsIgnoreCase(want)) { out = d; return true; }
    return false;
}

int measureLatencyChange(adi::device::Vst3Host& host, const juce::String& want) {
    juce::KnownPluginList list;
    host.scan(host.defaultSearchPaths(), list);

    juce::PluginDescription found;
    const bool haveIt = pickPlugin(list, want, found);
    if (!haveIt) {
        std::printf("  skip  no plugin matching '%s' is installed\n", want.toRawUTF8());
        return 0;
    }

    std::string err;
    auto dev = host.makeDevice(found, 48000.0, 512, err);
    auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
    if (v3 == nullptr || !v3->loaded()) {
        std::printf("  FAIL  %s did not load: %s\n", found.name.toRawUTF8(), err.c_str());
        return 1;
    }
    v3->prepare(48000.0, 512);

    std::printf("  plugin   %s %s\n", found.name.toRawUTF8(), found.version.toRawUTF8());
    std::printf("  latency  %d samples at rest\n", v3->latencySamples());
    std::printf("  params   %d\n", v3->paramCount());

    // Find something that plausibly switches processing mode. Named by
    // pattern rather than by index, because an index is a different
    // parameter in the next version.
    const adi::device::ParamDescriptor* mode = nullptr;
    for (std::int32_t i = 0; i < v3->paramCount(); ++i) {
        const auto* d = v3->paramAt(i);
        if (d == nullptr) continue;
        const juce::String n(d->name);
        if (n.containsIgnoreCase("phase") || n.containsIgnoreCase("processing mode")
            || n.containsIgnoreCase("linear")) { mode = d; break; }
    }
    if (mode == nullptr) {
        std::printf("  skip  no phase/mode parameter found by name\n");
        return 0;
    }
    std::printf("  sweeping '%s'\n", mode->name.c_str());

    // Sweep it and watch. latencyEpoch() is bumped from
    // audioProcessorChanged, which JUCE delivers on the message thread, so
    // the loop has to be pumped or nothing arrives at all.
    struct Hit { std::int64_t ms; std::uint64_t epoch; int latency; };
    std::vector<Hit> hits;
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    std::uint64_t lastEpoch = v3->latencyEpoch();

    // RAPID FIRE, and the distinction matters. A first attempt changed the
    // parameter then pumped 400 ms before the next, and duly reported
    // ~1000 ms gaps -- which were MY sweep rate, not the plugin's. What the
    // coalescer needs to know is how a plugin behaves when a user drags a
    // mode control, so the changes go in as fast as the message loop allows
    // and the gaps measured are the plugin's own.
    const double values[] = {0.34, 0.67, 1.0, 0.34, 0.67, 1.0, 0.0};
    std::size_t next = 0;
    for (int i = 0; i < 300; ++i) {                 // ~1.5 s total
        if (next < std::size(values) && (i % 2) == 0)
            v3->setParam(mode->id,
                         adi::device::ParamValue::fromNormalized(values[next++]));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
        const std::uint64_t e = v3->latencyEpoch();
        if (e != lastEpoch) {
            lastEpoch = e;
            hits.push_back({static_cast<std::int64_t>(
                                juce::Time::getMillisecondCounterHiRes() - t0),
                            e, v3->latencySamples()});
        }
    }

    std::printf("  reports  %zu\n", hits.size());
    for (const auto& h : hits)
        std::printf("    t=%4lldms  epoch=%llu  latency=%d\n",
                    static_cast<long long>(h.ms),
                    static_cast<unsigned long long>(h.epoch), h.latency);

    if (hits.size() >= 2) {
        std::int64_t maxGap = 0, prev = hits.front().ms;
        for (const auto& h : hits) { maxGap = std::max(maxGap, h.ms - prev); prev = h.ms; }
        const std::int64_t span = hits.back().ms - hits.front().ms;
        std::printf("  BURST    span %lldms, largest gap between reports %lldms\n",
                    static_cast<long long>(span), static_cast<long long>(maxGap));
        std::printf("  -> a quiet period must EXCEED %lldms to coalesce this burst\n",
                    static_cast<long long>(maxGap));
        std::printf("  -> a ceiling must EXCEED %lldms or it cuts the burst short\n",
                    static_cast<long long>(span));
    }
    return 0;
}

}  // namespace

/// Drive a real instrument through the RAW path and check sound comes out.
///
/// Reaching `IAudioProcessor` only proves `queryInterface` worked. This
/// proves our own `ProcessData` — our buses, our `IEventList`, our
/// `IParameterChanges` — actually makes a plugin produce audio, which is the
/// whole of ADR-0073's takeover.
/// ADR-0097: what this plugin declared, and the route it got. Reported, not
/// asserted -- the right answer depends on the plugin.
void reportExpression(const adi::device::Vst3Device& v3) {
    const auto& c = v3.expressionCaps();
    const char* route = v3.expressionRoute() == adi::engine::ExpressionRoute::MpeMidi ? "MpeMidi"
                        : v3.expressionRoute() == adi::engine::ExpressionRoute::Plain ? "Plain"
                                                                                       : "NoteExpression";
    std::printf("  expression  controller=%s noteExpr=%s perChannelBend=%d -> route %s\n",
                c.controllerReachable ? "reachable" : "UNREACHABLE (separate class)",
                c.noteExpression ? "yes" : "no", c.perChannelBend(), route);
}

int renderThrough(adi::device::Vst3Host& host, const juce::String& want) {
    juce::KnownPluginList list;
    host.scan(host.defaultSearchPaths(), list);

    juce::PluginDescription found;
    const bool haveIt = pickPlugin(list, want, found);
    if (!haveIt) { std::printf("  skip  no plugin matching '%s'\n", want.toRawUTF8()); return 0; }

    std::string err;
    auto dev = host.makeDevice(found, 48000.0, 512, err);
    auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
    if (v3 == nullptr || !v3->loaded()) {
        std::printf("  FAIL  %s did not load: %s\n", found.name.toRawUTF8(), err.c_str());
        return 1;
    }
    v3->prepare(48000.0, 512);
    std::printf("  plugin  %s  raw=%s  canCarryNoteExpr=%s\n", found.name.toRawUTF8(),
                v3->usingRawProcessor() ? "yes" : "NO (fell back to JUCE)",
                v3->supportsNoteExpression() ? "yes" : "no");
    reportExpression(*v3);
    if (!v3->usingRawProcessor()) return 1;

    // CONTROL FIRST. Without this, "peak > 0" proves only that the plugin
    // makes noise, not that OUR note caused it -- a synth with a free-running
    // oscillator or a tail would pass either way. Render silence first and
    // require it to actually be silent.
    std::vector<float> ql(512, 0.0f), qr(512, 0.0f);
    float* quiet[2] = {ql.data(), qr.data()};
    adi::engine::NodeIo qio;
    qio.out = quiet; qio.channels = 2; qio.frames = 512; qio.sampleRate = 48000.0;
    double idle = 0.0;
    for (int blk = 0; blk < 10; ++blk) {
        v3->process(qio);
        for (std::size_t i = 0; i < ql.size(); ++i)
            idle = std::max(idle, std::abs((double) ql[i]));
    }
    std::printf("  idle    %.9f with no events\n", idle);
    check(idle < 1e-6, "the plugin is SILENT before any note -- so what follows is ours");

    // A note, and a 14-bit-resolution bend on it. Frames are BLOCK-relative
    // (ADR-0081); this block is one segment so the offset is zero.
    adi::engine::Event on;
    on.type = adi::engine::EventType::NoteOn;
    on.noteId = 77; on.dim = 60; on.value = 100.0 / 127.0; on.frame = 0; on.channel = 2;
    v3->pushEvent(on);
    adi::engine::Event bend;
    bend.type = adi::engine::EventType::NoteExpression;
    bend.dim = static_cast<std::uint16_t>(adi::ExpressionDim::Pitch);
    bend.noteId = 77;
    bend.value = 12.0 + 96.0 / 16384.0;      // one 14-bit LSB above an octave
    bend.frame = 8;
    v3->pushEvent(bend);

    std::vector<float> l(512, 0.0f), r(512, 0.0f);
    float* outp[2] = {l.data(), r.data()};
    adi::engine::NodeIo io;
    io.out = outp; io.channels = 2; io.frames = 512; io.sampleRate = 48000.0;

    double peak = 0.0;
    for (int blk = 0; blk < 40; ++blk) {      // ~0.4 s; synths have attacks
        v3->process(io);
        for (std::size_t i = 0; i < l.size(); ++i)
            peak = std::max(peak, std::abs((double) l[i]));
    }

    std::printf("  peak    %.6f after 40 blocks\n", peak);
    // An EFFECT handed no input is correctly silent, so asserting audio on
    // one says nothing about our ProcessData. Only an instrument can answer
    // "did our note reach it". Pointing this at 'Serum 2 FX' -- the effect
    // half of that bundle -- produced a red check that was entirely my
    // matcher picking the wrong plugin.
    if (found.isInstrument) {
        check(peak > idle * 1000.0 && peak > 1e-5,
              "the plugin produced AUDIO through our own ProcessData -- buses, "
              "IEventList and IParameterChanges all ours (ADR-0073)");
    } else {
        std::printf("  skip  %s is an effect, not an instrument; silence with no "
                    "input proves nothing either way\n", found.name.toRawUTF8());
    }
    check(v3->eventsOutOfRange() == 0, "no event was refused for landing outside its segment");
    check(v3->eventsDropped() == 0, "and none dropped for capacity");
    return 0;
}


/// SC-310: does a value the HOST sets (ADI's panel, Undo, Delete, a project's rows at open: all
/// `setParam`) reach a real plug-in's sound, as the same value sent as automation does? A held note
/// (or, on an effect, a tone in), the level measured before, after `setParam`, back, and after the
/// same value as a ParamValue event; stopped, then with the transport playing.
/// --param-reach <plugin> <parameter name> <normalized value>
int paramReach(adi::device::Vst3Host& host, const juce::String& want, const juce::String& paramName, double target) {
    juce::KnownPluginList list;
    host.scan(host.defaultSearchPaths(), list);
    juce::PluginDescription found;
    if (!pickPlugin(list, want, found)) { std::printf("  skip  no plugin matching '%s'\n", want.toRawUTF8()); return 0; }
    // Three fresh instances on the same timeline, the change at the same block: none, the value set by
    // the host, the same value as automation. A held note drifts and a compressor moves on its own, so
    // only runs that are identical but for the change can be compared.
    enum class Change { None, Host, Automation };
    struct Run {
        double level = 0.0;
        std::string name;
        double original = 0.0;
        bool ok = false;
    };
    const auto run = [&](Change change, bool playing) {
        Run out;
        std::string err;
        auto dev = host.makeDevice(found, 48000.0, 512, err);
        auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
        if (v3 == nullptr || !v3->loaded()) {
            std::printf("  FAIL  %s did not load: %s\n", found.name.toRawUTF8(), err.c_str());
            return out;
        }
        v3->prepare(48000.0, 512);
        std::int32_t index = -1;
        for (std::int32_t i = 0; i < v3->paramCount(); ++i)
            if (const auto* d = v3->paramAt(i); d != nullptr && juce::String(d->name).equalsIgnoreCase(paramName))
                index = i;
        if (index < 0) {
            std::printf("  FAIL  %s has no parameter '%s'; its level-like ones:\n", found.name.toRawUTF8(),
                        paramName.toRawUTF8());
            for (std::int32_t i = 0; i < v3->paramCount(); ++i)
                if (const auto* d = v3->paramAt(i); d != nullptr) {
                    const juce::String name(d->name);
                    if (name.containsIgnoreCase("vol") || name.containsIgnoreCase("gain") ||
                        name.containsIgnoreCase("out") || name.containsIgnoreCase("level") ||
                        name.containsIgnoreCase("mix"))
                        std::printf("        '%s'\n", d->name.c_str());
                }
            return out;
        }
        const auto* desc = v3->paramAt(index);
        const std::string id = desc->id;
        out.name = desc->name;
        out.original = v3->getParam(id).normalized;
        std::vector<float> l(512), r(512), il(512), ir(512);
        float* outp[2] = {l.data(), r.data()};
        const float* inp[2] = {il.data(), ir.data()};
        adi::engine::DeviceTransport clock;
        clock.playing = playing;
        std::int64_t at = 0;
        double phase = 0.0;
        const auto block = [&] {
            for (std::size_t i = 0; i < il.size(); ++i) { // a 220 Hz tone in, for an effect
                il[i] = ir[i] = static_cast<float>(0.25 * std::sin(phase));
                phase += 2.0 * juce::MathConstants<double>::pi * 220.0 / 48000.0;
            }
            clock.sample = at;
            clock.quarterNotes = static_cast<double>(at) / 24000.0;
            adi::engine::NodeIo io;
            io.in = inp; io.out = outp; io.channels = 2; io.frames = 512; io.sampleRate = 48000.0;
            io.deviceTransport = &clock;
            v3->process(io);
            at += 512;
        };
        if (found.isInstrument) {
            adi::engine::Event on;
            on.type = adi::engine::EventType::NoteOn; on.noteId = 1; on.dim = 48; on.value = 0.8; on.frame = 0;
            v3->pushEvent(on);
        }
        for (int b = 0; b < 30; ++b) block();
        if (change == Change::Host)
            v3->setParam(id, adi::device::ParamValue::fromNormalized(target));
        else if (change == Change::Automation) {
            adi::engine::Event automation;
            automation.type = adi::engine::EventType::ParamValue;
            automation.paramId = static_cast<std::uint32_t>(std::stoul(id));
            automation.value = target;
            automation.frame = 0;
            v3->pushEvent(automation);
        }
        for (int b = 0; b < 8; ++b) block();
        double sum = 0.0;
        std::size_t n = 0;
        for (int b = 0; b < 20; ++b) {
            block();
            for (std::size_t i = 0; i < l.size(); ++i) { sum += double(l[i]) * l[i]; ++n; }
        }
        out.level = 10.0 * std::log10(sum / double(n) + 1e-20);
        out.ok = true;
        if (change == Change::Automation) {
            // SC-311: the controller (what ADI's panel and the plug-in's window show) follows the lane.
            v3->pumpMainThread();
            const double shown = v3->getParam(id).normalized;
            std::printf("  after the lane's value and a pump, the controller shows %.3f (the lane sent %.3f)\n", shown,
                        target);
            check(std::fabs(shown - target) < 1e-3, "an automated parameter moves where it is shown (SC-311)");
        }
        return out;
    };
    int rc = 0;
    for (const bool playing : {false, true}) {
        const auto none = run(Change::None, playing);
        const auto bySet = run(Change::Host, playing);
        const auto byAutomation = run(Change::Automation, playing);
        if (!none.ok || !bySet.ok || !byAutomation.ok) return 1;
        std::printf("  %s, %s, '%s' %.3f -> %.3f: unchanged %.1f dB, set by the host %.1f dB, as automation %.1f dB\n",
                    found.name.toRawUTF8(), playing ? "playing" : "stopped", none.name.c_str(), none.original, target,
                    none.level, bySet.level, byAutomation.level);
        const bool moves = std::fabs(byAutomation.level - none.level) > 3.0;
        check(moves, "the same value as automation moves the level (else the parameter proves nothing)");
        const bool reaches = std::fabs(bySet.level - byAutomation.level) < 1.0;
        check(reaches, std::string(playing ? "playing: " : "stopped: ") +
                           "a value the host sets moves the sound as automation does");
        if (!moves || !reaches) rc = 1;
    }
    return rc;
}

/// SC-312: the sustain pedal, the mod wheel and the pitch wheel on a real VST3 synth, through ADI's
/// host. VST3 has no raw controller events: the host maps each through the plug-in's IMidiMapping to a
/// parameter. Reports what the host sees of the map, then measures: a note released with the pedal down
/// keeps sounding; a channel bend of +2 semitones moves the pitch; CC 1 and CC 7 are taken, not dropped.
/// --controllers <plugin>
int controllersProbe(adi::device::Vst3Host& host, const juce::String& want) {
    namespace pr = adi::probe;
    using adi::engine::Event;
    using adi::engine::EventType;
    juce::KnownPluginList list;
    host.scan(host.defaultSearchPaths(), list);
    juce::PluginDescription found;
    if (!pickPlugin(list, want, found)) { std::printf("  skip  no plugin matching '%s'\n", want.toRawUTF8()); return 0; }
    const auto make = [&]() -> std::unique_ptr<adi::device::DeviceInstance> {
        std::string err;
        auto dev = host.makeDevice(found, 48000.0, 512, err);
        auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
        if (v3 == nullptr || !v3->loaded()) {
            std::printf("  FAIL  %s did not load: %s\n", found.name.toRawUTF8(), err.c_str());
            return nullptr;
        }
        v3->prepare(48000.0, 512);
        return dev;
    };
    auto first = make();
    if (!first) return 1;
    auto* v3 = dynamic_cast<adi::device::Vst3Device*>(first.get());
    const auto& caps = v3->expressionCaps();
    const auto mapped = [&](int cc) { return caps.controllerParam[0][static_cast<std::size_t>(cc)] != adi::engine::kNoParam; };
    std::printf("  %s: controller reachable %s; CC 1 %s, CC 7 %s, CC 64 %s, bend %s\n", found.name.toRawUTF8(),
                caps.controllerReachable ? "yes" : "NO", mapped(1) ? "mapped" : "unmapped",
                mapped(7) ? "mapped" : "unmapped", mapped(64) ? "mapped" : "unmapped",
                caps.bendParam[0] != adi::engine::kNoParam ? "mapped" : "unmapped");
    {
        int midiCc = 0;
        std::string firstCc;
        for (std::int32_t i = 0; i < v3->paramCount(); ++i)
            if (const auto* d = v3->paramAt(i); d != nullptr && d->name.rfind("MIDI CC ", 0) == 0) {
                if (midiCc++ == 0) firstCc = d->name + " = " + d->id;
            }
        std::printf("  %d parameters in all; %d named \"MIDI CC c|n\" (the first: %s)\n", v3->paramCount(), midiCc,
                    firstCc.c_str());
    }
    const auto nameOf = [&](std::uint32_t id) {
        for (std::int32_t i = 0; i < v3->paramCount(); ++i)
            if (const auto* d = v3->paramAt(i); d != nullptr && d->id == std::to_string(id)) return d->name;
        return std::string("?");
    };
    std::printf("  the map: CC 1 -> '%s', CC 64 -> '%s', bend -> '%s'\n", nameOf(caps.controllerParam[0][1]).c_str(),
                nameOf(caps.controllerParam[0][64]).c_str(), nameOf(caps.bendParam[0]).c_str());
    check(mapped(1) && mapped(64) && mapped(7), "CC 1, CC 7 and CC 64 have a place in the plug-in's map");
    first.reset();

    Event on{};
    on.type = EventType::NoteOn; on.noteId = 1; on.dim = 60; on.value = 0.8; on.frame = 0; on.channel = 1;
    Event off{};
    off.type = EventType::NoteOff; off.noteId = 1; off.dim = 60; off.value = 0.0; off.frame = 0; off.channel = 1;
    // Sustain: the note released at block 10; measured over blocks 40 to 60.
    const auto releasedLevel = [&](bool pedal) {
        auto dev = make();
        if (!dev) return -200.0;
        auto* d = dynamic_cast<adi::device::Vst3Device*>(dev.get());
        std::vector<float> l(512), r(512);
        float* outp[2] = {l.data(), r.data()};
        double sum = 0.0;
        std::size_t n = 0;
        for (int b = 0; b < 60; ++b) {
            if (b == 0) d->pushEvent(on);
            if (b == 2 && pedal) {
                Event cc{};
                cc.type = EventType::Controller; cc.channel = 0; cc.paramId = 64; cc.value = 1.0; cc.frame = 0;
                d->pushEvent(cc);
            }
            if (b == 10) d->pushEvent(off);
            adi::engine::NodeIo io;
            io.out = outp; io.channels = 2; io.frames = 512; io.sampleRate = 48000.0; io.inputSilent = true;
            d->process(io);
            if (b >= 40)
                for (const float v : l) { sum += double(v) * v; ++n; }
        }
        std::printf("    %s pedal: dropped controllers %u\n", pedal ? "with" : "without", d->unsupportedControllers());
        return 10.0 * std::log10(sum / double(n) + 1e-20);
    };
    const double free = releasedLevel(false), held = releasedLevel(true);
    std::printf("  sustain: released note, without the pedal %.1f dB, with it %.1f dB\n", free, held);
    check(held > free + 20.0, "a note released with the sustain pedal down keeps sounding");
    // Pitch: a held C4, then a channel bend of +2 semitones (the pitch wheel, a channel-wide Pitch
    // expression on note 0, as ADI's MIDI input makes it).
    {
        auto dev = make();
        if (!dev) return 1;
        auto* d = dynamic_cast<adi::device::Vst3Device*>(dev.get());
        std::vector<float> l(512), r(512), all;
        float* outp[2] = {l.data(), r.data()};
        for (int b = 0; b < 60; ++b) {
            if (b == 0) d->pushEvent(on);
            if (b == 30) {
                Event bend{};
                bend.type = EventType::NoteExpression; bend.channel = 0; bend.noteId = 0;
                bend.dim = static_cast<std::uint16_t>(adi::ExpressionDim::Pitch); bend.value = 2.0; bend.frame = 0;
                d->pushEvent(bend);
            }
            if (b == 31) {
                Event cc{};
                cc.type = EventType::Controller; cc.channel = 0; cc.paramId = 1; cc.value = 0.5; cc.frame = 0;
                d->pushEvent(cc);
                cc.paramId = 7; cc.value = 0.9;
                d->pushEvent(cc);
            }
            adi::engine::NodeIo io;
            io.out = outp; io.channels = 2; io.frames = 512; io.sampleRate = 48000.0; io.inputSilent = true;
            d->process(io);
            all.insert(all.end(), l.begin(), l.end());
        }
        const double before = pr::estimateHz(all, 512 * 20, 4096, 48000.0, 100.0, 1000.0);
        const double after = pr::estimateHz(all, 512 * 45, 4096, 48000.0, 100.0, 1000.0);
        std::printf("  pitch: before the bend %.1f Hz, after +2 semitones %.1f Hz (%.0f cents); dropped controllers %u\n",
                    before, after, pr::centsBetween(after, before), d->unsupportedControllers());
        check(std::fabs(pr::centsBetween(after, before) - 200.0) < 20.0, "the pitch wheel bends the synth +2 semitones");
        check(d->unsupportedControllers() == 0, "the mod wheel and CC 7 reach the plug-in, none dropped");
    }
    return g_failures ? 1 : 0;
}

/// ADR-0098: does per-note expression reach a REAL synth as the music meant?
///
/// Every route, on a fresh instance each time, two scenes:
///   A  one note (C4) bent +12 semitones -- it must SOUND an octave up, or not
///      at all where the route drops pitch;
///   B  C4 bent +7 and E4 left alone -- MPE's whole point. A bend that lands
///      globally moves E4 to B4, and that is what this listens for.
/// Pitch is measured from the audio, not inferred from what was sent.
int mpeAcceptance(adi::device::Vst3Host& host, const juce::String& want) {
    using adi::engine::Event;
    using adi::engine::EventType;
    using adi::engine::ExpressionRoute;
    using adi::engine::RouteChoice;
    namespace pr = adi::probe;

    double worst = 0.0;
    const bool trusted = pr::selfTest(&worst);
    check(trusted, "the pitch and level measurements pass their own self-test (worst " +
                       std::to_string(worst) + " cents on a known sawtooth)");
    if (!trusted) return 1;

    juce::KnownPluginList list;
    host.scan(host.defaultSearchPaths(), list);
    juce::PluginDescription found;
    bool haveIt = false;
    for (const auto& d : list.getTypes())
        if (d.isInstrument && d.name.containsIgnoreCase(want)) { found = d; haveIt = true; break; }
    if (!haveIt) { check(false, "an INSTRUMENT matching '" + want.toStdString() + "' is installed"); return 1; }
    std::printf("  plugin  %s by %s %s\n", found.name.toRawUTF8(),
                found.manufacturerName.toRawUTF8(), found.version.toRawUTF8());

    const double sr = 48000.0;
    const int blocks = 64;                        // 0.68 s: past the attack
    const std::size_t from = 32768 - 16384, n = 16384;

    auto note = [](std::uint64_t id, int key, int chan) {
        Event e; e.type = EventType::NoteOn; e.noteId = id; e.dim = static_cast<std::uint16_t>(key);
        e.channel = static_cast<std::uint8_t>(chan); e.value = 0.8; return e;
    };
    auto bend = [](std::uint64_t id, double semis, int chan) {
        Event e; e.type = EventType::NoteExpression; e.noteId = id; e.channel = static_cast<std::uint8_t>(chan);
        e.dim = static_cast<std::uint16_t>(adi::ExpressionDim::Pitch); e.value = semis; return e;
    };

    auto off = [](std::uint64_t id, int key, int chan, std::int32_t frame) {
        Event e; e.type = EventType::NoteOff; e.noteId = id; e.dim = static_cast<std::uint16_t>(key);
        e.channel = static_cast<std::uint8_t>(chan); e.frame = frame; return e;
    };

    struct Result {
        double hzA = 0, hzD = 0;
        double l392 = 0, l330 = 0, l494 = 0, l262 = 0;      // scene B
        double c392 = 0, c330 = 0, c494 = 0, c262 = 0;      // scene C
        ExpressionRoute used{};
    };
    auto run = [&](RouteChoice choice, Result& res) -> bool {
        // Scenes C and D test allocation and the channel reset, which mean
        // something only on MpeMidi.
        const int scenes = choice == RouteChoice::MpeMidi ? 4 : 2;
        for (int scene = 0; scene < scenes; ++scene) {
            std::string err;
            auto dev = host.makeDevice(found, sr, 512, err);
            auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
            if (v3 == nullptr || !v3->loaded()) {
                check(false, "the plugin loads: " + err);
                return false;
            }
            if (scene == 0 && choice == RouteChoice::Auto) reportExpression(*v3);
            v3->setExpressionRoute(choice);
            v3->prepare(sr, 512);
            // The raw processor is acquired IN prepare (ADR-0073), so this is
            // the first moment the question has an answer.
            if (!v3->usingRawProcessor()) {
                check(false, "the raw IAudioProcessor path is live -- JUCE's fallback cannot carry any of this");
                return false;
            }
            std::vector<Event> ev;
            if (scene == 0) {
                // The controller sends it on channel 2, as an MPE controller would.
                ev = {note(1, 60, 2), bend(1, 12.0, 2)};
            } else if (scene == 1) {
                ev = {note(1, 60, 2), bend(1, 7.0, 2), note(2, 64, 3)};
            } else if (scene == 3) {
                // C: B again, but BOTH notes arrive on channel 1, as from a
                // plain keyboard. The route must still give them separate
                // member channels, or the bend lands on both.
                ev = {note(1, 60, 1), bend(1, 7.0, 1), note(2, 64, 1)};
            } else {
                // D: note 1 is bent an octave and released; 14 more notes use
                // and release channels 2..15; note 16, unbent, then lands on
                // channel 1 again -- released longest ago. Without the reset
                // before its note-on it would inherit note 1's octave.
                ev = {note(1, 60, 2), bend(1, 12.0, 2)};
                ev.push_back(off(1, 60, 2, 10));
                for (int k = 2; k <= 15; ++k) {
                    Event on = note(static_cast<std::uint64_t>(k), 40 + k, 2);
                    on.frame = 20 + 4 * k;
                    ev.push_back(on);
                    ev.push_back(off(static_cast<std::uint64_t>(k), 40 + k, 2, 22 + 4 * k));
                }
                Event last = note(16, 64, 2);
                last.frame = 120;
                ev.push_back(last);
            }
            const auto audio = pr::render(*v3, ev, blocks, 512, sr);
            res.used = v3->expressionRoute();
            if (scene == 0) {
                res.hzA = pr::estimateHz(audio, from, n, sr, 80.0, 1200.0);
            } else if (scene == 3) {
                res.c392 = pr::toneLevel(audio, from, n, sr, 392.0);
                res.c330 = pr::toneLevel(audio, from, n, sr, pr::midiHz(64));
                res.c494 = pr::toneLevel(audio, from, n, sr, pr::midiHz(71));
                res.c262 = pr::toneLevel(audio, from, n, sr, pr::midiHz(60));
            } else if (scene == 2) {
                res.hzD = pr::estimateHz(audio, from, n, sr, 80.0, 1200.0);
                check(v3->expressionRouter().sharedChannels() == 0,
                      "scene D used 16 notes on 15 channels one after another, never sharing");
            } else {
                res.l392 = pr::toneLevel(audio, from, n, sr, 392.0);
                res.l330 = pr::toneLevel(audio, from, n, sr, pr::midiHz(64));
                res.l494 = pr::toneLevel(audio, from, n, sr, pr::midiHz(71));
                res.l262 = pr::toneLevel(audio, from, n, sr, pr::midiHz(60));
            }
            check(v3->eventsDropped() == 0 && v3->eventsOutOfRange() == 0,
                  "nothing dropped or out of range in the scene");
        }
        return true;
    };

    auto describe = [&](const char* name, const Result& r) {
        const double top = std::max({r.l392, r.l330, r.l494, r.l262});
        std::printf("  %-15s A: %8.2f Hz (%+7.1f c from C5, %+7.1f c from C4)   "
                    "B: G4 %6.1f  E4 %6.1f  B4 %6.1f  C4 %6.1f dB\n",
                    name, r.hzA, pr::centsBetween(r.hzA, pr::midiHz(72)),
                    pr::centsBetween(r.hzA, pr::midiHz(60)), pr::dbRel(r.l392, top),
                    pr::dbRel(r.l330, top), pr::dbRel(r.l494, top), pr::dbRel(r.l262, top));
    };
    auto present = [](double l, double top) { return pr::dbRel(l, top) > -12.0; };
    auto absent = [](double l, double top) { return pr::dbRel(l, top) < -30.0; };

    Result autoR, plain, mpe, ne;
    if (!run(RouteChoice::Auto, autoR) || !run(RouteChoice::Plain, plain) ||
        !run(RouteChoice::MpeMidi, mpe) || !run(RouteChoice::NoteExpression, ne))
        return 1;
    std::printf("\n");
    describe("Auto", autoR);
    describe("Plain", plain);
    describe("MpeMidi", mpe);
    describe("NoteExpression", ne);
    std::printf("\n");

    check(mpe.used == ExpressionRoute::MpeMidi && plain.used == ExpressionRoute::Plain &&
              ne.used == ExpressionRoute::NoteExpression,
          "each device ran the route it was asked for");

    // WHAT A ROUTE MAY DO, AND WHAT IT MAY NOT. Whether a plugin reads a
    // route is the plugin's business: Surge XT reads MpeMidi and ignores note
    // expression, Serum 2 the reverse. What no route may ever do is sound a
    // note at a WRONG pitch -- a bend at the wrong range, or a bend that drags
    // another note with it. So each scene must come out BENT exactly as sent,
    // or UNBENT, and nothing else; and at least one route must deliver.
    enum class Heard { Bent, Unbent, Wrong };
    auto single = [&](double hz) {
        if (std::abs(pr::centsBetween(hz, pr::midiHz(72))) < 15.0) return Heard::Bent;
        if (std::abs(pr::centsBetween(hz, pr::midiHz(60))) < 15.0) return Heard::Unbent;
        return Heard::Wrong;
    };
    auto pair = [&](double g4, double e4, double b4, double c4) {
        const double top = std::max({g4, e4, b4, c4});
        if (present(g4, top) && present(e4, top) && absent(b4, top) && absent(c4, top))
            return Heard::Bent;                  // C4 moved to G4, E4 stayed
        if (present(c4, top) && present(e4, top) && absent(g4, top) && absent(b4, top))
            return Heard::Unbent;                // nothing moved
        return Heard::Wrong;                     // e.g. E4 dragged to B4
    };
    auto name = [](Heard h) {
        return h == Heard::Bent ? "bent" : (h == Heard::Unbent ? "unbent" : "WRONG");
    };

    const Heard pA = single(plain.hzA), pB = pair(plain.l392, plain.l330, plain.l494, plain.l262);
    const Heard mA = single(mpe.hzA), mB = pair(mpe.l392, mpe.l330, mpe.l494, mpe.l262);
    const Heard mC = pair(mpe.c392, mpe.c330, mpe.c494, mpe.c262);
    const Heard nA = single(ne.hzA), nB = pair(ne.l392, ne.l330, ne.l494, ne.l262);
    std::printf("  heard    Plain A %s B %s | MpeMidi A %s B %s C %s | NoteExpression A %s B %s\n",
                name(pA), name(pB), name(mA), name(mB), name(mC), name(nA), name(nB));

    // Plain: pitch has no per-note MIDI 1.0 form.
    check(pA == Heard::Unbent && pB == Heard::Unbent,
          "Plain: the bend is dropped and both notes sound unbent");

    // MpeMidi. C is B with both notes from ONE controller channel: the route
    // must allocate member channels itself, or the bend lands on both.
    check(mA != Heard::Wrong, "MpeMidi A: C4 sounds bent an octave or unbent -- never at a wrong "
                              "pitch (a missing MCM leaves Surge at +50 cents)");
    check(mB != Heard::Wrong, "MpeMidi B: no note is dragged by another's bend");
    check(mC != Heard::Wrong, "MpeMidi C: two notes from ONE controller channel still bend alone");
    check(mA == mB && mB == mC, "MpeMidi: the plugin reads the route in every scene or in none");
    std::printf("  MpeMidi D: note 16 on a reused channel sounds %.2f Hz (%+.1f c from E4)\n",
                mpe.hzD, pr::centsBetween(mpe.hzD, pr::midiHz(64)));
    check(std::abs(pr::centsBetween(mpe.hzD, pr::midiHz(64))) < 15.0,
          "MpeMidi D: a note on a REUSED member channel starts in tune -- reset, not left an "
          "octave up by the note before it");

    // NoteExpression.
    check(nA != Heard::Wrong && nB != Heard::Wrong,
          "NoteExpression: bent exactly or not at all, and never dragging another note");
    check(nA == nB, "NoteExpression: the plugin reads the route in every scene or in none");

    const bool mpeDelivers = mA == Heard::Bent, neDelivers = nA == Heard::Bent;
    const bool autoDelivers = (autoR.used == ExpressionRoute::MpeMidi && mpeDelivers) ||
                              (autoR.used == ExpressionRoute::NoteExpression && neDelivers);
    std::printf("  observe  %s reads: MpeMidi %s, NoteExpression %s; Auto chose %s, which %s\n",
                found.name.toRawUTF8(), mpeDelivers ? "YES" : "no", neDelivers ? "YES" : "no",
                autoR.used == ExpressionRoute::MpeMidi ? "MpeMidi"
                    : autoR.used == ExpressionRoute::Plain ? "Plain" : "NoteExpression",
                autoDelivers ? "DELIVERS" : "delivers NOTHING -- the user must choose");
    check(mpeDelivers || neDelivers,
          "per-note pitch reaches this synth through at least one route");

    // Measured 2026-09-21 (ADR-0098). Scene A per route.
    static const pr::Baseline kBase[] = {
        {"Surge XT", "1.3.4", "MpeMidi", "bent"},
        {"Surge XT", "1.3.4", "NoteExpression", "unbent"},
        {"Surge XT", "1.3.4", "Plain", "unbent"},
        {"Serum 2", "2.0.16", "MpeMidi", "unbent"},
        {"Serum 2", "2.0.16", "NoteExpression", "bent"},
        {"Serum 2", "2.0.16", "Plain", "unbent"},
    };
    const std::size_t nBase = sizeof kBase / sizeof kBase[0];
    const std::string pname = found.name.toStdString(), pver = found.version.toStdString();
    if (!pr::hasBaseline(kBase, nBase, pname, pver)) {
        std::printf("  (no baseline for %s %s: judged by the general rule only)\n", pname.c_str(), pver.c_str());
        return 0;
    }
    const std::pair<const char*, Heard> got[] = {{"MpeMidi", mA}, {"NoteExpression", nA}, {"Plain", pA}};
    for (const auto& g : got)
        if (const char* expected = pr::baselineFor(kBase, nBase, pname, pver, g.first))
            check(std::string(expected) == name(g.second),
                  std::string(g.first) + ": " + name(g.second) + ", as measured before (" + expected + ")");
    return 0;
}

/// ADR-0100: pressure and timbre through the VST3 host, measured on Surge XT
/// with a patch that makes each audible. Surge's VST3 state is JUCE's
/// "VST3PluginState" wrapper: the plugin's own stream is the IComponent child,
/// in JUCE's base64 -- unwrapped and rewrapped here with JUCE's own functions.
int vst3Dimensions(adi::device::Vst3Host& host, const juce::String& want) {
    using adi::engine::ExpressionRoute;
    using adi::engine::RouteChoice;
    namespace pr = adi::probe;

    juce::KnownPluginList list;
    host.scan(host.defaultSearchPaths(), list);
    juce::PluginDescription found;
    if (!pickPlugin(list, want, found) || !found.isInstrument) {
        check(false, "an INSTRUMENT matching '" + want.toStdString() + "' is installed");
        return 1;
    }

    // The plugin's own stream, out of JUCE's wrapper and back.
    auto routeState = [](std::vector<std::uint8_t>& state, adi::ExpressionDim d, std::string& why) {
        auto xml = juce::AudioProcessor::getXmlFromBinary(state.data(), static_cast<int>(state.size()));
        juce::XmlElement* comp = xml != nullptr ? xml->getChildByName("IComponent") : nullptr;
        if (comp == nullptr) { why = "no IComponent stream in JUCE's VST3 state"; return false; }
        juce::MemoryBlock mb;
        if (!mb.fromBase64Encoding(comp->getAllSubText())) { why = "the IComponent stream is not base64"; return false; }
        std::vector<std::uint8_t> raw(static_cast<const std::uint8_t*>(mb.getData()),
                                      static_cast<const std::uint8_t*>(mb.getData()) + mb.getSize());
        if (!pr::routeSurgePatch(raw, d, why)) return false;
        comp->deleteAllTextElements();
        comp->addTextElement(juce::MemoryBlock(raw.data(), raw.size()).toBase64Encoding());
        juce::MemoryBlock out;
        juce::AudioProcessor::copyXmlToBinary(*xml, out);
        state.assign(static_cast<const std::uint8_t*>(out.getData()),
                     static_cast<const std::uint8_t*>(out.getData()) + out.getSize());
        return true;
    };

    const double sr = 48000.0;
    const std::size_t from = 32768 - 16384, n = 16384;
    struct Route { const char* label; RouteChoice choice; };
    const Route routes[] = {{"MpeMidi", RouteChoice::MpeMidi}, {"Plain", RouteChoice::Plain},
                            {"NoteExpr", RouteChoice::NoteExpression}};
    const adi::ExpressionDim dims[] = {adi::ExpressionDim::Pressure, adi::ExpressionDim::Timbre};
    bool delivered[2] = {false, false};
    // Measured 2026-09-21 (ADR-0100).
    static const pr::Baseline kBase[] = {
        {"Surge XT", "1.3.4", "MpeMidi pressure", "per note"},
        {"Surge XT", "1.3.4", "MpeMidi timbre", "per note"},
        {"Surge XT", "1.3.4", "Plain pressure", "per note"},
        {"Surge XT", "1.3.4", "Plain timbre", "not delivered"},
        {"Surge XT", "1.3.4", "NoteExpr pressure", "not delivered"},
        {"Surge XT", "1.3.4", "NoteExpr timbre", "not delivered"},
    };
    const std::size_t nBase = sizeof kBase / sizeof kBase[0];
    const std::string pname = found.name.toStdString(), pver = found.version.toStdString();
    if (!pr::hasBaseline(kBase, nBase, pname, pver))
        std::printf("  (no baseline for %s %s: judged by the general rule only)\n", pname.c_str(), pver.c_str());

    std::printf("\n  %-8s %-9s %9s %9s  verdict\n", "route", "dimension", "single", "pair");
    for (const Route& rt : routes) {
        for (int di = 0; di < 2; ++di) {
            const adi::ExpressionDim d = dims[di];
            bool routed = true;
            auto render = [&](const std::vector<adi::engine::Event>& ev) {
                std::string err;
                auto dev = host.makeDevice(found, sr, 512, err);
                auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
                if (v3 == nullptr || !v3->loaded()) { routed = false; return std::vector<float>{}; }
                auto state = v3->saveState("chunk");
                std::string why;
                if (!routeState(state, d, why) || !v3->loadState("chunk", state)) {
                    std::printf("  could not route the patch: %s\n", why.c_str());
                    routed = false;
                    return std::vector<float>{};
                }
                v3->setExpressionRoute(rt.choice);
                v3->prepare(sr, 512);
                pr::render(*v3, {}, 16, 512, sr);          // let the new patch land first
                return pr::render(*v3, ev, 64, 512, sr);
            };
            // MPE's timbre neutral is CC74 64 -- see dimScenes.
            const double low = (d == adi::ExpressionDim::Timbre && rt.choice == RouteChoice::MpeMidi)
                                   ? 0.5 : 0.0;
            const pr::DimHeard h = pr::measureDimension(d, render, from, n, sr, low);
            const char* dname = d == adi::ExpressionDim::Pressure ? "pressure" : "timbre";
            std::printf("  %-8s %-9s %+8.1f %+8.1f  %s\n", rt.label, dname, h.single, h.pair,
                        pr::verdictName(h.verdict));
            std::printf("           C4 alone %+.1f/%+.1f   pair A: C4 %+.1f E4 %+.1f   pair B: C4 %+.1f E4 %+.1f\n",
                        h.c4Hi, h.c4Lo, h.c4A, h.e4A, h.c4B, h.e4B);
            check(routed, std::string(rt.label) + " " + dname + ": the patch was routed and loaded");
            check(h.verdict != pr::DimHeard::Verdict::Wrong,
                  std::string(rt.label) + " " + dname +
                      ": per note or not at all -- never applied to every note");
            if (h.verdict == pr::DimHeard::Verdict::PerNote) delivered[di] = true;
            const std::string what = std::string(rt.label) + " " + dname;
            if (const char* expected = pr::baselineFor(kBase, nBase, pname, pver, what))
                check(std::string(expected) == pr::verdictName(h.verdict),
                      what + ": " + pr::verdictName(h.verdict) + ", as measured before (" + expected + ")");
        }
    }
    std::printf("\n");
    check(delivered[0], "pressure reaches this synth per note on at least one route");
    check(delivered[1], "timbre reaches this synth per note on at least one route");
    return 0;
}

#ifdef ADI_TEST_VST3
// Diagnostic fixtures use the same mandatory child boundary as the app.
juce::Array<juce::PluginDescription> scanFixture(adi::device::Vst3Host& host) {
    juce::KnownPluginList found;
    const auto report=host.scanFile(juce::String::fromUTF8(ADI_TEST_VST3),found);
    for(const auto& failure:report.failures)
        std::printf("  fixture scan: %s: %s\n",failure.path.c_str(),failure.error.c_str());
    return found.getTypes();
}

/// ADR-0100: the fixture synth (tests/fixtures/vst3_expression_synth.cpp),
/// whose edit controller IS reachable. Everything ADR-0097 built for such a
/// plugin -- reading its capabilities, Auto's choice, MpeMidi's IMidiMapping
/// parameter path, the physical-UI mapping's custom types -- runs here for the
/// first time, and is judged by ear. Needs no installed plugin, so CI's
/// Windows JUCE job runs it.
/// ADR-0110 d3 and ADR-0124, against a real VST3 through JUCE: the fixture's
/// own window drags Drive from 0.2 to 0.7 (beginEdit, forty performEdits,
/// endEdit), which must become ONE op with the right inverse; the undo's set
/// must reach the plugin; and neither our own set nor the plugin's echoes of it
/// -- one at once, one later -- may become an op. Planted and watched fail:
/// the host's set unmuted, the gesture callbacks dropped, and `applied`
/// without its echo guard.
void fixtureGesture(adi::device::Vst3Host& host) {
    std::printf("\n[ADR-0110 d3] a knob moved inside the plugin's window is one op; undo reaches the plugin without an echo\n");
    const auto types=scanFixture(host);
    const juce::PluginDescription* plain = nullptr;
    for (const auto& t : types) if (t.name == "ADI Test Plain") plain = &t;
    check(plain != nullptr, "the Plain fixture is in the bundle");
    if (plain == nullptr) return;

    std::string err;
    // The device is declared before the glue: it must outlive it (ADR-0124).
    std::unique_ptr<adi::device::DeviceInstance> dev = host.makeDevice(*plain, 48000.0, 512, err);
    auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
    check(v3 != nullptr && v3->loaded(), "the fixture loads: " + err);
    if (v3 == nullptr || !v3->loaded()) return;

    std::string driveId;
    for (std::int32_t i = 0; i < v3->paramCount(); ++i)
        if (const auto* d = v3->paramAt(i); d != nullptr && d->name == "Drive") driveId = d->id;
    check(!driveId.empty(), "the fixture declares Drive");
    if (driveId.empty()) return;
    check(std::fabs(v3->getParam(driveId).normalized - 0.2) < 1e-6, "Drive starts at 0.2");

    adi::engine::ParamOps ops;
    check(ops.attach(1, *v3), "the parameter-op glue is attached");

    auto* comp = static_cast<Steinberg::Vst::IComponent*>(v3->rawComponent());
    Steinberg::Vst::IEditController* ec = nullptr;
    if (comp != nullptr)
        comp->queryInterface(Steinberg::Vst::IEditController::iid, reinterpret_cast<void**>(&ec));
    check(ec != nullptr, "its edit controller is reachable (ADR-0100)");
    if (ec == nullptr) return;

    // --- the user drags Drive in the plugin's window ------------------------
    ec->setParamNormalized(4001 /* kGestureTrigger */, 1.0);
    std::vector<adi::OpRequest> out;
    const std::size_t n = ops.drain(10000, out);
    check(n == 2, "one gesture is two requests -- the first-touch opener and ONE edit, not forty: got " +
                      std::to_string(n));
    if (out.size() == 2) {
        check(out[0].payload.value("param", std::string()) == driveId, "both on Drive");
        check(std::fabs(out[0].payload.value("norm", -1.0) - 0.2) < 1e-6, "the opener carries where the drag started: 0.2");
        check(std::fabs(out[1].payload.value("norm", -1.0) - 0.7) < 1e-6, "the edit carries where it ended: 0.7");
    }
    const auto* cs = ops.captureStats(1);
    // `stats()` refreshes the producer's counters when it is CALLED, so a held
    // pointer reads a stale `pushed`: ask again each time.
    auto pushed = [&ops]() -> long long {
        const auto* st = ops.captureStats(1);
        return st != nullptr ? static_cast<long long>(st->pushed) : -1;
    };
    check(cs != nullptr && cs->implicitEdits == 0,
          "bracketed by beginEdit/endEdit: an explicit gesture, not a coalesced one");
    check(pushed() == 42,
          "forty-two broadcasts arrived: begin, forty values, end -- got " +
              std::to_string(pushed()));
    check(std::fabs(v3->getParam(driveId).normalized - 0.7) < 1e-6, "JUCE's parameter followed the plugin to 0.7");

    // --- undo: the edit's inverse goes back through applied() ---------------
    const adi::Payload undo = {{"dev", 1}, {"param", driveId}, {"norm", 0.2}};
    check(ops.applied(undo, 20000), "the undo sets the plugin");
    check(std::fabs(v3->getParam(driveId).normalized - 0.2) < 1e-6, "JUCE's parameter is back at 0.2");
    check(std::fabs(ec->getParamNormalized(4000 /* kDrive */) - 0.2) < 1e-6,
          "the plugin's controller received it at once: JUCE 9 hands a host set over synchronously");
    std::vector<adi::OpRequest> after;
    ops.drain(20100, after);   // the capture's counters are the consumer's: read them after a drain
    check(pushed() == 42,
          "and the plugin's immediate echo landed inside our own set, which is muted: nothing broadcast -- "
          "pushed " + std::to_string(pushed()) + ", swallowed " +
          std::to_string(cs != nullptr ? cs->echoesSwallowed : -1));

    // A plugin that echoes LATER, from its own timer: the capture's guard.
    ec->setParamNormalized(4002 /* kDeferredEcho */, 1.0);
    ops.drain(20200, after);   // the echo, inside the guard's lifetime
    ops.drain(21000, after);   // and past the quiet window, so nothing is left open
    check(pushed() == 43, "the deferred echo arrived through JUCE's listener: pushed " +
                                                 std::to_string(pushed()));
    check(cs != nullptr && cs->echoesSwallowed == 1,
          "and the guard swallowed it: " + std::to_string(cs != nullptr ? cs->echoesSwallowed : -1));
    check(after.empty(), "the undo produced no op, from either echo -- got " + std::to_string(after.size()));
    ec->release();
}

void fixtureWindowStateUndo(adi::device::Vst3Host& host) {
    std::printf("\n[HI-07] native VST3 editor state and project history\n");
    const auto types = scanFixture(host);
    const auto found = std::find_if(types.begin(), types.end(), [](const auto& type) {
        return type.name == "ADI Test Plain";
    });
    check(found != types.end(), "the native Plain VST3 fixture is available");
    if (found == types.end()) return;
    const auto ident = adi::device::identityOf(*found);
    const adi::test::TempDirectory scratch("vst3_probe", "window-undo-state");
    const auto loader = [&](const adi::engine::DeviceRequest& request, std::string& error)
        -> std::unique_ptr<adi::device::DeviceInstance> {
        if (request.ref == nullptr || request.ref->uid != ident.uid) return {};
        return host.makeDevice(*found, request.sampleRate, request.maxFrames, error);
    };
    adi::rows::PluginRef reference;
    reference.format = ident.format;
    reference.uid = ident.uid;
    reference.name = ident.name;
    reference.vendor = ident.vendor;
    reference.version = ident.version;
    reference.subtype = "instrument";
    reference.pathHint = ADI_TEST_VST3;
    constexpr std::int64_t track = 2;
    const auto start = [&](const char* name) -> std::unique_ptr<adi::ui::ProjectDocument> {
        std::string error;
        auto doc = adi::ui::ProjectDocument::open(scratch.path() / name, true, loader, error);
        if (!doc || !doc->insertPlugin(reference, track) || !doc->capturePluginState()) {
            check(false, "prepare native fixture project: " + (doc ? doc->error() : error));
            return {};
        }
        return doc;
    };
    const auto fixtureId = [&](adi::ui::ProjectDocument& doc) {
        const auto current = doc.parameterFeed().current();
        const auto entry = std::find_if(current->begin(), current->end(), [&](const auto& panel) {
            return panel.name == ident.name && panel.track == track;
        });
        return entry == current->end() ? std::int64_t{0} : entry->id;
    };
    const auto chunk = [](adi::ui::ProjectDocument& doc, std::int64_t id) {
        const auto* plugin = doc.session().instanceFor(id);
        return plugin ? plugin->saveState("chunk") : std::vector<std::uint8_t>{};
    };
    const auto editController = [](adi::ui::ProjectDocument& doc, std::int64_t id) -> Steinberg::Vst::IEditController* {
        auto* plugin = dynamic_cast<adi::device::Vst3Device*>(doc.session().instanceFor(id));
        auto* component = plugin ? static_cast<Steinberg::Vst::IComponent*>(plugin->rawComponent()) : nullptr;
        Steinberg::Vst::IEditController* controller = nullptr;
        if (component == nullptr || component->queryInterface(Steinberg::Vst::IEditController::iid,
                reinterpret_cast<void**>(&controller)) != Steinberg::kResultOk || controller == nullptr)
            return nullptr;
        return controller;
    };
    const auto send = [&](adi::ui::ProjectDocument& doc, std::int64_t id, Steinberg::Vst::ParamID param, double value) {
        auto* controller = editController(doc, id);
        if (!controller) return false;
        const bool accepted = controller->setParamNormalized(param, value) == Steinberg::kResultOk;
        controller->release();
        return accepted;
    };
    const auto patch = [&](adi::ui::ProjectDocument& doc, std::int64_t id) {
        auto* controller = editController(doc, id);
        if (!controller) return -1;
        const auto value = controller->getParamNormalized(4004 /* kPatch */);
        controller->release();
        return static_cast<int>(std::lround(value * 127));
    };
    const auto drive = [](adi::ui::ProjectDocument& doc, std::int64_t id) {
        const auto* plugin = doc.session().instanceFor(id);
        if (plugin)
            for (std::int32_t i = 0; i < plugin->paramCount(); ++i)
                if (const auto* parameter = plugin->paramAt(i); parameter && parameter->name == "Drive")
                    return plugin->getParam(parameter->id).normalized;
        return -1.0;
    };
    const auto begin = [](adi::ui::ProjectDocument& doc, std::int64_t id) { return doc.beginPluginEditorState(id); };
    const auto end = [](adi::ui::ProjectDocument& doc, std::int64_t id) { return doc.endPluginEditorState(id); };
    const auto undo = [](adi::ui::ProjectDocument& doc) {
        const bool ok = doc.ops().undo().ok && doc.synchronise();
        doc.tick(1);
        return ok;
    };
    const auto redo = [](adi::ui::ProjectDocument& doc) {
        const bool ok = doc.ops().redo().ok && doc.synchronise();
        doc.tick(1);
        return ok;
    };
    constexpr Steinberg::Vst::ParamID silentPatch = 4008, nativeGesture = 4001, browserPreset = 4003;

    if (auto doc = start("close.adi")) {
        const auto id = fixtureId(*doc);
        const auto opening = chunk(*doc, id);
        const auto before = adi::History(doc->store()).head();
        const auto digest = adi::test::pluginEditorProjectDigest(doc->store());
        check(!opening.empty() && begin(*doc, id) && end(*doc, id) && adi::History(doc->store()).head() == before,
              "opening and closing the untouched native editor leaves its history unchanged");
        check(begin(*doc, id) && send(*doc, id, silentPatch, .15) && send(*doc, id, silentPatch, .35),
              "the native editor makes several silent opaque changes");
        doc->tick(1000);
        const auto changed = chunk(*doc, id);
        check(!changed.empty() && changed != opening && adi::History(doc->store()).head() == before && end(*doc, id) &&
              adi::History(doc->store()).head() != before, "several changes to the real VST3 chunk become one close step");
        const auto after = adi::test::pluginEditorProjectDigest(doc->store());
        check(undo(*doc) && adi::History(doc->store()).head() == before && chunk(*doc, id) == opening &&
              adi::test::pluginEditorProjectDigest(doc->store()) == digest, "one Undo restores the opening VST3 chunk and digest");
        check(redo(*doc) && chunk(*doc, id) == changed && adi::test::pluginEditorProjectDigest(doc->store()) == after,
              "Redo restores the exact native closing chunk and digest");
    }
    if (auto doc = start("save-open.adi")) {
        const auto id = fixtureId(*doc);
        const auto opening = chunk(*doc, id);
        const auto before = adi::History(doc->store()).head();
        check(begin(*doc, id) && send(*doc, id, silentPatch, .42), "change the real editor before Save");
        const auto changed = chunk(*doc, id);
        const auto savedPath = scratch.path() / "saved.adi";
        std::string error;
        auto saved = doc->saveCopy(savedPath) ? adi::ui::ProjectDocument::open(savedPath, false, loader, error) : nullptr;
        check(saved && changed != opening && chunk(*saved, id) == changed,
              "Save while open reopens with the present native plug-in chunk");
        check(adi::History(doc->store()).head() == before,
              "Save while open keeps the native editor step pending");
        const bool editedAgain = send(*doc, id, silentPatch, .52);
        const auto closing = chunk(*doc, id);
        check(editedAgain && closing != changed && end(*doc, id) && undo(*doc) &&
              adi::History(doc->store()).head() == before && chunk(*doc, id) == opening &&
              redo(*doc) && chunk(*doc, id) == closing,
              "the open-window Save does not move the original native editor Undo baseline");
    }
    if (auto doc = start("undo-open.adi")) {
        const auto id = fixtureId(*doc);
        const auto opening = chunk(*doc, id);
        const auto before = adi::History(doc->store()).head();
        check(begin(*doc, id) && send(*doc, id, silentPatch, .57), "make a pending native opaque editor change");
        const auto changed = chunk(*doc, id);
        check(undo(*doc) && adi::History(doc->store()).head() == before && chunk(*doc, id) == opening &&
              adi::History(doc->store()).nextRedo().has_value() && redo(*doc) && chunk(*doc, id) == changed,
              "project Undo first writes the open VST3 editor step then undoes it, and Redo restores it");
        const auto after = adi::History(doc->store()).head();
        check(end(*doc, id) && adi::History(doc->store()).head() == after,
              "closing the native editor after project Undo/Redo writes no duplicate step");
    }
    if (auto doc = start("visible-only.adi")) {
        const auto id = fixtureId(*doc);
        const auto before = adi::History(doc->store()).head();
        check(begin(*doc, id) && send(*doc, id, nativeGesture, 1) && doc->settleParameters() &&
              std::fabs(drive(*doc, id) - .7) < 1e-6 && adi::History(doc->store()).head() != before,
              "a native Drive gesture inside an editor makes one host-visible step");
        const auto gesture = adi::History(doc->store()).head();
        check(end(*doc, id) && adi::History(doc->store()).head() == gesture &&
              undo(*doc) && adi::History(doc->store()).head() == before && std::fabs(drive(*doc, id) - .2) < 1e-6 &&
              redo(*doc) && adi::History(doc->store()).head() == gesture && std::fabs(drive(*doc, id) - .7) < 1e-6,
              "closing after only a native Drive gesture adds no step and that gesture still undoes and redoes once");
    }
    if (auto doc = start("gesture.adi")) {
        const auto id = fixtureId(*doc);
        const auto before = adi::History(doc->store()).head();
        check(patch(*doc, id) == 0 && begin(*doc, id) && send(*doc, id, silentPatch, .61) &&
              patch(*doc, id) == 77 && send(*doc, id, nativeGesture, 1) &&
              doc->settleParameters() && std::fabs(drive(*doc, id) - .7) < 1e-6 &&
              adi::History(doc->store()).head() != before,
              "a host-visible native Drive gesture commits its own step while the silent patch stays pending");
        const auto gesture = adi::History(doc->store()).head();
        check(end(*doc, id) && undo(*doc) && adi::History(doc->store()).head() == gesture &&
              patch(*doc, id) == 0 && std::fabs(drive(*doc, id) - .7) < 1e-6,
              "undoing the opaque editor step preserves the separate latest native Drive gesture");
        check(undo(*doc) && adi::History(doc->store()).head() == before && patch(*doc, id) == 0 &&
              std::fabs(drive(*doc, id) - .2) < 1e-6,
              "one further Undo reverses the single host-visible Drive gesture");
    }
    if (auto doc = start("preset.adi")) {
        const auto id = fixtureId(*doc);
        const auto opening = chunk(*doc, id);
        const auto before = adi::History(doc->store()).head();
        check(begin(*doc, id) && send(*doc, id, browserPreset, 1), "choose an actual VST3 preset that signals restartComponent");
        doc->tick(1000);
        check(chunk(*doc, id) != opening && adi::History(doc->store()).head() == before && end(*doc, id) &&
              undo(*doc) && adi::History(doc->store()).head() == before && chunk(*doc, id) == opening,
              "signaled VST3 bulk state inside an editor also waits for its single window step");
    }
    if (auto doc = start("copy-open.adi")) {
        const auto id = fixtureId(*doc);
        const auto before = adi::History(doc->store()).head();
        const auto digest = adi::digestProject(doc->store()).text;
        check(begin(*doc, id) && send(*doc, id, silentPatch, .74), "make a silent real VST3 editor change before Copy");
        const auto changed = chunk(*doc, id);
        adi::DeviceCopy copy;
        const bool copied = doc->copyDevice(id, copy);
        check(copied && adi::History(doc->store()).head() == before && adi::digestProject(doc->store()).text == digest,
              "Copying the edited real VST3 produces no source change or Undo step");
        check(send(*doc, id, silentPatch, .275) && copied && doc->pasteDevice(copy, 3, {}),
              "the live native VST3 clipboard copy can be pasted in an independent MIDI track");
        const auto current = doc->parameterFeed().current();
        const auto pasted = std::find_if(current->begin(), current->end(), [&](const auto& panel) {
            return panel.track == 3 && panel.name == ident.name;
        });
        check(pasted != current->end() && chunk(*doc, pasted->id) == changed,
              "pasting restores the real VST3 chunk at Copy time after the source changes again");
    }
}

/// ADR-0142 against a real VST3 through JUCE, the session and the journal.
/// The fixture's own preset browser picks patch 7 and moves Drive with no
/// gesture, then says restartComponent(kParamValuesChanged). That must be ONE
/// transaction of `device.loadState` (the chunk it replaced, then the new one)
/// and no parameter op; a second session must load it back; undo must put the
/// plugin's patch back; neither the plugin's answer to our load nor its late
/// answer may become an op; and a Drive drag after the preset must survive a
/// reload on top of the chunk.
void fixtureState(adi::device::Vst3Host& host) {
    std::printf("\n[ADR-0142] a preset picked in the plugin's browser is one op; the project reloads it; undo reaches the plugin\n");
    const auto types=scanFixture(host);
    const juce::PluginDescription* plain = nullptr;
    for (const auto& t : types) if (t.name == "ADI Test Plain") plain = &t;
    check(plain != nullptr, "the Plain fixture is in the bundle");
    if (plain == nullptr) return;
    const adi::device::DeviceIdentity ident = adi::device::identityOf(*plain);

    // Declared first: the store and every session close before it goes.
    const adi::test::TempDirectory scratch("vst3_probe", "state");
    adi::StoreError se = adi::StoreError::Ok;
    auto store = adi::Store::create(scratch.path() / "state.adi", se);
    check(store != nullptr, "a project is created");
    if (!store) return;
    adi::OpJournal j(*store);
    auto commit1 = [&](const char* type, adi::Payload p) {
        adi::OpRequest r;
        r.opType = type;
        r.payload = std::move(p);
        const adi::CommitResult res = j.commit(r);
        check(res.ok, std::string(type) + ": " + res.error);
    };
    commit1("track.create", {{"id", 1}, {"kind", "midi"}, {"name", "Keys"}});
    commit1("track.create", {{"id", 9}, {"kind", "master"}, {"name", "Master"}, {"index", 1}});
    try {
        SQLite::Statement st(store->db(),
            "INSERT INTO plugin_refs(id, format, uid, vendor, name, version, subtype, path_hint) "
            "VALUES (1, 'vst3', ?, ?, ?, ?, 'instrument', ?)");
        st.bind(1, ident.uid);
        st.bind(2, ident.vendor);
        st.bind(3, ident.name);
        st.bind(4, ident.version);
        st.bind(5, std::string(ADI_TEST_VST3));
        st.exec();
    } catch (const std::exception& e) {
        check(false, std::string("the plugin_refs row: ") + e.what());
        return;
    }
    commit1("chain.create", {{"id", 10}, {"track", 1}});
    commit1("device.insert", {{"id", 100}, {"chain", 10}, {"ord", 0}, {"ref", 1}, {"name", "Plain"}});

    auto loader = [&](const adi::engine::DeviceRequest& rq,
                      std::string& err) -> std::unique_ptr<adi::device::DeviceInstance> {
        if (rq.ref == nullptr || rq.ref->uid != ident.uid) { err = "not the fixture"; return nullptr; }
        return host.makeDevice(*plain, rq.sampleRate, rq.maxFrames, err);
    };
    auto rowHash = [&]() -> std::string {
        SQLite::Statement st(store->db(),
            "SELECT state_hash FROM plugin_state WHERE device_id = 100 AND stream_role = 'chunk'");
        return st.executeStep() ? st.getColumn(0).getString() : std::string("(none)");
    };
    auto idOf = [](const adi::device::DeviceInstance& d, const char* name) {
        for (std::int32_t i = 0; i < d.paramCount(); ++i)
            if (const auto* p = d.paramAt(i); p != nullptr && p->name == name) return p->id;
        return std::string();
    };
    constexpr double kPatchStep = 1.0 / 127.0;
    auto patchOf = [&](const adi::device::DeviceInstance& d) {
        return static_cast<int>(std::lround(d.getParam(idOf(d, "Patch")).normalized / kPatchStep));
    };
    auto driveOf = [&](const adi::device::DeviceInstance& d) { return d.getParam(idOf(d, "Drive")).normalized; };

    // The session first, the glue second: the devices outlive the glue (ADR-0124).
    adi::engine::Session s;
    check(s.load(*store, loader, adi::engine::SessionSpec{}), "the session loads: " + s.error());
    auto* v3 = dynamic_cast<adi::device::Vst3Device*>(s.instanceFor(100));
    check(v3 != nullptr && v3->loaded(), "the fixture is device 100");
    if (v3 == nullptr || !v3->loaded()) return;
    check(!idOf(*v3, "Patch").empty() && !idOf(*v3, "Drive").empty(), "it declares Patch and Drive");
    check(patchOf(*v3) == 0 && std::fabs(driveOf(*v3) - 0.2) < 1e-6, "patch 0, Drive 0.2");
    check(v3->stateRoles() == std::vector<std::string>{"chunk"}, "one state role: chunk");
    const std::vector<std::uint8_t> baselineBytes = v3->saveState("chunk");
    check(!baselineBytes.empty(), "and JUCE hands back a chunk: " + std::to_string(baselineBytes.size()) + " bytes");

    adi::engine::ParamOps ops;
    check(ops.attachSession(s) == 1, "the glue is attached");

    auto* comp = static_cast<Steinberg::Vst::IComponent*>(v3->rawComponent());
    Steinberg::Vst::IEditController* ec = nullptr;
    if (comp != nullptr)
        comp->queryInterface(Steinberg::Vst::IEditController::iid, reinterpret_cast<void**>(&ec));
    check(ec != nullptr, "its edit controller is reachable (ADR-0100)");
    if (ec == nullptr) return;

    // --- the user picks a preset in the plugin's window ----------------------
    const std::uint64_t epoch0 = v3->stateEpoch();
    ec->setParamNormalized(4003 /* kPresetTrigger */, 1.0);
    check(v3->stateEpoch() == epoch0 + 1, "the plugin's restartComponent reached us as ONE boundary: epoch " +
                                               std::to_string(v3->stateEpoch() - epoch0));
    check(patchOf(*v3) == 7 && std::fabs(driveOf(*v3) - 0.45) < 1e-6,
          "JUCE re-read the parameters: patch 7, Drive 0.45 -- got " + std::to_string(patchOf(*v3)) + ", " +
              std::to_string(driveOf(*v3)));
    const auto callbackHead = j.headSeq();
    check(!adi::History(*store).undo().ok && !store->saveAs(scratch.path() / "inflight.adi").ok &&
              j.headSeq() == callbackHead,
          "HI-01 real unmuted VST3 restart fences navigation before the owner drains it");
    std::vector<adi::OpRequest> out;
    ops.drain(1000, out);
    check(!out.empty() && out.front().capturedTransaction && !adi::History(*store).undo().ok,
          "HI-01 actual VST3 preset transfers its callback reservation to a typed retained gesture");
    long long loads = 0, sets = 0;
    for (const auto& r : out) (r.opType == "device.loadState" ? loads : sets) += 1;
    check(loads == 2 && sets == 0,
          "one preset is two device.loadState -- the chunk it replaced, then the new one -- and no "
          "parameter op: got " + std::to_string(loads) + " and " + std::to_string(sets));
    const auto* cs = ops.captureStats(100);
    check(cs != nullptr && cs->absorbed >= 1,
          "the preset's value broadcasts were absorbed into it: " + std::to_string(cs ? cs->absorbed : -1));
    std::string err;
    const auto changesBeforeStaging = sqlite3_total_changes64(store->db().getHandle());
    const auto blobsBeforeStaging = store->db().execAndGet("SELECT count(*) FROM state_blobs").getInt64();
    check(ops.writeBlobs(*store, err), "the complete VST3 chunks are staged for their transaction: " + err);
    check(sqlite3_total_changes64(store->db().getHandle()) == changesBeforeStaging &&
              store->db().execAndGet("SELECT count(*) FROM state_blobs").getInt64() == blobsBeforeStaging,
          "HI-01 unchanged writeBlobs bridge performs zero SQL before ordinary journal admission");
    const adi::CommitResult res = j.commit(out);
    check(res.ok, "and the pair commits as one transaction: " + res.error);
    check(ops.retryApplied(1100).state == adi::engine::AppliedDeliveryState::Idle,
          "HI-01 actual VST3 own preset receipt acknowledges without another state capture");
    const std::string presetHash = out.size() == 2 ? out[1].payload.value("hash", std::string()) : "";
    check(!presetHash.empty() && rowHash() == presetHash, "plugin_state holds the preset's chunk");

    // --- a second session, from the file ---------------------------------------
    {
        adi::engine::Session s2;
        check(s2.load(*store, loader, adi::engine::SessionSpec{}), "a second session loads: " + s2.error());
        check(s2.stats().statesLoaded == 1, "statesLoaded 1: got " + std::to_string(s2.stats().statesLoaded));
        const auto* d2 = s2.instanceFor(100);
        check(d2 != nullptr && patchOf(*d2) == 7 && std::fabs(driveOf(*d2) - 0.45) < 1e-6,
              "its fixture came up on patch 7 with Drive 0.45 -- the chunk, through JUCE, byte for byte");
    }

    // --- undo ----------------------------------------------------------------------
    adi::History h(*store);
    const adi::History::Result u = h.undo();
    check(u.ok, "undone: " + u.error);
    const std::uint64_t muted0 = v3->mutedStateSignals();
    const auto loadsBeforeUndo = ops.stats().statesApplied;
    check(ops.retryApplied(2000).state == adi::engine::AppliedDeliveryState::Idle,
          "HI-01 actual journal Undo reaches VST3 automatically through the ordered receipt");
    check(ops.stats().statesApplied == loadsBeforeUndo + 1,
          "one actual inverse loads a chunk while its paired clear preserves row absence");
    check(patchOf(*v3) == 0 && std::fabs(driveOf(*v3) - 0.2) < 1e-6,
          "the undo reached the plugin: patch 0, Drive 0.2 -- got " + std::to_string(patchOf(*v3)) + ", " +
              std::to_string(driveOf(*v3)));
    check(v3->mutedStateSignals() > muted0, "the plugin answered our load with restartComponent, and it was muted");
    check(rowHash() == "(none)", "the row is gone: the project had no chunk before the preset");
    std::vector<adi::OpRequest> after;
    ops.drain(2100, after);
    check(after.empty(), "the undo made no op: got " + std::to_string(after.size()));
    ec->setParamNormalized(4005 /* kDeferredRestart */, 1.0);   // the plugin answers again, later
    ops.drain(2200, after);
    check(after.empty(), "nor did its late answer, whose chunk is the one we loaded: got " + std::to_string(after.size()));

    // --- redo, then a drag on top of the preset ----------------------------------
    const adi::History::Result rd = h.redo();
    check(rd.ok, "redone: " + rd.error);
    check(ops.retryApplied(2300).state == adi::engine::AppliedDeliveryState::Idle,
          "HI-01 actual journal Redo reaches the VST3 through its forward receipt");
    check(patchOf(*v3) == 7, "redo: patch 7 again");
    ec->setParamNormalized(4001 /* kGestureTrigger */, 1.0);    // drags Drive from 0.45 to 0.7
    std::vector<adi::OpRequest> drag;
    ops.drain(2400, drag);
    check(drag.size() == 2 && std::fabs(drag[0].payload.value("norm", -1.0) - 0.45) < 1e-6,
          "the drag starts where the preset put Drive: the opener is 0.45");
    check(j.commit(drag).ok, "and commits");
    check(ops.retryApplied(2500).state == adi::engine::AppliedDeliveryState::Idle,
          "HI-01 controller gesture receipt releases its completed common owner");
    {
        adi::engine::Session s3;
        check(s3.load(*store, loader, adi::engine::SessionSpec{}), "a third session loads: " + s3.error());
        const auto* d3 = s3.instanceFor(100);
        check(s3.stats().statesLoaded == 1 && s3.stats().paramsApplied == 1,
              "the chunk loaded, and the one row it disagrees with went on top");
        check(d3 != nullptr && patchOf(*d3) == 7 && std::fabs(driveOf(*d3) - 0.7) < 1e-6,
              "patch 7 from the chunk, Drive 0.7 from the drag -- not the chunk's 0.45");
    }
    std::vector<adi::OpRequest> echoes;
    ops.drain(2600, echoes);
    check(echoes.empty() && adi::History(*store).switchToBranch(j.currentBranchId()).ok,
          "HI-01 muted host set/load leaves no false gesture or pending navigation reservation");
    {
        const auto inFlightStateSignal = v3->beginStateSignal();
        check(!v3->captureCallbacksQuiescent() && !adi::History(*store).undo().ok,
              "HI-01 VST3 capture binding is announced and reserves navigation before epoch publication");
        ops.detach(100);
        check(!v3->captureCallbacksQuiescent() && !v3->collectCaptureBindings(),
              "HI-01 detach cannot reclaim an in-flight VST3 state callback binding");
    }
    check(v3->captureCallbacksQuiescent() && v3->collectCaptureBindings(),
          "HI-01 owner reclaims the detached VST3 callback binding only after its announcement ends");
    ops.pumpGestures(2700);
    check(ops.attachSession(s) == 1, "HI-01 actual VST3 reattaches after quiescent binding retirement");
    ec->setParamNormalized(4003 /* kPresetTrigger */, 1.0);
    std::vector<adi::OpRequest> reattached;
    ops.drain(2800, reattached);
    check(!reattached.empty() && reattached.front().capturedTransaction,
          "HI-01 real VST3 restart after reattach reaches the new retained binding");
    for (const auto& pending : ops.pendingGestures()) {
        if (pending.owner && pending.state != adi::gesture::State::Committed && pending.state != adi::gesture::State::Cancelled)
            check(ops.cancelPending(*pending.owner, 2900).status.ok(), "HI-01 explicit final real-host capture cancellation");
    }
    ec->release();
}

/// ADR-0089 d4 for VST3: a reactivation waits for the call in flight, reaches
/// the plug-in, and leaves nothing behind. The fixture holds a process call
/// for 300 ms when its Slow Block switch arrives in it, refuses a block
/// longer than it was set up for, and counts its live plugin objects.
void fixtureReactivation(adi::device::Vst3Host& host) {
    using adi::engine::Event;
    using adi::engine::EventType;
    using adi::device::Vst3Device;

    std::printf("\n[ADR-0089 d4] the fixture through a reactivation\n");
    const auto types=scanFixture(host);
    const juce::PluginDescription* d = nullptr;
    for (const auto& t : types) if (t.name == "ADI Test NoteExpr") d = &t;
    check(d != nullptr, "ADI Test NoteExpr: found");
    if (d == nullptr) return;

    constexpr double sr = 48000.0;
    auto make = [&](int block) {
        std::string err;
        auto dev = host.makeDevice(*d, sr, block, err);
        if (auto* v3 = dynamic_cast<Vst3Device*>(dev.get()); v3 != nullptr && v3->loaded()) v3->prepare(sr, block);
        else check(false, "the fixture loads: " + err);
        return dev;
    };
    // One call of `frames` frames, with these events at its start; its peak.
    auto once = [](Vst3Device& v3, int frames, std::vector<Event> ev) {
        std::vector<float> l(static_cast<std::size_t>(frames)), r(static_cast<std::size_t>(frames));
        float* out[2] = {l.data(), r.data()};
        adi::engine::NodeIo io;
        io.out = out; io.channels = 2; io.frames = frames; io.sampleRate = 48000.0; io.inputSilent = true;
        io.events = adi::engine::EventSpan{ev.data(), static_cast<std::int32_t>(ev.size())};
        v3.process(io);
        float p = 0.0f;
        for (float x : l) p = std::max(p, std::fabs(x));
        return p;
    };
    Event note;
    note.type = EventType::NoteOn; note.noteId = 1; note.dim = 60; note.channel = 1; note.value = 0.8;
    Event slow;
    slow.type = EventType::ParamValue; slow.paramId = 4006; slow.value = 1.0;   // Slow Block
    auto waitFor = [](auto pred) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!pred()) {
            if (std::chrono::steady_clock::now() > until) return false;
            std::this_thread::yield();
        }
        return true;
    };

    // The fixture's counters, from its own binary inside the bundle.
    juce::File bin;
    const juce::File bundle(ADI_TEST_VST3);
    for (const auto& f : bundle.getChildFile("Contents").findChildFiles(juce::File::findFiles, true))
        if (f.getFileNameWithoutExtension() == bundle.getFileNameWithoutExtension()) bin = f;
    juce::DynamicLibrary lib;
    using Count = int (*)();
    const bool opened = lib.open(bin.getFullPathName());
    const auto live = opened ? reinterpret_cast<Count>(lib.getFunction("adiFixtureLiveSynths")) : nullptr;
    const auto overlaps = opened ? reinterpret_cast<Count>(lib.getFunction("adiFixtureOverlaps")) : nullptr;
    const auto inProcess = opened ? reinterpret_cast<Count>(lib.getFunction("adiFixtureInProcess")) : nullptr;
    check(live != nullptr && overlaps != nullptr && inProcess != nullptr,
          "the fixture's counters are reachable: " + bin.getFullPathName().toStdString());
    if (live == nullptr || overlaps == nullptr || inProcess == nullptr) return;

    const auto workerCalls = reinterpret_cast<Count>(lib.getFunction("adiFixtureWorkerProcessCalls"));
    check(workerCalls != nullptr, "the VST3 fixture exposes calls off its owner thread");
    if (workerCalls) {
        class Pattern final : public adi::engine::Node {
        public:
            void process(const adi::engine::NodeIo& io) noexcept override {
                for (int c = 0; c < io.channels; ++c)
                    for (int i = io.blockOffset; i < io.blockOffset + io.frames; ++i)
                        io.out[c][i] = static_cast<float>((17 * i + 3 * c) % 97 - 48) / 64.0f;
            }
        };
        using Audio = std::array<std::array<float, 256>, 2>;
        auto render = [&](bool parallel) {
            std::array<std::unique_ptr<adi::device::DeviceInstance>, 4> devices;
            std::array<std::unique_ptr<adi::device::DeviceNode>, 4> nodes;
            Pattern pattern;
            adi::engine::SumNode sum;
            adi::engine::Graph graph;
            graph.setChannels(2);
            const auto source = graph.addNode(pattern);
            const auto output = graph.addNode(sum);
            graph.setOutput(output);
            for (std::size_t i = 0; i < devices.size(); ++i) {
                devices[i] = make(256);
                nodes[i] = std::make_unique<adi::device::DeviceNode>(*devices[i]);
                const auto node = graph.addNode(*nodes[i]);
                graph.connect(source, node);
                graph.connect(node, output);
            }
            if (parallel) graph.setParallelRendering(2, 1, 2);
            graph.prepare(sr, 256);
            Audio samples{};
            float* out[]{samples[0].data(), samples[1].data()};
            adi::engine::AudioIo io;
            io.out = out;
            io.numOut = 2;
            io.frames = 256;
            graph.process(io);
            if (parallel)
                check(graph.stats().workerNodeBlocks > 0, "independent VST3 slots run on graph workers");
            return samples;
        };
        const int before = workerCalls();
        const auto serial = render(false);
        check(workerCalls() == before, "serial VST3 processing stays on the callback thread");
        const auto parallel = render(true);
        check(workerCalls() > before && parallel == serial && serial[0][0] != 0,
              "real VST3 calls moved to workers and produced identical dense audio");
    }

    using ReadTransport = void (*)(double*);
    const auto readTransport = reinterpret_cast<ReadTransport>(lib.getFunction("adiFixtureReadTransport"));
    check(readTransport != nullptr, "the VST3 fixture exposes what process received");
    if (readTransport) {
        auto dev = make(256);
        if (auto* v3 = dynamic_cast<Vst3Device*>(dev.get()); v3 && v3->usingRawProcessor()) {
            using namespace Steinberg::Vst;
            std::array<double, 12> received{};
            std::array<float, 256> left{}, right{};
            float* outputs[]{left.data(), right.data()};
            adi::engine::DeviceTransport clock;
            clock.sample = -1024;
            clock.quarterNotes = -0.125;
            clock.barStart = -3.0;
            clock.bpm = 75.0;
            clock.numerator = 3;
            clock.playing = true;
            clock.looping = true;
            clock.loopBeginQuarterNotes = 1.5;
            clock.loopEndQuarterNotes = 4.5;
            adi::engine::NodeIo io;
            io.out = outputs;
            io.channels = 2;
            io.frames = 256;
            io.deviceTransport = &clock;
            for (const bool offline : {false, true}) {
                v3->setOffline(offline);
                v3->prepare(sr, io.frames);
                v3->process(io);
                readTransport(received.data());
                using Context = ProcessContext;
                const auto flags = Context::kPlaying | Context::kCycleActive | Context::kProjectTimeMusicValid |
                                   Context::kBarPositionValid | Context::kCycleValid | Context::kTempoValid |
                                   Context::kTimeSigValid;
                const auto mode = static_cast<double>(offline ? kOffline : kRealtime);
                check(received == std::array<double, 12>{static_cast<double>(flags), sr, -1024.0, -0.125,
                                                        -3.0, 1.5, 4.5, 75.0, 3.0, 4.0, mode, mode},
                      offline ? "offline setup and process both supply the signed transport"
                              : "realtime setup and process both supply the signed transport");
            }
            // SC-333: while ADI records a take, the plug-in's process context says it records.
            clock.recording = true;
            v3->setOffline(false);
            v3->prepare(sr, io.frames);
            v3->process(io);
            readTransport(received.data());
            check((static_cast<std::uint32_t>(received[0]) & ProcessContext::kRecording) != 0 &&
                      (static_cast<std::uint32_t>(received[0]) & ProcessContext::kPlaying) != 0,
                  "recording: the VST3's process context has kRecording, and kPlaying (SC-333)");
            clock.recording = false;
        } else {
            check(false, "the transport fixture loaded through the raw VST3 processor");
        }

        adi::test::TempDirectory directory{"vst3_fixture", "rounded_bar"};
        adi::StoreError error{};
        const auto project = adi::Store::createEmpty(directory.path() / "transport.adi", error);
        check(static_cast<bool>(project), "create the native rounded VST3 bar project");
        if (project) {
            auto& db = project->db();
            db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Instrument',0),(9,'master','Main',1);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','fixture.clock','Clock','instrument');"
                "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name,always_process) VALUES(1,1,0,1,'Clock',1);"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,117,0);"
                "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4)");
            SQLite::Statement meter(db, "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(?,3,4)");
            meter.bind(1, 8 * adi::textproj::kPPQ);
            meter.exec();
            for (const double rate : {48000.0, 44100.0}) {
                adi::engine::Session session;
                adi::engine::SessionSpec spec;
                spec.sampleRate = rate;
                spec.maxFrames = 64;
                const auto load = [&](const adi::engine::DeviceRequest&, std::string& details) {
                    return host.makeDevice(*d, rate, spec.maxFrames, details);
                };
                if (!session.load(*project, load, spec)) {
                    check(false, "load the rounded VST3 bar session: " + session.error());
                    continue;
                }
                const auto boundary = std::llround(8.0 * 60.0 / 117.0 * rate);
                session.transport().locate(boundary - 32);
                session.transport().play();
                adi::engine::AudioIo io;
                io.frames = 64;
                session.process(io);
                std::array<double, 12> received{};
                readTransport(received.data());
                check(received[1] == rate && received[2] == static_cast<double>(boundary) &&
                          received[3] == 8.0 && received[4] == 8.0 && received[8] == 3.0 && received[9] == 4.0,
                      "VST3's rounded meter boundary splits on time and aligns musical position with bar start");
            }
        }
    }

    // DF-E20 (b) through the per-bus input tables (ADR-0248 d4): the device's
    // owner requests the key, and the fixture reports what its auxiliary bus
    // received (the first sample of the segment and the last channel's last).
    using KeySample = double (*)();
    const auto keyFirst = reinterpret_cast<KeySample>(lib.getFunction("adiFixtureKeyFirst"));
    const auto keyLast = reinterpret_cast<KeySample>(lib.getFunction("adiFixtureKeyLast"));
    const auto keyChannels = reinterpret_cast<Count>(lib.getFunction("adiFixtureKeyChannels"));
    check(keyFirst != nullptr && keyLast != nullptr && keyChannels != nullptr,
          "the VST3 fixture reports what its auxiliary input received");
    if (keyFirst && keyLast && keyChannels) {
        auto dev = make(256);
        if (auto* v3 = dynamic_cast<Vst3Device*>(dev.get()); v3 && v3->usingRawProcessor()) {
            check(v3->configureSidechain(true), "the owner requests the fixture's stereo key input");
            v3->prepare(sr, 256);
            std::array<float, 256> left{}, right{}, keyLeft{}, keyRight{};
            keyLeft[31] = 0.75f;
            keyLeft[32] = 0.25f;
            keyRight[95] = -0.5f;
            const float* key[]{keyLeft.data(), keyRight.data()};
            float* out[]{left.data(), right.data()};
            adi::engine::NodeIo io;
            io.out = out;
            io.channels = 2;
            io.frames = 64;
            io.blockOffset = 32;
            io.sidechain = key;
            io.sidechainSilent = false;
            v3->process(io);
            check(keyChannels() == 2 && keyFirst() == 0.25 && keyLast() == -0.5,
                  "the VST3 auxiliary input receives the segment's stereo key at the right offset");
            io.sidechain = nullptr;
            io.sidechainSilent = true;
            v3->process(io);
            check(keyFirst() == 0.0 && keyLast() == 0.0, "an unconnected key is silent on the next call");

            std::array<double, 256> wideLeft{}, wideRight{}, wideKeyLeft{}, wideKeyRight{};
            wideKeyLeft[32] = 0.1 + 1e-11;   // bits a float cannot carry
            wideKeyRight[95] = -0.2 - 3e-11;
            const double* wideKey[]{wideKeyLeft.data(), wideKeyRight.data()};
            double* wideOut[]{wideLeft.data(), wideRight.data()};
            v3->willBeHanded(adi::engine::Precision::Float64);
            v3->prepare(sr, 256);
            io.out = nullptr;
            io.out64 = wideOut;
            io.sidechain64 = wideKey;
            io.sidechainSilent = false;
            v3->process(io);
            check(v3->processingDouble() && keyFirst() == 0.1 + 1e-11 && keyLast() == -0.2 - 3e-11,
                  "the auxiliary input preserves double precision at both channels");
        } else {
            check(false, "the side-chain fixture loaded through the raw VST3 processor");
        }
    }
    // A new block size on a device still active reaches the plug-in. JUCE's
    // prepareToPlay returns at once on an active instance at the rate and
    // block it is handed, and prepare handed it them first.
    {
        auto dev = make(256);
        auto* v3 = dynamic_cast<Vst3Device*>(dev.get());
        if (v3 != nullptr) {
            const std::int64_t before = v3->activations();
            v3->prepare(sr, 1024);
            check(v3->activations() == before + 1, "a new block size on an active device reactivates it");
            check(once(*v3, 1024, {note}) > 0.05f,
                  "and a block of 1024 plays: the plug-in was set up for 1024, not left at 256");
        }
    }

    // The raw interface's reference is released, so a device that reactivated
    // three times leaves no plug-in behind when it goes.
    {
        const int before = live();
        {
            auto dev = make(256);
            if (auto* v3 = dynamic_cast<Vst3Device*>(dev.get())) {
                v3->prepare(44100.0, 256);
                v3->prepare(sr, 512);
            }
            check(live() == before + 1, "one plugin object is alive while its device is");
        }
        check(live() == before, "and none once the device is gone, after three activations: " +
                                    std::to_string(live() - before) + " left");
    }

    // The gate, from the VST3 side: with a call held inside the plug-in, a
    // reactivation and a release each wait for it to leave. The fixture
    // counts any setActive or setupProcessing that arrives under a call.
    {
        auto dev = make(512);
        auto* v3 = dynamic_cast<Vst3Device*>(dev.get());
        if (v3 != nullptr) {
            for (const bool rel : {false, true}) {
                const std::string what = rel ? "a release" : "a reactivation";
                const int before = overlaps();
                std::thread audio([&] { (void)once(*v3, 512, {slow}); });
                // Inside the plug-in, not only past the gate: a release made
                // between the two would deactivate it before the call arrived.
                check(waitFor([&] { return inProcess() > 0; }), "a call is inside the plug-in, held there");
                if (rel) v3->release();
                else     v3->prepare(44100.0, 512);
                audio.join();
                check(overlaps() == before, what + " never reached the plug-in under the call: " +
                                                std::to_string(overlaps() - before) + " setup calls under it");
                check(!v3->reactivating(), "and lets go");
                if (!rel) check(once(*v3, 512, {note}) > 0.05f, "and the plug-in plays after it");
            }
        }
    }
}

/// ADR-0207 d2: the fixture at 64, driven as the graph drives a device -- told
/// its width, prepared, then handed a block at that width in segments.
///
/// The proof that kSample64 went all the way is in the samples: the fixture
/// computes a voice in double and writes it at the width it was set up at,
/// so a 64-bit render holds values no float can hold, and its 32-bit twin is
/// the same render rounded to float. A host that narrowed anywhere -- set the
/// plugin up at 32, or handed it float buffers -- makes every sample float.
void fixturePrecision(adi::device::Vst3Host& host) {
    using adi::engine::Event;
    using adi::engine::EventType;
    using adi::engine::Precision;
    using adi::device::Vst3Device;

    std::printf("\n[ADR-0207] the fixture at 64: kSample64 from setupProcessing to the graph's buffers\n");
    const auto types=scanFixture(host);
    auto find = [&](const char* name) -> const juce::PluginDescription* {
        for (const auto& t : types) if (t.name == name) return &t;
        return nullptr;
    };

    constexpr double sr = 48000.0;
    constexpr int kBlock = 512, kBlocks = 8;
    constexpr double kStale = 7.0;   // what a buffer holds before a block: never a sample
    auto make = [&](const juce::PluginDescription& d, Precision width) {
        std::string err;
        auto dev = host.makeDevice(d, sr, kBlock, err);
        auto* v3 = dynamic_cast<Vst3Device*>(dev.get());
        if (v3 == nullptr || !v3->loaded()) {
            check(false, "the fixture loads: " + err);
            return std::unique_ptr<adi::device::DeviceInstance>{};
        }
        v3->willBeHanded(width);
        v3->prepare(sr, kBlock);
        return dev;
    };
    // kBlocks blocks of the left channel, then the same of the right, every
    // block in segments of `segment` frames and a note at the very start.
    // `extra` are block-relative events in block `extraBlock`, each handed to
    // the segment it falls in. A device is played once per activation, so one
    // voice sounds: two at one pitch and different phases can cancel.
    constexpr auto kLen = static_cast<std::size_t>(kBlock * kBlocks);   // one channel's samples
    auto record = [&](std::vector<double>& to, const double* wide, const float* narrow) {
        for (std::size_t i = 0; i < static_cast<std::size_t>(kBlock); ++i)
            to.push_back(wide != nullptr ? wide[i] : static_cast<double>(narrow[i]));
    };
    auto play = [&](Vst3Device& v3, bool wide, int segment, const std::vector<Event>& extra = {},
                    int extraBlock = 0) {
        Event on;
        on.type = EventType::NoteOn; on.noteId = 1; on.dim = 60; on.channel = 1; on.value = 0.8;
        std::vector<double> l(kBlock), r(kBlock), all, right;
        std::vector<float> lf(kBlock), rf(kBlock);
        double* out64[2] = {l.data(), r.data()};
        float* out[2] = {lf.data(), rf.data()};
        for (int b = 0; b < kBlocks; ++b) {
            for (auto* ch : {&l, &r}) std::fill(ch->begin(), ch->end(), kStale);
            for (auto* ch : {&lf, &rf}) std::fill(ch->begin(), ch->end(), static_cast<float>(kStale));
            for (int at = 0; at < kBlock; at += segment) {
                std::vector<Event> ev;
                if (b == 0 && at == 0) ev.push_back(on);
                if (b == extraBlock)
                    for (const Event& e : extra) if (e.frame >= at && e.frame < at + segment) ev.push_back(e);
                adi::engine::NodeIo io;
                if (wide) io.out64 = out64; else io.out = out;
                io.channels = 2;
                io.frames = segment;
                io.blockOffset = at;
                io.sampleRate = sr;
                io.inputSilent = true;
                io.events = adi::engine::EventSpan{ev.data(), static_cast<std::int32_t>(ev.size())};
                v3.process(io);
            }
            record(all, wide ? l.data() : nullptr, lf.data());
            record(right, wide ? r.data() : nullptr, rf.data());
        }
        all.insert(all.end(), right.begin(), right.end());
        return all;
    };
    auto peak = [](const std::vector<double>& a) {
        double p = 0.0;
        for (double x : a) p = std::max(p, std::fabs(x));
        return p;
    };
    // Sounding samples a float could hold exactly, out of all sounding ones.
    auto floatSamples = [](const std::vector<double>& a) {
        std::size_t exact = 0, sounding = 0;
        for (double x : a) {
            if (x == 0.0) continue;
            ++sounding;
            if (static_cast<double>(static_cast<float>(x)) == x) ++exact;
        }
        return std::make_pair(exact, sounding);
    };
    auto rounded = [](const std::vector<double>& a, const std::vector<double>& b) {
        if (a.size() != b.size() || a.empty()) return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (static_cast<double>(static_cast<float>(a[i])) != b[i]) return false;
        return true;
    };

    for (const char* name : {"ADI Test MPE", "ADI Test NoteExpr"}) {
        const juce::PluginDescription* d = find(name);
        const std::string who = name;
        check(d != nullptr, who + ": found");
        if (d == nullptr) continue;

        auto dev64 = make(*d, Precision::Float64);
        auto dev32 = make(*d, Precision::Float32);
        auto* v64 = dynamic_cast<Vst3Device*>(dev64.get());
        auto* v32 = dynamic_cast<Vst3Device*>(dev32.get());
        if (v64 == nullptr || v32 == nullptr) continue;
        check(v64->processesDouble(), who + ": says it takes kSample64, so a graph at 64 hands it double");
        check(v64->processingDouble(), who + ": told 64, it is set up at kSample64");
        check(!v32->processingDouble(), who + ": told 32, it is set up at 32 -- the width is the graph's, "
                                               "whatever the plugin supports");

        const std::vector<double> a = play(*v64, true, kBlock);
        const auto [exact, sounding] = floatSamples(a);
        check(peak(a) > 0.05, who + ": it sounds at 64, peak " + std::to_string(peak(a)));
        check(sounding > 1000 && exact == 0,
              who + ": and no sample of it is a float -- " + std::to_string(exact) + " of " +
                  std::to_string(sounding) + ": the plugin wrote double, and nothing narrowed it");
        const std::vector<double> b = play(*v32, false, kBlock);
        check(rounded(a, b), who + ": the render at 32 is the render at 64 rounded to float, sample for sample");

        {
            auto seg = make(*d, Precision::Float64);
            auto* vs = dynamic_cast<Vst3Device*>(seg.get());
            check(vs != nullptr && play(*vs, true, 128) == a,
                  who + ": in segments of 128 it is the same render, bit for bit: the offset is applied at 64");
        }
        {
            // ADR-0089 d4: a rebuild prepares the next graph while the last
            // one still plays, and both hold this device. Whichever width the
            // device is set up at, the other graph's buffers still work.
            auto x64 = make(*d, Precision::Float64);
            auto x32 = make(*d, Precision::Float32);
            auto* w64 = dynamic_cast<Vst3Device*>(x64.get());
            auto* w32 = dynamic_cast<Vst3Device*>(x32.get());
            check(w64 != nullptr && rounded(a, play(*w64, false, kBlock)),
                  who + ": set up at 64 and handed float, it plays the same render, rounded once at its seam");
            check(w32 != nullptr && rounded(a, play(*w32, true, kBlock)),
                  who + ": set up at 32 and handed double, the same, rounded once and widened");
        }

        // The switch: a new width is a reactivation, and only a new width.
        const std::int64_t before = v32->activations();
        v32->willBeHanded(Precision::Float64);
        v32->prepare(sr, kBlock);
        check(v32->processingDouble() && v32->activations() == before + 1,
              who + ": told 64 on the same rate and block, it reactivates once, at kSample64");
        check(play(*v32, true, kBlock) == a,
              who + ": and plays what a device set up at 64 from the start plays, bit for bit");
        v32->willBeHanded(Precision::Float64);
        v32->prepare(sr, kBlock);
        check(v32->activations() == before + 1, who + ": the same width again reactivates nothing (ADR-0090)");
        v32->willBeHanded(Precision::Float32);
        v32->prepare(sr, kBlock);
        check(!v32->processingDouble() && v32->activations() == before + 2,
              who + ": told 32 again, it reactivates at 32");
        check(rounded(a, play(*v32, false, kBlock)), who + ": and plays the render at 32 again");
    }

    // The input: the fixture passes it through, so what comes out is what the
    // host handed the plugin. Doubles no float can hold, in segments of 128,
    // and a different stream on each channel, so a channel handed another's
    // samples shows.
    if (const auto* d = find("ADI Test NoteExpr")) {
        std::vector<double> noise(2 * kLen);   // the left channel's, then the right's
        std::uint64_t seed = 0x9E3779B97F4A7C15ull;
        for (double& x : noise) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            x = (static_cast<double>(seed >> 11) / 9007199254740992.0 - 0.5) * 0.5;   // 53 bits
        }
        auto feed = [&](Vst3Device& v3, bool wide) {
            std::vector<double> in(2 * static_cast<std::size_t>(kBlock)), l(kBlock), r(kBlock), all, right;
            std::vector<float> inf(2 * static_cast<std::size_t>(kBlock)), lf(kBlock), rf(kBlock);
            const double* in64[2] = {in.data(), in.data() + kBlock};
            const float* in32[2] = {inf.data(), inf.data() + kBlock};
            double* out64[2] = {l.data(), r.data()};
            float* out[2] = {lf.data(), rf.data()};
            for (int b = 0; b < kBlocks; ++b) {
                for (std::size_t c = 0; c < 2; ++c)
                    for (std::size_t i = 0; i < static_cast<std::size_t>(kBlock); ++i) {
                        const double x = noise[c * kLen + static_cast<std::size_t>(b * kBlock) + i];
                        in[c * static_cast<std::size_t>(kBlock) + i] = x;
                        inf[c * static_cast<std::size_t>(kBlock) + i] = static_cast<float>(x);
                    }
                for (auto* ch : {&l, &r}) std::fill(ch->begin(), ch->end(), kStale);
                for (auto* ch : {&lf, &rf}) std::fill(ch->begin(), ch->end(), static_cast<float>(kStale));
                for (int off = 0; off < kBlock; off += 128) {
                    adi::engine::NodeIo io;
                    if (wide) { io.in64 = in64; io.out64 = out64; }
                    else      { io.in = in32; io.out = out; }
                    io.channels = 2;
                    io.frames = 128;
                    io.blockOffset = off;
                    io.sampleRate = sr;
                    v3.process(io);
                }
                record(all, wide ? l.data() : nullptr, lf.data());
                record(right, wide ? r.data() : nullptr, rf.data());
            }
            all.insert(all.end(), right.begin(), right.end());
            return all;
        };
        auto at64 = make(*d, Precision::Float64);
        auto at32 = make(*d, Precision::Float32);
        auto* v64 = dynamic_cast<Vst3Device*>(at64.get());
        auto* v32 = dynamic_cast<Vst3Device*>(at32.get());
        if (v64 != nullptr && v32 != nullptr) {
            check(feed(*v64, true) == noise,
                  "the input at 64, in segments: the plugin is handed it bit for bit, at its offset");
            check(rounded(noise, feed(*v32, true)),
                  "set up at 32 and handed double input: it is rounded once, on the way in");
            check(rounded(noise, feed(*v64, false)),
                  "set up at 64 and handed float input: it is the float input, widened exactly");
        }
    }

    // A block the plugin refuses is silent where it is, and only there. The
    // switch arrives in the second block's second segment.
    if (const auto* d = find("ADI Test NoteExpr")) {
        for (const bool wide : {true, false}) {
            const std::string at = wide ? "at 64" : "at 32";
            auto ref = make(*d, wide ? Precision::Float64 : Precision::Float32);
            auto bad = make(*d, wide ? Precision::Float64 : Precision::Float32);
            auto* vr = dynamic_cast<Vst3Device*>(ref.get());
            auto* vb = dynamic_cast<Vst3Device*>(bad.get());
            if (vr == nullptr || vb == nullptr) continue;
            Event refuse;
            refuse.type = EventType::ParamValue; refuse.paramId = 4007; refuse.value = 1.0; refuse.frame = 128;
            const std::vector<double> good = play(*vr, wide, 128);
            const std::vector<double> got = play(*vb, wide, 128, {refuse}, 1);
            const auto s = static_cast<std::size_t>(kBlock);
            bool before = true, silent = true, after = true;
            for (std::size_t c0 : {std::size_t{0}, kLen}) {   // each channel
                for (std::size_t i = s; i < s + 128; ++i) before = before && got[c0 + i] == good[c0 + i];
                for (std::size_t i = s + 128; i < s + 256; ++i) silent = silent && got[c0 + i] == 0.0;
                const auto from = got.begin() + static_cast<std::ptrdiff_t>(c0 + s + 256);
                after = after && peak(std::vector<double>(from, from + static_cast<std::ptrdiff_t>(kLen - s - 256))) > 0.05;
            }
            check(before, "a refused segment " + at + ": the segment before it keeps its audio");
            check(silent, "and the refused one is silent, at its offset -- not left holding the last block");
            check(after, "and the plugin plays on after it");
        }
    }

    // Plain refuses kSample64: the host never sets it up at a width it refused.
    if (const auto* d = find("ADI Test Plain")) {
        auto dev = make(*d, Precision::Float64);
        auto* v3 = dynamic_cast<Vst3Device*>(dev.get());
        if (v3 != nullptr) {
            check(!v3->processesDouble(), "ADI Test Plain refuses kSample64, and the device says so: "
                                          "a graph at 64 converts at its seam");
            check(!v3->processingDouble(), "told 64 regardless, it is set up at 32");
            const std::vector<double> a = play(*v3, true, kBlock);
            const auto [exact, sounding] = floatSamples(a);
            check(peak(a) > 0.05 && sounding > 1000 && exact == sounding,
                  "handed double, it plays at 32, widened at its seam: every sample is a float");
        }
    }
}

void fixtureAcceptance(adi::device::Vst3Host& host) {
    using adi::engine::Event;
    using adi::engine::EventType;
    using adi::engine::ExpressionRoute;
    using adi::engine::RouteChoice;
    namespace pr = adi::probe;

    std::printf("\n[ADR-0100] the fixture synth: a VST3 whose edit controller is reachable\n");
    const auto types=scanFixture(host);
    check(types.size() == 3, "the fixture bundle declares three instruments, saw " +
                                 std::to_string(types.size()));

    const auto brightness = static_cast<std::uint32_t>(adi::engine::Vst3NoteExprType::Brightness);
    const auto expression = static_cast<std::uint32_t>(adi::engine::Vst3NoteExprType::Expression);
    struct Expect {
        const char* name;
        bool noteExpr; int perChannelBend; bool rpn;
        std::uint32_t timbreType, pressureType;
        ExpressionRoute route; bool bends; const char* pressure; const char* timbre;
    };
    const Expect expects[] = {
        {"ADI Test MPE", false, 16, true, brightness, expression,
         ExpressionRoute::MpeMidi, true, "per note", "per note"},
        {"ADI Test NoteExpr", true, 0, false, 100001, 100002,
         ExpressionRoute::NoteExpression, true, "per note", "per note"},
        {"ADI Test Plain", false, 1, false, brightness, expression,
         ExpressionRoute::Plain, false, "per note", "not delivered"},
    };

    const double sr = 48000.0;
    const std::size_t from = 32768 - 16384, n = 16384;
    auto note = [](std::uint64_t id, int key, int chan, std::int32_t frame = 0) {
        Event e; e.type = EventType::NoteOn; e.noteId = id; e.dim = static_cast<std::uint16_t>(key);
        e.channel = static_cast<std::uint8_t>(chan); e.value = 0.8; e.frame = frame; return e;
    };
    auto off = [](std::uint64_t id, int key, std::int32_t frame) {
        Event e; e.type = EventType::NoteOff; e.noteId = id; e.dim = static_cast<std::uint16_t>(key);
        e.channel = 2; e.frame = frame; return e;
    };
    auto bend = [](std::uint64_t id, double semis, int chan) {
        Event e; e.type = EventType::NoteExpression; e.noteId = id; e.channel = static_cast<std::uint8_t>(chan);
        e.dim = static_cast<std::uint16_t>(adi::ExpressionDim::Pitch); e.value = semis; return e;
    };
    auto find = [&](const char* name) -> const juce::PluginDescription* {
        for (const auto& t : types) if (t.name == name) return &t;
        return nullptr;
    };
    auto render = [&](const juce::PluginDescription& d, RouteChoice choice, const std::vector<Event>& ev,
                      const std::vector<Event>& later = {}) {
        std::string err;
        auto dev = host.makeDevice(d, sr, 512, err);
        auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
        if (v3 == nullptr || !v3->loaded()) { check(false, "the fixture loads: " + err); return std::vector<float>{}; }
        v3->setExpressionRoute(choice);
        v3->prepare(sr, 512);
        auto a = pr::render(*v3, ev, 64, 512, sr);
        if (!later.empty()) {
            const auto tail = pr::render(*v3, later, 64, 512, sr);
            a.insert(a.end(), tail.begin(), tail.end());
        }
        check(v3->eventsDropped() == 0 && v3->paramsDropped() == 0 && v3->eventsOutOfRange() == 0,
              "nothing dropped: events, parameter points or offsets");
        return a;
    };
    auto octave = [&](const std::vector<float>& a) {
        const double hz = pr::estimateHz(a, from, n, sr, 80.0, 1200.0);
        if (std::abs(pr::centsBetween(hz, pr::midiHz(72))) < 15.0) return std::string("bent");
        if (std::abs(pr::centsBetween(hz, pr::midiHz(60))) < 15.0) return std::string("unbent");
        return "WRONG (" + std::to_string(hz) + " Hz)";
    };
    auto pair = [&](const std::vector<float>& a) {
        const double g4 = pr::toneLevel(a, from, n, sr, 392.0), e4 = pr::toneLevel(a, from, n, sr, pr::midiHz(64));
        const double b4 = pr::toneLevel(a, from, n, sr, pr::midiHz(71)), c4 = pr::toneLevel(a, from, n, sr, pr::midiHz(60));
        const double top = std::max({g4, e4, b4, c4});
        auto present = [&](double l) { return pr::dbRel(l, top) > -12.0; };
        auto absent = [&](double l) { return pr::dbRel(l, top) < -30.0; };
        if (present(g4) && present(e4) && absent(b4) && absent(c4)) return std::string("bent");
        if (present(c4) && present(e4) && absent(g4) && absent(b4)) return std::string("unbent");
        return std::string("WRONG");
    };

    for (const Expect& x : expects) {
        const juce::PluginDescription* d = find(x.name);
        const std::string who = x.name;
        check(d != nullptr && d->isInstrument, who + ": found, as an instrument");
        if (d == nullptr) continue;

        // --- what the controller says, and what Auto makes of it ---------
        {
            std::string err;
            auto dev = host.makeDevice(*d, sr, 512, err);
            auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get());
            check(v3 != nullptr && v3->loaded(), who + ": loads: " + err);
            if (v3 == nullptr) continue;
            const auto& c = v3->expressionCaps();
            reportExpression(*v3);
            check(c.controllerReachable, who + ": the controller is REACHABLE -- the one arrangement our host can see");
            check(c.noteExpression == x.noteExpr, who + ": note expression declared " + (x.noteExpr ? "yes" : "no"));
            check(c.perChannelBend() == x.perChannelBend,
                  who + ": bend on its own parameter on " + std::to_string(x.perChannelBend) + " channel(s), saw " +
                      std::to_string(c.perChannelBend()));
            check((c.rpnParam[0] != adi::engine::kNoParam && c.rpnParam[2] != adi::engine::kNoParam) == x.rpn,
                  who + ": the Configuration Message's CCs are mapped: " + (x.rpn ? "yes" : "no"));
            check(c.timbreType == x.timbreType && c.pressureType == x.pressureType,
                  who + ": timbre and pressure types " + std::to_string(c.timbreType) + "/" +
                      std::to_string(c.pressureType) + (x.noteExpr ? " -- the plugin's own, from its physical-UI mapping"
                                                                   : " -- the defaults"));
            check(v3->expressionRoute() == x.route, who + ": Auto chose the route the controller implies");
        }

        // --- pitch, on Auto ---------------------------------------------
        const std::string want = x.bends ? "bent" : "unbent";
        const std::string a = octave(render(*d, RouteChoice::Auto, {note(1, 60, 2), bend(1, 12.0, 2)}));
        check(a == want, who + ": +12 sounds " + a + ", expected " + want +
                             (x.route == ExpressionRoute::MpeMidi ? " -- through PARAMETERS, and at +/-48 because the "
                                                                    "MCM arrived as parameters too" : ""));
        const std::string b = pair(render(*d, RouteChoice::Auto, {note(1, 60, 2), bend(1, 7.0, 2), note(2, 64, 3)}));
        const std::string c1 = pair(render(*d, RouteChoice::Auto, {note(1, 60, 1), bend(1, 7.0, 1), note(2, 64, 1)}));
        check(b == want, who + ": C4 +7 beside E4 -- " + b);
        check(c1 == want, who + ": the same with both notes from ONE channel -- " + c1);

        // --- pressure and timbre ------------------------------------------
        for (adi::ExpressionDim dim : {adi::ExpressionDim::Pressure, adi::ExpressionDim::Timbre}) {
            const pr::DimHeard h = pr::measureDimension(
                dim, [&](const std::vector<Event>& ev) { return render(*d, RouteChoice::Auto, ev); }, from, n, sr, 0.0);
            const bool isP = dim == adi::ExpressionDim::Pressure;
            const std::string expected = isP ? x.pressure : x.timbre;
            std::printf("  %-18s %-8s single %+6.1f  pair %+6.1f  %s\n", x.name, isP ? "pressure" : "timbre",
                        h.single, h.pair, pr::verdictName(h.verdict));
            check(expected == pr::verdictName(h.verdict),
                  who + ": " + (isP ? "pressure " : "timbre ") + pr::verdictName(h.verdict) + ", expected " + expected);
        }

        // --- MpeMidi: a reused member channel starts in tune ---------------
        if (x.route == ExpressionRoute::MpeMidi) {
            std::vector<Event> ev = {note(1, 60, 2), bend(1, 12.0, 2), off(1, 60, 10)};
            for (int k = 2; k <= 15; ++k) {
                ev.push_back(note(static_cast<std::uint64_t>(k), 40 + k, 2, 20 + 4 * k));
                ev.push_back(off(static_cast<std::uint64_t>(k), 40 + k, 22 + 4 * k));
            }
            ev.push_back(note(16, 64, 2, 120));
            const double hz = pr::estimateHz(render(*d, RouteChoice::Auto, ev), from, n, sr, 80.0, 1200.0);
            check(std::abs(pr::centsBetween(hz, pr::midiHz(64))) < 15.0,
                  who + ": note 16 on a reused member channel is reset -- " + std::to_string(hz) + " Hz");
        }
    }

    // --- Auto's choice matters: the wrong route delivers nothing ---------
    if (const auto* mpe = find("ADI Test MPE"))
        check(octave(render(*mpe, RouteChoice::NoteExpression, {note(1, 60, 2), bend(1, 12.0, 2)})) == "unbent",
              "ADI Test MPE on NoteExpression: unbent -- it reads MIDI as parameters, not note expression");
    if (const auto* ne = find("ADI Test NoteExpr")) {
        check(octave(render(*ne, RouteChoice::MpeMidi, {note(1, 60, 2), bend(1, 12.0, 2)})) == "unbent",
              "ADI Test NoteExpr on MpeMidi: unbent -- no mapping, and it ignores legacy MIDI events");
        const auto clip = (std::uint64_t{1} << 32) | 1;
        const auto live = adi::engine::kLiveNoteIdPrefix | 1;
        const auto audio = render(*ne, RouteChoice::NoteExpression,
                                  {note(clip, 60, 2), note(live, 60, 2), bend(live, 12.0, 2)},
                                  {off(live, 60, 0)});
        const double c4 = pr::toneLevel(audio, 2048, 4096, sr, pr::midiHz(60));
        const double c5 = pr::toneLevel(audio, 2048, 4096, sr, pr::midiHz(72));
        const double remaining = pr::estimateHz(audio, 32768 + from, n, sr, 80.0, 1200.0);
        check(c4 > 1e-3 && c5 > 1e-3 && std::abs(pr::centsBetween(remaining, pr::midiHz(60))) < 15,
              "VST3 bends just the live same-pitch voice and releases it without stopping the clip");
    }

    fixtureGesture(host);
    fixtureState(host);
    fixtureWindowStateUndo(host);
    fixtureReactivation(host);
    fixturePrecision(host);
}
#endif

bool runPluginEditorJuceTests();

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    bool requirePlugin = false;
    juce::String latencyProbe;
    juce::String renderName;
    juce::String mpeName;
    juce::String pluginName;
    juce::String dimName;
    juce::String reachName, reachParam;
    juce::String controllersName;
    double reachValue = 0.1;
    bool fixtureOnly = false;
    bool windowUndoState = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--fixture") fixtureOnly = true;
        if (std::string(argv[i]) == "--window-undo-state") windowUndoState = true;
    }
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--dimensions") dimName = argv[i + 1];
        if (std::string(argv[i]) == "--plugin") pluginName = argv[i + 1];
        if (std::string(argv[i]) == "--mpe") mpeName = argv[i + 1];
        if (std::string(argv[i]) == "--latency-probe") latencyProbe = argv[i + 1];
        if (std::string(argv[i]) == "--render") renderName = argv[i + 1];
        if (std::string(argv[i]) == "--controllers") controllersName = argv[i + 1];
    }
    for (int i = 1; i + 3 < argc; ++i)
        if (std::string(argv[i]) == "--param-reach") {
            reachName = argv[i + 1];
            reachParam = argv[i + 2];
            reachValue = std::atof(argv[i + 3]);
        }
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--require-plugin") requirePlugin = true;

    std::printf("adi_vst3_probe -- VST3 hosting behind the device contract\n\n");

    juce::ScopedJuceInitialiser_GUI juceInit;
    check(runPluginEditorJuceTests(), "plug-in editor ownership and FloatingHost component bridge");
    adi::device::Vst3Host host;

    if (windowUndoState) {
#ifdef ADI_TEST_VST3
        fixtureWindowStateUndo(host);
#else
        check(false, "the VST3 fixture bundle is unavailable");
#endif
        std::printf("\n%s -- %d checks, %d failure(s)\n",
                    g_failures ? "FAILED" : "PASS", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }

    // --dump-state <plugin> <file>: the plugin's opaque state as our host
    // saves it -- for reading a format before a test edits it (ADR-0100).
    for (int i = 1; i + 2 < argc; ++i) {
        if (std::string(argv[i]) != "--dump-state") continue;
        juce::KnownPluginList list;
        host.scan(host.defaultSearchPaths(), list);
        juce::PluginDescription desc;
        if (!pickPlugin(list, argv[i + 1], desc)) { std::printf("no plugin '%s'\n", argv[i + 1]); return 1; }
        std::string err;
        auto dev = host.makeDevice(desc, 48000.0, 512, err);
        if (!dev || !dev->loaded()) { std::printf("did not load: %s\n", err.c_str()); return 1; }
        const auto st = dev->saveState("chunk");
        std::ofstream f(argv[i + 2], std::ios::binary);
        f.write(reinterpret_cast<const char*>(st.data()), static_cast<std::streamsize>(st.size()));
        std::printf("dumped %zu bytes of %s\n", st.size(), desc.name.toRawUTF8());
        return f.good() ? 0 : 1;
    }

    if (fixtureOnly) {
#ifdef ADI_TEST_VST3
        fixtureAcceptance(host);
#else
        std::printf("  skip  the fixture synth is built on Windows only (ADR-0100)\n");
#endif
        std::printf("\n%s -- %d checks, %d failure(s)\n",
                    g_failures ? "FAILED" : "PASS", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }

    if (dimName.isNotEmpty()) {
        std::printf("[ADR-0100] pressure and timbre through VST3, measured on a real synth\n");
        const int rc = vst3Dimensions(host, dimName);
        std::printf("\n%s -- %d checks, %d failure(s)\n",
                    g_failures ? "FAILED" : "PASS", g_checks, g_failures);
        return g_failures ? 1 : rc;
    }

    if (mpeName.isNotEmpty()) {
        std::printf("[ADR-0097/0098] MPE+ through VST3, measured on a real synth\n");
        const int rc = mpeAcceptance(host, mpeName);
        std::printf("\n%s -- %d checks, %d failure(s)\n",
                    g_failures ? "FAILED" : "PASS", g_checks, g_failures);
        return g_failures ? 1 : rc;
    }

    if (reachName.isNotEmpty()) {
        std::printf("[SC-310] a value the host sets reaches a real plug-in's sound\n");
        const int rc = paramReach(host, reachName, reachParam, reachValue);
        std::printf("\n%s -- %d checks, %d failure(s)\n",
                    g_failures ? "FAILED" : "PASS", g_checks, g_failures);
        return g_failures ? 1 : rc;
    }

    if (controllersName.isNotEmpty()) {
        std::printf("[SC-312] the sustain pedal, the mod wheel and the pitch wheel on a real VST3 synth\n");
        const int rc = controllersProbe(host, controllersName);
        std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks, g_failures);
        return g_failures ? 1 : rc;
    }

    if (renderName.isNotEmpty()) {
        std::printf("[ADR-0073] rendering through our own ProcessData\n");
        const int rc = renderThrough(host, renderName);
        std::printf("\n%s -- %d checks, %d failure(s)\n",
                    g_failures ? "FAILED" : "PASS", g_checks, g_failures);
        return g_failures ? 1 : rc;
    }

    if (latencyProbe.isNotEmpty()) {
        std::printf("[ADR-0082] measuring a real runtime latency change\n");
        return measureLatencyChange(host, latencyProbe);
    }

    // --- ADR-0041, at run time ---------------------------------------------
    std::printf("[ADR-0041] one host format, and it is VST3\n");
    const auto names = host.formatNames();
    check(names.size() == 1, "exactly one format is registered, saw "
                             + std::to_string(names.size()));
    check(!names.empty() && names[0] == "VST3", "and it is VST3");
    // Named individually, because "there is one format and it is VST3" already
    // implies these -- but a future change that adds a second format should
    // fail on the specific one it added rather than on a count.
    for (const char* forbidden : {"AudioUnit", "AudioUnit v3", "VST", "LV2", "LADSPA", "ARA"}) {
        const bool present = std::find(names.begin(), names.end(),
                                       std::string(forbidden)) != names.end();
        check(!present, std::string("no ") + forbidden + " host is registered");
    }

    // And the sidechain bus survives prepare. See vst3_host.cpp: the obvious
    // setPlayConfigDetails call disables non-main buses, which would switch
    // off the key input ADR-0043 needs live.
    std::printf("\n[ADR-0043/0056] prepare does not disable a plugin's aux buses\n");

    // --- ADR-0054, reported rather than assumed ----------------------------
    std::printf("\n[ADR-0054] the note-expression capability is declared honestly\n");
    std::printf("  (per instance now, not per build -- checked on a real plugin below)\n");

    // --- ADR-0057: the event path VST3 actually needs -----------------------
    std::printf("\n[ADR-0054/0057] the event list carries a note id and a double\n");
    {
        adi::device::Vst3EventList list;
        list.reserve(2048);

        adi::engine::Event on;
        on.type = adi::engine::EventType::NoteOn;
        on.channel = 2;
        on.dim = 60;
        on.noteId = 7;
        on.value = 100.0 / 127.0;
        check(list.add(on), "a note on is translated");

        adi::engine::Event bend;
        bend.type = adi::engine::EventType::NoteExpression;
        bend.dim = static_cast<std::uint16_t>(adi::ExpressionDim::Pitch);
        bend.noteId = 7;
        bend.value = 12.0;                     // one octave up, in semitones
        check(list.add(bend), "and a pitch expression");

        check(list.getEventCount() == 2, "both are in the list");

        Steinberg::Vst::Event e{};
        list.getEvent(0, e);
        // THE LINE JUCE HARDCODES TO -1. Without it VST3 has nothing to
        // anchor note expression to and every per-note value goes channel-wide.
        check(e.noteOn.noteId == 7, "the note on carries a REAL note id, not -1");
        check(e.type == Steinberg::Vst::Event::kNoteOnEvent, "and is a note-on event");

        list.getEvent(1, e);
        check(e.type == Steinberg::Vst::Event::kNoteExpressionValueEvent,
              "the expression is a kNoteExpressionValueEvent -- the type JUCE "
              "never constructs");
        check(e.noteExpressionValue.noteId == 7, "anchored to the same note");
        check(e.noteExpressionValue.typeId == Steinberg::Vst::kTuningTypeID,
              "pitch is VST3's Tuning");
        const double expect = 12.0 / 240.0 + 0.5;
        check(std::abs(e.noteExpressionValue.value - expect) < 1e-15,
              "and the value is the SDK's own formula, as a double");

        // Overflow is counted rather than a silent break.
        adi::device::Vst3EventList small;
        small.reserve(1);
        check(small.add(on), "one fits");
        check(!small.add(bend), "the second is refused");
        check(small.dropped() == 1, "and COUNTED -- JUCE's own path breaks silently");
    }

    // --- ADR-0073: parameters ride the same call as the events -------------
    std::printf("\n[ADR-0073] the parameter queue is ours, and sample-accurate\n");
    {
        adi::device::Vst3ParamChanges changes;
        changes.reserve(4);

        check(changes.getParameterCount() == 0, "empty to begin with");
        check(changes.set(7, 0.25, 0), "a value at offset 0");
        check(changes.set(7, 0.75, 256), "and another mid-block");
        check(changes.getParameterCount() == 1,
              "both went into ONE queue -- two queues for one ParamID is "
              "malformed and some plugins read only the first");

        auto* q = changes.getParameterData(0);
        check(q != nullptr && q->getParameterId() == 7, "the queue knows its id");
        check(q != nullptr && q->getPointCount() == 2, "with two points");

        // Sample-accurate by construction. ADR-0042 splits a block at every
        // event boundary so automation does not step at 85 ms; a parameter
        // path that could only place a value at offset 0 would undo that for
        // every plugin parameter, which is most of the automation there is.
        Steinberg::int32 off = -1;
        Steinberg::Vst::ParamValue v = -1.0;
        q->getPoint(1, off, v);
        check(off == 256, "the second point keeps its sample offset");
        check(std::abs(v - 0.75) < 1e-15, "and its value");

        // Points stay in sample order however they arrive. Out of order makes
        // a ramp jump backwards mid-block, which sounds like a click.
        changes.clear();
        check(changes.set(9, 0.9, 512), "a late point first");
        check(changes.set(9, 0.1, 64), "then an early one");
        q = changes.getParameterData(0);
        Steinberg::int32 o0 = -1, o1 = -1;
        Steinberg::Vst::ParamValue v0 = 0.0, v1 = 0.0;
        q->getPoint(0, o0, v0);
        q->getPoint(1, o1, v1);
        check(o0 == 64 && o1 == 512, "they come back in sample order");
        check(std::abs(v0 - 0.1) < 1e-15, "with the right values attached");

        // Out of range is clamped: the SDK does not define behaviour outside
        // 0..1 and a plugin handed 1.4 may do anything at all.
        changes.clear();
        changes.set(1, 1.4, 0);
        changes.set(2, -0.3, 0);
        Steinberg::int32 oo = 0;
        Steinberg::Vst::ParamValue hi = 0.0, lo = 0.0;
        changes.getParameterData(0)->getPoint(0, oo, hi);
        changes.getParameterData(1)->getPoint(0, oo, lo);
        check(hi == 1.0 && lo == 0.0, "values are clamped to 0..1");

        // Pool exhaustion is counted rather than allocated through -- ADR-0010
        // says process() does not allocate, and a std::vector that grows on
        // the audio thread is exactly that.
        adi::device::Vst3ParamChanges small;
        small.reserve(2);
        check(small.set(1, 0.5, 0) && small.set(2, 0.5, 0), "two fit");
        check(!small.set(3, 0.5, 0), "the third is refused");
        check(small.dropped() == 1, "and counted, not allocated for");
    }

    // --- ADR-0081 on the VST3 side, which had only a weak `== 0` check -----
    std::printf("\n[ADR-0081] a VST3 event outside its segment is counted, not dropped quietly\n");
    {
        adi::device::Vst3EventList list;
        list.reserve(16);

        adi::engine::Event e;
        e.type = adi::engine::EventType::NoteExpression;
        e.dim = static_cast<std::uint16_t>(adi::ExpressionDim::Pitch);
        e.noteId = 3;
        e.value = 12.0;

        // Segment [256, 256+128). Event::frame is BLOCK-relative and
        // sampleOffset is SEGMENT-relative, so 300 becomes 44.
        e.frame = 300;
        check(list.add(e, 256, 128), "an event inside the segment is accepted");
        check(list.getEventCount() == 1, "and is in the list");
        Steinberg::Vst::Event out{};
        list.getEvent(0, out);
        check(out.sampleOffset == 44,
              "its sampleOffset is segment-relative: 300 - 256, saw " +
              std::to_string(out.sampleOffset));

        e.frame = 100;
        check(!list.add(e, 256, 128), "one before the segment is refused");
        e.frame = 500;
        check(!list.add(e, 256, 128), "one after it is refused");
        check(list.outOfRange() == 2,
              "and BOTH are counted -- a refusal that looks like absence reads as "
              "someone forgetting to send rather than sending the wrong thing");
        check(list.dropped() == 0, "not confused with a capacity drop");

        // The bound itself. Off by one here puts an event in the next
        // segment's first sample, which a plugin reads as a different instant.
        e.frame = 256;
        check(list.add(e, 256, 128), "the first sample of the segment is inside");
        e.frame = 256 + 128;
        check(!list.add(e, 256, 128), "the sample after the last is outside");
    }

    // --- ADR-0097: MPE+ out, in Steinberg's own structs ---------------------
    std::printf("\n[ADR-0097] per-note expression without breaking plain MIDI\n");
    {
        namespace SV = Steinberg::Vst;
        using adi::engine::MpeOut;

        // THE BACKWARD-COMPATIBILITY LINE. An MPE controller sends each note
        // on channel 2..16; a plugin that listens on channel 1 must still
        // hear it.
        adi::device::Vst3EventList list;
        list.reserve(64);
        adi::engine::Event on;
        on.type = adi::engine::EventType::NoteOn;
        on.channel = 5;
        on.dim = 60;
        on.noteId = 9;
        on.value = 0.5;
        check(list.add(on), "a note from member channel 5 is translated");
        SV::Event e{};
        list.getEvent(0, e);
        check(e.type == SV::Event::kNoteOnEvent && e.noteOn.channel == 0,
              "and goes to the plugin on channel 0 -- the controller's channel is transport");

        // A 14-bit bend as a legacy event: LSB in value, MSB in value2, which
        // is how JUCE's VST3 client reassembles it.
        MpeOut bend;
        bend.kind = MpeOut::Kind::Control;
        bend.channel = 3;
        bend.ctrl = adi::engine::kCtrlPitchBend;
        bend.word = 10239;
        check(list.addOut(bend), "a member-channel bend with no mapping is an event");
        list.getEvent(1, e);
        const int back = (e.midiCCOut.value & 0x7F) | ((e.midiCCOut.value2 & 0x7F) << 7);
        check(e.type == SV::Event::kLegacyMIDICCOutEvent &&
                  e.midiCCOut.controlNumber == SV::kPitchBend && e.midiCCOut.channel == 3,
              "a kLegacyMIDICCOutEvent for pitch bend, on member channel 3");
        check(back == 10239, "whose two 7-bit halves reassemble to the word, saw " +
                                 std::to_string(back));

        MpeOut mapped = bend;
        mapped.paramId = 1234;
        check(!list.addOut(mapped) && list.getEventCount() == 2 && list.dropped() == 0,
              "with a mapped parameter it is NOT an event, and not counted as a drop");

        MpeOut poly;
        poly.kind = MpeOut::Kind::PolyPressure;
        poly.key = 64;
        poly.noteId = 9;
        poly.value = 0.25;
        check(list.addOut(poly), "poly pressure is an event");
        list.getEvent(2, e);
        check(e.type == SV::Event::kPolyPressureEvent && e.polyPressure.pitch == 64 &&
                  e.polyPressure.noteId == 9 && e.polyPressure.pressure == 0.25f,
              "a kPolyPressureEvent on the note's key and id");

        // The router through the real structs: a note from channel 2 on the
        // MpeMidi route is announced (MCM), reset, and played on member 1.
        adi::engine::MpeRouter router;
        router.configure(adi::engine::ExpressionRoute::MpeMidi, adi::engine::ExpressionCaps{});
        std::vector<MpeOut> store(16);
        adi::engine::MpeOutList routed(store.data(), 16);
        on.channel = 2;
        router.route(&on, 1, 0, routed);
        adi::device::Vst3EventList mpe;
        mpe.reserve(16);
        for (const MpeOut& o : routed) mpe.addOut(o);
        check(mpe.getEventCount() == 7, "MCM (3) + channel reset (3) + the note, saw " +
                                            std::to_string(mpe.getEventCount()));
        mpe.getEvent(6, e);
        check(e.type == SV::Event::kNoteOnEvent && e.noteOn.channel == 1 && e.noteOn.noteId == 9,
              "the note is on member channel 1, with its id");

        // The parameter queue is bounded now (ADR-0010).
        adi::device::Vst3ParamChanges changes;
        changes.reserve(2, 3);
        check(changes.set(7, 0.1, 0) && changes.set(7, 0.2, 1) && changes.set(7, 0.3, 2),
              "three points fit a three-point queue");
        check(!changes.set(7, 0.4, 3) && changes.dropped() == 1,
              "the fourth is refused and counted rather than allocated for");
    }

    // --- ADR-0082: something actually calls poll() now ---------------------
    std::printf("\n[ADR-0082] the timer that ticks DeviceHost\n");
    {
        adi::device::DeviceHost dh;
        adi::engine::Graph g;
        adi::engine::SumNode only;
        g.setOutput(g.addNode(only));
        g.prepare(48000.0, 512);
        dh.attachGraph(g);

        adi::device::DeviceHostTimer timer(dh);
        check(timer.ticks() == 0, "no ticks before it is started");
        timer.start(20);
        // Pump the message loop, which is where juce::Timer fires and where
        // reconfiguring the graph is allowed (ADR-0066).
        //
        // ASSERT THAT IT FIRES, NOT HOW OFTEN. The first version required
        // five ticks in 200 ms at a 20 ms interval, which is arithmetic about
        // the MACHINE rather than about the code: a loaded CI runner
        // delivered two and the job went red. That is the same flaky-test
        // shape I had diagnosed in win's snapshot suite an hour earlier --
        // an assertion whose truth depends on scheduling.
        //
        // What the code promises is that the timer runs on the message
        // thread and that stop() stops it. The RATE is a tuning number
        // measured from Pro-Q 3 (26 ms largest report gap), and a test that
        // pins it would fail on any busy machine without finding a defect.
        for (int i = 0; i < 20 && timer.ticks() == 0; ++i)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
        timer.stop();
        check(timer.ticks() >= 1,
              "the timer fired on the message thread, " +
              std::to_string(timer.ticks()) + " tick(s)");
        check(timer.retaps() == 0, "and retapped nothing, because nothing reported");

        // stop() is not timing-dependent: after it, no further pumping may
        // produce a tick however long the loop runs.
        const std::int64_t frozen = timer.ticks();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(150);
        check(timer.ticks() == frozen,
              "stop() actually stops it -- still " + std::to_string(frozen));
    }

    // --- ADR-0011, with no plugin needed -----------------------------------
    std::printf("\n[ADR-0011] a plugin that cannot be instantiated becomes a placeholder\n");
    {
        juce::PluginDescription desc;
        desc.name = "Valhalla VintageVerb";
        desc.manufacturerName = "Valhalla DSP";
        desc.version = "2.1.0";
        desc.pluginFormatName = "VST3";
        desc.fileOrIdentifier = "/nonexistent/NoSuchPlugin.vst3";

        std::string err;
        auto dev = host.makeDevice(desc, 48000.0, 512, err);
        check(dev != nullptr, "makeDevice never returns null");
        check(dev && !dev->loaded(), "and the device knows it did not load");
        check(dev && dev->tailSamples() == 0, "a placeholder holds nothing back");
        check(dev && dev->latencySamples() == 0, "and delays nothing");

        const std::string d = dev ? dev->identity().describe() : std::string();
        check(d.find("VintageVerb") != std::string::npos,
              "the identity survives so the user is told WHAT is missing: " + d);
        check(d.find("Valhalla DSP") != std::string::npos, "vendor too");

        // The placeholder must pass audio, not silence it.
        std::vector<float> l(64, 0.25f), r(64, 0.25f);
        std::vector<float> ol(64, -1.0f), orr(64, -1.0f);
        const float* inp[2] = {l.data(), r.data()};
        float* outp[2] = {ol.data(), orr.data()};
        adi::engine::NodeIo io;
        io.in = inp; io.out = outp; io.channels = 2; io.frames = 64;
        io.sampleRate = 48000.0;
        if (dev) dev->process(io);
        bool through = true;
        for (std::size_t i = 0; i < 64; ++i)
            if (ol[i] != 0.25f || orr[i] != 0.25f) through = false;
        check(through, "and the signal continues past it unchanged");
    }

#ifdef ADI_TEST_VST3
    // --- ADR-0100: the fixture, which needs nothing installed ---------------
    fixtureAcceptance(host);
#endif

    // --- with a plugin, if there is one ------------------------------------
    std::printf("\n[scan] looking for an installed VST3\n");
    juce::KnownPluginList list;
    host.scan(host.defaultSearchPaths(), list);
    std::printf("  found %d plugin(s)\n", list.getNumTypes());

    if (list.getNumTypes() == 0) {
        if (requirePlugin) {
            std::printf("  FAIL  --require-plugin was given and none was found\n");
            ++g_failures;
        } else {
            std::printf("  skip  no VST3 installed; the checks above are the ones "
                        "that must hold everywhere\n");
        }
    } else {
        // --plugin chooses; otherwise the first the scan found.
        juce::PluginDescription desc = list.getTypes().getReference(0);
        if (pluginName.isNotEmpty() && !pickPlugin(list, pluginName, desc))
            check(false, "a plugin matching --plugin '" + pluginName.toStdString() + "' is installed");
        std::printf("  using %s by %s\n", desc.name.toRawUTF8(),
                    desc.manufacturerName.toRawUTF8());

        std::string err;
        auto dev = host.makeDevice(desc, 48000.0, 512, err);
        check(dev != nullptr && dev->loaded(),
              "it instantiated" + (err.empty() ? std::string() : " (" + err + ")"));
        if (dev && dev->loaded()) {
            dev->prepare(48000.0, 512);

            std::printf("  tail %lld samples, latency %d samples\n",
                        static_cast<long long>(dev->tailSamples()),
                        dev->latencySamples());
            check(dev->latencySamples() >= 0, "latency is never negative");

            // ADR-0038: opaque state round-trips byte for byte.
            const auto before = dev->saveState("chunk");
            check(!before.empty(), "state reads back, " +
                                   std::to_string(before.size()) + " bytes");
            check(dev->loadState("chunk", before), "and loads again");
            const auto after = dev->saveState("chunk");
            check(after == before,
                  "state is byte-identical across a save/load/save round trip");

            std::printf("  %d parameter(s)\n", dev->paramCount());
            if (dev->paramCount() > 0) {
                const auto* p = dev->paramAt(0);
                check(p != nullptr && !p->id.empty(),
                      "the first parameter has a non-empty TEXT id");
                // The finding from the design panel, observed on a real plugin
                // rather than argued: VST3 gives a normalized value and no
                // parseable real one.
                const auto v = dev->getParam(p->id);
                check(!v.hasReal,
                      "and no real value -- VST3 exposes one only as a display "
                      "string, so the lane is normalized by necessity");
                check(v.normalized >= 0.0 && v.normalized <= 1.0,
                      "the normalized value is in range");
            }

            // rawComponent() is on the CONCRETE type and deliberately not on
            // DeviceInstance: the contract must not grow a member that only
            // one format can answer, or it stops being format-agnostic at the
            // first place somebody calls it.
            if (auto* v3 = dynamic_cast<adi::device::Vst3Device*>(dev.get())) {
                // ADR-0073: did the takeover actually take? A false here
                // means we fell back to JUCE's MidiBuffer, where noteId is
                // hardcoded to -1 and velocity is value/127.
                check(v3->usingRawProcessor(),
                      "the raw IAudioProcessor was reached -- the note-expression path is live");
                check(v3->supportsNoteExpression(),
                      "and our path can CARRY note expression to it -- whether the plugin "
                      "READS it is expressionCaps' question, and Surge XT does not (ADR-0098)");
                check(v3->rawComponent() != nullptr,
                      "the raw IComponent is reachable -- this is the route to "
                      "note expression without reimplementing discovery and state");
                check(v3->latencyEpoch() == 0,
                      "no latency change has been reported yet");
                reportExpression(*v3);

                // The guard at the top of prepare(). Unreachable until
                // ADR-0097, so every prepare re-activated the plugin.
                const std::int64_t activated = v3->activations();
                v3->prepare(48000.0, 512);
                check(v3->activations() == activated && activated == 1,
                      "a second prepare with the same numbers does NOT re-activate "
                      "the plugin: " + std::to_string(v3->activations()) + " activation(s)");
            } else {
                check(false, "a loaded VST3 should be a Vst3Device");
            }
        }
    }

    std::printf("\n%s -- %d checks, %d failure(s)\n",
                g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
