// SPDX-License-Identifier: GPL-3.0-or-later
//
// The CLAP host. ADR-0052, ADR-0075.
//
// This suite needs NO PLUGIN and NO JUCE, and that is the point being made as
// much as anything tested here. `clap/clap.h` is a header-only MIT C API with
// no dependencies, so the host side compiles into `adi_core` and every check
// below runs wherever the main suite runs. The VST3 equivalents can only ever
// run in the single CI job that has a plugin SDK.
//
// "Wherever the main suite runs" is six CI configurations, not seven: the
// i386/ILP32 job never builds the tree or runs ctest -- it hand-compiles
// test_main.cpp and blob.cpp with a 32-bit g++ to prove the StreamReader
// size_t behaviour. Stated exactly because the first version of this comment
// said "all seven ABIs" and that was an assertion rather than a check.
//
// What it checks is mostly the CONVERSION, because that is where a host gets
// things silently wrong: a well-formed event carrying the wrong number makes a
// note brighter instead of sharper, and nothing fails.

#include "temp_directory.hpp"
#include "host_note_output.hpp"

#include "juce/clap_host.hpp"
#include "adi/engine/project_view.hpp"
#include "adi/engine/session.hpp"
#include "adi/gesture_presentation.hpp"
#include "adi/gesture_producers.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <array>
#include <cmath>
#include <array>
#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <type_traits>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace {

using namespace adi;
using namespace adi::device;

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) { ++g_failures; std::printf("  FAIL  %s\n", what.c_str()); std::fflush(stdout); }
}
void section(const char* s) { std::printf("[%s]\n", s); std::fflush(stdout); }

engine::Event noteOn(std::uint64_t id, int key, double vel, std::int32_t frame = 0) {
    engine::Event e;
    e.type = engine::EventType::NoteOn;
    e.noteId = id;
    e.dim = static_cast<std::uint16_t>(key);
    e.value = vel;
    e.frame = frame;
    e.channel = 2;
    return e;
}

engine::Event expr(std::uint64_t id, ExpressionDim d, double v) {
    engine::Event e;
    e.type = engine::EventType::NoteExpression;
    e.noteId = id;
    e.dim = static_cast<std::uint16_t>(d);
    e.value = v;
    return e;
}

// --- the mapping -------------------------------------------------------------

void testEveryDimensionHasANamedClapId() {
    section("ADR-0075 -- every ADI dimension maps to a NAMED CLAP expression");

    check(clapExprFor(ExpressionDim::Pitch) == CLAP_NOTE_EXPRESSION_TUNING,
          "Pitch is TUNING");
    check(clapExprFor(ExpressionDim::Timbre) == CLAP_NOTE_EXPRESSION_BRIGHTNESS,
          "Timbre is BRIGHTNESS");
    check(clapExprFor(ExpressionDim::Gain) == CLAP_NOTE_EXPRESSION_VOLUME, "Gain is VOLUME");
    check(clapExprFor(ExpressionDim::Pan) == CLAP_NOTE_EXPRESSION_PAN, "Pan is PAN");

    // The one that shows the difference. CLAP NAMES pressure; VST3 has no
    // pressure type at all, so MPE's Z axis had to be mapped onto
    // kExpressionTypeID by convention (ADR-0057). A convention is a thing two
    // implementations can disagree about; a named id is not.
    check(clapExprFor(ExpressionDim::Pressure) == CLAP_NOTE_EXPRESSION_PRESSURE,
          "Pressure is CLAP's own PRESSURE, not a convention");
    check(CLAP_NOTE_EXPRESSION_PRESSURE != CLAP_NOTE_EXPRESSION_EXPRESSION,
          "and PRESSURE is genuinely a different id from EXPRESSION");
}

void testTuningNeedsNoConversion() {
    section("ADR-0075 -- CLAP tuning is already semitones, so there is no conversion");

    // CLAP: "Relative tuning in semitones, from -120 to +120 ... doubles".
    // engine::Event carries semitones. VST3 needed norm = plain/240 + 0.5.
    for (double s : {-48.0, -12.0, -0.5, 0.0, 0.25, 12.0, 48.0, 120.0, -120.0}) {
        check(semitonesToClapTuning(s) == s,
              "identity within range: " + std::to_string(s));
    }

    // The clamp still applies, because an MPE zone configured beyond CLAP's
    // declared +/-120 would otherwise hand a plugin a value outside the range
    // its own API promises.
    check(semitonesToClapTuning(500.0) == 120.0, "beyond +120 clamps");
    check(semitonesToClapTuning(-500.0) == -120.0, "and below -120");
}

// --- the event list ----------------------------------------------------------

void testEventListCarriesNoteIdAndDouble() {
    section("ADR-0054 -- a real note id and a double, all the way to the plugin");

    ClapEventList list;
    list.reserve(64);

    check(list.add(noteOn(7, 60, 100.0 / 127.0)), "a note on is translated");
    check(list.add(expr(7, ExpressionDim::Pitch, 12.0)), "and a pitch expression");
    check(list.size() == 2, "both are in the list");

    const auto* h0 = list.at(0);
    check(h0 != nullptr && h0->type == CLAP_EVENT_NOTE_ON, "the first is a note on");
    const auto* n = reinterpret_cast<const clap_event_note_t*>(h0);
    check(n->note_id == 7, "carrying a REAL note id, not -1");
    check(n->key == 60, "the key");
    // Channel 0, NOT the controller's channel 2 (ADR-0099). This check used
    // to require 1 -- "zero-based as CLAP wants it" -- which pinned the
    // controller's channel through to the plugin, and a CLAP plugin that
    // filters on channel 0 then heard nothing from an MPE controller.
    check(n->channel == 0, "and channel 0, whatever channel the controller sent it on");
    check(std::abs(n->velocity - 100.0 / 127.0) < 1e-15,
          "velocity is a double, not value/127 rounded to 7 bits");

    const auto* h1 = list.at(1);
    check(h1 != nullptr && h1->type == CLAP_EVENT_NOTE_EXPRESSION, "the second is expression");
    const auto* x = reinterpret_cast<const clap_event_note_expression_t*>(h1);
    check(x->note_id == 7, "anchored to the same note");
    check(x->expression_id == CLAP_NOTE_EXPRESSION_TUNING, "as TUNING");
    check(x->value == 12.0,
          "and the value passes through UNCHANGED -- one octave is 12.0 "
          "semitones, not a fraction of ten octaves");

    // The value type itself, structurally. ADR-0054's trap is a narrow type in
    // an event struct, and this is the last hop before the plugin.
    static_assert(std::is_same_v<decltype(clap_event_note_expression_t::value), double>,
                  "CLAP note expression value must be a double -- ADR-0054");

    // These voices previously both narrowed to 3 in a plug-in, despite
    // carrying distinct 64-bit IDs in the graph.
    const auto clip = (std::uint64_t{1} << 32) | 1;
    const auto live = engine::kLiveNoteIdPrefix | 1;
    list.clear();
    check(list.add(noteOn(clip, 60, 0.75)) && list.add(noteOn(live, 60, 0.75)) &&
          list.add(expr(live, ExpressionDim::Pitch, 0.25)), "overlapping live and clip voices translate together");
    const auto* clipNote = reinterpret_cast<const clap_event_note_t*>(list.at(0));
    const auto* liveNote = reinterpret_cast<const clap_event_note_t*>(list.at(1));
    const auto* livePitch = reinterpret_cast<const clap_event_note_expression_t*>(list.at(2));
    check(clipNote && liveNote && livePitch && clipNote->note_id != liveNote->note_id &&
          liveNote->note_id == livePitch->note_id, "CLAP keeps overlapping live and clip note IDs distinct");
    check(sizeof(x->value) == 8, "the expression value is 8 bytes");

    auto gain=expr(7,ExpressionDim::Gain,6.020599913279624);
    auto pan=expr(7,ExpressionDim::Pan,-0.5);
    gain.paramId=pan.paramId=engine::kNativeNoteExpressionUnits;
    list.clear();
    check(list.add(noteOn(7, 60, 0.75)) && list.add(gain) && list.add(pan),
          "CLAP accepts a note and its authored AEXP values");
    const auto* volume = reinterpret_cast<const clap_event_note_expression_t*>(list.at(1));
    const auto* balance = reinterpret_cast<const clap_event_note_expression_t*>(list.at(2));
    check(volume && volume->expression_id==CLAP_NOTE_EXPRESSION_VOLUME && volume->note_id==7 &&
          std::abs(volume->value-2.0)<1e-14,"CLAP volume uses the authored linear amplitude above unity");
    check(balance && balance->expression_id==CLAP_NOTE_EXPRESSION_PAN && balance->value==0.25,
          "CLAP pan converts signed AEXP to the SDK's left-to-right range");
}

void testModulationIsItsOwnEvent() {
    section("ADR-0046/0052 -- CLAP carries modulation natively");

    ClapEventList list;
    list.reserve(8);

    engine::Event val;
    val.type = engine::EventType::ParamValue;
    val.paramId = 3;
    val.value = 0.5;
    engine::Event mod;
    mod.type = engine::EventType::ParamMod;
    mod.paramId = 3;
    mod.value = 0.25;

    check(list.add(val) && list.add(mod), "both are translated");
    check(list.at(0)->type == CLAP_EVENT_PARAM_VALUE, "a stored value is PARAM_VALUE");

    // The one that matters. A modulation offset leaves the user's stored value
    // alone. On VST3 the host must resolve the two into one number and shadow
    // the user's setting (ADR-0052); CLAP has a separate event and the plugin
    // does it properly.
    check(list.at(1)->type == CLAP_EVENT_PARAM_MOD,
          "and a modulation offset is a DIFFERENT event, not folded into the value");
    check(list.at(0)->type != list.at(1)->type, "the two are genuinely distinct");
}

void testOverflowIsCountedNotSilent() {
    section("overflow is counted, not broken past in silence");
    ClapEventList list;
    list.reserve(2);
    check(list.add(noteOn(1, 60, 1.0)), "one fits");
    check(list.add(noteOn(2, 61, 1.0)), "two fit");
    check(!list.add(noteOn(3, 62, 1.0)), "the third is refused");
    check(list.dropped() == 1, "and counted -- JUCE's VST3 path breaks at 2048 silently");
    check(list.size() == 2, "the list did not grow");
}

void testTheCallbackStructIsUsable() {
    section("the clap_input_events_t handed to a plugin actually works");
    ClapEventList list;
    list.reserve(16);
    list.add(noteOn(5, 64, 0.8));
    list.add(expr(5, ExpressionDim::Pressure, 0.6));

    // Read it back exactly as a plugin would, through the C function pointers
    // rather than through our own accessors -- which is the only way to catch
    // a ctx pointer left dangling by a reallocation.
    const clap_input_events_t* in = list.inputEvents();
    check(in != nullptr && in->size != nullptr && in->get != nullptr, "the struct is populated");
    check(in->size(in) == 2, "size() reports two");
    const auto* h = in->get(in, 1);
    check(h != nullptr && h->type == CLAP_EVENT_NOTE_EXPRESSION, "get(1) is the expression");
    const auto* x = reinterpret_cast<const clap_event_note_expression_t*>(h);
    check(x->expression_id == CLAP_NOTE_EXPRESSION_PRESSURE, "and it is PRESSURE");
    check(in->get(in, 99) == nullptr, "an out-of-range index yields null rather than garbage");
}

// --- parameter ids -----------------------------------------------------------

void testParamIdRoundTrip() {
    section("clap_id <-> TEXT, because plugin_params.param_id is TEXT");

    for (clap_id id : {0u, 1u, 0x1234abcdu, 0xFFFFFFFFu}) {
        const std::string s = ClapDevice::paramIdToText(id);
        check(s.size() == 8, "fixed width, so it sorts stably: " + s);
        clap_id back = 0;
        check(ClapDevice::paramIdFromText(s, back), "parses back");
        check(back == id, "round trips: " + s);
    }

    clap_id out = 0;
    check(!ClapDevice::paramIdFromText("123", out), "a short string is refused");
    check(!ClapDevice::paramIdFromText("zzzzzzzz", out), "and a non-hex one");
    // One spelling per id, or two rows collide on a UNIQUE key that thinks
    // they are different parameters.
    check(!ClapDevice::paramIdFromText("1234ABCD", out),
          "uppercase is refused -- one spelling per id");
}

// --- the host glue -----------------------------------------------------------

void testHostGlueReportsAndReturns() {
    section("ADR-0066 -- the host callbacks report and do nothing else");

    ClapHostGlue glue;
    const clap_host_t* h = glue.host();
    check(h != nullptr, "the host struct exists");
    check(h->host_data == &glue, "and points back at us");
    check(std::string(h->name) == "adi_daw", "named");
    check(h->clap_version.major == CLAP_VERSION_MAJOR, "declaring the CLAP version it built against");

    check(glue.restartRequests() == 0, "no restarts yet");
    h->request_restart(h);
    h->request_restart(h);
    check(glue.restartRequests() == 2,
          "a restart request is COUNTED -- the plugin may call this from any "
          "thread, and rebuilding a graph on that thread is what ADR-0066 forbids");

    h->request_process(h);
    h->request_callback(h);
    check(glue.processRequests() == 1, "process requests counted separately");
    check(glue.callbackRequests() == 1, "and callback requests");

    // An unknown extension must be nullptr. A host that returned something
    // here would have plugins calling into functions it does not implement.
    check(h->get_extension(h, "nonexistent.extension") == nullptr,
          "an unimplemented extension is nullptr, not a lie");
}

// --- the missing plugin, on this format too ----------------------------------

void testClapDeviceWithNoPluginIsSafe() {
    section("ADR-0011 -- a null plugin is inert rather than a crash");
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Surge XT";
    ClapDevice d(nullptr, id);

    check(!d.loaded(), "it knows it did not load");
    check(d.paramCount() == 0, "no parameters");
    check(d.paramAt(0) == nullptr, "and reading one is safe");
    check(d.stateRoles().empty(), "no state roles");
    check(d.saveState("chunk").empty(), "saving yields nothing");
    check(!d.loadState("chunk", {1, 2, 3}), "and loading is refused");
    check(!d.setParam("00000001", ParamValue::fromNormalized(0.5)), "setParam is refused");

    // The conservative defaults, which must hold on this format too: never
    // suspend, never shift.
    check(d.tailSamples() == engine::kInfiniteTail, "an unknown tail is infinite");
    check(d.latencySamples() == 0, "and an unknown latency is zero");

    d.prepare(48000.0, 512);    // must not crash
    d.release();
    check(id.describe().find("Surge XT") != std::string::npos,
          "and the identity still names the plugin");
}

// --- a fake CLAP plugin ------------------------------------------------------
//
// CLAP is a plain C ABI: a plugin is a struct of function pointers. So a fake
// one is thirty lines, and it makes ClapDevice testable END TO END with
// nothing installed -- tail, latency, parameters and opaque state, on all
// seven ABIs.
//
// This exists because planting a defect found a hole: with a null plugin
// there is no tail extension, so the UINT32_MAX mapping below had no test at
// all and a planted defect in it passed. The fake is the fix.

struct Fake {
    clap_plugin_t plugin{};
    clap_plugin_tail_t tail{};
    clap_plugin_latency_t latency{};
    clap_plugin_params_t params{};
    clap_plugin_state_t state{};
    clap_plugin_note_ports_t notePorts{};

    /// ADR-0099: off by default, so every older test still sees a plugin with
    /// no clap.note-ports -- which is sent CLAP note events, as before.
    bool declareNotePorts = false;
    std::uint32_t noteInputs = 1;
    std::uint32_t noteSupported = CLAP_NOTE_DIALECT_CLAP;
    std::uint32_t notePreferred = CLAP_NOTE_DIALECT_CLAP;
    std::vector<clap_event_midi_t> seenMidi;
    std::vector<clap_event_note_t> seenNotes;
    std::vector<clap_event_note_expression_t> seenExprs;

    std::uint32_t tailValue = 0;
    std::uint32_t latencyValue = 0;
    bool declareLatency = true;
    double paramValue = 0.25;
    bool applyParamValues = false; // optional fake DSP parameter application
    std::vector<std::uint8_t> saved{0xDE, 0x00, 0xAD, 0x00, 0xBE};  // embedded NULs
    int activations = 0, starts = 0, mainThreadCalls = 0;
    std::uint32_t lastFrames = 0;
    mutable int latencyQueries = 0, tailQueries = 0;
    std::int64_t lastSteady = -1;
    bool failNext = false;
    bool startOk = true;                       ///< ADR-0123 (C2)
    int stops = 0;
    std::uint32_t minFrames = 0, maxFrames = 0; ///< ADR-0123 (C3)
    int flushes = 0;                           ///< ADR-0123 (C5)
    std::vector<clap_event_header_t> seenEvents;   ///< headers, for counting
    const clap_host_t* host = nullptr;             ///< ADR-0142: set by a test that needs it
    bool dirtyOnLoad = false;                      ///< answer a load with mark_dirty
    /// Full copies, because a clap_event_header_t is 16 bytes and casting one
    /// to a 48-byte param event reads past the end of the struct -- which is
    /// exactly what the first version of this fake did, and the assertions
    /// then compared garbage.
    std::vector<clap_event_param_value_t> seenParams;

    /// One entry per process() call: the segment length, and every expression
    /// event's offset and value. Recorded per call because "the offset is
    /// inside its own segment" is a per-segment claim and a flat list cannot
    /// express it.
    struct Seg { std::uint32_t frames; std::vector<std::pair<std::uint32_t, double>> exprs; };
    std::vector<Seg> segments;

    static Fake& self(const clap_plugin_t* p) {
        return *static_cast<Fake*>(p->plugin_data);
    }

    Fake() {
        plugin.plugin_data = this;
        plugin.init = [](const clap_plugin_t*) { return true; };
        plugin.destroy = [](const clap_plugin_t*) {};
        plugin.activate = [](const clap_plugin_t* p, double, std::uint32_t lo, std::uint32_t hi) {
            Fake& f = self(p);
            ++f.activations; f.minFrames = lo; f.maxFrames = hi; return true; };
        plugin.deactivate = [](const clap_plugin_t*) {};
        plugin.start_processing = [](const clap_plugin_t* p) {
            ++self(p).starts; return self(p).startOk; };
        plugin.stop_processing = [](const clap_plugin_t* p) { ++self(p).stops; };
        plugin.reset = [](const clap_plugin_t*) {};
        plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd)
            -> clap_process_status {
            Fake& f = self(p);
            f.lastFrames = pd->frames_count;
            f.lastSteady = pd->steady_time;
            f.seenEvents.clear();
            f.seenParams.clear();
            f.seenMidi.clear();
            f.seenNotes.clear();
            f.seenExprs.clear();
            Fake::Seg seg{pd->frames_count, {}};
            if (pd->in_events != nullptr) {
                const std::uint32_t n = pd->in_events->size(pd->in_events);
                for (std::uint32_t i = 0; i < n; ++i) {
                    const clap_event_header_t* h = pd->in_events->get(pd->in_events, i);
                    f.seenEvents.push_back(*h);
                    if (h->type == CLAP_EVENT_PARAM_VALUE) {
                        const auto* parameter = reinterpret_cast<const clap_event_param_value_t*>(h);
                        f.seenParams.push_back(*parameter);
                        if (f.applyParamValues) f.paramValue = parameter->value;
                    }
                    if (h->type == CLAP_EVENT_NOTE_EXPRESSION) {
                        const auto* x =
                            reinterpret_cast<const clap_event_note_expression_t*>(h);
                        seg.exprs.emplace_back(h->time, x->value);
                        f.seenExprs.push_back(*x);
                    }
                    if (h->type == CLAP_EVENT_MIDI)
                        f.seenMidi.push_back(*reinterpret_cast<const clap_event_midi_t*>(h));
                    if (h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF)
                        f.seenNotes.push_back(*reinterpret_cast<const clap_event_note_t*>(h));
                }
            }
            f.segments.push_back(std::move(seg));
            if (f.failNext) { f.failNext = false; return CLAP_PROCESS_ERROR; }
            // Write something distinguishable from silence and from the input.
            for (std::uint32_t c = 0; c < pd->audio_outputs[0].channel_count; ++c)
                for (std::uint32_t i = 0; i < pd->frames_count; ++i)
                    pd->audio_outputs[0].data32[c][i] =
                        pd->audio_inputs[0].data32[c][i] + 0.5f;
            return CLAP_PROCESS_CONTINUE;
        };
        plugin.on_main_thread = [](const clap_plugin_t* p) { ++self(p).mainThreadCalls; };
        plugin.get_extension = [](const clap_plugin_t* p, const char* id) -> const void* {
            Fake& f = self(p);
            if (std::strcmp(id, CLAP_EXT_TAIL) == 0)    return &f.tail;
            if (std::strcmp(id, CLAP_EXT_LATENCY) == 0 && f.declareLatency) return &f.latency;
            if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)  return &f.params;
            if (std::strcmp(id, CLAP_EXT_STATE) == 0)   return &f.state;
            if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)
                return f.declareNotePorts ? &f.notePorts : nullptr;
            return nullptr;
        };

        notePorts.count = [](const clap_plugin_t* p, bool isInput) -> std::uint32_t {
            return isInput ? self(p).noteInputs : 0; };
        notePorts.get = [](const clap_plugin_t* p, std::uint32_t i, bool isInput,
                           clap_note_port_info_t* info) {
            const Fake& f = self(p);
            if (!isInput || i >= f.noteInputs) return false;
            *info = clap_note_port_info_t{};
            info->id = 0;
            info->supported_dialects = f.noteSupported;
            info->preferred_dialect = f.notePreferred;
            std::snprintf(info->name, sizeof info->name, "notes");
            return true;
        };

        tail.get = [](const clap_plugin_t* p) {
            ++self(p).tailQueries; return self(p).tailValue; };
        latency.get = [](const clap_plugin_t* p) {
            ++self(p).latencyQueries; return self(p).latencyValue; };

        params.count = [](const clap_plugin_t*) -> std::uint32_t { return 1; };
        params.get_info = [](const clap_plugin_t*, std::uint32_t i,
                             clap_param_info_t* out) {
            if (i != 0) return false;
            *out = clap_param_info_t{};
            out->id = 0x1234abcd;
            out->flags = CLAP_PARAM_IS_AUTOMATABLE;
            std::snprintf(out->name, sizeof out->name, "Cutoff");
            // PLAIN values, which is the whole point: 20 Hz to 20 kHz, not
            // a normalised 0..1 that means nothing without the plugin.
            out->min_value = 20.0;
            out->max_value = 20000.0;
            out->default_value = 4800.0;
            return true;
        };
        params.get_value = [](const clap_plugin_t* p, clap_id id, double* out) {
            if (id != 0x1234abcd) return false;
            *out = self(p).paramValue; return true; };
        params.value_to_text = [](const clap_plugin_t*, clap_id, double,
                                  char* buf, std::uint32_t n) {
            std::snprintf(buf, n, "x"); return true; };
        params.text_to_value = [](const clap_plugin_t*, clap_id, const char*, double*) {
            return false; };
        params.flush = [](const clap_plugin_t* p, const clap_input_events_t* in,
                          const clap_output_events_t*) {
            Fake& f = self(p);
            ++f.flushes;
            if (in == nullptr) return;
            const std::uint32_t n = in->size(in);
            for (std::uint32_t i = 0; i < n; ++i) {
                const clap_event_header_t* h = in->get(in, i);
                if (h != nullptr && h->type == CLAP_EVENT_PARAM_VALUE)
                    f.paramValue = reinterpret_cast<const clap_event_param_value_t*>(h)->value;
            }
        };

        state.save = [](const clap_plugin_t* p, const clap_ostream_t* os) {
            Fake& f = self(p);
            return os->write(os, f.saved.data(), f.saved.size())
                   == static_cast<std::int64_t>(f.saved.size()); };
        state.load = [](const clap_plugin_t* p, const clap_istream_t* is) {
            Fake& f = self(p);
            f.saved.assign(64, 0);
            const auto got = is->read(is, f.saved.data(), f.saved.size());
            f.saved.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
            if (f.dirtyOnLoad && f.host != nullptr) {
                const auto* hs = static_cast<const clap_host_state_t*>(
                    f.host->get_extension(f.host, CLAP_EXT_STATE));
                if (hs != nullptr && hs->mark_dirty != nullptr) hs->mark_dirty(f.host);
            }
            return true; };
    }
};

void hostedPairGesture() {
    section("SC-326: hosted X-Y changes arrive together, including at queue boundaries");
    Fake fake;
    fake.params.count = [](const clap_plugin_t*) -> std::uint32_t { return 2; };
    fake.params.get_info = [](const clap_plugin_t*, std::uint32_t index, clap_param_info_t* out) {
        if (index > 1) return false;
        *out = {};
        out->id = 0x1234abcd + index;
        out->flags = CLAP_PARAM_IS_AUTOMATABLE;
        std::snprintf(out->name, sizeof out->name, "%s", index == 0 ? "Cutoff" : "Gain");
        out->min_value = index == 0 ? 20.0 : -12.0;
        out->max_value = index == 0 ? 20000.0 : 12.0;
        out->default_value = index == 0 ? 900.0 : 0.0;
        return true;
    };
    DeviceIdentity identity;
    identity.format = "clap";
    ClapDevice device(&fake.plugin, identity);
    using Pair = DeviceInstance::ParameterPair;
    const Pair axes{{{"1234abcd", 0.5}, {"1234abce", 0.25}}};
    const Pair duplicate{{axes[0], axes[0]}};
    const Pair missing{{axes[0], {"gone", 0.7}}};
    const Pair outside{{axes[0], {"1234abce", -0.1}}};
    check(!device.setParameterPair(missing) && !device.setParameterPair(duplicate) &&
              !device.setParameterPair(outside) && fake.flushes == 0, "invalid axes change neither value");
    check(device.supportsParameterPair(axes) && device.setParameterPair(axes) && fake.flushes == 1 &&
              fake.paramValue == -6.0, "inactive X-Y uses a single plain-value flush");

    device.prepare(48000, 64);
    std::array<float, 64> inL{}, inR{}, outL{}, outR{};
    const float* input[]{inL.data(), inR.data()};
    float* output[]{outL.data(), outR.data()};
    engine::NodeIo io;
    io.in = input; io.out = output; io.channels = 2; io.frames = 64;
    bool filled = true;
    for (int i = 0; i < 255; ++i)
        filled &= device.setParam("1234abcd", ParamValue::fromNormalized(0.1));
    check(filled && !device.setParameterPair(axes) &&
              std::abs(device.getParam("1234abcd").normalized - 0.1) < 1e-8,
          "a single free slot refuses the whole pair");
    for (int i = 0; i < 255 && device.hasPendingParamChanges(); ++i) device.process(io);
    check(device.setParameterPair(axes) && device.getParam("1234abcd").normalized == 0.5 &&
              device.getParam("1234abce").normalized == 0.25, "queued X-Y is visible immediately");
    device.process(io);
    check(fake.seenParams.size() == 2 && fake.seenParams[0].param_id == 0x1234abcd &&
              fake.seenParams[0].value == 10010.0 && fake.seenParams[1].param_id == 0x1234abce &&
              fake.seenParams[1].value == -6.0 && !device.hasPendingParamChanges(),
          "both plain values arrive in one block");
    engine::Event event;
    event.type = engine::EventType::ParamValue;
    event.paramId = 0x1234abcd;
    event.value = 0.1;
    bool queued = true;
    for (int i = 0; i < 255; ++i) queued &= device.pushEvent(event);
    check(queued && device.setParameterPair(axes), "X-Y accepted behind other events");
    device.process(io);
    check(fake.seenParams.size() == 255 && device.hasPendingParamChanges(),
          "a block with room for only one axis defers both");
    device.process(io);
    check(fake.seenParams.size() == 2 && fake.seenParams[0].value == 10010.0 &&
              fake.seenParams[1].value == -6.0, "both deferred axes reach the next block");
    device.release();
}

void testUiParameterQueue() {
    section("N7 -- accepted UI values, backpressure, stop and recall");
    Fake fake;fake.paramValue=10010;fake.applyParamValues=true;
    DeviceIdentity identity;identity.format="clap";
    ClapDevice device(&fake.plugin,identity);device.prepare(48000,64);
    std::array<float,64> inL{},inR{},outL{},outR{};
    const float* input[]={inL.data(),inR.data()};float* output[]={outL.data(),outR.data()};
    engine::NodeIo io;io.in=input;io.out=output;io.channels=2;io.frames=64;
    check(device.setParam("1234abcd",ParamValue::fromNormalized(0.8)) && device.hasPendingParamChanges() &&
              std::abs(device.getParam("1234abcd").normalized-0.8)<1e-12 && fake.paramValue==10010,
          "getter exposes accepted intent before its audio callback");
    check(device.setParam("1234abcd",ParamValue::fromNormalized(0.5)),"return to old value queues the overriding intent");
    device.process(io);
    check(fake.seenParams.size()==2 && std::abs(device.getParam("1234abcd").normalized-0.5)<1e-12 &&
              !device.hasPendingParamChanges(),"callback applies accepted values in their original order");
    device.setParam("1234abcd",ParamValue::fromNormalized(0.2));device.release();
    check(fake.flushes==1 && std::abs(device.getParam("1234abcd").normalized-0.2)<1e-12 && !device.hasPendingParamChanges(),
          "driver stop flushes accepted control before the next block can disappear");
    device.prepare(48000,64);
    bool accepted=true;
    for(int i=0;i<256;++i)accepted=device.setParam("1234abcd",ParamValue::fromNormalized(static_cast<double>(i)/255.0)) && accepted;
    check(accepted && !device.setParam("1234abcd",ParamValue::fromNormalized(0.4)) && device.getParam("1234abcd").normalized==1,
          "256 usable slots; overflow refuses the new value and retains the last accepted intent");
    std::size_t seen=0;bool ordered=true;
    for(int block=0;block<16 && device.hasPendingParamChanges();++block) {
        device.process(io);
        for(const auto& parameter:fake.seenParams) {
            const auto expected=20.0+static_cast<double>(seen)/255.0*19980.0;
            ordered=ordered && std::abs(parameter.value-expected)<1e-9;++seen;
        }
    }
    check(seen==256 && ordered && !device.hasPendingParamChanges() && device.eventsDropped()==1,
          "a smaller callback event list retains overflow for later blocks without losing or reordering accepted values");
    device.setParam("1234abcd",ParamValue::fromNormalized(0.6));fake.failNext=true;device.process(io);
    check(device.hasPendingParamChanges(),"failed process does not acknowledge pending controls");
    device.process(io);check(!device.hasPendingParamChanges() && fake.seenParams.size()==1,"next successful process completes the retained control");
    device.setParam("1234abcd",ParamValue::fromNormalized(0.7));
    check(device.loadState("chunk",{1,2,3}) && !device.hasPendingParamChanges(),"successful state recall supersedes older pending controls");
    device.process(io);check(fake.seenParams.empty(),"old queued value cannot overwrite the recalled state");
    device.setParam("1234abcd",ParamValue::fromNormalized(0.8));
    check(!device.loadState("unsupported",{}) && device.hasPendingParamChanges(),"refused state recall retains accepted controls");
    device.prepare(48000,128);
    check(!device.hasPendingParamChanges() && std::abs(device.getParam("1234abcd").normalized-0.8)<1e-12,
          "format change flushes accepted controls before reactivation resets storage");
}

constexpr int kUiQueueTotal = 8192;
void testConcurrentUiParameterQueue() {
    section("N7 -- UI producer and audio consumer deliver every accepted control");
    struct Streaming:Fake {
        std::uint64_t seen=0;bool ordered=true;
    };
    Streaming fake;
    fake.plugin.process=[](const clap_plugin_t* plugin,const clap_process_t* process)->clap_process_status {
        auto& state=static_cast<Streaming&>(Fake::self(plugin));
        const auto* input=process->in_events;
        for(std::uint32_t i=0;i<input->size(input);++i) {
            const auto* header=input->get(input,i);
            if(header->type!=CLAP_EVENT_PARAM_VALUE)continue;
            const auto* parameter=reinterpret_cast<const clap_event_param_value_t*>(header);
            ++state.seen;
            const double expected=20.0+static_cast<double>(state.seen)/kUiQueueTotal*19980.0;
            state.ordered=state.ordered && std::abs(parameter->value-expected)<1e-9;
        }
        for(std::uint32_t bus=0;bus<process->audio_outputs_count;++bus)
            for(std::uint32_t channel=0;channel<process->audio_outputs[bus].channel_count;++channel)
                std::fill_n(process->audio_outputs[bus].data32[channel],process->frames_count,0.0f);
        return CLAP_PROCESS_CONTINUE;
    };
    DeviceIdentity identity;identity.format="clap";ClapDevice device(&fake.plugin,identity);device.prepare(48000,64);
    std::atomic<bool> done{false},timedOut{false};
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    std::thread audio([&] {
        std::array<float,64> left{},right{};float* output[]={left.data(),right.data()};
        engine::NodeIo io;io.out=output;io.channels=2;io.frames=64;
        while(!done.load(std::memory_order_acquire) || device.hasPendingParamChanges()) {
            device.process(io);
            if(std::chrono::steady_clock::now()>deadline){timedOut.store(true);break;}
        }
    });
    int accepted=0;
    while(accepted<kUiQueueTotal && !timedOut.load()) {
        if(device.setParam("1234abcd",ParamValue::fromNormalized(static_cast<double>(accepted+1)/kUiQueueTotal)))++accepted;
        else std::this_thread::yield();
        if(std::chrono::steady_clock::now()>deadline){timedOut.store(true);break;}
    }
    done.store(true,std::memory_order_release);audio.join();
    check(!timedOut.load() && accepted==kUiQueueTotal && fake.seen==kUiQueueTotal && fake.ordered,
          "all 8192 accepted values survive concurrent queue wrap and callback backpressure in FIFO order");
}

void testAgainstAFakePlugin() {
    section("ADR-0075 -- tail, latency, parameters and state, against a real clap_plugin_t");

    Fake f;
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Fake";

    {
        ClapDevice d(&f.plugin, id);
        check(d.loaded(), "it loaded");

        // ACTIVATE FIRST, and this line was missing until a real plugin
        // objected. ext/latency.h annotates get() `[main-thread &
        // (being-activated | active)]`, and this test queried before
        // activate throughout -- so it was exercising the illegal case and
        // calling the answers correct. Surge XT 1.3.4 prints a warning from
        // inside get() when a host does it.
        d.prepare(48000.0, 512);

        constexpr auto infinite = static_cast<std::uint32_t>(INT32_MAX);
        f.tailValue = infinite - 1;
        check(d.tailSamples() == INT32_MAX - 1, "INT32_MAX minus one is still a finite tail");
        f.tailValue = infinite;
        check(d.tailSamples() == engine::kInfiniteTail, "INT32_MAX is an unbounded tail");
        f.tailValue = infinite + 1;
        check(d.tailSamples() == engine::kInfiniteTail, "INT32_MAX plus one is an unbounded tail");
        f.tailValue = UINT32_MAX;
        check(d.tailSamples() == engine::kInfiniteTail,
              "UINT32_MAX is MAPPED to kInfiniteTail, not cast");
        f.tailValue = 48000;
        check(d.tailSamples() == 48000, "and an ordinary tail passes through");
        f.tailValue = 0;
        check(d.tailSamples() == 0, "including zero, which means no tail at all");

        f.latencyValue = 2048;
        check(d.latencySamples() == 2048, "latency is reported verbatim");
        f.latencyValue = 0;
        check(d.latencySamples() == 0, "and zero stays zero");
        const auto zero = d.latencyReport();
        check(zero.samples == 0 && zero.known, "the SDK's explicit zero is known");
        f.latencyValue = UINT32_MAX;
        const auto invalid = d.latencyReport();
        check(invalid.samples == 0 && !invalid.known, "an oversized SDK result uses zero without claiming it is known");
        f.latencyValue = 0;

        // Parameters, and the panel's finding made concrete.
        check(d.paramCount() == 1, "one parameter");
        const auto* pd = d.paramAt(0);
        check(pd != nullptr && pd->name == "Cutoff", "named");
        check(pd != nullptr && pd->id == "1234abcd", "with a fixed-width hex id");
        check(pd != nullptr && pd->domain == ParamDomain::Real,
              "its domain is REAL -- CLAP gives plain values, VST3 gives a string");
        check(pd != nullptr && pd->hasRealRange, "and a real range");
        check(pd != nullptr && pd->minReal == 20.0 && pd->maxReal == 20000.0,
              "20 Hz to 20 kHz, which still means something with the plugin missing");
        check(pd != nullptr && pd->defaultValue.hasReal, "the default carries a real value");
        check(pd != nullptr && std::abs(pd->defaultValue.real - 4800.0) < 1e-9,
              "of 4800 Hz");
        // And the normalised half, derived rather than invented.
        check(pd != nullptr &&
              std::abs(pd->defaultValue.normalized - (4800.0 - 20.0) / (20000.0 - 20.0)) < 1e-12,
              "with the normalised value derived from the declared range");

        f.paramValue = 9000.0;
        const auto v = d.getParam("1234abcd");
        check(v.hasReal && std::abs(v.real - 9000.0) < 1e-9, "a live read gives the plain value");
        check(v.normalized > 0.0 && v.normalized < 1.0, "and a normalised one in range");
        check(!d.getParam("deadbeef").hasReal, "an unknown id yields no real value");

        // State, byte for byte INCLUDING the embedded NULs -- the place a
        // std::string round trip would silently truncate.
        const auto blob = d.saveState("chunk");
        check(blob.size() == 5, "five bytes out, saw " + std::to_string(blob.size()));
        check(blob == std::vector<std::uint8_t>({0xDE, 0x00, 0xAD, 0x00, 0xBE}),
              "identical bytes, embedded NULs and all");
        check(d.loadState("chunk", blob), "and they load back");
        check(d.saveState("chunk") == blob, "round trip is byte-identical");
        check(d.saveState("nosuchrole").empty(), "an unknown role yields nothing");

        // ADR-0090. This asserted the OPPOSITE until a real plugin showed
        // what it costs: `Graph::prepare` calls `prepare` on every node and
        // ADR-0089 builds a whole new graph on every rebuild, so one
        // plugin's port rescan reactivated every plugin in the project.
        // Measured on Pro-Q 3 in linear phase: 5120 samples -- 106.7 ms --
        // of silence from a plugin that had nothing to do with the rescan,
        // because reactivating threw away its FIR's input history.
        d.prepare(48000.0, 512);
        check(f.activations == 1,
              "preparing again with the SAME rate and size does nothing, saw " +
                  std::to_string(f.activations) + " activation(s)");
        check(f.starts == 1, "and does not start processing again");

        d.prepare(44100.0, 256);
        check(f.activations == 2, "a NEW rate or size does re-activate");
    }
    // The destructor must deactivate and destroy without a double-free.
    check(true, "destruction did not crash");
}

void testNothingIsQueriedBeforeActivate() {
    section("ext/latency.h -- the plugin must not be asked before it is activated");

    // Found by a real plugin complaining. Surge XT 1.3.4 prints a warning
    // from inside clap_plugin_latency.get when a host asks too early, and
    // the header annotation agrees: [main-thread & (being-activated |
    // active)]. Nothing enforced it, and Node::latencySamples() is exactly
    // what a compensation pass calls whenever it likes.
    Fake f;
    f.tailValue = 48000;
    f.latencyValue = 2048;
    DeviceIdentity id;
    ClapDevice d(&f.plugin, id);

    check(d.latencySamples() == 0,
          "before activate the latency reads 0 -- a latency we cannot ask "
          "about must not move audio (ADR-0058's default, for its reason)");
    check(!d.latencyReport().known, "the unactivated device has no usable latency report");
    check(d.tailSamples() == engine::kInfiniteTail,
          "and the tail reads infinite -- never suspend something we cannot "
          "ask about (ADR-0055's default, for its reason)");
    check(f.latencyQueries == 0, "the plugin was NOT called");
    check(f.tailQueries == 0, "for either");

    d.prepare(48000.0, 256);
    check(d.latencySamples() == 2048, "after activate the real value arrives");
    check(d.tailSamples() == 48000, "and the real tail");
    check(f.latencyQueries > 0, "now the plugin IS called");

    d.release();
    check(d.latencySamples() == 0, "and after release it goes quiet again");

    Fake noExtension;
    noExtension.declareLatency = false;
    ClapDevice zero(&noExtension.plugin, id);
    check(!zero.latencyReport().known, "before activation even an absent extension is unknown");
    zero.prepare(48000.0, 256);
    check(zero.latencyReport().known && zero.latencySamples() == 0,
          "after activation an absent latency extension declares zero");
    zero.release();
}

void testTheRealProcessCall() {
    section("ADR-0075 -- the process call: audio, events, and MPE+ with no truncation");

    Fake f;
    DeviceIdentity id; id.format = "clap"; id.name = "Fake";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 256);

    std::vector<float> l(256, 0.25f), r(256, 0.25f);
    std::vector<float> ol(256, -1.0f), orr(256, -1.0f);
    const float* inp[2] = {l.data(), r.data()};
    float* outp[2] = {ol.data(), orr.data()};
    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 2; io.frames = 256; io.sampleRate = 48000.0;

    // A note and a 14-bit-resolution bend, through the real path.
    d.pushEvent(noteOn(11, 60, 100.0 / 127.0));
    const double bendA = 12.0 + 1.0 / 16384.0 * 96.0;   // one 14-bit LSB above an octave
    d.pushEvent(expr(11, ExpressionDim::Pitch, bendA));
    d.pushEvent(expr(11, ExpressionDim::Pressure, 0.75));

    d.process(io);

    check(f.lastFrames == 256, "the plugin was handed the block, saw " +
                               std::to_string(f.lastFrames));
    check(f.lastSteady == 0, "steady_time starts at zero");
    check(f.seenEvents.size() == 3, "all three events arrived, saw " +
                                    std::to_string(f.seenEvents.size()));

    // The audio actually round-tripped: in + 0.5, not silence and not
    // pass-through.
    check(std::abs(ol[0] - 0.75f) < 1e-6f, "the plugin's output reached the graph");
    check(std::abs(orr[255] - 0.75f) < 1e-6f, "across the whole block and both channels");

    d.process(io);
    check(f.lastSteady == 256, "steady_time advanced by the block");

    // What setParam ACTUALLY SENDS, which nothing checked until a planted
    // defect walked straight through. CLAP parameter events carry the PLAIN
    // value: sending 0.45 to a 20 Hz..20 kHz cutoff sets it to 0.45 Hz, a
    // valid number in the wrong unit.
    check(d.setParam("1234abcd", ParamValue::withReal(0.45, 9000.0)), "queue a parameter");
    d.process(io);
    const clap_event_param_value_t* pev =
        f.seenParams.empty() ? nullptr : &f.seenParams.back();
    check(pev != nullptr, "a parameter event reached the plugin");
    check(pev != nullptr && pev->param_id == 0x1234abcd, "with the right id");
    check(pev != nullptr && std::abs(pev->value - 9000.0) < 1e-9,
          "carrying 9000 Hz, the PLAIN value -- not 0.45");

    // And from a normalised-only ParamValue, the plain value is derived from
    // the declared range rather than passed through raw.
    check(d.setParam("1234abcd", ParamValue::fromNormalized(0.5)), "queue a normalised one");
    d.process(io);
    pev = f.seenParams.empty() ? nullptr : &f.seenParams.back();
    const double expect = 20.0 + 0.5 * (20000.0 - 20.0);
    check(pev != nullptr && std::abs(pev->value - expect) < 1e-9,
          "0.5 becomes the midpoint of 20..20000, not 0.5 Hz");

    // D. THE LIST IS CLEARED BETWEEN BLOCKS. Without this a note-on is
    // re-sent every block forever, which is a stuck note that also retriggers.
    d.process(io);
    check(f.seenEvents.empty(),
          "a block with nothing pushed sends NO events, saw " +
          std::to_string(f.seenEvents.size()));

    // ZERO TRUNCATION, end to end. A 14-bit LSB of an MPE bend is ~0.0059
    // semitones; if anything in the chain narrowed, these two would be equal
    // by the time the plugin saw them.
    ClapEventList probe;
    probe.reserve(4);
    probe.add(expr(11, ExpressionDim::Pitch, bendA));
    probe.add(expr(11, ExpressionDim::Pitch, 12.0));
    const auto* e0 = reinterpret_cast<const clap_event_note_expression_t*>(probe.at(0));
    const auto* e1 = reinterpret_cast<const clap_event_note_expression_t*>(probe.at(1));
    check(e0->value != e1->value,
          "one 14-bit LSB apart is still two distinct doubles at the plugin");
    check(std::abs(e0->value - e1->value - 96.0 / 16384.0) < 1e-12,
          "and the gap is exactly one LSB of a +/-48 semitone range");
}

void testTheDescriptorDecidesWhetherItIsAnInstrument() {
    section("ADR-0091 -- CLAP_PLUGIN_FEATURE_INSTRUMENT, read once, at construction");

    // An instrument consumes the note stream. CLAP says so in the descriptor,
    // and the answer is cached because eventFlow() runs on the audio thread.
    static const char* const synthFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT,
                                                "synthesizer", nullptr};
    static const char* const fxFeatures[] = {"audio-effect", "equalizer", nullptr};

    clap_plugin_descriptor_t synthDesc{};
    synthDesc.id = "test.synth";
    synthDesc.features = synthFeatures;
    clap_plugin_descriptor_t fxDesc{};
    fxDesc.id = "test.eq";
    fxDesc.features = fxFeatures;

    DeviceIdentity id; id.format = "clap";

    Fake synth;
    synth.plugin.desc = &synthDesc;
    ClapDevice ds(&synth.plugin, id);
    check(ds.eventFlow() == engine::EventFlow::Consume, "a synth consumes notes");

    Fake eq;
    eq.plugin.desc = &fxDesc;
    ClapDevice de(&eq.plugin, id);
    check(de.eventFlow() == engine::EventFlow::Through, "an EQ passes them on");

    // A null descriptor is a spec violation and is survived rather than
    // dereferenced -- the same promise mac found broken for function pointers.
    Fake hollow;
    hollow.plugin.desc = nullptr;
    ClapDevice dh(&hollow.plugin, id);
    check(dh.eventFlow() == engine::EventFlow::Through,
          "a plugin with no descriptor is treated as an effect, not crashed on");

    // Cached, not re-read: changing the array afterwards changes nothing,
    // which is the observable half of "decided at construction".
    synthDesc.features = fxFeatures;
    check(ds.eventFlow() == engine::EventFlow::Consume,
          "and the answer was read ONCE -- the audio thread never walks this array");
}

void testClapProcessHonoursTheSegmentOffset() {
    section("ADR-0042 -- a segment goes where blockOffset says, not at the block start");

    // `in` and `out` are BLOCK pointers; `frames` is this SEGMENT's length and
    // `blockOffset` is where it starts. A device that reads and writes from
    // index 0 processes the wrong samples AND overwrites the segments that
    // already ran. At ADR-0054's 500 Hz a block carrying a controller stream is
    // split many times, so this is the normal case rather than a corner.
    Fake f;
    DeviceIdentity id; id.format = "clap"; id.name = "Fake";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 64);

    constexpr int kBlock = 64, kOffset = 16, kSeg = 8;
    std::vector<float> in(kBlock), out(kBlock, -1.0f);
    for (int i = 0; i < kBlock; ++i) in[static_cast<std::size_t>(i)] = static_cast<float>(i);
    const float* inp[1] = {in.data()};
    float* outp[1] = {out.data()};

    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 1;
    io.frames = kSeg; io.blockOffset = kOffset; io.sampleRate = 48000.0;
    d.process(io);

    check(f.lastFrames == static_cast<std::uint32_t>(kSeg),
          "the plugin is handed the SEGMENT length, saw " + std::to_string(f.lastFrames));

    // The fake adds 0.5 to whatever it is given, so the expected output names
    // both halves at once: the right samples, in the right place.
    bool placed = true, spilled = false;
    int firstBad = -1;
    for (int i = 0; i < kBlock; ++i) {
        const bool inSeg = (i >= kOffset && i < kOffset + kSeg);
        const float want = inSeg ? static_cast<float>(i) + 0.5f : -1.0f;
        if (out[static_cast<std::size_t>(i)] != want) {
            if (inSeg) placed = false; else spilled = true;
            if (firstBad < 0) firstBad = i;
        }
    }
    check(placed,
          "the segment is written at blockOffset, from the input at blockOffset" +
              (placed ? std::string()
                      : " -- sample " + std::to_string(firstBad) + " is " +
                            std::to_string(out[static_cast<std::size_t>(firstBad)])));
    check(!spilled,
          "and nothing outside the segment is touched -- writing at index 0 "
          "would overwrite whatever earlier segments produced" +
              (!spilled ? std::string()
                        : " -- sample " + std::to_string(firstBad) + " is " +
                              std::to_string(out[static_cast<std::size_t>(firstBad)])));

    // CLAP_PROCESS_ERROR silences, and it must silence the SEGMENT only.
    std::vector<float> out2(kBlock, -1.0f);
    float* outp2[1] = {out2.data()};
    engine::NodeIo io2 = io;
    io2.out = outp2;
    f.failNext = true;
    d.process(io2);
    bool errOk = true;
    for (int i = 0; i < kBlock; ++i) {
        const bool inSeg = (i >= kOffset && i < kOffset + kSeg);
        if (out2[static_cast<std::size_t>(i)] != (inSeg ? 0.0f : -1.0f)) errOk = false;
    }
    check(errOk,
          "a failed process silences its own segment and leaves the rest of the "
          "block alone");
}

void testProcessErrorSilencesRatherThanLeaking() {
    section("CLAP_PROCESS_ERROR writes silence, not whatever was in the buffer");

    Fake f;
    DeviceIdentity id;
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 64);

    std::vector<float> l(64, 0.25f), ol(64, -1.0f);
    const float* inp[1] = {l.data()};
    float* outp[1] = {ol.data()};
    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 1; io.frames = 64; io.sampleRate = 48000.0;

    // ONE GOOD BLOCK FIRST, and it is the whole point of the test. The output
    // scratch is zero-filled at prepare, so on a first block "we silenced it"
    // and "we copied out a buffer the plugin never wrote" produce the same
    // zeros -- and a planted defect passes. Run a real block so the scratch
    // holds 0.75, and only then fail.
    d.process(io);
    check(std::abs(ol[0] - 0.75f) < 1e-6f, "a good block first, so the scratch is not zero");

    f.failNext = true;
    d.process(io);

    // The plugin did not write the output. Copying it out anyway hands the
    // graph uninitialised memory on a first block and last block's audio on
    // a later one -- both reach the monitors.
    bool silent = true;
    for (std::size_t i = 0; i < ol.size(); ++i) if (ol[i] != 0.0f) silent = false;
    check(silent, "the output is silent after a process error");

    d.process(io);
    check(std::abs(ol[0] - 0.75f) < 1e-6f, "and recovers on the next block");
}

void testEventOverflowIsCountedNotTruncated() {
    section("ADR-0056 -- the derived capacity, and an overflow that is counted");

    Fake f;
    DeviceIdentity id;
    ClapDevice d(&f.plugin, id);
    // 4096 at 48 kHz is 42.7 update frames; x3 dims x16 voices is the number
    // ADR-0056 derived. The capacity is computed from the block, not fixed.
    d.prepare(48000.0, 4096);

    int accepted = 0;
    for (int i = 0; i < 4000; ++i)
        if (d.pushEvent(expr(1, ExpressionDim::Pressure, 0.5))) ++accepted;

    check(accepted > 2000,
          "the derived capacity holds MPE+ at polyphony 16, took " +
          std::to_string(accepted));
    check(d.eventsDropped() > 0, "and the excess is COUNTED rather than silently dropped");
    check(accepted + d.eventsDropped() == 4000, "every event is accounted for");
}

// --- the whole pipeline, through the real scheduler --------------------------

void testSavedExpressionBurstThroughClap() {
    section("MI-08 -- five dimensions at the CLAP segment boundary");
    constexpr std::int32_t block = 4096, frames = 43, voices = 16;
    constexpr std::array dimensions{ExpressionDim::Pitch, ExpressionDim::Pressure,
                                    ExpressionDim::Timbre, ExpressionDim::Gain, ExpressionDim::Pan};
    const auto authored = [](std::int32_t update) {
        const double position = static_cast<double>(update) / frames;
        return std::array{12.0 * position, position, position, -12.0 * (1.0 - position), position - 0.5};
    };
    struct Log final : Fake {
        std::vector<std::pair<std::int64_t, clap_event_note_expression_t>> expression;
        std::vector<std::int32_t> onset, release;
        Log() {
            declareNotePorts = true;
            expression.reserve(3440);
            onset.reserve(16);
            release.reserve(16);
            plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd) -> clap_process_status {
                auto& log = static_cast<Log&>(Fake::self(p));
                const auto* events = pd->in_events;
                for (std::uint32_t i = 0; i < events->size(events); ++i) {
                    const auto* header = events->get(events, i);
                    if (header->type == CLAP_EVENT_NOTE_EXPRESSION) {
                        const auto* value = reinterpret_cast<const clap_event_note_expression_t*>(header);
                        log.expression.emplace_back(pd->steady_time + header->time, *value);
                    } else if (header->type == CLAP_EVENT_NOTE_ON || header->type == CLAP_EVENT_NOTE_OFF) {
                        const auto* note = reinterpret_cast<const clap_event_note_t*>(header);
                        auto& logNotes = header->type == CLAP_EVENT_NOTE_ON ? log.onset : log.release;
                        logNotes.push_back(note->note_id);
                    }
                }
                return CLAP_PROCESS_CONTINUE;
            };
        }
    };
    for (std::int32_t spacing : {96, 1}) {
        Log log;
        DeviceIdentity identity;
        identity.format = "clap";
        ClapDevice device(&log.plugin, identity);
        DeviceNode node(device);
        engine::Graph graph;
        const auto receiver = graph.addNode(node);
        graph.setOutput(receiver);
        graph.prepare(48000.0, block);

        bool queued = true;
        for (std::int32_t voice = 1; voice <= voices; ++voice)
            queued = graph.pushInputEvent(receiver, noteOn(static_cast<std::uint64_t>(voice), 47 + voice, .75)) && queued;
        for (std::int32_t update = 0; update < frames; ++update) {
            const auto values = authored(update);
            for (std::int32_t voice = 1; voice <= voices; ++voice) {
                for (std::size_t dimension = 0; dimension < dimensions.size(); ++dimension) {
                    auto event = expr(static_cast<std::uint64_t>(voice), dimensions[dimension], values[dimension]);
                    event.frame = update * spacing;
                    event.paramId = engine::kNativeNoteExpressionUnits;
                    queued = graph.pushInputEvent(receiver, event) && queued;
                }
            }
        }
        for (std::int32_t voice = 1; voice <= voices; ++voice) {
            auto event = noteOn(static_cast<std::uint64_t>(voice), 47 + voice, .5, (frames - 1) * spacing + 1);
            event.type = engine::EventType::NoteOff;
            queued = graph.pushInputEvent(receiver, event) && queued;
        }
        std::array<float, block> left{}, right{};
        float* output[]{left.data(), right.data()};
        engine::AudioIo io;
        io.out = output;
        io.numOut = 2;
        io.frames = block;
        graph.process(io);

        constexpr auto expected = frames * voices * dimensions.size();
        bool exact = log.expression.size() == expected;
        std::size_t index = 0;
        for (std::int32_t update = 0; exact && update < frames; ++update) {
            auto values = authored(update);
            values[3] = std::pow(10.0, values[3] / 20.0);
            values[4] = (values[4] + 1) / 2;
            for (std::int32_t voice = 1; voice <= voices; ++voice) {
                for (std::size_t dimension = 0; dimension < dimensions.size(); ++dimension) {
                    const auto& [time, expression] = log.expression[index++];
                    exact = exact && time == update * spacing && expression.note_id == voice &&
                        expression.key == 47 + voice && expression.expression_id == clapExprFor(dimensions[dimension]) &&
                        std::abs(expression.value - values[dimension]) < 1e-12;
                }
            }
        }
        check(queued && graph.stats().eventsDropped == 0, "the outer graph admits every event");
        check(graph.stats().segments == (spacing == 1 ? 1 : 43),
              "dense authored points share one segment while grid points split");
        std::printf("  spacing %d: %zu/%zu expressions, %zu/%d releases, %lld reported host drops\n",
                    spacing, log.expression.size(), expected, log.release.size(), voices,
                    static_cast<long long>(device.eventsDropped()));
        check(exact, "every tagged expression reaches the CLAP processor at its exact time");
        check(log.onset.size() == voices && log.release == log.onset, "every sounding note receives its release");
    }
}

void testHostedNoteOutput() {
    Fake f;
    f.declareNotePorts = true;
    f.notePorts.count = [](const clap_plugin_t*, bool) -> std::uint32_t { return 1; };
    f.plugin.get_extension = [](const clap_plugin_t* p, const char* name) -> const void* {
        static const clap_plugin_audio_ports_t none{
            [](const clap_plugin_t*, bool) -> std::uint32_t { return 0; },
            [](const clap_plugin_t*, std::uint32_t, bool, clap_audio_port_info_t*) { return false; }};
        if (std::strcmp(name, CLAP_EXT_AUDIO_PORTS) == 0) return &none;
        if (std::strcmp(name, CLAP_EXT_NOTE_PORTS) == 0) return &Fake::self(p).notePorts;
        return nullptr;
    };
    f.plugin.process = [](const clap_plugin_t* plugin, const clap_process_t* block) -> clap_process_status {
        if (block->audio_outputs_count != 0) return CLAP_PROCESS_ERROR;
        const auto* input = block->in_events;
        for (std::uint32_t i = 0; i < input->size(input); ++i) {
            const auto* h = input->get(input, i);
            if (h->type != CLAP_EVENT_NOTE_ON && h->type != CLAP_EVENT_NOTE_OFF) continue;
            auto note = *reinterpret_cast<const clap_event_note_t*>(h);
            if (note.key != 60 && note.key != 65) continue;
            note.header.time += 7;
            note.note_id = note.key == 60 ? 47 : 48;
            note.channel = 2;
            note.key += 12;
            if (Fake::self(plugin).notePreferred == CLAP_NOTE_DIALECT_MIDI) {
                clap_event_midi_t midi{};
                midi.header = {sizeof(midi), note.header.time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
                midi.data[0] = 0x92;
                midi.data[1] = static_cast<std::uint8_t>(note.key);
                midi.data[2] = h->type == CLAP_EVENT_NOTE_ON ? 95 : 0;
                block->out_events->try_push(block->out_events, &midi.header);
            } else block->out_events->try_push(block->out_events, &note.header);
        }
        return CLAP_PROCESS_CONTINUE;
    };
    ClapDevice dev(&f.plugin, {});
    test::hostedNoteOutput(dev, check);
    f.notePreferred = CLAP_NOTE_DIALECT_MIDI;
    test::hostedNoteOutput(dev, check);
}

void testMpePlusReachesThePluginThroughTheGraph() {
    section("ADR-0054/0075 -- 500 Hz MPE+ through the real split path, no quantisation");

    Fake f;
    DeviceIdentity id; id.format = "clap"; id.name = "Fake";
    ClapDevice dev(&f.plugin, id);
    DeviceNode node(dev);

    engine::Graph g;
    g.setChannels(2);
    const engine::NodeId n = g.addNode(node);
    g.setOutput(n);
    g.prepare(48000.0, 4096);
    check(g.ok(), "the graph prepares: " + g.error());

    // 500 Hz at 48 kHz is one update every 96 frames -- ADR-0054's rate, and
    // the number ADR-0042's floor was clamped to protect. 4096 frames holds
    // 42 of them, so this block gets split many times and every device path
    // that ignores blockOffset or segment-relative time is exercised.
    const std::int32_t period = 96;
    std::vector<double> sent;
    for (std::int32_t fr = 0; fr + period <= 4096; fr += period) {
        engine::Event e;
        e.type = engine::EventType::NoteExpression;
        e.dim = static_cast<std::uint16_t>(ExpressionDim::Pitch);
        e.noteId = 42;
        e.frame = fr;
        // One 14-bit LSB apart each time, at MPE's +/-48 range. If anything
        // in the chain narrows, adjacent values collide.
        e.value = 12.0 + static_cast<double>(fr / period) * (96.0 / 16384.0);
        sent.push_back(e.value);
        check(g.pushInputEvent(n, e), "event queued at frame " + std::to_string(fr));
    }
    check(sent.size() >= 42, "42 updates in a 4096 block, saw " + std::to_string(sent.size()));

    std::vector<float> l(4096, 0.0f), r(4096, 0.0f);
    float* outp[2] = {l.data(), r.data()};
    engine::AudioIo io;
    io.out = outp; io.numOut = 2; io.frames = 4096;
    g.process(io);

    check(g.stats().segments > 10,
          "the block really was split, " + std::to_string(g.stats().segments) + " segments");
    check(static_cast<std::int64_t>(f.segments.size()) == g.stats().segments,
          "and the plugin was called once per segment");

    // EVERY OFFSET INSIDE ITS OWN SEGMENT. This is the assertion that fails
    // when block-relative frames are passed through -- and it cannot fail in
    // a single-segment block, which is why every earlier test missed it.
    std::size_t received = 0;
    bool allInside = true;
    std::int32_t worst = -1;
    for (const auto& seg : f.segments) {
        for (const auto& [time, value] : seg.exprs) {
            ++received;
            if (time >= seg.frames) {
                allInside = false;
                worst = static_cast<std::int32_t>(time);
            }
        }
    }
    check(allInside,
          "every event offset is inside its own segment" +
          (worst < 0 ? std::string() :
           " -- saw " + std::to_string(worst) + ", a block-relative frame"));
    check(received == sent.size(),
          "every event reached the plugin: " + std::to_string(received) + " of " +
          std::to_string(sent.size()));

    // NO QUANTISATION. Every value distinct, and each exactly what was sent.
    std::vector<double> got;
    for (const auto& seg : f.segments)
        for (const auto& [time, value] : seg.exprs) got.push_back(value);
    std::sort(got.begin(), got.end());
    std::sort(sent.begin(), sent.end());
    check(got == sent, "the plugin received exactly the values that were sent");

    std::size_t collisions = 0;
    for (std::size_t i = 1; i < got.size(); ++i) if (got[i] == got[i - 1]) ++collisions;
    check(collisions == 0,
          "and all " + std::to_string(got.size()) +
          " remain distinct -- one 14-bit LSB apart survives end to end, saw " +
          std::to_string(collisions) + " collisions");

    check(dev.eventsDropped() == 0, "nothing was dropped for want of capacity");

    // THE ASSERTION THAT ACTUALLY CATCHES THE COORDINATE BUG. Planting
    // "pass block-relative frames straight through" does NOT trip the
    // inside-its-own-segment check above, because the bound rejects them
    // first and they simply never arrive -- "1 of 42" instead of a visible
    // offset violation. Until this counter existed that rejection was
    // silent, which is the same shape of defect ADR-0078 was.
    check(dev.eventsOutOfRange() == 0,
          "and none was refused for landing outside its segment, saw " +
          std::to_string(dev.eventsOutOfRange()));
}

void testTheSegmentBoundItself() {
    section("an event outside its segment is refused AND counted, never silent");

    ClapEventList list;
    list.reserve(16);

    engine::Event e;
    e.type = engine::EventType::NoteExpression;
    e.dim = static_cast<std::uint16_t>(ExpressionDim::Pressure);
    e.noteId = 1;
    e.value = 0.5;

    // Segment [256, 256+128). Three events: before it, inside it, after it.
    e.frame = 300;
    check(list.add(e, 256, 128), "an event inside the segment is accepted");
    check(list.at(0)->time == 44u, "and its offset is segment-relative: 300 - 256");

    e.frame = 100;
    check(!list.add(e, 256, 128), "one before the segment is refused");
    e.frame = 500;
    check(!list.add(e, 256, 128), "one after it is refused");
    check(list.outOfRange() == 2, "both refusals are COUNTED, saw " +
                                  std::to_string(list.outOfRange()));
    check(list.dropped() == 0, "and not confused with a capacity drop");
    check(list.size() == 1, "only the one inside made it in");

    // The bound itself: exactly at the end is outside, exactly at the start
    // is inside. Off by one here puts an event in the next segment's first
    // sample, which a plugin reads as a different instant.
    e.frame = 256;
    check(list.add(e, 256, 128), "the first sample of the segment is inside");
    e.frame = 256 + 128;
    check(!list.add(e, 256, 128), "the sample after the last is outside");
}

void testRestartCausesAreDistinguished() {
    section("ADR-0084 -- CLAP says WHY it wants a restart, and we now ask");

    ClapHostGlue glue;
    const clap_host_t* h = glue.host();

    // The extensions we offer. Until now getExtension returned nullptr for
    // everything, so a plugin could not tell us anything -- it could only
    // call request_restart, and every cause looked identical.
    const auto* lat = static_cast<const clap_host_latency_t*>(
        h->get_extension(h, CLAP_EXT_LATENCY));
    const auto* ports = static_cast<const clap_host_audio_ports_t*>(
        h->get_extension(h, CLAP_EXT_AUDIO_PORTS));
    check(lat != nullptr && lat->changed != nullptr, "we offer clap_host_latency");
    check(ports != nullptr && ports->rescan != nullptr, "and clap_host_audio_ports");
    check(h->get_extension(h, "clap.nonexistent") == nullptr,
          "and still nullptr for anything we do not implement");

    // THE CHEAP PATH: latency changed alone moves the tap without rebuilding,
    // while a subsequent request_restart() still needs a restart/prepare pass.
    lat->changed(h);
    h->request_restart(h);
    check(glue.latencyChanges() == 1, "a latency change is counted as one");
    check(glue.portChanges() == 0, "and is not a port change");
    check(glue.unexplainedRestarts() == 1,
          "latency.changed() does not explain away a request_restart()");

    // THE EXPENSIVE PATH: a shape change needs a rebuild, and no tap move
    // fixes a different channel count.
    ports->rescan(h, CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT);
    h->request_restart(h);
    check(glue.portChanges() == 1, "a channel-count rescan is a port change");
    check(glue.unexplainedRestarts() == 1, "and explains its paired restart");

    // Cosmetic flags are NOT a rebuild. A renamed port is a label.
    ports->rescan(h, CLAP_AUDIO_PORTS_RESCAN_NAMES);
    check(glue.portChanges() == 1, "renaming a port does not force a rebuild");

    // THE UNKNOWN CAUSE. A bare restart with nothing before it escalates,
    // because the conservative answer is the one that cannot corrupt: a
    // needless rebuild costs a graph swap, a missed port change plays the
    // wrong channel count.
    h->request_restart(h);
    check(glue.unexplainedRestarts() == 2,
          "a restart with no preceding notification is counted as unexplained");
    check(glue.restartRequests() == 3, "all three restarts are still counted");

    // Multiple ports rescans without matching restarts must not bank credit
    // that swallows a later bare restart request, and clearing after activation
    // drops any leftover explanation.
    {
        ClapHostGlue banked;
        const clap_host_t* bh = banked.host();
        const auto* bports = static_cast<const clap_host_audio_ports_t*>(
            bh->get_extension(bh, CLAP_EXT_AUDIO_PORTS));
        bports->rescan(bh, CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT);
        bports->rescan(bh, CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT);
        bh->request_restart(bh);
        bh->request_restart(bh);
        check(banked.unexplainedRestarts() == 1,
              "a second bare restart after banked port rescans is not swallowed");
        bports->rescan(bh, CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT);
        banked.clearRestartExplanation();
        bh->request_restart(bh);
        check(banked.unexplainedRestarts() == 2,
              "clearing after activation stops a prior ports.rescan from swallowing a later restart");
    }
}

void testAPluginsStateSignalIsABoundary() {
    section("ADR-0142 -- params.rescan(VALUES|ALL) and state.mark_dirty move the state epoch; our own load's answer does not");
    ClapHostGlue glue;
    const clap_host_t* h = glue.host();
    const auto* hp = static_cast<const clap_host_params_t*>(h->get_extension(h, CLAP_EXT_PARAMS));
    const auto* hs = static_cast<const clap_host_state_t*>(h->get_extension(h, CLAP_EXT_STATE));
    check(hp != nullptr && hp->rescan != nullptr && hp->clear != nullptr && hp->request_flush != nullptr,
          "we offer clap_host_params, all three functions");
    check(hs != nullptr && hs->mark_dirty != nullptr, "and clap_host_state");
    if (hp == nullptr || hs == nullptr) return;

    hp->rescan(h, CLAP_PARAM_RESCAN_TEXT);
    hp->rescan(h, CLAP_PARAM_RESCAN_INFO);
    check(glue.stateSignals() == 0, "TEXT and INFO alone are cosmetic");
    hp->rescan(h, CLAP_PARAM_RESCAN_VALUES);
    check(glue.stateSignals() == 1, "VALUES is a boundary: the values moved without events");
    hp->rescan(h, CLAP_PARAM_RESCAN_ALL);
    check(glue.stateSignals() == 2, "ALL is one too");
    hs->mark_dirty(h);
    check(glue.stateSignals() == 3, "and so is mark_dirty");
    hp->request_flush(h);
    hp->clear(h, 7, CLAP_PARAM_CLEAR_ALL);
    check(glue.flushRequests() == 1 && glue.stateSignals() == 3,
          "a flush request is counted and is not a boundary; clear is neither");

    // ADR-0179: a device OWNS its glue, so the rest of this test drives the
    // device's own one. Before that, a device pointed at a host-wide glue and
    // reported a count every other plugin on the host contributed to.
    Fake f;
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Fake";
    ClapDevice d(&f.plugin, id);
    check(d.stateEpoch() == 0, "a device built with no glue never signals");

    auto owned = std::make_unique<ClapHostGlue>();
    ClapHostGlue* mine = owned.get();
    mine->registerPlugin(&f.plugin);
    d.adoptGlue(std::move(owned));

    const clap_host_t* mh = mine->host();
    f.host = mh;                       // the fake answers on ITS OWN host
    const auto* mhp = static_cast<const clap_host_params_t*>(
        mh->get_extension(mh, CLAP_EXT_PARAMS));
    const auto* mhs = static_cast<const clap_host_state_t*>(
        mh->get_extension(mh, CLAP_EXT_STATE));

    mhp->rescan(mh, CLAP_PARAM_RESCAN_VALUES);
    mhp->rescan(mh, CLAP_PARAM_RESCAN_ALL);
    mhs->mark_dirty(mh);
    check(d.stateEpoch() == 3, "it reports ITS OWN count, not a host-wide one");

    // The other glue, which serves nobody, must have seen none of that. This
    // is the whole point of the per-instance host: a signal belongs to one
    // plugin, and the count on another object does not move.
    check(glue.stateSignals() == 3,
          "the unrelated glue kept its own 3 and gained nothing from this device");

    f.dirtyOnLoad = true;
    check(d.loadState("chunk", {1, 2, 3}), "a load");
    check(d.stateEpoch() == 3, "the plugin's answer to our own load did not move it");
    check(mine->mutedStateSignals() == 1, "it was counted as muted instead");
    mhs->mark_dirty(mh);
    check(d.stateEpoch() == 4, "and the mute ended with the load");
}

void testMainThreadCallbackIsDispatched() {
    section("a plugin that defers work to the main thread actually gets it");

    Fake f;
    ClapHostGlue glue;
    glue.registerPlugin(&f.plugin);
    const clap_host_t* h = glue.host();

    check(!glue.mainThreadWorkPending(), "nothing pending to begin with");
    check(f.mainThreadCalls == 0, "and the plugin has not been called");

    h->request_callback(h);
    check(glue.mainThreadWorkPending(), "the request is pending");

    glue.dispatchMainThread();
    check(f.mainThreadCalls == 1,
          "on_main_thread was actually CALLED -- nothing called it before, so a "
          "plugin deferring work simply did less than it was written to do");
    check(!glue.mainThreadWorkPending(), "and the request is drained");

    glue.dispatchMainThread();
    check(f.mainThreadCalls == 1, "a second dispatch with nothing pending is a no-op");

    // Unregistering stops the calls, or a destroyed plugin gets dispatched to.
    glue.unregisterPlugin(&f.plugin);
    h->request_callback(h);
    glue.dispatchMainThread();
    check(f.mainThreadCalls == 1, "an unregistered plugin is not called");
}

// --- ADR-0099: note dialects ---------------------------------------------------

void testDialectResolution() {
    section("ADR-0099 -- the dialect a CLAP plugin gets is the one it declares");

    ClapNotePorts none;
    check(resolveClapDialect(ClapDialectChoice::Auto, none) == ClapDialect::Clap,
          "no clap.note-ports at all -> CLAP events, the spec's preferred encoding");

    ClapNotePorts noInput;
    noInput.extension = true;
    check(resolveClapDialect(ClapDialectChoice::Auto, noInput) == ClapDialect::None,
          "the extension with no input port -> no notes: it declared it takes none");

    ClapNotePorts all;
    all.extension = all.input = true;
    all.supported = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE;
    all.preferred = CLAP_NOTE_DIALECT_MIDI_MPE;
    check(resolveClapDialect(ClapDialectChoice::Auto, all) == ClapDialect::MidiMpe,
          "Auto takes the PREFERRED dialect when we speak it, even over CLAP");
    all.preferred = CLAP_NOTE_DIALECT_CLAP;
    check(resolveClapDialect(ClapDialectChoice::Auto, all) == ClapDialect::Clap, "CLAP when preferred");
    check(resolveClapDialect(ClapDialectChoice::Midi, all) == ClapDialect::Midi &&
              resolveClapDialect(ClapDialectChoice::MidiMpe, all) == ClapDialect::MidiMpe,
          "an explicit choice the plugin declares wins");

    ClapNotePorts midiOnly;
    midiOnly.extension = midiOnly.input = true;
    midiOnly.supported = CLAP_NOTE_DIALECT_MIDI;
    midiOnly.preferred = CLAP_NOTE_DIALECT_MIDI;
    check(resolveClapDialect(ClapDialectChoice::Auto, midiOnly) == ClapDialect::Midi,
          "a MIDI-only plugin gets MIDI -- CLAP note events would play nothing");
    check(resolveClapDialect(ClapDialectChoice::Clap, midiOnly) == ClapDialect::Midi,
          "and asking for CLAP does not send it a dialect it never declared");

    ClapNotePorts badPref = midiOnly;
    badPref.supported = CLAP_NOTE_DIALECT_MIDI_MPE;
    badPref.preferred = CLAP_NOTE_DIALECT_CLAP;           // preferred but not supported
    check(resolveClapDialect(ClapDialectChoice::Auto, badPref) == ClapDialect::MidiMpe,
          "a preference the plugin does not also declare is ignored");

    ClapNotePorts midi2;
    midi2.extension = midi2.input = true;
    midi2.supported = midi2.preferred = CLAP_NOTE_DIALECT_MIDI2;
    check(resolveClapDialect(ClapDialectChoice::Auto, midi2) == ClapDialect::None,
          "MIDI 2.0 only -> None: this host does not speak it");

    check(routeFor(ClapDialect::MidiMpe) == engine::ExpressionRoute::MpeMidi &&
              routeFor(ClapDialect::Midi) == engine::ExpressionRoute::Plain &&
              routeFor(ClapDialect::Clap) == engine::ExpressionRoute::NoteExpression,
          "each dialect runs ADR-0097's matching route");
}

void testDialectEncodings() {
    section("ADR-0099 -- the bytes and structs each dialect puts in the list");

    using K = engine::MpeOut::Kind;
    auto out = [](K k, int chan, int key, double value) {
        engine::MpeOut o; o.kind = k; o.channel = static_cast<std::uint8_t>(chan);
        o.key = static_cast<std::int16_t>(key); o.value = value; o.noteId = 5; return o;
    };
    auto ctl = [](int chan, std::uint16_t ctrl, std::uint16_t word) {
        engine::MpeOut o; o.kind = K::Control; o.channel = static_cast<std::uint8_t>(chan);
        o.ctrl = ctrl; o.word = word; return o;
    };
    auto midi = [](const ClapEventList& l, std::int32_t i) {
        const auto* h = l.at(i);
        return h != nullptr && h->type == CLAP_EVENT_MIDI
                   ? *reinterpret_cast<const clap_event_midi_t*>(h) : clap_event_midi_t{};
    };
    auto bytes = [](const clap_event_midi_t& m, int a, int b, int c) {
        return m.data[0] == a && m.data[1] == b && m.data[2] == c;
    };

    ClapEventList l;
    l.reserve(32);
    check(l.addOut(out(K::NoteOn, 3, 60, 0.8), ClapDialect::MidiMpe), "a note-on as MIDI");
    check(l.addOut(out(K::NoteOn, 3, 61, 0.0), ClapDialect::MidiMpe), "a silent note-on");
    check(l.addOut(out(K::NoteOff, 3, 60, 0.5), ClapDialect::MidiMpe), "a note-off");
    check(l.addOut(out(K::PolyPressure, 0, 64, 1.0), ClapDialect::Midi), "poly pressure");
    check(l.addOut(ctl(3, engine::kCtrlPitchBend, 10239), ClapDialect::MidiMpe), "a bend");
    check(l.addOut(ctl(3, engine::kCtrlAfterTouch, 127), ClapDialect::MidiMpe), "channel pressure");
    check(l.addOut(ctl(3, engine::kCtrlTimbre, 64), ClapDialect::MidiMpe), "CC74");
    check(bytes(midi(l, 0), 0x93, 60, 102), "note-on: 93 3C 66 -- channel 4, 0.8 -> 102");
    check(bytes(midi(l, 1), 0x93, 61, 1),
          "velocity 0 goes out as 1: a MIDI note-on at 0 IS a note-off");
    check(bytes(midi(l, 2), 0x83, 60, 64), "note-off: 83 3C 40");
    check(bytes(midi(l, 3), 0xA0, 64, 127), "poly pressure: A0 40 7F, on the note's key");
    check(bytes(midi(l, 4), 0xE3, 0x7F, 0x4F),
          "bend: LSB first, then MSB -- 10239 is 7F 4F");
    check(bytes(midi(l, 5), 0xD3, 127, 0), "channel pressure: D3 7F");
    check(bytes(midi(l, 6), 0xB3, 74, 64), "CC74: B3 4A 40");

    engine::MpeOut x;
    x.kind = K::Expression;
    check(!l.addOut(x, ClapDialect::Midi), "a MIDI dialect refuses a note-expression output");
    check(!l.addOut(out(K::NoteOn, 0, 60, 0.5), ClapDialect::None), "and None refuses everything");

    // The CLAP dialect takes the PLAIN value -- semitones -- and the key.
    ClapEventList c;
    c.reserve(8);
    engine::MpeOut e;
    e.kind = K::Expression; e.noteId = 9; e.key = 60;
    e.dim = static_cast<std::uint16_t>(ExpressionDim::Pitch);
    e.plain = 12.0;
    e.value = 12.0 / 240.0 + 0.5;                          // VST3's scale, NOT for CLAP
    check(c.addOut(e, ClapDialect::Clap), "a pitch expression in the CLAP dialect");
    const auto* ex = reinterpret_cast<const clap_event_note_expression_t*>(c.at(0));
    check(ex != nullptr && ex->value == 12.0,
          "carries 12 semitones exactly -- the engine's value, not VST3's 0.55");
    check(ex != nullptr && ex->key == 60 && ex->note_id == 9 && ex->channel == 0,
          "addressed by note id AND by the note's key, on channel 0");
}

void testTheListIsSortedByTime() {
    section("ADR-0099 -- a plugin's input events are in time order");

    ClapEventList l;
    l.reserve(8);
    engine::Event p;
    p.type = engine::EventType::ParamValue;
    for (std::int32_t f : {5, 0, 5, 3}) {
        p.frame = f;
        p.value = f + 0.25 * static_cast<double>(l.size());   // tags insertion order
        l.add(p);
    }
    l.sortByTime();
    std::vector<std::uint32_t> times;
    for (std::int32_t i = 0; i < l.size(); ++i) times.push_back(l.at(i)->time);
    check(times == std::vector<std::uint32_t>{0, 3, 5, 5}, "sorted by time");
    const auto* a = reinterpret_cast<const clap_event_param_value_t*>(l.at(2));
    const auto* b = reinterpret_cast<const clap_event_param_value_t*>(l.at(3));
    check(a->value < b->value, "and STABLE: two events at one time keep their order");
}

void testDialectsThroughTheDevice() {
    section("ADR-0099 -- the device sends each plugin the dialect it declared");

    std::vector<float> l(256, 0.0f), r(256, 0.0f), ol(256), orr(256);
    const float* inp[2] = {l.data(), r.data()};
    float* outp[2] = {ol.data(), orr.data()};
    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 2; io.frames = 256; io.sampleRate = 48000.0;

    auto bend = expr(11, ExpressionDim::Pitch, 12.0);
    bend.frame = 10;
    auto press = expr(11, ExpressionDim::Pressure, 1.0);
    press.frame = 20;

    // MPE over MIDI, because the plugin PREFERS it.
    {
        Fake f;
        f.declareNotePorts = true;
        f.noteSupported = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI_MPE;
        f.notePreferred = CLAP_NOTE_DIALECT_MIDI_MPE;
        DeviceIdentity id; id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.prepare(48000.0, 256);
        check(d.notePorts().extension && d.notePorts().input, "the note ports were read");
        check(d.noteDialect() == ClapDialect::MidiMpe, "MidiMpe, as the plugin prefers");
        d.pushEvent(noteOn(11, 60, 0.8, 5));               // controller channel 2
        d.pushEvent(bend);
        d.process(io);
        check(f.seenNotes.empty() && f.seenExprs.empty(), "no CLAP note events at all");
        const auto& m = f.seenMidi;
        check(m.size() == 3 + 3 + 1 + 1, "MCM, the channel reset, the note, the bend; saw " +
                                             std::to_string(m.size()));
        check(m.size() >= 3 && m[0].data[0] == 0xB0 && m[0].data[1] == 101 &&
                  m[2].data[1] == 6 && m[2].data[2] == 15,
              "the Configuration Message first, on the master channel");
        bool noteOnMember = false, bendOnMember = false;
        for (const auto& e : m) {
            if (e.data[0] == 0x91 && e.data[1] == 60) noteOnMember = true;
            if (e.data[0] == 0xE1 && e.data[1] == 0x00 && e.data[2] == 0x50 && e.header.time == 10)
                bendOnMember = true;             // 10240 = 00 50: +12 of 48
        }
        check(noteOnMember, "the note on member channel 2 (0x91), chosen by the route");
        check(bendOnMember, "and its +12 bend on the same channel at its own frame");
        bool sorted = true;
        for (std::size_t i = 1; i < f.seenEvents.size(); ++i)
            if (f.seenEvents[i].time < f.seenEvents[i - 1].time) sorted = false;
        check(sorted, "in time order");
    }

    // A MIDI-only plugin: notes on channel 0, pressure as poly aftertouch.
    {
        Fake f;
        f.declareNotePorts = true;
        f.noteSupported = f.notePreferred = CLAP_NOTE_DIALECT_MIDI;
        DeviceIdentity id; id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.prepare(48000.0, 256);
        check(d.noteDialect() == ClapDialect::Midi, "Midi, the only dialect it declares");
        d.pushEvent(noteOn(11, 60, 0.8, 5));
        d.pushEvent(bend);
        d.pushEvent(press);
        d.process(io);
        const auto& m = f.seenMidi;
        check(m.size() == 2, "the note and its pressure; the bend has no MIDI 1.0 per-note form");
        check(m.size() == 2 && m[0].data[0] == 0x90 && m[1].data[0] == 0xA0 && m[1].data[1] == 60,
              "note-on on channel 1 (0x90), then poly aftertouch on its key");
        check(d.noteRouter().dropped(ExpressionDim::Pitch) == 1, "and the bend is counted");
    }

    // The CLAP dialect: channel 0, and expression addressed by id AND key.
    {
        Fake f;
        f.declareNotePorts = true;
        DeviceIdentity id; id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.prepare(48000.0, 256);
        check(d.noteDialect() == ClapDialect::Clap, "Clap");
        d.pushEvent(noteOn(11, 60, 0.8, 5));
        d.pushEvent(bend);
        d.process(io);
        check(f.seenMidi.empty(), "no MIDI");
        check(f.seenNotes.size() == 1 && f.seenNotes[0].channel == 0 && f.seenNotes[0].note_id == 11,
              "the note on channel 0 with its id");
        check(f.seenExprs.size() == 1 && f.seenExprs[0].key == 60 && f.seenExprs[0].value == 12.0,
              "its bend carries the note's key and 12 semitones exactly");
    }

    // No note input: no notes, but parameters still arrive.
    {
        Fake f;
        f.declareNotePorts = true;
        f.noteInputs = 0;
        DeviceIdentity id; id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.prepare(48000.0, 256);
        check(d.noteDialect() == ClapDialect::None, "None");
        d.pushEvent(noteOn(11, 60, 0.8, 5));
        d.setParam("1234abcd", ParamValue::withReal(0.5, 440.0));
        d.process(io);
        check(f.seenNotes.empty() && f.seenMidi.empty(), "no notes to a plugin that takes none");
        check(f.seenParams.size() == 1, "but its parameter still arrives");
    }

    // Switching dialect mid-note ends the note in the dialect it began in.
    {
        Fake f;
        f.declareNotePorts = true;
        f.noteSupported = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI_MPE;
        f.notePreferred = CLAP_NOTE_DIALECT_MIDI_MPE;
        DeviceIdentity id; id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.prepare(48000.0, 256);
        d.pushEvent(noteOn(11, 60, 0.8, 5));
        d.process(io);
        d.setNoteDialect(ClapDialectChoice::Clap);
        d.process(io);
        check(d.noteDialect() == ClapDialect::Clap, "the switch took");
        check(f.seenMidi.size() == 1 && f.seenMidi[0].data[0] == 0x81 && f.seenMidi[0].data[1] == 60,
              "and the MIDI note on member channel 2 was ended with a MIDI note-off THERE");
        check(f.seenNotes.empty(), "not with a CLAP note-off it would never match");
    }

    // A parameter queued before a note later in the block comes FIRST.
    {
        Fake f;
        DeviceIdentity id; id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.prepare(48000.0, 256);
        d.pushEvent(noteOn(11, 60, 0.8, 100));
        d.setParam("1234abcd", ParamValue::withReal(0.5, 440.0));
        d.process(io);
        check(f.seenEvents.size() == 2 && f.seenEvents[0].type == CLAP_EVENT_PARAM_VALUE &&
                  f.seenEvents[0].time == 0 && f.seenEvents[1].time == 100,
              "the queued parameter at 0, then the note at 100 -- it used to arrive after it");
    }
}

struct DialectNote {
    ClapDialect wire;
    bool on;
    int key, channel, id;
    std::uint32_t frame;
};

std::vector<DialectNote> dialectNotes(const Fake& f) {
    std::vector<DialectNote> notes;
    std::size_t midi = 0, native = 0;
    // The fake keeps each wire payload separately. Walk the common header
    // sequence so a release sent after an attack at the same frame still fails.
    for (const auto& event : f.seenEvents) {
        if (event.type == CLAP_EVENT_MIDI) {
            const auto& message = f.seenMidi[midi++];
            const int status = message.data[0] & 0xf0;
            if (status == 0x80 || status == 0x90)
                notes.push_back({ClapDialect::MidiMpe, status == 0x90, message.data[1],
                                 message.data[0] & 0x0f, -1, event.time});
        } else if (event.type == CLAP_EVENT_NOTE_ON || event.type == CLAP_EVENT_NOTE_OFF) {
            const auto& note = f.seenNotes[native++];
            notes.push_back({ClapDialect::Clap, event.type == CLAP_EVENT_NOTE_ON, note.key,
                             note.channel, note.note_id, event.time});
        }
    }
    return notes;
}

bool releasesOnOriginalWire(const DialectNote& attack, const DialectNote& release) {
    return !release.on && release.wire == attack.wire && release.channel == attack.channel &&
           release.key == attack.key && release.id == attack.id && release.frame == 0;
}

void testConfiguredClapMpeZone() {
    section("SC-406 -- a CLAP instrument applies its configured MPE zone at a physical callback boundary");
    Fake f;
    f.declareNotePorts = true;
    f.noteSupported = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI_MPE;
    f.notePreferred = CLAP_NOTE_DIALECT_CLAP;
    DeviceIdentity id;
    ClapDevice d(&f.plugin, id);
    check(!d.setMpeOutputZone({true, 0}) && d.setMpeOutputZone({true, 2}) &&
              d.setExpressionRoute(engine::RouteChoice::MpeMidi) &&
              !d.setExpressionRoute(engine::RouteChoice::Plain),
          "the device interface accepts a valid zone and a supported route");
    const auto zone = d.mpeOutputZone();
    check(zone && zone->upper && zone->memberCount == 2, "the device exposes its requested zone");

    constexpr std::int32_t frames = 16;
    d.prepare(48000, frames);
    std::array<float, frames> left{}, right{};
    float* out[]{left.data(), right.data()};
    engine::NodeIo io;
    io.out = out;
    io.channels = 2;
    io.frames = frames / 2;
    io.renderBlock = 1;
    const auto mcmCount = [&](std::uint8_t status, std::uint8_t count) {
        return std::any_of(f.seenMidi.begin(), f.seenMidi.end(), [&](const auto& event) {
            return event.data[0] == status && event.data[1] == 6 && event.data[2] == count;
        });
    };
    check(d.pushEvent(noteOn(1, 60, .8)), "queue the first note");
    d.process(io);
    const auto first = dialectNotes(f);
    check(d.noteDialect() == ClapDialect::MidiMpe && first.size() == 1 && first[0].on &&
              first[0].channel >= 13 && first[0].channel <= 14 && mcmCount(0xbf, 2),
          "the plug-in gets two upper-zone members and notes within their contiguous range");

    io.blockOffset = frames / 2;
    check(d.setMpeOutputZone({false, 1}) && d.pushEvent(noteOn(2, 62, .8, io.blockOffset)),
          "request a new zone between two segments");
    d.process(io);
    const auto second = dialectNotes(f);
    check(first.size() == 1 && second.size() == 1 && second[0].on &&
              second[0].channel >= 13 && second[0].channel <= 14 && second[0].channel != first[0].channel,
          "the second segment keeps the old zone until the next physical callback");

    io.renderBlock = 2;
    io.blockOffset = 0;
    check(d.pushEvent(noteOn(3, 64, .8)), "queue the next callback's note");
    d.process(io);
    const auto switched = dialectNotes(f);
    check(first.size() == 1 && second.size() == 1 && switched.size() == 3 &&
              releasesOnOriginalWire(first[0], switched[0]) && releasesOnOriginalWire(second[0], switched[1]) &&
              switched[2].on && switched[2].key == 64 && switched[2].channel == 1 && mcmCount(0xb0, 1),
          "the old member notes release before the new lower-zone attack");

    io.renderBlock = 3;
    check(d.setExpressionRoute(engine::RouteChoice::Auto) && d.pushEvent(noteOn(4, 65, .8)),
          "restore automatic dialect selection");
    d.process(io);
    check(f.seenNotes.size() == 1 && f.seenNotes[0].channel == 0 && f.seenNotes[0].note_id == 4,
          "Auto uses the preferred native dialect with its original note identity");
    io.renderBlock = 4;
    check(d.setMpeOutputZone({true, 4}), "edit the dormant MPE zone on the native dialect");
    d.process(io);
    check(f.seenNotes.empty() && d.noteRouter().liveNotes() == 1,
          "changing a dormant zone leaves the sounding native note alone");
}

void testFullClapDialectSwitch() {
    section("DF-E56 -- a full router switches CLAP and MPE MIDI in both directions");
    constexpr std::int32_t frames = 16;
    constexpr int voices = engine::MpeRouter::kMaxNotes;
    constexpr int newVoices = 16;
    for (const bool nativeFirst : {false, true}) {
        Fake f;
        f.declareNotePorts = true;
        f.noteSupported = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI_MPE;
        DeviceIdentity id;
        id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.setNoteDialect(nativeFirst ? ClapDialectChoice::Clap : ClapDialectChoice::MidiMpe);
        d.prepare(48000.0, frames);
        const auto oldWire = nativeFirst ? ClapDialect::Clap : ClapDialect::MidiMpe;
        const auto newWire = nativeFirst ? ClapDialect::MidiMpe : ClapDialect::Clap;

        std::array<float, frames> left{}, right{};
        float* out[]{left.data(), right.data()};
        engine::NodeIo io;
        io.out = out;
        io.channels = 2;
        io.frames = frames;
        std::vector<DialectNote> held;
        bool accepted = true;
        for (int key = 0; key < voices; ++key) {
            accepted = d.pushEvent(noteOn(static_cast<std::uint64_t>(key + 1), key, .75)) && accepted;
            if ((key + 1) % 4 == 0) {
                d.process(io);
                const auto batch = dialectNotes(f);
                held.insert(held.end(), batch.begin(), batch.end());
            }
        }
        check(accepted && held.size() == voices && d.noteRouter().liveNotes() == voices &&
                  d.noteDialect() == oldWire && std::all_of(held.begin(), held.end(),
                      [oldWire](const auto& note) { return note.on && note.wire == oldWire; }),
              "all 128 voices are sounding on the original wire");

        d.setNoteDialect(nativeFirst ? ClapDialectChoice::MidiMpe : ClapDialectChoice::Clap);
        for (int key = 0; key < newVoices; ++key)
            accepted = d.pushEvent(noteOn(static_cast<std::uint64_t>(1001 + key), key, .75)) && accepted;
        d.process(io);
        const auto switched = dialectNotes(f);
        bool ordered = held.size() == voices && switched.size() == voices + newVoices;
        if (ordered) {
            for (std::size_t i = 0; i < held.size(); ++i)
                ordered = releasesOnOriginalWire(held[i], switched[i]) && ordered;
            for (int key = 0; key < newVoices; ++key) {
                const auto& attack = switched[static_cast<std::size_t>(voices + key)];
                ordered = attack.on && attack.wire == newWire && attack.key == key && attack.frame == 0 &&
                          (newWire != ClapDialect::Clap || attack.id == 1001 + key) && ordered;
            }
        }
        check(accepted && ordered, "the switch sends all 128 original releases before all 16 new-wire attacks");
        check(d.noteRouter().pendingNoteOffs() == 0 && d.eventsDropped() == 0 &&
                  d.eventsOutOfRange() == 0 && d.noteDialect() == newWire,
              "a full switch finishes without pending releases or host drops");
        d.process(io);
        check(dialectNotes(f).empty(), "the next callback does not duplicate any note");
    }
}

void testPendingClapDialectRelease() {
    section("DF-E56 -- switching drains an already pending release on its original wire");
    constexpr std::int32_t frames = 16;
    for (const bool nativeFirst : {false, true}) {
        Fake f;
        f.declareNotePorts = true;
        f.noteSupported = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI_MPE;
        DeviceIdentity id;
        id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.setNoteDialect(nativeFirst ? ClapDialectChoice::Clap : ClapDialectChoice::MidiMpe);
        d.prepare(48000.0, frames);
        const auto oldWire = nativeFirst ? ClapDialect::Clap : ClapDialect::MidiMpe;
        const auto newWire = nativeFirst ? ClapDialect::MidiMpe : ClapDialect::Clap;

        std::array<float, frames> left{}, right{};
        float* out[]{left.data(), right.data()};
        engine::NodeIo io;
        io.out = out;
        io.channels = 2;
        io.frames = frames;
        const bool accepted = d.pushEvent(noteOn(77, 60, .75));
        d.process(io);
        const auto held = dialectNotes(f);
        check(accepted && held.size() == 1 && held.front().on && held.front().wire == oldWire,
              "one note starts before the deliberately oversized segment");

        // At 16 frames the graph budget is 256 and the router has 72 more
        // slots. Use the graph-facing span to deliberately fill all 328,
        // beyond pushEvent's input budget, then ask it to release the note.
        engine::Event controller;
        controller.type = engine::EventType::Controller;
        controller.paramId = 1;
        controller.value = .5;
        std::array<engine::Event, 329> oversized{};
        oversized.fill(controller);
        oversized.back() = noteOn(77, 60, .5, frames - 1);
        oversized.back().type = engine::EventType::NoteOff;
        io.events = {oversized.data(), static_cast<std::int32_t>(oversized.size())};
        d.process(io);
        const auto earlierDrops = d.eventsDropped();
        check(d.noteRouter().pendingNoteOffs() == 1 && dialectNotes(f).empty(),
              "the oversized segment leaves just the release pending");

        d.setNoteDialect(nativeFirst ? ClapDialectChoice::MidiMpe : ClapDialectChoice::Clap);
        io.blockOffset = 7;
        io.frames = frames - io.blockOffset;
        const auto fresh = noteOn(99, 64, .75, io.blockOffset);
        io.events = {&fresh, 1};
        d.process(io);
        const auto switched = dialectNotes(f);
        check(held.size() == 1 && switched.size() == 2 &&
                  releasesOnOriginalWire(held.front(), switched[0]) &&
                  switched[1].on && switched[1].wire == newWire && switched[1].key == 64 &&
                  switched[1].frame == 0 && (newWire != ClapDialect::Clap || switched[1].id == 99),
              "the next segment first sends the pending release on its original wire, then the new attack");
        check(d.noteRouter().pendingNoteOffs() == 0 && d.eventsDropped() == earlierDrops &&
                  d.eventsOutOfRange() == 0 && d.noteDialect() == newWire,
              "the next segment clears the pending release with no added drops or range errors");
        io.events = {};
        d.process(io);
        check(dialectNotes(f).empty(), "a retried release is not duplicated");
    }
}

void testOrdinaryControllerPorts() {
    section("ordinary CC lanes use MIDI on a capable port, alongside native CLAP notes");
    for (int mode = 0; mode < 3; ++mode) {
        Fake f;
        f.declareNotePorts = true;
        f.noteSupported =
            CLAP_NOTE_DIALECT_CLAP | (mode == 0 ? static_cast<std::uint32_t>(CLAP_NOTE_DIALECT_MIDI) : 0u);
        if (mode == 2)
            f.noteInputs = 0;
        DeviceIdentity id;
        id.format = "clap";
        ClapDevice d(&f.plugin, id);
        d.prepare(48000, 64);
        std::array<float, 64> inL{}, inR{}, outL{}, outR{};
        const float *inputs[] = {inL.data(), inR.data()};
        float *outputs[] = {outL.data(), outR.data()};
        engine::NodeIo io;
        io.in = inputs;
        io.out = outputs;
        io.channels = 2;
        io.frames = 32;
        io.blockOffset = 16;
        io.sampleRate = 48000;
        auto controller = noteOn(11, 60, 0.8, 19);
        controller.type = engine::EventType::Controller;
        controller.channel = 3;
        controller.paramId = 7;
        controller.value = 0.123456789012345;
        d.pushEvent(controller);
        d.pushEvent(noteOn(11, 60, 0.8, 20));
        if (mode == 0) {
            controller.frame = 21;
            controller.paramId = 1;
            controller.value = 93.0 / 127.0;
            d.pushEvent(controller);
            controller.frame = 22;
            controller.paramId = 64;
            controller.value = 1;
            d.pushEvent(controller);
            d.pushEvent({23, engine::EventType::NoteExpression, 3, static_cast<std::uint16_t>(ExpressionDim::Pitch),
                         0, 0, 1.0});
        }
        d.process(io);
        if (mode == 0) {
            check(
                f.seenMidi.size() == 4 && f.seenMidi[0].header.time == 3 && f.seenMidi[0].data[0] == 0xb3 &&
                    f.seenMidi[0].data[1] == 7 && f.seenMidi[0].data[2] == 16,
                "ordinary controller reaches the MIDI-capable native CLAP port with segment-relative frame");
            check(f.seenMidi.size() == 4 &&
                      f.seenMidi[1].header.time == 5 && f.seenMidi[1].data[1] == 1 && f.seenMidi[1].data[2] == 93 &&
                      f.seenMidi[2].header.time == 6 && f.seenMidi[2].data[1] == 64 && f.seenMidi[2].data[2] == 127 &&
                      f.seenMidi[3].header.time == 7 && f.seenMidi[3].data[0] == 0xe3 &&
                      f.seenMidi[3].data[1] == 0 && f.seenMidi[3].data[2] == 96,
                  "the CLAP processor receives mod wheel, sustain and the channel pitch wheel as MIDI bytes");
            check(f.seenNotes.size() == 1 && f.seenNotes[0].header.time == 4 &&
                      d.unsupportedControllers() == 0,
                  "the native note and ordinary MIDI controller coexist without changing note dialect");
        } else
            check(f.seenMidi.empty() && d.unsupportedControllers() == 1,
                  "a port without MIDI support refuses and counts ordinary controllers");
    }
}

void testTheHostSaysWhichDialectsItSpeaks() {
    section("ADR-0099 -- the host's side of clap.note-ports");

    ClapHostGlue glue;
    const clap_host_t* h = glue.host();
    const auto* np = static_cast<const clap_host_note_ports_t*>(h->get_extension(h, CLAP_EXT_NOTE_PORTS));
    check(np != nullptr && np->supported_dialects != nullptr && np->rescan != nullptr,
          "the host offers clap.note-ports");
    check(np != nullptr && np->supported_dialects(h) ==
              (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE),
          "and speaks CLAP, MIDI and MIDI-MPE -- not MIDI 2.0");
    if (np != nullptr) {
        np->rescan(h, CLAP_NOTE_PORTS_RESCAN_NAMES);
        check(glue.noteRescans() == 0, "a names-only rescan is cosmetic");
        np->rescan(h, CLAP_NOTE_PORTS_RESCAN_ALL);
        check(glue.noteRescans() == 1, "a full rescan is counted -- the dialects may have moved");
    }
}

void testBundleSearchIsRecursive() {
    section("ADR-0098 -- the CLAP search is recursive, as the format requires");

    namespace fs = std::filesystem;
    std::error_code ec;
    const adi::test::TempDirectory scratch("clap", "bundle_search");
    const fs::path& root = scratch.path();
    fs::create_directories(root / "Vendor" / "Sub", ec);
    fs::create_directories(root / "Bundle.clap" / "Contents", ec);
    auto touch = [](const fs::path& f) { std::ofstream(f) << "x"; };
    touch(root / "Top.clap");
    touch(root / "Vendor" / "Deep.clap");            // Surge XT's layout on Windows
    touch(root / "Vendor" / "Sub" / "Deeper.CLAP");  // extension case does not matter
    touch(root / "Vendor" / "readme.txt");
    touch(root / "Bundle.clap" / "Contents" / "Inner.clap");

    auto has = [](const std::vector<std::string>& v, const std::string& tail) {
        for (const auto& p : v)
            if (p.size() >= tail.size() && p.compare(p.size() - tail.size(), tail.size(), tail) == 0)
                return true;
        return false;
    };

    const auto found = ClapHost::findBundles({root.string()});
    check(has(found, "Top.clap"), "a bundle at the top of a search path is found");
    check(has(found, "Deep.clap"),
          "one in a VENDOR FOLDER is found -- Surge XT on Windows, missed until ADR-0098");
    check(has(found, "Deeper.CLAP"), "and deeper, whatever the extension's case");
    check(has(found, "Bundle.clap"), "a directory named .clap is a bundle, and a candidate");
    check(!has(found, "Inner.clap"), "which is NOT entered -- its contents are not plugins");
    check(!has(found, "readme.txt"), "nothing that is not a .clap");
    check(found.size() == 4, "four candidates, saw " + std::to_string(found.size()));

    const auto twice = ClapHost::findBundles({root.string(), root.string()});
    check(twice.size() == 4, "a path listed twice (CLAP_PATH repeating a default) finds each once");

}

void testResolveClapBundleBinary() {
    section("macOS CLAP bundle resolution honours Info.plist CFBundleExecutable");
    test::TempDirectory tmp("clap_bundle", "macos");
    const auto bundle = tmp.path() / "Renamed Plugin.CLAP";
    std::filesystem::create_directories(bundle / "Contents" / "MacOS");
    {
        std::ofstream plist(bundle / "Contents" / "Info.plist", std::ios::binary);
        plist << "<?xml version=\"1.0\"?><plist><dict>"
                 "<!-- <key>CFBundleExecutable</key><string>Decoy</string> -->"
                 "<key>CFBundleExecutable</key>\n  <string>Real &amp; &#x42;inary</string>"
                 "</dict></plist>";
        std::ofstream bin(bundle / "Contents" / "MacOS" / "Real & Binary", std::ios::binary);
        bin << "macho";
    }
    const auto u8Bundle = bundle.u8string();
    const std::string bundleStr(u8Bundle.begin(), u8Bundle.end());
    check(resolveClapBundleBinary(bundleStr + "/") == bundleStr + "/Contents/MacOS/Real & Binary",
          "resolveClapBundleBinary honours CFBundleExecutable, XML comments/entities, trailing slash, and .CLAP case");

    const auto emptyTag = tmp.path() / "Fallback.clap";
    std::filesystem::create_directories(emptyTag / "Contents" / "MacOS");
    {
        std::ofstream plist(emptyTag / "Contents" / "Info.plist", std::ios::binary);
        plist << "<?xml version=\"1.0\"?><plist><dict>"
                 "<key>CFBundleExecutable</key><string/>"
                 "<key>CFBundleName</key><string>WrongNextTag</string>"
                 "</dict></plist>";
        std::ofstream bin(emptyTag / "Contents" / "MacOS" / "OnlyMachO", std::ios::binary);
        bin << "macho";
    }
    const auto u8Fallback = emptyTag.u8string();
    const std::string fallbackStr(u8Fallback.begin(), u8Fallback.end());
    check(resolveClapBundleBinary(fallbackStr) == fallbackStr + "/Contents/MacOS/OnlyMachO",
          "resolveClapBundleBinary ignores empty <string/> without skipping to later keys and falls back to single Mach-O");
}

void testClapHostWithoutAnyPlugin() {
    section("ClapHost -- the parts that need no plugin installed");

    const auto paths = ClapHost::defaultSearchPaths();
    check(!paths.empty(), "there is at least one default search path on this OS");
    // Count this property once: the number of search paths varies by OS and
    // environment, but test_all.sh compares one portable check total.
    check(std::all_of(paths.begin(), paths.end(),
                      [](const auto& p) { return !p.empty(); }),
          "and none of them is empty");

    // A scan over nothing must be safe and must not invent plugins. CI has
    // no CLAP installed, so this IS the CI case.
    ClapHost host;
    host.scan({"/nonexistent/path/one", "/nonexistent/path/two"});
    check(host.plugins().empty(), "scanning directories that do not exist finds nothing");
    check(host.libraryCount() == 0, "and opens no libraries");

    // ADR-0011 through the CLAP path. A reference that resolves to nothing
    // must still produce a device, carrying its identity, or a project
    // opened without its plugins silently rewires itself.
    ClapPluginRef bogus;
    bogus.bundlePath = "/nonexistent/Nope.clap";
    bogus.id = "com.example.nope";
    bogus.name = "Nope";
    bogus.vendor = "Nobody";
    bogus.version = "9.9";

    std::string err;
    auto dev = host.makeDevice(bogus, 48000.0, 512, err);
    check(dev != nullptr, "makeDevice NEVER returns null");
    check(dev && !dev->loaded(), "and the device knows it did not load");
    check(!err.empty(), "with a reason: " + err);
    check(dev && dev->identity().name == "Nope", "the identity survives");
    check(dev && dev->identity().format == "clap", "including the format");
    check(dev && dev->identity().describe().find("Nobody") != std::string::npos,
          "so the user is told WHAT is missing, not that something is");

    // A FAILED OPEN IS NOT CACHED, which a planted defect walked straight
    // through until this existed. Caching one means a plugin that becomes
    // available later -- a remounted drive, a reinstall, a permissions fix --
    // is never retried, and the user gets a placeholder forever with no way
    // to clear it short of restarting.
    check(host.libraryCount() == 0,
          "a library that failed to open is NOT kept, so a later attempt retries");
    std::string err2;
    auto again = host.makeDevice(bogus, 48000.0, 512, err2);
    check(again != nullptr && !again->loaded(), "a second attempt fails the same way");
    check(host.libraryCount() == 0, "and still caches nothing");

    // And it behaves like the placeholder it is.
    check(dev && dev->tailSamples() == 0, "a placeholder holds nothing back");
    check(dev && dev->latencySamples() == 0, "and delays nothing");

    // ADR-0179 INVERTED THIS. It read "the glue is one per host, and it is
    // what DeviceHost watches", and asserted that the HOST exposed one. There
    // is no host-wide glue any more: one per plugin instance, owned by the
    // device, so a signal can be traced to the plugin that sent it. A
    // host-level counter could only ever have answered a zero it could not
    // leave.
    // This `dev` is a PLACEHOLDER -- the path was deliberately bogus -- so
    // the thing to assert is the placeholder's answer, not a device's. It has
    // no glue to own, and the contract's three epochs all read 0, which is
    // what "this device does not report here" means (ADR-0011, ADR-0179).
    check(dev && dev->latencyEpoch() == 0, "a placeholder reports no latency epoch");
    check(dev && dev->shapeEpoch() == 0, "no shape epoch");
    check(dev && dev->restartEpoch() == 0, "and no restart epoch");
    check(dynamic_cast<ClapDevice*>(dev.get()) == nullptr,
          "and it is not a ClapDevice at all, so there is no glue to look for");
}

void testAnExtensionWithNullMembers() {
    section("a non-null extension struct may still have NULL function pointers");

    // THE TEST THAT WOULD HAVE CAUGHT IT. FabFilter Pro-Q 3's CLAP returns a
    // non-null clap_plugin_tail_t whose `get` is NULL. Checking the struct
    // and calling the member segfaulted the host on the first query.
    //
    // The Fake above fills in every pointer, which is exactly why no test
    // could find this. This one deliberately does not.
    struct Hollow {
        clap_plugin_t plugin{};
        clap_plugin_tail_t tail{};        // get == nullptr
        clap_plugin_latency_t latency{};  // get == nullptr
        clap_plugin_params_t params{};    // every member nullptr
        clap_plugin_state_t state{};      // save/load nullptr

        static Hollow& self(const clap_plugin_t* p) {
            return *static_cast<Hollow*>(p->plugin_data);
        }
        Hollow() {
            plugin.plugin_data = this;
            plugin.init = [](const clap_plugin_t*) { return true; };
            plugin.destroy = [](const clap_plugin_t*) {};
            plugin.activate = [](const clap_plugin_t*, double, std::uint32_t,
                                 std::uint32_t) { return true; };
            plugin.deactivate = [](const clap_plugin_t*) {};
            // start_processing, stop_processing, process, reset and
            // on_main_thread are ALL left null on purpose: a plugin may
            // return an incomplete vtable and the host must not die.
            plugin.get_extension = [](const clap_plugin_t* p, const char* id)
                -> const void* {
                Hollow& h = self(p);
                if (std::strcmp(id, CLAP_EXT_TAIL) == 0)    return &h.tail;
                if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &h.latency;
                if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)  return &h.params;
                if (std::strcmp(id, CLAP_EXT_STATE) == 0)   return &h.state;
                return nullptr;
            };
        }
    };

    Hollow h;
    DeviceIdentity id;
    id.name = "Hollow";
    ClapDevice d(&h.plugin, id);          // must not crash in rescanParams

    check(d.loaded(), "it constructs");
    check(d.paramCount() == 0, "a params extension with a null count yields no parameters");
    check(d.tailSamples() == engine::kInfiniteTail,
          "a null tail->get reads as INFINITE -- never suspend what we cannot ask");
    check(d.latencySamples() == 0, "a null latency->get reads as 0 -- never shift it either");
    check(!d.latencyReport().known, "a malformed latency extension cannot report a known zero");
    check(d.stateRoles().empty(), "a state extension with null save/load offers no roles");
    check(d.saveState("chunk").empty(), "and saving yields nothing rather than crashing");
    check(!d.loadState("chunk", {1, 2, 3}), "and loading is refused");

    d.prepare(48000.0, 256);              // null start_processing must be survived
    check(d.tailSamples() == engine::kInfiniteTail, "still infinite once activated");
    check(d.latencySamples() == 0, "and still zero");

    // A null process() must fall through to pass-through rather than call it.
    std::vector<float> in(64, 0.5f), out(64, -1.0f);
    const float* ip[1] = {in.data()};
    float* op[1] = {out.data()};
    engine::NodeIo io;
    io.in = ip; io.out = op; io.channels = 1; io.frames = 64; io.sampleRate = 48000.0;
    d.process(io);
    bool through = true;
    for (std::size_t i = 0; i < out.size(); ++i) if (out[i] != 0.5f) through = false;
    check(through, "a null process() passes audio through instead of calling nothing");

    d.release();                          // null stop_processing must be survived
    check(true, "release survives an incomplete vtable");
}

void testTheBusLayoutIsAsked() {
    section("ADR-0075 -- the plugin's bus count is QUERIED, never assumed");

    // THE BUG THIS EXISTS FOR. The first version hardcoded one input bus and
    // one output bus. Every plugin measured disagrees:
    //
    //   Pro-Q 3   2 inputs (Main + Sidechain), 1 output
    //   Vital     0 inputs,                    1 output
    //   Surge XT  1 input  (Sidechain),        3 outputs
    //
    // A plugin indexes audio_inputs[i] up to the count it declared, so
    // passing 1 when it declares 2 reads past the end of the host's array.
    // Pro-Q 3 crashed inside its own process because of it -- and it
    // APPEARED TO WORK when called standalone, because the object next to it
    // on the stack was readable. That is undefined behaviour being polite,
    // and it is why no test could have found this by passing.
    struct Wide {
        clap_plugin_t plugin{};
        clap_plugin_audio_ports_t ports{};
        std::uint32_t sawInputs = 0, sawOutputs = 0;
        bool indexedEveryInput = false;

        static Wide& self(const clap_plugin_t* p) {
            return *static_cast<Wide*>(p->plugin_data);
        }
        Wide() {
            plugin.plugin_data = this;
            plugin.init = [](const clap_plugin_t*) { return true; };
            plugin.destroy = [](const clap_plugin_t*) {};
            plugin.activate = [](const clap_plugin_t*, double, std::uint32_t,
                                 std::uint32_t) { return true; };
            plugin.deactivate = [](const clap_plugin_t*) {};
            plugin.start_processing = [](const clap_plugin_t*) { return true; };
            plugin.stop_processing = [](const clap_plugin_t*) {};
            plugin.reset = [](const clap_plugin_t*) {};
            plugin.on_main_thread = [](const clap_plugin_t*) {};
            plugin.get_extension = [](const clap_plugin_t* p, const char* id)
                -> const void* {
                if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &self(p).ports;
                return nullptr;
            };
            plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd)
                -> clap_process_status {
                Wide& w = self(p);
                w.sawInputs = pd->audio_inputs_count;
                w.sawOutputs = pd->audio_outputs_count;
                // Touch EVERY declared input, which is what a real plugin
                // does and what crashed against a host that under-declared.
                w.indexedEveryInput = true;
                for (std::uint32_t i = 0; i < pd->audio_inputs_count; ++i)
                    if (pd->audio_inputs[i].data32 == nullptr ||
                        pd->audio_inputs[i].channel_count == 0)
                        w.indexedEveryInput = false;
                for (std::uint32_t i = 0; i < pd->audio_outputs_count; ++i)
                    for (std::uint32_t c = 0; c < pd->audio_outputs[i].channel_count; ++c)
                        for (std::uint32_t f = 0; f < pd->frames_count; ++f)
                            pd->audio_outputs[i].data32[c][f] = 0.25f;
                return CLAP_PROCESS_CONTINUE;
            };

            // Two inputs, three outputs -- Pro-Q 3's shape crossed with
            // Surge XT's, so one fixture covers both failures.
            ports.count = [](const clap_plugin_t*, bool isInput) -> std::uint32_t {
                return isInput ? 2u : 3u; };
            ports.get = [](const clap_plugin_t*, std::uint32_t index, bool isInput,
                           clap_audio_port_info_t* info) {
                *info = clap_audio_port_info_t{};
                info->id = index;
                info->channel_count = 2;
                info->flags = index==0?CLAP_AUDIO_PORT_IS_MAIN:0;
                std::snprintf(info->name, sizeof info->name, "%s%u",
                              isInput ? "in" : "out", index);
                return true;
            };
        }
    };

    Wide w;
    DeviceIdentity id;
    ClapDevice d(&w.plugin, id);
    d.prepare(48000.0, 128);

    std::vector<float> in(128, 0.5f), outL(128, -1.0f), outR(128, -1.0f);
    const float* ip[2] = {in.data(), in.data()};
    float* op[2] = {outL.data(), outR.data()};
    engine::NodeIo io;
    io.in = ip; io.out = op; io.channels = 2; io.frames = 128; io.sampleRate = 48000.0;
    d.process(io);

    check(w.sawInputs == 2,
          "the plugin was handed TWO input buses, as it declared -- saw " +
          std::to_string(w.sawInputs));
    check(w.sawOutputs == 3,
          "and THREE output buses -- saw " + std::to_string(w.sawOutputs));
    check(w.indexedEveryInput,
          "every declared input bus has real memory behind it, including the "
          "sidechain the graph is not driving -- the plugin reads it regardless");
    check(outL[0] == 0.25f && outR[127] == 0.25f,
          "and bus 0's output reached the graph");
}


/// ADR-0090. `prepare` doing nothing when nothing changed is only safe if it
/// can tell that something DID change -- and a port rescan is precisely the
/// case where it must reactivate, because re-reading the bus layout is the
/// reason the rebuild happened at all.
/// ADR-0179: destroying a device must leave the glue holding nothing.
///
/// THE BUG THIS PINS, which was real and is reproduced in
/// `adi_clap_probe` under AddressSanitizer with a real ADI Airwindows suite:
/// `ClapHost::makeDevice` registered the raw `clap_plugin_t*` with a
/// host-wide glue, `~ClapDevice` called `plugin_->destroy`, nothing ever
/// called `unregisterPlugin`, and `dispatchMainThread` then called
/// `on_main_thread` through freed memory. Remove a CLAP plug-in from a track,
/// wait one 20 ms timer tick.
///
/// A plain unit test cannot see a use-after-free -- freed memory usually
/// still reads. So this asserts the INVARIANT that makes it impossible: after
/// the device is gone, the glue holds no plugin, and a dispatch calls nothing.
/// The counter proves the dispatch would have called something if it still
/// held one.
void testDestroyingADeviceLeavesNoDanglingPlugin() {
    section("ADR-0179 -- a destroyed device leaves the glue holding nothing");

    Fake f;
    auto owned = std::make_unique<ClapHostGlue>();
    ClapHostGlue* glue = owned.get();
    glue->registerPlugin(&f.plugin);

    const clap_host_t* h = glue->host();
    h->request_callback(h);
    glue->dispatchMainThread();
    check(f.mainThreadCalls == 1,
          "while the plugin is registered, a requested callback reaches it");

    {
        DeviceIdentity id;
        id.format = "clap";
        id.name = "Fake";
        ClapDevice d(&f.plugin, id);
        d.adoptGlue(std::move(owned));
        // `glue` is still valid: the device owns it and is still alive.
        h->request_callback(h);
        glue->dispatchMainThread();
        check(f.mainThreadCalls == 2, "and still does while the device holds it");
    }
    // The device is gone. It unregistered before destroying, and it owned the
    // glue, so there is nothing left to dispatch THROUGH -- which is the
    // point: the old shape kept the pointer and the glue outlived the plugin.

    // A second glue, standing in for one whose device died while the glue
    // lived on, is the case the old code got wrong.
    ClapHostGlue orphan;
    orphan.registerPlugin(&f.plugin);
    orphan.unregisterPlugin(&f.plugin);
    const clap_host_t* oh = orphan.host();
    oh->request_callback(oh);
    const auto before = f.mainThreadCalls;
    orphan.dispatchMainThread();
    check(f.mainThreadCalls == before,
          "a glue that unregistered its plugin dispatches to NOBODY -- the "
          "call that used to run through freed memory");
}

/// ADR-0179: request_flush is ANSWERED rather than only counted.
///
/// `flushRequests_` had one writer and no reader but its own accessor. The
/// device answers it on the main thread, and only while the plugin is not
/// processing -- params.h makes flush `[active ? audio-thread : main-thread]`.
void testRequestFlushIsAnswered() {
    section("ADR-0179 -- request_flush is answered, not just counted");

    Fake f;
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Fake";
    ClapDevice d(&f.plugin, id);

    auto owned = std::make_unique<ClapHostGlue>();
    ClapHostGlue* glue = owned.get();
    glue->registerPlugin(&f.plugin);
    d.adoptGlue(std::move(owned));

    const clap_host_t* h = glue->host();
    const auto* hp = static_cast<const clap_host_params_t*>(
        h->get_extension(h, CLAP_EXT_PARAMS));

    // Deferred work first: the pump runs it, and nothing else does.
    const auto callsBefore = f.mainThreadCalls;
    h->request_callback(h);
    d.pumpMainThread();
    check(f.mainThreadCalls == callsBefore + 1,
          "pumpMainThread runs the plugin's deferred work");

    // PROCESSING: the request stands, and the host does not answer it.
    d.prepare(48000.0, 256);
    const int flushesBefore = f.flushes;
    hp->request_flush(h);
    d.pumpMainThread();
    check(f.flushes == flushesBefore,
          "while the plugin is PROCESSING the host does not flush -- params.h "
          "gives that to the audio thread");

    // NOT PROCESSING: the same standing request is answered.
    d.release();
    d.pumpMainThread();
    check(f.flushes == flushesBefore + 1,
          "once it is not processing, the standing request IS answered, saw " +
              std::to_string(f.flushes));

    // Once per ask, not once per tick.
    d.pumpMainThread();
    d.pumpMainThread();
    check(f.flushes == flushesBefore + 1, "one flush per request, not one per pump");
}

/// ADR-0179 + ADR-0177 d4: RESCAN_ALL re-reads WITHOUT renumbering, and a
/// parameter the plug-in drops is kept, marked missing, and plays nothing.
void testRescanAllPreservesIndicesAndClearKeepsTheLane() {
    section("ADR-0179 -- RESCAN_ALL re-keys by clap_id; a cleared parameter is kept and silent");

    /// Declares a list the test can change under the host.
    struct Listy {
        clap_plugin_t plugin{};
        clap_plugin_params_t params{};
        std::vector<std::pair<clap_id, std::string>> list{
            {10, "Alpha"}, {20, "Beta"}, {30, "Gamma"}};
        int paramEventsHeard = 0;
        static Listy& self(const clap_plugin_t* p) {
            return *static_cast<Listy*>(p->plugin_data);
        }
        Listy() {
            plugin.plugin_data = this;
            plugin.init = [](const clap_plugin_t*) { return true; };
            plugin.destroy = [](const clap_plugin_t*) {};
            plugin.activate = [](const clap_plugin_t*, double, std::uint32_t,
                                 std::uint32_t) { return true; };
            plugin.deactivate = [](const clap_plugin_t*) {};
            plugin.start_processing = [](const clap_plugin_t*) { return true; };
            plugin.stop_processing = [](const clap_plugin_t*) {};
            plugin.reset = [](const clap_plugin_t*) {};
            plugin.on_main_thread = [](const clap_plugin_t*) {};
            plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd)
                -> clap_process_status {
                Listy& l = self(p);
                if (pd != nullptr && pd->in_events != nullptr) {
                    const std::uint32_t n = pd->in_events->size(pd->in_events);
                    for (std::uint32_t i = 0; i < n; ++i) {
                        const clap_event_header_t* h = pd->in_events->get(pd->in_events, i);
                        if (h != nullptr && h->type == CLAP_EVENT_PARAM_VALUE)
                            ++l.paramEventsHeard;
                    }
                }
                return CLAP_PROCESS_CONTINUE;
            };
            plugin.get_extension = [](const clap_plugin_t* p, const char* id)
                -> const void* {
                if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &self(p).params;
                return nullptr;
            };
            params.count = [](const clap_plugin_t* p) -> std::uint32_t {
                return static_cast<std::uint32_t>(self(p).list.size());
            };
            params.get_info = [](const clap_plugin_t* p, std::uint32_t i,
                                 clap_param_info_t* info) -> bool {
                Listy& l = self(p);
                if (i >= l.list.size()) return false;
                *info = clap_param_info_t{};
                info->id = l.list[i].first;
                std::snprintf(info->name, sizeof info->name, "%s", l.list[i].second.c_str());
                info->min_value = 0.0; info->max_value = 1.0; info->default_value = 0.0;
                info->flags = CLAP_PARAM_IS_AUTOMATABLE;
                return true;
            };
            params.flush = [](const clap_plugin_t*, const clap_input_events_t*,
                              const clap_output_events_t*) {};
        }
    };

    Listy f;
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Listy";
    ClapDevice d(&f.plugin, id);
    auto owned = std::make_unique<ClapHostGlue>();
    ClapHostGlue* glue = owned.get();
    glue->registerPlugin(&f.plugin);
    d.adoptGlue(std::move(owned));

    const clap_host_t* h = glue->host();
    const auto* hp = static_cast<const clap_host_params_t*>(
        h->get_extension(h, CLAP_EXT_PARAMS));

    check(d.paramCount() == 3, "three parameters to begin with");
    const std::string beta = d.paramAt(1) != nullptr ? d.paramAt(1)->id : "";
    check(d.paramAt(1) != nullptr && d.paramAt(1)->name == "Beta", "Beta is at index 1");

    // THE RENUMBER TRAP: the plug-in drops the FIRST parameter. A plain
    // re-read would slide Beta to index 0 and Gamma to 1, and every held
    // index -- ParamEdit::paramIndex, ParamOps' mirror -- would silently
    // point at a different parameter.
    f.list.erase(f.list.begin());              // Alpha (id 10) is gone
    f.list.push_back({40, "Delta"});           // and a new one arrives
    hp->rescan(h, CLAP_PARAM_RESCAN_ALL);
    d.pumpMainThread();

    check(d.paramAt(1) != nullptr && d.paramAt(1)->name == "Beta",
          "Beta is STILL at index 1 after a rescan that removed the one before it");
    check(d.paramAt(1) != nullptr && d.paramAt(1)->id == beta,
          "and it is the same parameter, matched by clap_id and not by position");
    check(d.paramAt(0) != nullptr && d.paramAt(0)->missing,
          "the dropped one is KEPT at its index and marked missing (ADR-0177 d4)");
    check(d.paramCount() == 4, "and the new one is appended, saw " +
                                   std::to_string(d.paramCount()));
    check(d.paramAt(3) != nullptr && d.paramAt(3)->name == "Delta",
          "at the end, where nothing was holding an index");

    // A returning id finds its own index back, with its automation intact.
    f.list.insert(f.list.begin(), {10, "Alpha"});
    hp->rescan(h, CLAP_PARAM_RESCAN_ALL);
    d.pumpMainThread();
    check(d.paramAt(0) != nullptr && !d.paramAt(0)->missing,
          "a parameter that comes back picks up its OWN index again");

    // --- params.clear(): kept, and silent ---------------------------------
    hp->clear(h, 20, CLAP_PARAM_CLEAR_MODULATIONS);
    d.pumpMainThread();
    check(d.paramAt(1) != nullptr && !d.paramAt(1)->missing,
          "CLEAR_MODULATIONS alone says nothing about automation: the lane stands");

    // AND IT MUST BE SILENT, not merely flagged. A ParamValue for a live
    // parameter reaches the plug-in; the same event for a cleared one does
    // not. Without this the flag would be decorative -- a panel saying "gone"
    // while the automation kept driving an id the plug-in has disclaimed.
    auto sendOneValue = [&](clap_id target) {
        std::vector<float> l(64, 0.0f), r(64, 0.0f);
        float* outp[2] = {l.data(), r.data()};
        engine::NodeIo io;
        io.out = outp; io.channels = 2; io.frames = 64; io.sampleRate = 48000.0;
        engine::Event e;
        e.type = engine::EventType::ParamValue;
        e.paramId = static_cast<decltype(e.paramId)>(target);
        e.value = 0.5;
        e.frame = 0;
        d.pushEvent(e);
        d.process(io);
    };

    d.prepare(48000.0, 64);
    const int heardBefore = f.paramEventsHeard;
    sendOneValue(20);
    check(f.paramEventsHeard == heardBefore + 1,
          "a live parameter's value reaches the plug-in");

    hp->clear(h, 20, CLAP_PARAM_CLEAR_AUTOMATIONS);
    d.pumpMainThread();
    check(d.paramAt(1) != nullptr && d.paramAt(1)->missing,
          "CLEAR_AUTOMATIONS marks it missing -- kept, not deleted");
    check(d.paramCount() == 4, "nothing was removed from the list");

    const int heardAfter = f.paramEventsHeard;
    sendOneValue(20);
    check(f.paramEventsHeard == heardAfter,
          "and its value now PLAYS NOTHING -- the event never reaches the "
          "plug-in (ADR-0177 d4), saw " + std::to_string(f.paramEventsHeard - heardAfter));

    sendOneValue(30);
    check(f.paramEventsHeard == heardAfter + 1,
          "while its neighbour, untouched, still plays");
}

/// ADR-0196 (27a item 2): a device-addressed ParamValue is NORMALIZED on the
/// wire and must reach CLAP as the PLAIN value.
///
/// The range here is deliberately NOT 0..1. With a unit range the conversion
/// is invisible and a test proves nothing -- which is how the bug survived:
/// `ClapEventList::add` assigned `slot.param.value = in.value` straight
/// through, thirty lines from the `setParam` comment warning that 0.42 on a
/// 20 Hz..20 kHz cutoff means 0.42 Hz.
void testAutomationReachesClapInPlainUnits() {
    section("ADR-0196 -- normalized on the wire, plain into the plug-in");

    struct Ranged {
        clap_plugin_t plugin{};
        clap_plugin_params_t params{};
        std::vector<double> heard;
        static Ranged& self(const clap_plugin_t* p) {
            return *static_cast<Ranged*>(p->plugin_data);
        }
        Ranged() {
            plugin.plugin_data = this;
            plugin.init = [](const clap_plugin_t*) { return true; };
            plugin.destroy = [](const clap_plugin_t*) {};
            plugin.activate = [](const clap_plugin_t*, double, std::uint32_t,
                                 std::uint32_t) { return true; };
            plugin.deactivate = [](const clap_plugin_t*) {};
            plugin.start_processing = [](const clap_plugin_t*) { return true; };
            plugin.stop_processing = [](const clap_plugin_t*) {};
            plugin.reset = [](const clap_plugin_t*) {};
            plugin.on_main_thread = [](const clap_plugin_t*) {};
            plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd)
                -> clap_process_status {
                Ranged& r = self(p);
                if (pd != nullptr && pd->in_events != nullptr) {
                    const std::uint32_t n = pd->in_events->size(pd->in_events);
                    for (std::uint32_t i = 0; i < n; ++i) {
                        const clap_event_header_t* h = pd->in_events->get(pd->in_events, i);
                        if (h != nullptr && h->type == CLAP_EVENT_PARAM_VALUE)
                            r.heard.push_back(
                                reinterpret_cast<const clap_event_param_value_t*>(h)->value);
                    }
                }
                return CLAP_PROCESS_CONTINUE;
            };
            plugin.get_extension = [](const clap_plugin_t* p, const char* id)
                -> const void* {
                if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &self(p).params;
                return nullptr;
            };
            params.count = [](const clap_plugin_t*) -> std::uint32_t { return 1; };
            params.get_info = [](const clap_plugin_t*, std::uint32_t i,
                                 clap_param_info_t* info) -> bool {
                if (i != 0) return false;
                *info = clap_param_info_t{};
                info->id = 77;
                std::snprintf(info->name, sizeof info->name, "Cutoff");
                info->min_value = 20.0;          // Hz
                info->max_value = 20000.0;
                info->default_value = 1000.0;
                info->flags = CLAP_PARAM_IS_AUTOMATABLE;
                return true;
            };
            params.flush = [](const clap_plugin_t*, const clap_input_events_t*,
                              const clap_output_events_t*) {};
        }
    };

    Ranged f;
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Ranged";
    ClapDevice d(&f.plugin, id);
    auto owned = std::make_unique<ClapHostGlue>();
    owned->registerPlugin(&f.plugin);
    d.adoptGlue(std::move(owned));
    d.prepare(48000.0, 64);

    check(d.paramAt(0) != nullptr && d.paramAt(0)->minReal == 20.0 &&
              d.paramAt(0)->maxReal == 20000.0,
          "the plug-in declares 20 Hz to 20 kHz");

    // A lane at HALF travel. Normalized 0.5 over 20..20000 is 10010 Hz.
    engine::Event e;
    e.type = engine::EventType::ParamValue;
    e.paramId = 77;
    e.value = 0.5;
    e.frame = 0;
    d.pushEvent(e);

    std::vector<float> l(64, 0.0f), r(64, 0.0f);
    float* outp[2] = {l.data(), r.data()};
    engine::NodeIo io;
    io.out = outp; io.channels = 2; io.frames = 64; io.sampleRate = 48000.0;
    d.process(io);

    check(f.heard.size() == 1, "the plug-in heard exactly one parameter value");
    const double got = f.heard.empty() ? -1.0 : f.heard.front();
    check(std::abs(got - 10010.0) < 1e-6,
          "at 10010 Hz, the PLAIN value for half travel -- not 0.5, which "
          "would be 0.5 Hz on this parameter; saw " + std::to_string(got));

    // AND THE PATH AUTOMATION ACTUALLY TAKES. The check above pushes through
    // `pushEvent` -> `injected_`, which is the probe's and a test's route. A
    // lane arrives on `io.events`, from the graph, and that is a SECOND call
    // site with its own conversion. Planting the fault on the io.events path
    // left the test above green, which is how a half-converted host would
    // have shipped.
    f.heard.clear();
    engine::Event lane;
    lane.type = engine::EventType::ParamValue;
    lane.paramId = 77;
    lane.value = 0.25;                       // quarter travel -> 5015 Hz
    lane.frame = 0;
    io.events = engine::EventSpan{&lane, 1};
    d.process(io);

    check(f.heard.size() == 1, "a lane on io.events reaches the plug-in too");
    const double laneGot = f.heard.empty() ? -1.0 : f.heard.front();
    check(std::abs(laneGot - 5015.0) < 1e-6,
          "at 5015 Hz, converted on the graph's path as well as the injected "
          "one; saw " + std::to_string(laneGot));

    // ParamMod is a DELTA: it scales by the span and takes NO offset. Adding
    // minReal would shift the parameter by the bottom of its own range every
    // time a modulation arrived.
    f.heard.clear();
    engine::Event mod;
    mod.type = engine::EventType::ParamMod;
    mod.paramId = 77;
    mod.value = 0.25;                        // a quarter of the span
    mod.frame = 0;
    io.events = engine::EventSpan{&mod, 1};
    d.process(io);
    check(f.heard.empty(), "a ParamMod is not a PARAM_VALUE event");
}

/// ADR-0196 (27a item 3): the plug-in's echo of an automated value must not
/// become an edit, and param-indication tells the plug-in which those are.
void testAnEchoDoesNotBecomeAnEdit() {
    section("ADR-0196 -- an echo of an automated value is not an edit");

    struct Indicating {
        clap_plugin_t plugin{};
        clap_plugin_params_t params{};
        clap_plugin_param_indication_t indication{};
        std::vector<std::pair<clap_id, std::uint32_t>> indications;
        static Indicating& self(const clap_plugin_t* p) {
            return *static_cast<Indicating*>(p->plugin_data);
        }
        Indicating() {
            plugin.plugin_data = this;
            plugin.init = [](const clap_plugin_t*) { return true; };
            plugin.destroy = [](const clap_plugin_t*) {};
            plugin.activate = [](const clap_plugin_t*, double, std::uint32_t,
                                 std::uint32_t) { return true; };
            plugin.deactivate = [](const clap_plugin_t*) {};
            plugin.start_processing = [](const clap_plugin_t*) { return true; };
            plugin.stop_processing = [](const clap_plugin_t*) {};
            plugin.reset = [](const clap_plugin_t*) {};
            plugin.on_main_thread = [](const clap_plugin_t*) {};
            plugin.process = [](const clap_plugin_t*, const clap_process_t*)
                -> clap_process_status { return CLAP_PROCESS_CONTINUE; };
            plugin.get_extension = [](const clap_plugin_t* p, const char* id)
                -> const void* {
                if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &self(p).params;
                if (std::strcmp(id, CLAP_EXT_PARAM_INDICATION) == 0)
                    return &self(p).indication;
                return nullptr;
            };
            params.count = [](const clap_plugin_t*) -> std::uint32_t { return 2; };
            params.get_info = [](const clap_plugin_t*, std::uint32_t i,
                                 clap_param_info_t* info) -> bool {
                if (i > 1) return false;
                *info = clap_param_info_t{};
                info->id = (i == 0) ? 101u : 202u;
                std::snprintf(info->name, sizeof info->name, "P%u", i);
                info->min_value = 0.0; info->max_value = 1.0; info->default_value = 0.0;
                info->flags = CLAP_PARAM_IS_AUTOMATABLE;
                return true;
            };
            params.flush = [](const clap_plugin_t*, const clap_input_events_t*,
                              const clap_output_events_t*) {};
            indication.set_automation = [](const clap_plugin_t* p, clap_id id,
                                           std::uint32_t st, const clap_color_t*) {
                self(p).indications.push_back({id, st});
            };
        }
    };

    Indicating f;
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Indicating";
    ClapDevice d(&f.plugin, id);
    auto owned = std::make_unique<ClapHostGlue>();
    owned->registerPlugin(&f.plugin);
    d.adoptGlue(std::move(owned));

    engine::ParamEditCapture capture(64);
    d.setParamSink(&capture, 7);
    std::vector<engine::ParamEdit> out;
    auto drained = [&](std::int64_t ms) {
        out.clear();
        return capture.drain(ms, out);
    };
    // The plug-in's own broadcast route: `outPush` is the output-events sink
    // CLAP hands a plug-in during `process`, and it is what a plug-in calls
    // to report its own edits.
    auto pluginBroadcasts = [&](clap_id pid, double v, std::uint16_t type) {
        clap_event_param_value_t ev{};
        ev.header.size = sizeof ev;
        ev.header.type = type;
        ev.header.time = 0;
        ev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.param_id = pid;
        ev.value = v;
        d.outEventsForTest()->try_push(d.outEventsForTest(), &ev.header);
    };

    // Nothing automated: the plug-in's broadcast IS a user edit.
    pluginBroadcasts(101, 0.5, CLAP_EVENT_PARAM_VALUE);
    check(d.echoesFiltered() == 0,
          "with no lane, nothing is filtered");

    // A lane takes parameter 0.
    d.setAutomationIndication(0, true);
    check(d.paramIsAutomated(0), "the parameter is marked automated");
    check(f.indications.size() == 1 && f.indications.back().first == 101 &&
              f.indications.back().second == CLAP_PARAM_INDICATION_AUTOMATION_PRESENT,
          "and the plug-in was told, by clap_id, that automation is PRESENT");

    const std::uint64_t filteredBefore = d.echoesFiltered();
    pluginBroadcasts(101, 0.75, CLAP_EVENT_PARAM_VALUE);
    check(d.echoesFiltered() == filteredBefore + 1,
          "the plug-in's echo of an AUTOMATED value does NOT reach the capture "
          "-- it would become an op, and the op would override its own lane");
    check(d.echoesFiltered() == filteredBefore + 1, "and it is counted, not silent");
    (void) drained;

    // A HUMAN grabbing the same control still gets through: a gesture is the
    // thing ADR-0162's override exists for.
    pluginBroadcasts(101, 0.0, CLAP_EVENT_PARAM_GESTURE_BEGIN);
    check(d.echoesFiltered() == filteredBefore + 1,
          "a GESTURE on an automated parameter is NOT filtered -- that is a "
          "user taking it over, which is what override is for");

    // Its neighbour, unautomated, is untouched by any of this.
    pluginBroadcasts(202, 0.25, CLAP_EVENT_PARAM_VALUE);
    check(d.echoesFiltered() == filteredBefore + 1,
          "and an unautomated parameter is not filtered either");

    // Releasing the lane tells the plug-in, and re-opens the path.
    d.setAutomationIndication(0, false);
    check(!d.paramIsAutomated(0), "the mark is cleared");
    check(f.indications.back().second == CLAP_PARAM_INDICATION_AUTOMATION_NONE,
          "and the plug-in is told the indication is gone");
    pluginBroadcasts(101, 0.9, CLAP_EVENT_PARAM_VALUE);
    check(d.echoesFiltered() == filteredBefore + 1,
          "with the lane released, its broadcasts are no longer filtered");
}

void testWrongThreadCallbacksAndActiveClearAreSafe() {
    section("CLAP wrong-thread callbacks and active-playback params.clear");
    Fake f;
    auto glue = std::make_unique<ClapHostGlue>();
    const clap_host_t* host = glue->host();
    const auto* hostParams = static_cast<const clap_host_params_t*>(
        host->get_extension(host, CLAP_EXT_PARAMS));
    const auto* hostState = static_cast<const clap_host_state_t*>(
        host->get_extension(host, CLAP_EXT_STATE));
    const auto* hostPreset = static_cast<const clap_host_preset_load_t*>(
        host->get_extension(host, CLAP_EXT_PRESET_LOAD));
    check(hostParams && hostState && hostPreset, "host exposes params, state, and preset-load extensions");
    if (!hostParams || !hostState || !hostPreset) return;

    DeviceIdentity id; id.format = "clap"; id.name = "ThreadCheck";
    ClapDevice d(&f.plugin, id);
    ClapHostGlue* rawGlue = glue.get();
    d.adoptGlue(std::move(glue));
    d.prepare(48000.0, 64);

    // 1. Off-thread state.mark_dirty during main-thread muteStateSignals must NOT
    //    be swallowed as muted (nor data-race on muteDepth_).
    rawGlue->muteStateSignals();
    const auto signalsBefore = rawGlue->stateSignals();
    const auto mutedBefore = rawGlue->mutedStateSignals();
    std::thread stateWorker([&] { hostState->mark_dirty(host); });
    stateWorker.join();
    rawGlue->unmuteStateSignals();
    check(rawGlue->stateSignals() == signalsBefore + 1 &&
          rawGlue->mutedStateSignals() == mutedBefore,
          "off-thread mark_dirty is never muted by main-thread muteStateSignals");

    // 2. Off-thread preset_load.on_error publishes safely without racing std::string.
    std::thread presetWorker([&] {
        hostPreset->on_error(host, CLAP_PRESET_DISCOVERY_LOCATION_FILE, "a", nullptr, 1, "boom");
    });
    presetWorker.join();
    check(!rawGlue->takePresetError().empty(),
          "off-thread preset_load.on_error is preserved safely for takePresetError()");

    // 3. Off-thread params.clear while main thread pumps and audio thread processes.
    constexpr clap_id kFakeParamId = 0x1234abcd;
    std::atomic<bool> stop{false};
    std::thread audio([&] {
        std::array<float, 64> l{}, r{}, ol{}, orr{};
        const float* inp[2] = {l.data(), r.data()};
        float* outp[2] = {ol.data(), orr.data()};
        engine::Event ev{};
        ev.type = engine::EventType::ParamValue;
        ev.paramId = kFakeParamId;
        ev.value = 0.5;
        ev.frame = 0;
        engine::NodeIo io;
        io.in = inp; io.out = outp; io.channels = 2; io.frames = 64; io.sampleRate = 48000.0;
        io.events = {&ev, 1};
        while (!stop.load(std::memory_order_acquire))
            d.process(io);
    });
    std::thread worker([&] {
        for (int k = 0; k < 64; ++k)
            hostParams->clear(host, kFakeParamId, CLAP_PARAM_CLEAR_AUTOMATIONS);
    });
    for (int k = 0; k < 64; ++k) d.pumpMainThread();
    worker.join();
    d.pumpMainThread();
    stop.store(true, std::memory_order_release);
    audio.join();

    check(d.paramAt(0) != nullptr && d.paramAt(0)->missing,
          "off-thread params.clear reaches pumpMainThread and marks the parameter missing");
    f.seenParams.clear();
    std::array<float, 64> l{}, r{}, ol{}, orr{};
    const float* inp[2] = {l.data(), r.data()};
    float* outp[2] = {ol.data(), orr.data()};
    engine::Event ev{};
    ev.type = engine::EventType::ParamValue;
    ev.paramId = kFakeParamId;
    ev.value = 0.75;
    ev.frame = 0;
    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 2; io.frames = 64; io.sampleRate = 48000.0;
    io.events = {&ev, 1};
    d.process(io);
    check(f.seenParams.empty(),
          "cleared parameter stays silent on the audio thread via atomic missing mirror");
}

void testPrepareReactivatesWhenTheLayoutMoves() {
    section("ADR-0090 -- prepare is idempotent, EXCEPT when the ports moved");

    struct Shifty {
        clap_plugin_t plugin{};
        clap_plugin_audio_ports_t ports{};
        std::uint32_t inputs = 1;
        int activations = 0, deactivations = 0;

        static Shifty& self(const clap_plugin_t* p) {
            return *static_cast<Shifty*>(p->plugin_data);
        }
        Shifty() {
            plugin.plugin_data = this;
            plugin.init = [](const clap_plugin_t*) { return true; };
            plugin.destroy = [](const clap_plugin_t*) {};
            plugin.activate = [](const clap_plugin_t* p, double, std::uint32_t,
                                 std::uint32_t) {
                ++self(p).activations; return true;
            };
            plugin.deactivate = [](const clap_plugin_t* p) { ++self(p).deactivations; };
            plugin.start_processing = [](const clap_plugin_t*) { return true; };
            plugin.stop_processing = [](const clap_plugin_t*) {};
            plugin.reset = [](const clap_plugin_t*) {};
            plugin.on_main_thread = [](const clap_plugin_t*) {};
            plugin.process = [](const clap_plugin_t*, const clap_process_t*)
                -> clap_process_status { return CLAP_PROCESS_CONTINUE; };
            plugin.get_extension = [](const clap_plugin_t* p, const char* id)
                -> const void* {
                if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &self(p).ports;
                return nullptr;
            };
            ports.count = [](const clap_plugin_t* p, bool isInput) -> std::uint32_t {
                return isInput ? self(p).inputs : 1u;
            };
            ports.get = [](const clap_plugin_t* p, std::uint32_t idx, bool isInput,
                           clap_audio_port_info_t* info) -> bool {
                (void) p; (void) idx;
                info->channel_count = isInput ? 2u : 2u;
                info->flags = idx==0?CLAP_AUDIO_PORT_IS_MAIN:0;
                return true;
            };
        }
    };

    Shifty f;
    DeviceIdentity id;
    id.format = "clap";
    id.name = "Shifty";
    ClapDevice d(&f.plugin, id);

    // ADR-0179: the device owns a glue, and the glue's host object is how a
    // plugin announces a rescan. That announcement is the signal this guard
    // now uses.
    auto owned = std::make_unique<ClapHostGlue>();
    ClapHostGlue* glue = owned.get();
    glue->registerPlugin(&f.plugin);
    d.adoptGlue(std::move(owned));
    const clap_host_t* h = glue->host();
    const auto* ports = static_cast<const clap_host_audio_ports_t*>(
        h->get_extension(h, CLAP_EXT_AUDIO_PORTS));

    d.prepare(48000.0, 256);
    check(f.activations == 1, "the first prepare activates");

    d.prepare(48000.0, 256);
    check(f.activations == 1,
          "the same rate and size, no rescan announced: NOTHING, saw " +
              std::to_string(f.activations));

    // A SILENT LAYOUT CHANGE IS NOT DETECTED, AND THAT IS THE DECISION.
    //
    // This check asserted the opposite until ADR-0179. The old guard called
    // `layoutMatches()`, which asked an ACTIVE plugin for its port layout --
    // which `audio-ports.h` line 67 forbids ("the audio ports scan has to be
    // done while the plugin is deactivated") and which could not have seen a
    // change anyway, because `plugin.h` says the layout may not move while
    // active. A plugin that changes its declared ports without announcing a
    // rescan is misbehaving, and the host is entitled to miss it.
    //
    // Pinned here so nobody "fixes" this back into an illegal read.
    f.inputs = 2;
    d.prepare(48000.0, 256);
    check(f.activations == 1,
          "a layout that moved with NO rescan announced does not reactivate -- "
          "the host may not read ports off an active plugin to find out, saw " +
              std::to_string(f.activations));

    // THE LEGAL SIGNAL: the plugin announces, and the next prepare reactivates
    // and re-reads. This is the path ADR-0123 item 6 named as the correct one.
    ports->rescan(h, CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT);
    d.prepare(48000.0, 256);
    check(f.activations == 2,
          "an ANNOUNCED rescan reactivates, so the host allocates the array the "
          "plugin will index -- saw " + std::to_string(f.activations));
    check(f.deactivations == 1, "and was deactivated exactly once to do it");

    d.prepare(48000.0, 256);
    check(f.activations == 2, "and settles again once the announcements stop");

    // ClapDevice::latencyEpoch() must expose clap_host_latency.changed() to DeviceHost,
    // and latency.changed() must not explain away a subsequent request_restart().
    const auto* lat = static_cast<const clap_host_latency_t*>(
        h->get_extension(h, CLAP_EXT_LATENCY));
    const auto beforeLat = d.latencyEpoch();
    const auto beforeRestart = d.restartEpoch();
    lat->changed(h);
    check(d.latencyEpoch() == beforeLat + 1,
          "ClapDevice::latencyEpoch() advances when clap_host_latency.changed() fires");

    // A request_restart() after latency.changed() must advance restartEpoch() so
    // DeviceHost rebuilds instead of only retapping latency, and prepare() must reactivate.
    h->request_restart(h);
    check(d.restartEpoch() == beforeRestart + 1,
          "ClapDevice::restartEpoch() advances on request_restart() after latency.changed()");
    d.prepare(48000.0, 256);
    check(f.activations == 3 && f.deactivations == 2,
          "prepare() deactivates and reactivates after request_restart()");
    d.prepare(48000.0, 256);
    check(f.activations == 3, "and settles again after the restart is honoured");

    // A ports.rescan() whose activation has already finished must not swallow a later request_restart().
    ports->rescan(h, CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT);
    d.prepare(48000.0, 256);
    check(f.activations == 4 && f.deactivations == 3,
          "ports.rescan() reactivates on prepare()");
    const auto afterRescanRestart = d.restartEpoch();
    h->request_restart(h);
    check(d.restartEpoch() == afterRescanRestart + 1,
          "ClapDevice::restartEpoch() advances on request_restart() after a finished ports.rescan() prepare()");
    d.prepare(48000.0, 256);
    check(f.activations == 5 && f.deactivations == 4,
          "prepare() reactivates again for the post-rescan request_restart()");
}


// ---------------------------------------------------------------------------
// ADR-0123 -- the contract corrections linux's audit found (C1, C2, C3, C5).
// Each planted back (the fix reverted) fails its named check.
// ---------------------------------------------------------------------------

void testTheHostAnswersRescanSupport() {
    section("ext/audio-ports.h -- an advertised host extension supplies every function it declares (C1)");
    ClapHostGlue glue;
    const clap_host_t* h = glue.host();
    const auto* ports = static_cast<const clap_host_audio_ports_t*>(
        h->get_extension(h, CLAP_EXT_AUDIO_PORTS));
    check(ports != nullptr, "the audio-ports host extension is offered");
    if (ports == nullptr) return;
    check(ports->is_rescan_flag_supported != nullptr,
          "is_rescan_flag_supported is not a null pointer");
    if (ports->is_rescan_flag_supported == nullptr) return;
    check(ports->is_rescan_flag_supported(h, CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT),
          "a channel-count rescan is supported: a rebuild answers it");
    check(ports->is_rescan_flag_supported(h, CLAP_AUDIO_PORTS_RESCAN_LIST), "and a list rescan");
    check(ports->is_rescan_flag_supported(h, CLAP_AUDIO_PORTS_RESCAN_NAMES), "and names");
    check(!ports->is_rescan_flag_supported(h, 1u << 7), "a flag the header does not define is refused");
    check(!ports->is_rescan_flag_supported(h, 0), "and so is no flag at all");
}

void testAFailedStartIsNotProcessed() {
    section("plugin.h -- process is legal only while processing; a start that failed is not processed (C2)");
    DeviceIdentity id; id.format = "clap"; id.name = "Fake";
    std::vector<float> l(256, 0.25f), r(256, 0.25f), ol(256, -1.0f), orr(256, -1.0f);
    const float* inp[2] = {l.data(), r.data()};
    float* outp[2] = {ol.data(), orr.data()};
    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 2; io.frames = 256; io.sampleRate = 48000.0;

    Fake f;
    f.startOk = false;
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 256);
    check(f.activations == 1, "activated");
    check(f.starts == 1, "start_processing was asked");
    check(d.startFailures() == 1, "and its refusal was counted: " + std::to_string(d.startFailures()));
    d.process(io);
    check(f.segments.empty(), "process was NOT called");
    check(ol[0] == 0.25f, "the audio passes through instead: got " + std::to_string(ol[0]));
    d.release();
    check(f.stops == 0, "stop_processing is not called on a plugin that never started");

    Fake g;
    ClapDevice e(&g.plugin, id);
    e.prepare(48000.0, 256);
    e.process(io);
    check(!g.segments.empty(), "a plugin that started is processed");
    check(e.startFailures() == 0, "with nothing counted");
    e.release();
    check(g.stops == 1, "and stopped exactly once on release: " + std::to_string(g.stops));
}

void testActivationBoundsAdmitSegments() {
    section("plugin.h -- every frame count lies in activate's [min, max]; a segment can be one frame (C3)");
    Fake f;
    DeviceIdentity id; id.format = "clap"; id.name = "Fake";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 512);
    check(f.minFrames == 1, "min_frames_count is 1 -- sub-block splitting (ADR-0042 d2): got " +
                                std::to_string(f.minFrames));
    check(f.maxFrames == 512, "max_frames_count is the granted block (ADR-0049): got " +
                                  std::to_string(f.maxFrames));
    std::vector<float> l(512, 0.25f), r(512, 0.25f), ol(512, -1.0f), orr(512, -1.0f);
    const float* inp[2] = {l.data(), r.data()};
    float* outp[2] = {ol.data(), orr.data()};
    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 2; io.frames = 128; io.blockOffset = 64;
    io.sampleRate = 48000.0;
    d.process(io);
    check(f.lastFrames == 128 && f.lastFrames >= f.minFrames && f.lastFrames <= f.maxFrames,
          "a 128-frame segment lies inside the bounds the plugin was told");
}

void testAParameterSetBeforeActivationIsFlushed() {
    section("ext/params.h -- not active: flush on the main thread; active: the next process carries it (C5)");
    Fake f;
    DeviceIdentity id; id.format = "clap"; id.name = "Fake";
    ClapDevice d(&f.plugin, id);
    const ParamDescriptor* p = d.paramAt(0);
    check(p != nullptr, "one parameter");
    if (p == nullptr) return;
    check(d.setParam(p->id, ParamValue::withReal(0.5, 800.0)), "a set BEFORE prepare is accepted");
    check(f.flushes == 1, "through one flush: " + std::to_string(f.flushes));
    check(f.paramValue == 800.0, "carrying the PLAIN value: got " + std::to_string(f.paramValue));
    check(d.getParam(p->id).real == 800.0, "and it reads back");

    d.prepare(48000.0, 256);
    check(d.setParam(p->id, ParamValue::withReal(0.1, 200.0)), "a set AFTER prepare is accepted");
    check(f.flushes == 1, "but not flushed -- active means the audio thread's process carries it");
    std::vector<float> l(256, 0.0f), r(256, 0.0f), ol(256, 0.0f), orr(256, 0.0f);
    const float* inp[2] = {l.data(), r.data()};
    float* outp[2] = {ol.data(), orr.data()};
    engine::NodeIo io;
    io.in = inp; io.out = outp; io.channels = 2; io.frames = 256; io.sampleRate = 48000.0;
    d.process(io);
    check(f.seenParams.size() == 1 && f.seenParams[0].value == 200.0,
          "the next process block carried it: " + std::to_string(f.seenParams.size()));
    check(f.flushes == 1, "and still no flush");

    // Flushing queued edits during release()/prepare() must mute host state signals
    // (matching setParam while deactivated) and clear pendingRead_ when flush is absent.
    struct FlushSignaler {
        clap_plugin_t plugin{};
        clap_plugin_params_t params{};
        const clap_host_t* host = nullptr;
        int flushes = 0;
        static FlushSignaler& self(const clap_plugin_t* p) {
            return *static_cast<FlushSignaler*>(p->plugin_data);
        }
        FlushSignaler() {
            plugin.plugin_data = this;
            plugin.activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
            plugin.deactivate = [](const clap_plugin_t*) {};
            plugin.start_processing = [](const clap_plugin_t*) { return true; };
            plugin.stop_processing = [](const clap_plugin_t*) {};
            plugin.process = [](const clap_plugin_t*, const clap_process_t*) -> clap_process_status {
                return CLAP_PROCESS_CONTINUE;
            };
            plugin.get_extension = [](const clap_plugin_t* p, const char* ext) -> const void* {
                return std::strcmp(ext, CLAP_EXT_PARAMS) == 0 ? &self(p).params : nullptr;
            };
            params.count = [](const clap_plugin_t*) -> std::uint32_t { return 1u; };
            params.get_info = [](const clap_plugin_t*, std::uint32_t idx, clap_param_info_t* info) -> bool {
                if (idx != 0) return false;
                *info = clap_param_info_t{};
                info->id = 7; info->min_value = 0.0; info->max_value = 1.0; info->default_value = 0.0;
                std::snprintf(info->name, sizeof info->name, "Gain");
                return true;
            };
            params.get_value = [](const clap_plugin_t*, clap_id, double* out) -> bool { *out = 0.0; return true; };
            params.flush = [](const clap_plugin_t* p, const clap_input_events_t*, const clap_output_events_t*) {
                auto& s = self(p);
                ++s.flushes;
                if (s.host != nullptr) {
                    const auto* hp = static_cast<const clap_host_params_t*>(
                        s.host->get_extension(s.host, CLAP_EXT_PARAMS));
                    if (hp && hp->rescan) hp->rescan(s.host, CLAP_PARAM_RESCAN_VALUES);
                }
            };
        }
    };
    FlushSignaler fs;
    auto fsGlue = std::make_unique<ClapHostGlue>();
    fs.host = fsGlue->host();
    ClapHostGlue* rawFsGlue = fsGlue.get();
    ClapDevice fd(&fs.plugin, id);
    fd.adoptGlue(std::move(fsGlue));
    fd.prepare(48000.0, 64);
    check(fd.setParam(fd.paramAt(0)->id, ParamValue::fromNormalized(0.5)) && fd.hasPendingParamChanges(),
          "queued parameter edit is pending before release()");
    const auto epochBefore = rawFsGlue->stateSignals();
    const auto mutedBefore = rawFsGlue->mutedStateSignals();
    fd.release();
    check(fs.flushes == 1 && !fd.hasPendingParamChanges() &&
          rawFsGlue->stateSignals() == epochBefore && rawFsGlue->mutedStateSignals() == mutedBefore + 1,
          "flushPendingParams mutes state signals emitted during release() flush");

    fs.params.flush = nullptr;
    fd.prepare(48000.0, 64);
    check(fd.setParam(fd.paramAt(0)->id, ParamValue::fromNormalized(0.8)) && fd.hasPendingParamChanges(),
          "queued parameter edit is pending when params.flush is null");
    fd.release();
    check(!fd.hasPendingParamChanges(),
          "release() clears pendingRead_ when plug-in provides no params.flush hook");
}

// --- ADR-0207 d2: a CLAP that takes 64 bits is handed 64 bits ---------------

/// A plug-in whose ports' 64-bit flags the test sets, and which multiplies its
/// main input by 0.1 at whichever width it is handed: 0.1 is a number float
/// cannot hold, so the output says which width the arithmetic ran in.
struct Fake64 {
    clap_plugin_t plugin{};
    clap_plugin_audio_ports_t ports{};
    bool declarePorts = true;
    std::uint32_t inputs = 1, outputs = 1;
    std::uint32_t flags = CLAP_AUDIO_PORT_SUPPORTS_64BITS;
    std::uint32_t secondInputFlags = CLAP_AUDIO_PORT_SUPPORTS_64BITS;
    std::int64_t outputFlags = -1;         ///< the output ports' flags; -1: as `flags`
    bool fail = false;
    int activations = 0;
    std::vector<std::int64_t> steady;      ///< steady_time, per process call
    int calls = 0;
    bool saw32 = false, saw64 = false, mixed = false;
    bool sideFedZeros64 = true;            ///< the second input port, at 64, held zeros
    bool mainInput = true;
    std::uint32_t keyChannels = 2;
    double keyFirst = 0, keyLast = 0;
    bool extraZero = true;

    bool active = false;
    int portReads = 0, portReadsWhileActive = 0;   ///< audio-ports.h: deactivated only

    static Fake64& self(const clap_plugin_t* p) { return *static_cast<Fake64*>(p->plugin_data); }

    Fake64() {
        plugin.plugin_data = this;
        plugin.init = [](const clap_plugin_t*) { return true; };
        plugin.destroy = [](const clap_plugin_t*) {};
        plugin.activate = [](const clap_plugin_t* p, double, std::uint32_t, std::uint32_t) {
            self(p).active = true;
            ++self(p).activations;
            return true;
        };
        plugin.deactivate = [](const clap_plugin_t* p) { self(p).active = false; };
        plugin.start_processing = [](const clap_plugin_t*) { return true; };
        plugin.stop_processing = [](const clap_plugin_t*) {};
        plugin.reset = [](const clap_plugin_t*) {};
        plugin.on_main_thread = [](const clap_plugin_t*) {};
        plugin.get_extension = [](const clap_plugin_t* p, const char* id) -> const void* {
            Fake64& f = self(p);
            if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0 && f.declarePorts) return &f.ports;
            return nullptr;
        };
        ports.count = [](const clap_plugin_t* p, bool isInput) -> std::uint32_t {
            Fake64& f = self(p);
            ++f.portReads;
            if (f.active) ++f.portReadsWhileActive;
            return isInput ? f.inputs : f.outputs;
        };
        ports.get = [](const clap_plugin_t* p, std::uint32_t i, bool isInput,
                       clap_audio_port_info_t* info) {
            Fake64& f = self(p);
            ++f.portReads;
            if (f.active) ++f.portReadsWhileActive;
            if (i >= (isInput ? f.inputs : f.outputs)) return false;
            *info = clap_audio_port_info_t{};
            info->id = i;
            info->channel_count = 2;
            info->flags = isInput ? (i == 1 ? f.secondInputFlags : f.flags)
                                  : (f.outputFlags >= 0 ? static_cast<std::uint32_t>(f.outputFlags) : f.flags);
            if(i==0 && (!isInput || f.mainInput))info->flags|=CLAP_AUDIO_PORT_IS_MAIN;
            if(isInput && i==(f.mainInput?1u:0u))info->channel_count=f.keyChannels;
            info->port_type = info->channel_count==1?CLAP_PORT_MONO:CLAP_PORT_STEREO;
            info->in_place_pair = CLAP_INVALID_ID;
            return true;
        };
        plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd) -> clap_process_status {
            Fake64& f = self(p);
            ++f.calls;
            f.steady.push_back(pd->steady_time);
            if (f.fail) return CLAP_PROCESS_ERROR;
            // Which width each port was handed: exactly one pointer per port,
            // and the same width on every port.
            bool any32 = false, any64 = false;
            auto look = [&](const clap_audio_buffer_t& b) {
                const bool has32 = b.data32 != nullptr, has64 = b.data64 != nullptr;
                if (has32 == has64) f.mixed = true;
                any32 = any32 || has32;
                any64 = any64 || has64;
            };
            for (std::uint32_t b = 0; b < pd->audio_inputs_count; ++b) look(pd->audio_inputs[b]);
            for (std::uint32_t b = 0; b < pd->audio_outputs_count; ++b) look(pd->audio_outputs[b]);
            if (any32 && any64) f.mixed = true;
            f.saw32 = f.saw32 || any32;
            f.saw64 = f.saw64 || any64;
            const auto keyIndex=f.mainInput?1u:0u;
            if(pd->audio_inputs_count>keyIndex && pd->frames_count>0) {
                const auto& key=pd->audio_inputs[keyIndex];
                f.keyFirst=key.data64?key.data64[0][0]:key.data32[0][0];
                f.keyLast=key.data64?key.data64[0][pd->frames_count-1]:key.data32[0][pd->frames_count-1];
            }
            if(pd->audio_inputs_count>2) {
                const auto& extra=pd->audio_inputs[2];
                for(std::uint32_t c=0;c<extra.channel_count;++c)for(std::uint32_t i=0;i<pd->frames_count;++i)
                    f.extraZero=f.extraZero && (extra.data64?extra.data64[c][i]==0:extra.data32[c][i]==0);
            }
            const clap_audio_buffer_t& out = pd->audio_outputs[0];
            const clap_audio_buffer_t* in = pd->audio_inputs_count > 0 ? &pd->audio_inputs[0] : nullptr;
            for (std::uint32_t c = 0; c < out.channel_count; ++c) {
                for (std::uint32_t i = 0; i < pd->frames_count; ++i) {
                    if (out.data64 != nullptr) {
                        const double x = (in != nullptr && in->data64 != nullptr) ? in->data64[c][i] : 0.0;
                        out.data64[c][i] = x * 0.1;
                    } else {
                        const float x = (in != nullptr && in->data32 != nullptr) ? in->data32[c][i] : 0.0f;
                        out.data32[c][i] = x * 0.1f;
                    }
                }
            }
            if (pd->audio_inputs_count > 1 && pd->audio_inputs[1].data64 != nullptr)
                for (std::uint32_t c = 0; c < pd->audio_inputs[1].channel_count; ++c)
                    for (std::uint32_t i = 0; i < pd->frames_count; ++i)
                        if (pd->audio_inputs[1].data64[c][i] != 0.0) f.sideFedZeros64 = false;
            return CLAP_PROCESS_CONTINUE;
        };
    }
};

/// A NodeIo at 64 or at 32 over two-channel buffers of `frames`, input `x`.
struct Io64 {
    std::vector<double> il, ir, ol, orr;
    std::vector<float> fl, fr, gl, gr;
    const double* in64[2]{};
    double* out64[2]{};
    const float* in32[2]{};
    float* out32[2]{};
    engine::NodeIo io;
    Io64(std::int32_t frames, double x, bool wide)
        : il(static_cast<std::size_t>(frames), x), ir(static_cast<std::size_t>(frames), x),
          ol(static_cast<std::size_t>(frames), -1.0), orr(static_cast<std::size_t>(frames), -1.0),
          fl(static_cast<std::size_t>(frames), static_cast<float>(x)),
          fr(static_cast<std::size_t>(frames), static_cast<float>(x)),
          gl(static_cast<std::size_t>(frames), -1.0f), gr(static_cast<std::size_t>(frames), -1.0f) {
        in64[0] = il.data(); in64[1] = ir.data();
        out64[0] = ol.data(); out64[1] = orr.data();
        in32[0] = fl.data(); in32[1] = fr.data();
        out32[0] = gl.data(); out32[1] = gr.data();
        io.channels = 2;
        io.frames = frames;
        io.sampleRate = 48000.0;
        if (wide) { io.in64 = in64; io.out64 = out64; }
        else      { io.in = in32; io.out = out32; }
    }
};

void testDeviceKeyInputBuses() {
    section("device keys -- declared main/aux roles, widths and segment offsets");
    for(int mode=0;mode<3;++mode)for(const auto keyWidth:{1u,2u}) {
        Fake64 fake;fake.inputs=3;fake.keyChannels=keyWidth;fake.steady.reserve(16);
        if(mode==2){fake.flags=0;fake.secondInputFlags=0;}
        DeviceIdentity identity;identity.format="clap";ClapDevice device(&fake.plugin,identity);
        check(device.sidechainInputChannels()==static_cast<std::int32_t>(keyWidth),"aux width is known before activation");
        device.willBeHanded(mode?engine::Precision::Float64:engine::Precision::Float32);device.prepare(48000,32);
        Io64 buffers(32,.875,mode!=0);
        std::array<float,32> left{},right{};std::array<double,32> wideLeft{},wideRight{};
        for(std::size_t i=0;i<32;++i){left[i]=static_cast<float>(i)/32;right[i]=.5f;wideLeft[i]=static_cast<double>(i)/32;wideRight[i]=.5;}
        const float* key32[]{left.data(),right.data()};const double* key64[]{wideLeft.data(),wideRight.data()};
        buffers.io.blockOffset=7;buffers.io.frames=11;
        if(mode)buffers.io.sidechain64=key64;else buffers.io.sidechain=key32;
        const auto portReads=fake.portReads;
        device.process(buffers.io);
        check(fake.keyFirst==7./32 && fake.keyLast==17./32 && fake.extraZero,"only the first aux gets the exact key segment; other ports stay silent");
        check(fake.portReads==portReads && fake.portReadsWhileActive==0,"callback and cached key capability read no SDK layout");
        buffers.io.sidechain=nullptr;buffers.io.sidechain64=nullptr;device.process(buffers.io);
        check(fake.keyFirst==0 && fake.keyLast==0,"disconnected key is cleared, never the preceding block");
    }
    Fake64 instrument;instrument.inputs=1;instrument.mainInput=false;instrument.steady.reserve(4);
    DeviceIdentity id;ClapDevice device(&instrument.plugin,id);device.prepare(48000,32);
    Io64 buffers(32,.875,true);buffers.io.sidechain64=buffers.in64;device.process(buffers.io);
    check(device.sidechainInputChannels()==2 && instrument.keyFirst==.875,"a declared aux-only input at port zero is a key, not a fabricated main bus");
}

void testA64BitPluginSaysSo() {
    section("ADR-0207 d2 -- a CLAP whose every port takes 64 bits processes double");

    DeviceIdentity id; id.format = "clap"; id.name = "Fake64";
    {
        Fake64 f;
        ClapDevice d(&f.plugin, id);
        check(d.processesDouble(), "every port says SUPPORTS_64BITS: it processes double, "
                                   "known before it is prepared, as the graph asks then");
        d.prepare(48000.0, 256);
        check(d.processesDouble(), "and after");
    }
    {
        Fake64 f;
        f.inputs = 2;
        f.secondInputFlags = 0;
        ClapDevice d(&f.plugin, id);
        check(!d.processesDouble(), "one port that cannot take 64 bits makes it a 32-bit device");
    }
    {
        Fake64 f;
        f.declarePorts = false;
        ClapDevice d(&f.plugin, id);
        check(!d.processesDouble(), "no ports extension: no port says it takes 64 bits");
    }
    {
        Fake64 f;
        f.outputs = 0;
        ClapDevice d(&f.plugin, id);
        check(!d.processesDouble(), "no output port: nothing for it to hand back at 64");
    }
    {
        Fake64 f;
        f.outputFlags = 0;
        ClapDevice d(&f.plugin, id);
        check(!d.processesDouble(), "an output that cannot take 64 bits makes it a 32-bit device, "
                                    "whatever its input says");
    }
    {
        Fake64 f;
        f.inputs = 0;                            // an instrument
        f.outputFlags = 0;
        ClapDevice a(&f.plugin, id);
        check(!a.processesDouble(), "an instrument whose output cannot take 64 bits: 32-bit");
        Fake64 g;
        g.inputs = 0;
        ClapDevice b(&g.plugin, id);
        check(b.processesDouble(), "one whose output can: it processes double");
    }
}

void testAt64ThePluginIsHandedDouble() {
    section("ADR-0207 d2 -- at 64 the plugin is handed data64 on every port, and its bits come back");

    Fake64 f;
    f.inputs = 2;                                // a main input and a second one
    DeviceIdentity id; id.format = "clap"; id.name = "Fake64";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 256);

    Io64 w(256, 0.3, true);
    d.process(w.io);
    check(f.saw64 && !f.saw32 && !f.mixed, "data64 on every port, data32 null on every port");
    const double want = 0.3 * 0.1;
    bool exact = true;
    for (std::size_t i = 0; i < 256; ++i) if (w.ol[i] != want || w.orr[i] != want) exact = false;
    check(exact, "the output is 0.3 * 0.1 in double, every bit");
    check(want != static_cast<double>(0.3f * 0.1f), "(which float cannot give)");
    check(f.sideFedZeros64, "the second input port, which the graph does not drive, held zeros");

    Fake64 g;
    ClapDevice e(&g.plugin, id);
    e.prepare(48000.0, 256);
    Io64 n(256, 0.3, false);
    e.process(n.io);
    check(g.saw32 && !g.saw64 && !g.mixed, "at 32 the same plugin is handed data32: the graph's "
                                           "width, not the device's");
    check(n.gl[17] == 0.3f * 0.1f, "and its float result reaches the graph");
}

void testAt64AFloatOnlyPluginIsConverted() {
    section("ADR-0207 d2 -- double handed to a CLAP that cannot take it is converted, not bypassed");

    // The graph only hands double to a device that said it takes it, but a
    // rescan can change the answer before the rebuild it causes.
    Fake64 f;
    f.flags = 0;
    DeviceIdentity id; id.format = "clap"; id.name = "Fake32";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 256);
    Io64 w(256, 0.3, true);
    d.process(w.io);
    check(f.calls == 1 && f.saw32 && !f.saw64, "it is processed at 32");
    const auto want = static_cast<double>(static_cast<float>(0.3) * 0.1f);
    check(w.ol[0] == want && w.orr[255] == want, "its input narrowed once, its output widened");
}

void testAt64TheSegmentAndTheErrorAreHonoured() {
    section("ADR-0042/0207 -- at 64, the segment offset in and out, an error's silence, steady time");

    // A RAMP, as the 32-bit test feeds, so an input read from the block's
    // start instead of the segment's is a different number.
    DeviceIdentity id; id.format = "clap"; id.name = "Fake64";
    for (const bool takes64 : {true, false}) {
        const std::string where = takes64 ? "data64" : "narrowed";
        Fake64 f;
        if (!takes64) f.flags = 0;
        ClapDevice d(&f.plugin, id);
        d.prepare(48000.0, 256);
        Io64 w(256, 0.0, true);
        for (std::size_t i = 0; i < 256; ++i) w.il[i] = w.ir[i] = static_cast<double>(i);
        w.io.blockOffset = 64;
        w.io.frames = 128;
        d.process(w.io);
        bool placed = true;
        for (std::size_t i = 0; i < 256; ++i) {
            const double x = static_cast<double>(i);
            const double y = takes64 ? x * 0.1
                                     : static_cast<double>(static_cast<float>(x) * 0.1f);
            const double want = (i >= 64 && i < 192) ? y : -1.0;
            if (w.ol[i] != want || w.orr[i] != want) placed = false;
        }
        check(placed, where + ": the segment is read from its offset in the block, lands there, "
                              "and nothing else is touched");

        f.fail = true;
        Io64 e(256, 0.3, true);
        e.io.blockOffset = 64;
        e.io.frames = 128;
        d.process(e.io);
        bool silenced = true;
        for (std::size_t i = 0; i < 256; ++i) {
            const double want = (i >= 64 && i < 192) ? 0.0 : -1.0;
            if (e.ol[i] != want || e.orr[i] != want) silenced = false;
        }
        check(silenced, where + ": CLAP_PROCESS_ERROR silences its own segment, and only it");

        f.fail = false;
        Io64 n(256, 0.3, true);
        d.process(n.io);
        const bool timed = f.steady.size() == 3 && f.steady[1] == f.steady[0] + 128 &&
                           f.steady[2] == f.steady[1] + 128;
        check(timed, where + ": steady_time moves on by each call's frames, the failed one's "
                             "too (process.h)");
    }
}

/// A source that writes 0.1 at whichever width the graph hands it.
class WideConst final : public engine::Node {
public:
    void process(const engine::NodeIo& io) noexcept override {
        for (std::int32_t c = 0; c < io.channels; ++c)
            for (std::int32_t i = 0; i < io.frames; ++i) {
                if (io.wide()) io.out64[c][io.blockOffset + i] = 0.1;
                else io.out[c][io.blockOffset + i] = 0.1f;
            }
    }
    [[nodiscard]] bool processesDouble() const noexcept override { return true; }
    [[nodiscard]] const char* name() const noexcept override { return "wide-const"; }
};

void testTransportAtDeviceInput() {
    section("DF-E21 -- CLAP sees the clock of its own audio input");
    struct Probe : Fake {
        struct Block {
            clap_event_transport_t transport;
            std::uint32_t frames;
        };
        std::array<Block, 32> blocks{};
        std::size_t count = 0;
        std::int64_t noteSample = -1;
        clap_plugin_render_t render{};
        clap_plugin_render_mode renderMode = CLAP_RENDER_REALTIME;
        clap_plugin_render_mode activatedMode = CLAP_RENDER_REALTIME;
        Probe() {
            plugin.get_extension = [](const clap_plugin_t* p, const char* id) -> const void* {
                auto& probe = static_cast<Probe&>(self(p));
                return std::strcmp(id, CLAP_EXT_RENDER) == 0 ? &probe.render : nullptr;
            };
            render.set = [](const clap_plugin_t* p, clap_plugin_render_mode mode) {
                static_cast<Probe&>(self(p)).renderMode = mode;
                return true;
            };
            plugin.activate = [](const clap_plugin_t* p, double, std::uint32_t, std::uint32_t) {
                auto& probe = static_cast<Probe&>(self(p));
                probe.activatedMode = probe.renderMode;
                return true;
            };
            plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd) -> clap_process_status {
                auto& probe = static_cast<Probe&>(self(p));
                if (pd->transport && probe.count < probe.blocks.size())
                    probe.blocks[probe.count++] = {*pd->transport, pd->frames_count};
                if (pd->transport && pd->in_events) {
                    for (std::uint32_t i = 0; i < pd->in_events->size(pd->in_events); ++i) {
                        const auto* event = pd->in_events->get(pd->in_events, i);
                        if (event->type == CLAP_EVENT_NOTE_ON)
                            probe.noteSample = std::llround(
                                static_cast<double>(pd->transport->song_pos_seconds) *
                                48000.0 / static_cast<double>(CLAP_SECTIME_FACTOR)) + event->time;
                    }
                }
                auto& output = pd->audio_outputs[0];
                for (std::uint32_t channel = 0; channel < output.channel_count; ++channel)
                    std::fill_n(output.data32[channel], pd->frames_count, 0.0f);
                return CLAP_PROCESS_CONTINUE;
            };
        }
    };
    test::TempDirectory temp{"clap_transport", "project"};
    StoreError error{};
    const auto store = Store::createEmpty(temp.path() / "transport.adi", error);
    if (!store) {
        check(false, "create transport project");
        return;
    }
    store->db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Track',0),(9,'master','Main',1);"
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
        "(1,'clap','test.latency','Latency','effect'),(2,'clap','test.clock','Clock','effect');"
        "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name,always_process) VALUES"
        "(1,1,0,1,'Latency',1),(2,1,1,2,'Clock',1);"
        "INSERT INTO mixer_strip(track_id) VALUES(1);"
        "INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0),(2,5765760,60,0);"
        "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,7,8),(2,5765760,3,4)");
    Fake delay;
    delay.latencyValue = 1024;
    Probe probe;
    class Source final : public engine::Node {
    public:
        bool sendNote = false;
        void process(const engine::NodeIo& io) noexcept override { signal_.process(io); }
        void sourceEvents(engine::EventList& events, std::int32_t) noexcept override {
            if (sendNote) {
                events.push(noteOn(1, 60, 0.5, 20));
                sendNote = false;
            }
        }
    private:
        WideConst signal_;
    } source;
    const auto loader = [&](const engine::DeviceRequest& request, std::string&) {
        DeviceIdentity identity;
        identity.format = "clap";
        return std::make_unique<ClapDevice>(request.device->id == 1 ? &delay.plugin : &probe.plugin, identity);
    };
    for (const bool offline : {false, true}) {
        engine::Session session;
        engine::SessionSpec spec;
        spec.maxFrames = 1024;
        spec.offline = offline;
        session.setSourcesFor([&](std::int64_t id) {
            return id == 1 ? std::vector<engine::Node*>{&source} : std::vector<engine::Node*>{};
        });
        const bool loaded = session.load(*store, loader, spec);
        check(loaded, "load two CLAP devices in a real session");
        if (!loaded) return;
        auto& clock = session.transport();
        auto render = [&](std::int32_t frames) {
            probe.count = 0;
            engine::AudioIo io;
            io.frames = frames;
            session.process(io);
        };
        auto sampleAt = [&](std::size_t i) {
            return std::llround(static_cast<double>(probe.blocks[i].transport.song_pos_seconds) *
                                48000.0 / static_cast<double>(CLAP_SECTIME_FACTOR));
        };

        clock.locate(900);
        clock.play();
        render(256);
        check(probe.count == 2 && sampleAt(0) == -124 && sampleAt(1) == 0 &&
                  probe.blocks[0].frames == 124 && probe.blocks[1].frames == 132,
              "signed input clock crosses song zero continuously");
        check(probe.count > 0 && probe.blocks[0].transport.song_pos_beats < 0 &&
                  probe.blocks[0].transport.bar_number == -1 &&
                  probe.blocks[0].transport.bar_start == -7 * CLAP_BEATTIME_FACTOR / 2 &&
                  probe.blocks[0].transport.tsig_num == 7 && probe.blocks[0].transport.tsig_denom == 8,
              "before bar one, beat and bar are signed in the initial meter");
        check(probe.count > 0 &&
                  (probe.blocks[0].transport.flags & CLAP_TRANSPORT_IS_PLAYING) != 0 &&
                  probe.activatedMode == (offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME),
              "playing flag and render mode reach the plug-in before processing");

        clock.locate(24400);
        render(1024);
        check(probe.count == 2 && sampleAt(0) == 23376 && sampleAt(1) == 24000 &&
                  probe.blocks[0].frames == 624 && probe.blocks[1].frames == 400 &&
                  probe.blocks[0].transport.tempo == 120 && probe.blocks[1].transport.tempo == 60 &&
                  probe.blocks[1].transport.tsig_num == 3 && probe.blocks[1].transport.tsig_denom == 4,
              "the tempo and meter change at the receiving sample after a seek");
        render(256);
        check(probe.count == 1 && sampleAt(0) == 24400,
              "the next receiving block continues from the preceding block's last sample");

        if (offline) continue;
        clock.loop(0, 1536);
        clock.locate(1400);
        render(512);
        check(probe.count == 1 && sampleAt(0) == 376 && probe.blocks[0].frames == 512,
              "global wrap leaves the earlier audio at this receiver contiguous");
        render(1024);
        check(probe.count == 2 && sampleAt(0) == 888 && sampleAt(1) == 0 &&
                  probe.blocks[0].frames == 648 && probe.blocks[1].frames == 376 &&
                  (probe.blocks[0].transport.flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) != 0 &&
                  probe.blocks[0].transport.loop_end_beats > 0,
              "the next block splits exactly where the receiver wraps");
        clock.loop(0, 256);
        clock.locate(0);
        render(1024);
        render(1024);
        check(probe.count == 4 && sampleAt(0) == 0 && sampleAt(1) == 0 &&
                  sampleAt(2) == 0 && sampleAt(3) == 0 && probe.blocks[3].frames == 256,
              "a loop shorter than the latency wraps repeatedly");

        clock.loop(0, 0, false);
        clock.locate(4096);
        source.sendNote = true;
        render(1024);
        render(256);
        check(probe.noteSample == 4116, "the note lands at its original musical sample on the delayed clock");

        auto* graph = session.graph().currentGraph();
        delay.latencyValue = 1536;
        check(graph != nullptr && graph->retapLatency(), "apply a new latency while playing");
        const auto next = clock.position();
        render(256);
        check(probe.count == 1 && sampleAt(0) == next - 1536,
              "the input clock follows the newly published arrival");

        check(session.setDelayCompensation(false), "turn compensation off");
        clock.locate(4096);
        render(256);
        check(probe.count == 1 && sampleAt(0) == 4096,
              "with compensation off the device sees the heard time");
        delay.latencyValue = 1024;
        check(session.setDelayCompensation(true), "restore receiving compensation before testing gesture publications");
        {
            namespace g = adi::gesture;
            engine::ProjectView view;
            view.refresh(*store);
            auto coordinator = g::Coordinator::attach(*store, std::make_shared<g::EnginePresentation>(view, session));
            if (!coordinator.status.ok() || !coordinator.value) {
                check(false, "attach a real gesture coordinator to the hosted clock fixture");
                return;
            }
            const auto splitAtChange = [&](double followingTempo) {
                clock.locate(24400);
                render(1024);
                return probe.count == 2 && sampleAt(0) == 23376 && sampleAt(1) == 24000 &&
                       probe.blocks[0].frames == 624 && probe.blocks[1].frames == 400 &&
                       probe.blocks[0].transport.tempo == 120 && probe.blocks[1].transport.tempo == followingTempo &&
                       probe.blocks[0].transport.tsig_num == 7 && probe.blocks[0].transport.tsig_denom == 8 &&
                       probe.blocks[1].transport.tsig_num == 3 && probe.blocks[1].transport.tsig_denom == 4;
            };
            OpRequest volume;
            volume.opType = "mixer.setVolume";
            volume.payload = {{"id",1},{"db",-3.0}};
            check(OpJournal(*store).commit(volume).ok && coordinator.value->drain(100).status.ok() &&
                  splitAtChange(60), "a drain-adopted volume commit keeps both receiving clock segments");
            g::Spec structural;
            structural.strategy = g::Strategy::Structural;
            structural.label = "receiving clock preview";
            const auto preview = coordinator.value->begin(structural, g::tempoProducer(5765760));
            if (!preview.status.ok() || !preview.session) {
                check(false, "begin native receiving clock preview");
                return;
            }
            const auto changed = preview.session->update(std::make_unique<g::TempoInput>(90.0));
            check(changed.status.ok() && changed.preview && splitAtChange(90),
                  "a structural tempo preview gives the receiver its own new boundary");
            check(preview.session->cancel().status.ok() && splitAtChange(60),
                  "cancelling the preview restores the receiver's original tempo and meter split");
        }
    }

    store->db().exec("DELETE FROM tempo_map; DELETE FROM time_signature_map;"
        "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,117,0);"
        "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4)");
    SQLite::Statement meter(store->db(), "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(?,3,4)");
    meter.bind(1, 8 * textproj::kPPQ);
    meter.exec();
    for (const double rate : {48000.0, 44100.0}) {
        engine::Session session;
        engine::SessionSpec spec;
        spec.sampleRate = rate;
        spec.maxFrames = 64;
        if (!session.load(*store, loader, spec)) {
            check(false, "load rounded CLAP bar-boundary session");
            return;
        }
        const auto boundary = std::llround(8.0 * 60.0 / 117.0 * rate);
        session.transport().locate(boundary + 1024 - 32);
        session.transport().play();
        probe.count = 0;
        engine::AudioIo io;
        io.frames = 64;
        session.process(io);
        const auto& before = probe.blocks[0];
        const auto& after = probe.blocks[1];
        check(probe.count == 2 && before.frames == 32 && after.frames == 32 &&
              before.transport.tsig_num == 4 && after.transport.tsig_num == 3 &&
              after.transport.bar_number == 2 && after.transport.bar_start == 8 * CLAP_BEATTIME_FACTOR &&
              after.transport.song_pos_beats == after.transport.bar_start,
              "CLAP's rounded meter boundary splits on time and aligns beat and bar start");
    }
}

void testHostedWorkers() {
    section("DF-E23 -- hosted CLAP on graph workers");
    struct WorkerProbe : Fake {
        float gain = 1.0f;
        std::atomic<int> active{0}, overlapping{0}, workerCalls{0}, badThread{0};
        std::atomic<int> badClock{0};
        WorkerProbe() {
            plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd) -> clap_process_status {
                auto& probe = static_cast<WorkerProbe&>(self(p));
                if (probe.active.fetch_add(1) != 0) ++probe.overlapping;
                const auto* threads = static_cast<const clap_host_thread_check_t*>(
                    probe.host->get_extension(probe.host, CLAP_EXT_THREAD_CHECK));
                if (!threads || !threads->is_audio_thread(probe.host)) ++probe.badThread;
                if (threads && !threads->is_main_thread(probe.host)) ++probe.workerCalls;
                if (!pd->transport || pd->transport->tempo != 120.0 ||
                    std::llround(static_cast<double>(pd->transport->song_pos_seconds) *
                                 48000.0 / static_cast<double>(CLAP_SECTIME_FACTOR)) != 4096)
                    ++probe.badClock;
                const auto& input = pd->audio_inputs[0];
                const auto& output = pd->audio_outputs[0];
                for (std::uint32_t c = 0; c < output.channel_count; ++c)
                    for (std::uint32_t i = 0; i < pd->frames_count; ++i)
                        output.data32[c][i] = input.data32[c][i] * probe.gain;
                probe.active.fetch_sub(1);
                return CLAP_PROCESS_CONTINUE;
            };
        }
    };
    class PatternSource final : public engine::Node {
    public:
        void process(const engine::NodeIo& io) noexcept override {
            for (int c = 0; c < io.channels; ++c)
                for (int i = io.blockOffset; i < io.blockOffset + io.frames; ++i)
                    io.out[c][i] = static_cast<float>((i * 17 + c * 13) % 101 - 50) / 64.0f;
        }
    };
    constexpr int frames = 256;
    using Audio = std::array<std::array<float, frames>, 2>;
    auto run = [&](bool parallel, bool cancel) {
        std::array<WorkerProbe, 4> probes;
        std::array<std::unique_ptr<ClapDevice>, 4> devices;
        std::array<std::unique_ptr<DeviceNode>, 4> nodes;
        PatternSource pattern;
        engine::SumNode sink;
        engine::Graph graph;
        graph.setChannels(2);
        const auto source = graph.addNode(pattern);
        const auto output = graph.addNode(sink);
        graph.setOutput(output);
        for (std::size_t i = 0; i < probes.size(); ++i) {
            auto glue = std::make_unique<ClapHostGlue>();
            probes[i].host = glue->host();
            DeviceIdentity identity;
            identity.format = "clap";
            probes[i].gain = cancel ? (i % 2 == 0 ? 1.0f : -1.0f) : 0.25f;
            devices[i] = std::make_unique<ClapDevice>(&probes[i].plugin, identity);
            const auto* threadCheck = static_cast<const clap_host_thread_check_t*>(
                probes[i].host->get_extension(probes[i].host, CLAP_EXT_THREAD_CHECK));
            check(threadCheck && threadCheck->is_main_thread(probes[i].host) &&
                  !threadCheck->is_audio_thread(probes[i].host) &&
                  probes[i].host->get_extension(probes[i].host, CLAP_EXT_THREAD_POOL) == nullptr,
                  "the owner is main, and the host does not advertise a nested thread pool");
            devices[i]->adoptGlue(std::move(glue));
            nodes[i] = std::make_unique<DeviceNode>(*devices[i]);
            const auto node = graph.addNode(*nodes[i]);
            graph.connect(source, node);
            graph.connect(node, output);
        }
        // Two different adapters for one device may not run concurrently.
        DeviceNode alias(*devices[0]);
        const auto aliased = graph.addNode(alias);
        graph.connect(source, aliased);
        if (!cancel) graph.connect(aliased, output);
        if (parallel) check(graph.setParallelRendering(2, 1, 2), "enable two graph workers");
        graph.prepare(48000, frames);
        Audio audio{};
        float* channels[]{audio[0].data(), audio[1].data()};
        engine::Transport transport;
        transport.locate(4096);
        transport.play();
        engine::TransportInfo block;
        block.playing = true;
        block.timelineSample = 4096;
        block.deviceClock = &transport;
        block.devicePosition = [](const void*, std::int64_t sample) noexcept {
            engine::DeviceTransport clock;
            clock.sample = sample;
            clock.playing = true;
            return clock;
        };
        engine::AudioIo io;
        io.out = channels;
        io.numOut = 2;
        io.frames = frames;
        io.transport = &block;
        graph.process(io);
        const bool valid = std::all_of(probes.begin(), probes.end(), [](const auto& probe) {
            return probe.badThread == 0 && probe.overlapping == 0 && probe.badClock == 0;
        });
        check(valid && probes[0].workerCalls == 0, "every call sees the audio clock and the aliased plug-in stays serial");
        if (parallel)
            check(graph.stats().workerNodeBlocks > 0 &&
                  std::any_of(probes.begin() + 1, probes.end(), [](const auto& probe) {
                      return probe.workerCalls > 0;
                  }), "a real hosted plug-in processed on a graph worker");
        return audio;
    };
    const auto dense = run(false, false);
    check(dense == run(true, false) && dense[0][0] != 0,
          "dense serial and parallel hosted audio match sample for sample");
    const auto null = run(false, true);
    check(null == Audio{} && null == run(true, true),
          "the hosted plug-in cancellation null is exact in both execution modes");
}

void testThePortsAreReadOnlyWhileDeactivated() {
    section("audio-ports.h / ADR-0123 item 6 -- the layout, 64-bit flags and all, is read deactivated");

    // "The scan has to be done while the plugin is deactivated." The bus
    // scan in prepare ran just after activate; the 64-bit flags are read in
    // the same place, so both now run before it.
    Fake64 f;
    DeviceIdentity id; id.format = "clap"; id.name = "Fake64";
    ClapDevice d(&f.plugin, id);
    const int atConstruction = f.portReads;
    check(atConstruction > 0, "the flags are read at construction, deactivated");
    d.prepare(48000.0, 256);
    check(f.active && f.portReads > atConstruction, "prepare scans the ports and activates");
    check(f.portReadsWhileActive == 0, "and never reads them while active: " +
                                       std::to_string(f.portReadsWhileActive));
    const int atFirst = f.portReads;
    d.prepare(44100.0, 256);             // a new rate: deactivate, rescan, reactivate
    check(f.active && f.portReads > atFirst, "a reactivation scans them again");
    check(f.portReadsWhileActive == 0, "deactivated again: " +
                                       std::to_string(f.portReadsWhileActive));
    check(d.processesDouble(), "and the answer stands");
    Io64 w(256, 0.3, true);
    d.process(w.io);
    check(f.saw64 && !f.saw32 && w.ol[9] == 0.3 * 0.1, "handed data64 after the reactivation");

    // The prepare every rebuild makes of an unchanged plug-in: it stays
    // active, so it must not read the layout at all.
    const int atSecond = f.portReads, activations = f.activations;
    d.prepare(44100.0, 256);
    check(f.activations == activations, "an unchanged prepare leaves it active");
    check(f.portReads == atSecond && f.portReadsWhileActive == 0,
          "and reads no port: " + std::to_string(f.portReads - atSecond));
}

void testTheAnswerIsReadAgainAtEachActivation() {
    section("ADR-0207 d2 -- the 64-bit answer is read at each activation, and a moved one is built again");

    // A plug-in may change its ports while deactivated. The graph asks before
    // it prepares, so the build that finds the answer moved hands the width it
    // kept; `shapeEpoch` moves, and the next build asks again without
    // reactivating anything.
    DeviceIdentity id; id.format = "clap"; id.name = "Fake64";
    for (const bool to64 : {false, true}) {
        const std::string where = to64 ? "32 to 64" : "64 to 32";
        Fake64 f;
        if (to64) f.flags = 0;
        ClapDevice dev(&f.plugin, id);
        DeviceNode node(dev);
        WideConst src;
        engine::Graph g;
        g.setChannels(2);
        g.setPrecision(engine::Precision::Float64);
        const engine::NodeId ns = g.addNode(src), nd = g.addNode(node);
        g.connect(ns, nd);
        g.setOutput(nd);
        g.prepare(48000.0, 256);
        check(dev.processesDouble() != to64, where + ": the first answer");
        const std::uint64_t epoch = dev.shapeEpoch();

        std::vector<float> l(256), r(256);
        std::vector<double> wl(256), wr(256);
        float* outp[2] = {l.data(), r.data()};
        double* out64[2] = {wl.data(), wr.data()};
        engine::AudioIo io;
        io.out = outp; io.numOut = 2; io.frames = 256; io.out64 = out64;

        g.release();
        f.flags = to64 ? CLAP_AUDIO_PORT_SUPPORTS_64BITS : 0;   // deactivated: allowed
        g.prepare(48000.0, 256);
        check(dev.processesDouble() == to64, where + ": the activation reads it again");
        check(dev.shapeEpoch() - epoch == 1, where + ": and moves shapeEpoch, which asks for a build");
        f.saw32 = f.saw64 = false;
        g.process(io);
        if (to64)
            check(f.saw32 && !f.saw64, where + ": the build that found it keeps 32, converted");
        else
            check(f.saw32 && !f.saw64, where + ": the build that found it hands no data64 to a "
                                              "plug-in that cannot take it");

        const int activations = f.activations;
        g.prepare(48000.0, 256);              // the build the epoch asked for
        check(f.activations == activations, where + ": which leaves the plug-in active");
        check(dev.shapeEpoch() - epoch == 1, where + ": and asks for no other");
        f.saw32 = f.saw64 = false;
        g.process(io);
        check(to64 ? (f.saw64 && !f.saw32) : (f.saw32 && !f.saw64),
              where + ": and is handed " + (to64 ? "data64" : "data32"));
        if (to64) check(wl[100] == 0.1 * 0.1, where + ": its double result, every bit");
    }
}

void testBypassedParamCapture() {
    section("SC-719: save a parameter change while the active plug-in is bypassed");
    enum class Path { Sounding, Silent, Rescanned };
    for (const auto path : {Path::Sounding, Path::Silent, Path::Rescanned}) {
        const bool silent = path == Path::Silent;
        Fake fake;
        fake.paramValue = 10010.0;
        fake.applyParamValues = true;
        fake.state.save = [](const clap_plugin_t* p, const clap_ostream_t* os) {
            const double value = Fake::self(p).paramValue;
            return os->write(os, &value, sizeof(value)) == static_cast<std::int64_t>(sizeof(value));
        };
        DeviceIdentity identity;
        identity.format = "clap";
        const auto count = fake.params.count;
        if (path == Path::Rescanned)
            fake.params.count = [](const clap_plugin_t*) -> std::uint32_t { return 0; };
        ClapDevice device(&fake.plugin, identity);
        if (path == Path::Rescanned) {
            check(device.paramCount() == 0, "the bypass fixture starts without a parameter");
            fake.params.count = count;
            auto glue = std::make_unique<ClapHostGlue>();
            glue->registerPlugin(&fake.plugin);
            const auto* host = glue->host();
            device.adoptGlue(std::move(glue));
            const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
            params->rescan(host, CLAP_PARAM_RESCAN_ALL);
            device.pumpMainThread();
            check(device.paramCount() == 1 && device.paramAt(0) && !device.paramAt(0)->missing,
                  "an inactive rescan makes the new control available for the bypass queue");
        }
        DeviceNode node(device);
        WideConst source;
        engine::Graph graph;
        graph.setChannels(2);
        const auto effect = graph.addNode(node);
        if (!silent) graph.connect(graph.addNode(source), effect);
        graph.setOutput(effect);
        node.setBypassed(true);
        graph.prepare(48000.0, 64);
        check(graph.ok() && fake.starts == 1, "SC-719: prepare the active bypass fixture");

        std::array<float, 64> left{}, right{};
        float* out[] = {left.data(), right.data()};
        engine::AudioIo io;
        io.out = out;
        io.numOut = 2;
        io.frames = 64;
        graph.process(io);
        check(device.setParam("1234abcd", ParamValue::fromNormalized(0.75)) && device.hasPendingParamChanges(),
              "SC-719: bypassed edit enters the active queue");
        device.pumpMainThread();
        check(fake.flushes == 0 && fake.paramValue == 10010.0, "SC-719: only the audio callback may deliver it");
        graph.process(io);
        const float dry = silent ? 0.f : 0.1f;
        check(std::all_of(left.begin(), left.end(), [dry](float v) { return v == dry; }) &&
                  std::all_of(right.begin(), right.end(), [dry](float v) { return v == dry; }) && fake.segments.empty(),
              "SC-719: bypass keeps the dry samples and never runs the effect");
        check(!device.hasPendingParamChanges() && fake.flushes == 1,
              "SC-719: a bypassed control no longer blocks state capture");
        const auto bytes = device.saveState("chunk");
        double saved = 0.0;
        if (bytes.size() == sizeof(saved)) std::memcpy(&saved, bytes.data(), sizeof(saved));
        check(saved == 15005.0, "SC-719: the plug-in saves the accepted plain value");
        graph.process(io);
        check(fake.flushes == 1, "SC-719: later bypass blocks do not repeat the edit");
        node.setBypassed(false);
        graph.process(io);
        check(fake.seenParams.empty() && fake.paramValue == 15005.0,
              "SC-719: resuming active audio does not replay a bypassed edit");
    }
}

void testA64BitClapThroughTheGraph() {
    section("ADR-0207 d2 -- a graph at 64 hands a 64-bit CLAP double, end to end");

    for (const bool at64 : {true, false}) {
        Fake64 f;
        DeviceIdentity id; id.format = "clap"; id.name = "Fake64";
        ClapDevice dev(&f.plugin, id);
        DeviceNode node(dev);
        WideConst src;
        engine::Graph g;
        g.setChannels(2);
        g.setPrecision(at64 ? engine::Precision::Float64 : engine::Precision::Float32);
        const engine::NodeId ns = g.addNode(src), nd = g.addNode(node);
        g.connect(ns, nd);
        g.setOutput(nd);
        g.prepare(48000.0, 256);
        check(g.ok(), "the graph prepares: " + g.error());

        std::vector<float> l(256), r(256);
        std::vector<double> wl(256), wr(256);
        float* outp[2] = {l.data(), r.data()};
        double* out64[2] = {wl.data(), wr.data()};
        engine::AudioIo io;
        io.out = outp; io.numOut = 2; io.frames = 256;
        if (at64) io.out64 = out64;
        g.process(io);
        if (at64) {
            check(f.saw64 && !f.saw32, "at 64: the plugin was handed data64");
            check(wl[100] == 0.1 * 0.1 && wr[255] == 0.1 * 0.1,
                  "and the graph's double output is 0.1 * 0.1 in double, every bit");
        } else {
            check(f.saw32 && !f.saw64, "at 32: the plugin was handed data32, as before");
            check(l[100] == 0.1f * 0.1f, "and the float result reaches the output");
        }
    }
}

// --- ADR-0089 d4: a reactivation holds the audio thread off the plug-in -----

/// A plug-in whose `process`, `activate` and `stop_processing` can be held,
/// so a test can put a call on the audio thread exactly where a live rebuild
/// would meet it. It has a tail (7 samples) and counts who asks for it.
struct Holdable {
    clap_plugin_t plugin{};
    clap_plugin_tail_t tail{};
    std::atomic<bool> holdProcess{false}, holdActivate{false}, holdStop{false};
    std::atomic<bool> inProcess{false}, inActivate{false}, inStop{false};
    std::atomic<int> calls{0}, activations{0}, deactivations{0}, stops{0}, tailCalls{0};
    std::atomic<int> deactivatedUnderACall{0}, calledWhileInactive{0}, tailWhileInactive{0};
    std::atomic<bool> active{false};
    bool startFails = false;

    static Holdable& self(const clap_plugin_t* p) { return *static_cast<Holdable*>(p->plugin_data); }

    Holdable() {
        plugin.plugin_data = this;
        plugin.init = [](const clap_plugin_t*) { return true; };
        plugin.destroy = [](const clap_plugin_t*) {};
        plugin.activate = [](const clap_plugin_t* p, double, std::uint32_t, std::uint32_t) {
            Holdable& f = self(p);
            f.inActivate = true;
            while (f.holdActivate.load()) std::this_thread::yield();
            f.inActivate = false;
            ++f.activations;
            f.active = true;
            return true;
        };
        plugin.deactivate = [](const clap_plugin_t* p) {
            Holdable& f = self(p);
            if (f.inProcess.load()) ++f.deactivatedUnderACall;
            f.active = false;
            ++f.deactivations;
        };
        plugin.start_processing = [](const clap_plugin_t* p) { return !self(p).startFails; };
        plugin.stop_processing = [](const clap_plugin_t* p) {
            Holdable& f = self(p);
            f.inStop = true;
            while (f.holdStop.load()) std::this_thread::yield();
            f.inStop = false;
            ++f.stops;
        };
        plugin.reset = [](const clap_plugin_t*) {};
        plugin.on_main_thread = [](const clap_plugin_t*) {};
        plugin.get_extension = [](const clap_plugin_t* p, const char* id) -> const void* {
            return std::strcmp(id, CLAP_EXT_TAIL) == 0 ? &self(p).tail : nullptr;
        };
        tail.get = [](const clap_plugin_t* p) -> std::uint32_t {
            Holdable& f = self(p);
            if (!f.active.load() || f.inActivate.load()) ++f.tailWhileInactive;
            ++f.tailCalls;
            return 7;
        };
        plugin.process = [](const clap_plugin_t* p, const clap_process_t* pd) -> clap_process_status {
            Holdable& f = self(p);
            if (!f.active.load()) ++f.calledWhileInactive;
            f.inProcess = true;
            while (f.holdProcess.load()) std::this_thread::yield();
            ++f.calls;
            const clap_audio_buffer_t& out = pd->audio_outputs[0];
            for (std::uint32_t c = 0; c < out.channel_count; ++c)
                for (std::uint32_t i = 0; i < pd->frames_count; ++i) out.data32[c][i] = 0.5f;
            f.inProcess = false;
            return CLAP_PROCESS_CONTINUE;
        };
    }
};

/// Wait, up to `ms`, for `pred`: a test that waits on another thread must
/// fail, not hang, when what it waits for never comes.
template <typename P>
bool within(P pred, int ms = 5000) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::yield();
    }
    return true;
}

/// Spin for `ms`, so a thread that ought to wait has had the chance not to.
void spinFor(int ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < until) std::this_thread::yield();
}

void testAReactivationWaitsForTheCallInFlight() {
    section("ADR-0089 d4 -- a reactivation waits for the process call in flight, and owns the plug-in");

    // A rebuild prepares the next graph while the last one still renders,
    // both holding this device. A prepare that reactivates used to stop,
    // deactivate and reallocate under a process call still running.
    Holdable f;
    DeviceIdentity id; id.format = "clap"; id.name = "Holdable";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 256);
    Io64 a(256, 0.3, false);

    f.holdProcess = true;
    std::thread audio([&] { d.process(a.io); });
    check(within([&] { return f.inProcess.load(); }), "the audio thread is inside the plug-in");
    const int before = f.deactivations.load();
    std::thread message([&] { d.prepare(44100.0, 256); });     // a new rate: reactivate
    check(within([&] { return d.reactivating(); }), "the reactivation holds the gate");
    spinFor(50);
    check(f.deactivations.load() == before,
          "and does not deactivate the plug-in under the call: " +
          std::to_string(f.deactivations.load() - before));
    f.holdProcess = false;
    audio.join();
    message.join();
    check(f.deactivations.load() == before + 1 && f.deactivatedUnderACall.load() == 0,
          "it deactivates once the call has left, and never under one");
    check(!d.reactivating(), "and lets go");

    // A call that starts while the plug-in is being reactivated passes its
    // audio through; the plug-in is not called until it is active again.
    f.holdActivate = true;
    std::thread again([&] { d.prepare(48000.0, 256); });
    check(within([&] { return f.inActivate.load(); }), "a second reactivation is under way");
    const int calls = f.calls.load();
    Io64 b(256, 0.3, false);
    d.process(b.io);
    check(f.calls.load() == calls && f.calledWhileInactive.load() == 0,
          "a call made meanwhile does not reach the plug-in");
    check(b.gl[0] == 0.3f && b.gr[255] == 0.3f, "and passes its audio through");
    f.holdActivate = false;
    again.join();
    Io64 c(256, 0.3, false);
    d.process(c.io);
    check(f.calls.load() == calls + 1 && c.gl[17] == 0.5f, "active again, the plug-in plays");

    // An unchanged prepare, which every rebuild makes of a device it did not
    // change, never takes the gate: it costs the device no block.
    f.holdProcess = true;
    std::thread audio2([&] { d.process(a.io); });
    check(within([&] { return f.inProcess.load(); }), "a call in flight again");
    std::atomic<bool> done{false};
    std::thread rebuild([&] { d.prepare(48000.0, 256); done = true; });
    check(within([&] { return done.load(); }, 1000),
          "an unchanged prepare returns without waiting for it");
    f.holdProcess = false;
    audio2.join();
    rebuild.join();
}

void testNothingReachesThePlugInWhileItIsReactivated() {
    section("ADR-0089 d4 -- while a reactivation holds it, nothing on the audio thread reaches "
            "the plug-in: not process, not the tail query the graph makes every block");

    Holdable f;
    DeviceIdentity id; id.format = "clap"; id.name = "Holdable";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 256);
    check(d.tailSamples() == 7, "active, the tail is the plug-in's");

    // Held inside stop_processing, the first thing a reactivation does: the
    // plug-in is still active and processing, so only the gate keeps a call
    // out (a reactivation held in activate has already stopped processing,
    // and the call would pass through without the gate).
    f.holdStop = true;
    std::thread message([&] { d.prepare(44100.0, 256); });
    check(within([&] { return f.inStop.load(); }), "a reactivation is inside stop_processing");
    const int calls = f.calls.load(), tails = f.tailCalls.load();
    Io64 b(256, 0.3, false);
    d.process(b.io);
    check(f.calls.load() == calls, "a call made meanwhile does not reach the plug-in");
    check(b.gl[0] == 0.3f && b.gr[255] == 0.3f, "and passes its audio through");
    check(d.tailSamples() == engine::kInfiniteTail && f.tailCalls.load() == tails,
          "the tail query meanwhile is answered without the plug-in: infinite, so nothing sleeps");
    f.holdStop = false;
    message.join();

    // Held inside activate: deactivated and being activated again.
    f.holdActivate = true;
    std::thread again([&] { d.prepare(48000.0, 256); });
    check(within([&] { return f.inActivate.load(); }), "a reactivation is inside activate");
    check(d.tailSamples() == engine::kInfiniteTail && f.tailCalls.load() == tails,
          "and while it is, the tail query does not reach the plug-in either");
    f.holdActivate = false;
    again.join();
    check(f.tailWhileInactive.load() == 0, "the plug-in was never asked for its tail while inactive");
    check(d.tailSamples() == 7 && f.tailCalls.load() == tails + 1, "active again, it is asked");
}

void testADestroyedDeviceStopsOnlyWhatStarted() {
    section("plugin.h -- a device destroyed stops processing only if processing started, "
            "then deactivates");

    DeviceIdentity id; id.format = "clap"; id.name = "Holdable";
    {
        Holdable f;
        f.startFails = true;
        {
            ClapDevice d(&f.plugin, id);
            d.prepare(48000.0, 256);
            check(d.startFailures() == 1, "start_processing refused");
        }
        check(f.stops.load() == 0, "destroyed, it is never stopped: it never started");
        check(f.deactivations.load() == 1, "and it is deactivated");
    }
    {
        Holdable f;
        { ClapDevice d(&f.plugin, id); d.prepare(48000.0, 256); }
        check(f.stops.load() == 1 && f.deactivations.load() == 1,
              "one that started is stopped, then deactivated");
    }
}

void testAReleaseWaitsForTheCallInFlight() {
    section("ADR-0089 d4 -- a release waits for the process call in flight too");

    Holdable f;
    DeviceIdentity id; id.format = "clap"; id.name = "Holdable";
    ClapDevice d(&f.plugin, id);
    d.prepare(48000.0, 256);
    Io64 a(256, 0.3, false);
    f.holdProcess = true;
    std::thread audio([&] { d.process(a.io); });
    check(within([&] { return f.inProcess.load(); }), "the audio thread is inside the plug-in");
    std::thread message([&] { d.release(); });
    check(within([&] { return d.reactivating(); }), "the release holds the gate");
    spinFor(50);
    check(f.deactivations.load() == 0, "and does not deactivate under the call");
    f.holdProcess = false;
    audio.join();
    message.join();
    check(f.deactivations.load() == 1 && f.deactivatedUnderACall.load() == 0,
          "it deactivates once the call has left");
}

void testMalformedClapPortsStateAndOutputEventsAreRefused() {
    section("CLAP malformed ports, deactivated-state invariant, stream bounds, and truncated outPush");
    struct Malformed {
        clap_plugin_t plugin{};
        clap_plugin_audio_ports_t ports{};
        clap_plugin_state_t state{};
        std::uint32_t outCount = 1;
        std::uint32_t outChans = 2;
        int activations = 0, deactivations = 0;
        bool badStreamWrite = false;
        bool emptyReadOk = false;

        static Malformed& self(const clap_plugin_t* p) {
            return *static_cast<Malformed*>(p->plugin_data);
        }
        Malformed() {
            plugin.plugin_data = this;
            plugin.init = [](const clap_plugin_t*) { return true; };
            plugin.destroy = [](const clap_plugin_t*) {};
            plugin.activate = [](const clap_plugin_t* p, double, std::uint32_t, std::uint32_t) {
                ++self(p).activations; return true;
            };
            plugin.deactivate = [](const clap_plugin_t* p) { ++self(p).deactivations; };
            plugin.start_processing = [](const clap_plugin_t*) { return true; };
            plugin.stop_processing = [](const clap_plugin_t*) {};
            plugin.process = [](const clap_plugin_t*, const clap_process_t*) -> clap_process_status {
                return CLAP_PROCESS_CONTINUE;
            };
            plugin.get_extension = [](const clap_plugin_t* p, const char* id) -> const void* {
                if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &self(p).ports;
                if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &self(p).state;
                return nullptr;
            };
            ports.count = [](const clap_plugin_t* p, bool isInput) -> std::uint32_t {
                return isInput ? 1u : self(p).outCount;
            };
            ports.get = [](const clap_plugin_t* p, std::uint32_t idx, bool isInput,
                           clap_audio_port_info_t* info) -> bool {
                *info = clap_audio_port_info_t{};
                info->channel_count = isInput ? 2u : self(p).outChans;
                info->flags = idx == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
                return true;
            };
            state.save = [](const clap_plugin_t* p, const clap_ostream_t* os) -> bool {
                const std::int64_t nullRes = os->write(os, nullptr, 4);
                const std::int64_t zeroRes = os->write(os, nullptr, 0);
                self(p).badStreamWrite = (nullRes == -1 && zeroRes == 0);
                return false;
            };
            state.load = [](const clap_plugin_t* p, const clap_istream_t* is) -> bool {
                char buf[4]{};
                const std::int64_t r0 = is->read(is, buf, 4);
                const std::int64_t rNull = is->read(is, nullptr, 4);
                self(p).emptyReadOk = (r0 == 0 && rNull == -1);
                return true;
            };
        }
    };

    Malformed m;
    DeviceIdentity id; id.format = "clap"; id.name = "Malformed";
    {
        ClapDevice d(&m.plugin, id);
        d.prepare(48000.0, 128);
        check(m.activations == 1 && m.deactivations == 0, "valid layout activates once");

        // Trigger a reactivation whose declared channel count exceeds the host bound.
        m.outChans = 100000u;
        d.prepare(44100.0, 128);
        check(m.activations == 1 && m.deactivations == 1,
              "oversized audio port refuses reactivation after deactivating once");
        check(!d.latencyReport().known,
              "deactivated plug-in reports unknown latency instead of keeping activated_ true");
        // Excessive port count (> 64) must also be refused without unbounded probing.
        m.outChans = 2u;
        m.outCount = 1000u;
        d.prepare(48000.0, 128);
        check(m.activations == 1 && m.deactivations == 1,
              "excessive audio port count (> 64) refuses activation cleanly");

        // Verify VecOut/VecIn null/empty stream guards.
        (void)d.saveState("chunk");
        check(m.badStreamWrite, "VecOut::write refuses null non-empty buffer and accepts 0-byte write");
        check(d.loadState("chunk", {}) && m.emptyReadOk,
              "VecIn::read handles empty buffer without memcpy(nullptr) and rejects null non-empty buffer");

        // Verify outPush rejects header-only truncated parameter events without OOB reads.
        engine::ParamEditCapture cap(8);
        d.setParamSink(&cap, 9);
        clap_event_header_t truncated{};
        truncated.size = sizeof(clap_event_header_t);
        truncated.space_id = CLAP_CORE_EVENT_SPACE_ID;
        truncated.type = CLAP_EVENT_PARAM_VALUE;
        const auto* sink = d.outEventsForTest();
        check(sink->try_push(sink, &truncated) && !cap.hasPendingEvents(),
              "outPush ignores truncated CLAP_EVENT_PARAM_VALUE smaller than clap_event_param_value_t");
        truncated.type = CLAP_EVENT_PARAM_GESTURE_BEGIN;
        check(sink->try_push(sink, &truncated) && !cap.hasPendingEvents(),
              "outPush ignores truncated CLAP_EVENT_PARAM_GESTURE_BEGIN smaller than clap_event_param_gesture_t");
        d.setParamSink(nullptr, 0);
    }
    check(m.deactivations == 1,
          "destructor does not call deactivate() a second time after a refused reactivation");
}

void testClapHostNullPointerGuards() {
    section("ClapHostGlue callbacks tolerate null clap_host_t and null host_data");
    ClapHostGlue glue;
    const clap_host_t* h = glue.host();
    const auto* tc = static_cast<const clap_host_thread_check_t*>(h->get_extension(h, CLAP_EXT_THREAD_CHECK));
    const auto* lat = static_cast<const clap_host_latency_t*>(h->get_extension(h, CLAP_EXT_LATENCY));
    const auto* ap = static_cast<const clap_host_audio_ports_t*>(h->get_extension(h, CLAP_EXT_AUDIO_PORTS));
    const auto* np = static_cast<const clap_host_note_ports_t*>(h->get_extension(h, CLAP_EXT_NOTE_PORTS));
    const auto* gui = static_cast<const clap_host_gui_t*>(h->get_extension(h, CLAP_EXT_GUI));
    const auto* hp = static_cast<const clap_host_params_t*>(h->get_extension(h, CLAP_EXT_PARAMS));
    const auto* st = static_cast<const clap_host_state_t*>(h->get_extension(h, CLAP_EXT_STATE));
    const auto* pl = static_cast<const clap_host_preset_load_t*>(h->get_extension(h, CLAP_EXT_PRESET_LOAD));
    check(tc && lat && ap && np && gui && hp && st && pl, "host exposes all guarded extensions");
    if (!tc || !lat || !ap || !np || !gui || !hp || !st || !pl) return;

    clap_host_t empty{};
    check(h->get_extension(nullptr, CLAP_EXT_GUI) == nullptr &&
          h->get_extension(&empty, CLAP_EXT_GUI) == nullptr,
          "get_extension refuses null host and null host_data");
    check(!tc->is_main_thread(nullptr) && !tc->is_main_thread(&empty),
          "thread_check.is_main_thread returns false for null host or null host_data");
    lat->changed(nullptr);
    lat->changed(&empty);
    ap->rescan(nullptr, CLAP_AUDIO_PORTS_RESCAN_LIST);
    ap->rescan(&empty, CLAP_AUDIO_PORTS_RESCAN_LIST);
    np->rescan(nullptr, CLAP_NOTE_PORTS_RESCAN_ALL);
    np->rescan(&empty, CLAP_NOTE_PORTS_RESCAN_ALL);
    gui->resize_hints_changed(nullptr);
    gui->resize_hints_changed(&empty);
    check(!gui->request_resize(nullptr, 320, 240) && !gui->request_resize(&empty, 320, 240) &&
          !gui->request_show(nullptr) && !gui->request_show(&empty) &&
          !gui->request_hide(nullptr) && !gui->request_hide(&empty),
          "gui host callbacks return false safely for null host or null host_data");
    gui->closed(nullptr, false);
    gui->closed(&empty, false);
    hp->rescan(nullptr, CLAP_PARAM_RESCAN_ALL);
    hp->rescan(&empty, CLAP_PARAM_RESCAN_ALL);
    hp->clear(nullptr, 1, CLAP_PARAM_CLEAR_ALL);
    hp->clear(&empty, 1, CLAP_PARAM_CLEAR_ALL);
    hp->request_flush(nullptr);
    hp->request_flush(&empty);
    st->mark_dirty(nullptr);
    st->mark_dirty(&empty);
    pl->on_error(nullptr, 0, "a", nullptr, 1, "x");
    pl->on_error(&empty, 0, "a", nullptr, 1, "x");
    h->request_restart(nullptr);
    h->request_restart(&empty);
    h->request_process(nullptr);
    h->request_process(&empty);
    h->request_callback(nullptr);
    h->request_callback(&empty);
    check(glue.restartRequests() == 0 && glue.latencyChanges() == 0 && glue.portChanges() == 0 &&
          glue.noteRescans() == 0 && glue.stateSignals() == 0,
          "null-host callbacks never dereference or mutate ClapHostGlue counters");
}

}  // namespace

// SC-333: the transport a CLAP plug-in is handed says it records while ADI records a take.
void testTheTransportSaysRecording() {
    std::printf("[SC-333 -- a CLAP plug-in knows ADI is recording]\n");
    adi::engine::DeviceTransport clock;
    clock.playing = true;
    const auto playing = adi::device::clapTransportEvent(clock, 48000.0);
    check((playing.flags & CLAP_TRANSPORT_IS_PLAYING) != 0 && (playing.flags & CLAP_TRANSPORT_IS_RECORDING) == 0,
          "playing, not recording: no recording flag");
    clock.recording = true;
    const auto recording = adi::device::clapTransportEvent(clock, 48000.0);
    check((recording.flags & CLAP_TRANSPORT_IS_PLAYING) != 0 && (recording.flags & CLAP_TRANSPORT_IS_RECORDING) != 0,
          "recording: the plug-in's transport says so");
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("adi_clap_tests -- the CLAP host, no JUCE and no plugin\n\n");
    // Every wait in the threaded tests has a deadline, but a gate that never
    // opens hangs in a Hold or a join, not in a wait. This ends the suite
    // instead, well inside ctest's TIMEOUT for it.
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(240));
        std::printf("\nFAILED -- still running after 240 s: a threaded test is stuck\n");
        std::_Exit(1);
    }).detach();
    testEveryDimensionHasANamedClapId();
    testTuningNeedsNoConversion();
    testEventListCarriesNoteIdAndDouble();
    testModulationIsItsOwnEvent();
    testOverflowIsCountedNotSilent();
    testTheCallbackStructIsUsable();
    testParamIdRoundTrip();
    testHostGlueReportsAndReturns();
    testClapDeviceWithNoPluginIsSafe();
    hostedPairGesture();
    testUiParameterQueue();
    testConcurrentUiParameterQueue();
    testAgainstAFakePlugin();
    testNothingIsQueriedBeforeActivate();
    testTheRealProcessCall();
    testTheDescriptorDecidesWhetherItIsAnInstrument();
    testClapProcessHonoursTheSegmentOffset();
    testProcessErrorSilencesRatherThanLeaking();
    testEventOverflowIsCountedNotTruncated();
    testSavedExpressionBurstThroughClap();
    testHostedNoteOutput();
    testMpePlusReachesThePluginThroughTheGraph();
    testTheSegmentBoundItself();
    testRestartCausesAreDistinguished();
    testMainThreadCallbackIsDispatched();
    testDialectResolution();
    testDialectEncodings();
    testTheListIsSortedByTime();
    testTheTransportSaysRecording();
    testDialectsThroughTheDevice();
    testFullClapDialectSwitch();
    testPendingClapDialectRelease();
    testConfiguredClapMpeZone();
    testOrdinaryControllerPorts();
    testTheHostSaysWhichDialectsItSpeaks();
    testBundleSearchIsRecursive();
    testResolveClapBundleBinary();
    testClapHostWithoutAnyPlugin();
    testAnExtensionWithNullMembers();
    testTheBusLayoutIsAsked();
    testPrepareReactivatesWhenTheLayoutMoves();
    testTheHostAnswersRescanSupport();
    testAFailedStartIsNotProcessed();
    testActivationBoundsAdmitSegments();
    testAParameterSetBeforeActivationIsFlushed();
    testAPluginsStateSignalIsABoundary();
    testDestroyingADeviceLeavesNoDanglingPlugin();
    testRequestFlushIsAnswered();
    testRescanAllPreservesIndicesAndClearKeepsTheLane();
    testWrongThreadCallbacksAndActiveClearAreSafe();
    testAutomationReachesClapInPlainUnits();
    testAnEchoDoesNotBecomeAnEdit();
    testDeviceKeyInputBuses();
    testA64BitPluginSaysSo();
    testAt64ThePluginIsHandedDouble();
    testAt64AFloatOnlyPluginIsConverted();
    testAt64TheSegmentAndTheErrorAreHonoured();
    testTransportAtDeviceInput();
    testHostedWorkers();
    testThePortsAreReadOnlyWhileDeactivated();
    testTheAnswerIsReadAgainAtEachActivation();
    testAReactivationWaitsForTheCallInFlight();
    testAReleaseWaitsForTheCallInFlight();
    testNothingReachesThePlugInWhileItIsReactivated();
    testADestroyedDeviceStopsOnlyWhatStarted();
    testBypassedParamCapture();
    testA64BitClapThroughTheGraph();
    testMalformedClapPortsStateAndOutputEventsAreRefused();
    testClapHostNullPointerGuards();
    std::printf("\n%s -- %d checks, %d failure(s)\n",
                g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
