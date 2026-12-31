// SPDX-License-Identifier: GPL-3.0-or-later
//
// ADR-0165: a plug-in's parameters follow their automation lanes. The engine
// side, proved on the audio thread: the events, where they land, what they
// carry, and that the callback that makes them never allocates, never touches a
// file and survives a graph republished under it.
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/blob.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/engine/param_automation.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "juce/builtin_values.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace adi;
using namespace adi::engine;

namespace {
std::atomic<unsigned> g_allocations{0};
}
// Every allocation made on an audio thread is counted: the callback must make none.
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if (audio::onAudioThread) ++g_allocations;
}

namespace {

int g_checks = 0, g_failures = 0;
void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
void section(const char* s) { std::printf("[%s]\n", s); }

struct Pt {
    std::int64_t sample;   // at the lane's own rate, converted to ns exactly below
    double value;
    std::uint8_t curve = 1;
};

std::vector<std::byte> aaut(const std::vector<Pt>& pts, double rate) {
    std::vector<AutomationPoint> recs;
    for (std::size_t i = 0; i < pts.size(); ++i) {
        AutomationPoint a{};
        a.time = static_cast<std::int64_t>(std::llround(static_cast<double>(pts[i].sample) * 1e9 / rate));
        a.value = pts[i].value;
        a.curve = pts[i].curve;
        a.point_id = i + 1;
        recs.push_back(a);
    }
    return writeStream<AutomationPoint>(FourCC::Automation, recs, 1,
                                        StreamFlags::SortedByTime | StreamFlags::TimeIsNanos);
}

rows::Model laneModel(const std::vector<Pt>& pts, double rate, const char* param = "7",
                      const char* domain = "normalized") {
    rows::Model m;
    rows::AutomationLane l;
    l.id = 1;
    l.ownerKind = "device";
    l.ownerId = 1;
    l.paramRef = param;
    l.timeBase = 1;
    l.valueDomain = domain;
    m.automationLanes.push_back(l);
    rows::AutomationData d;
    d.laneId = 1;
    d.blob = aaut(pts, rate);
    m.automationData.push_back(d);
    return m;
}

/// One emitter over one program, with the transport it reads.
struct Emitter {
    Transport transport;
    std::shared_ptr<const AutomationProgram> program;
    std::shared_ptr<DeviceAutomationBinding> binding;
    DeviceAutomation* device = nullptr;
    std::vector<Event> store;
    EventList list;
    Emitter(const rows::Model& m, double rate, std::int32_t capacity = 8192)
        : program(compileAutomation(m, rate)), store(static_cast<std::size_t>(capacity)),
          list(store.data(), capacity) {
        binding = bindDeviceAutomation(program, {}, transport, rate);
        const auto it = binding->byDevice.find(1);
        device = it == binding->byDevice.end() ? nullptr : it->second.get();
        transport.play();
    }
    /// One block, emitted as the audio thread would. Returns its events.
    std::vector<Event> block(std::int32_t frames, std::int32_t arrival = 0) {
        list.clear();
        {
            audio::CallbackScope scope;
            if (device) device->emitAtInput(list, frames, arrival);
        }
        std::vector<Event> out(list.begin(), list.end());
        transport.advance(frames);
        return out;
    }
    [[nodiscard]] const AutomationLaneProgram& lane() const { return *program->lane(1); }
};

// ---------------------------------------------------------------------------

void testGridAndValues() {
    section("ADR-0165 d1 -- events on ADR-0054's grid, each value the lane's at that sample, exactly");
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0, 768000.0}) {
        const auto second = static_cast<std::int64_t>(rate);
        Emitter e(laneModel({{0, 0.0}, {second, 1.0}}, rate), rate);
        const std::int32_t interval = automationInterval(rate);
        check(e.device != nullptr && e.device->interval() == static_cast<std::int32_t>(std::lround(rate / 500)),
              "one event per sessionRate/500 samples at most, at " + std::to_string(static_cast<int>(rate)));
        bool exact = true, onGrid = true, rising = true;
        double prev = -1.0;
        std::int64_t at = 0;
        for (int b = 0; b < 4; ++b) {
            for (const Event& ev : e.block(4096)) {
                exact = exact && ev.type == EventType::ParamValue && ev.paramId == 7 &&
                        ev.value == std::clamp(valueAt(e.lane(), at + ev.frame), 0.0, 1.0);
                onGrid = onGrid && (ev.frame == 0 || ev.frame % interval == 0);
                rising = rising && ev.value > prev;
                prev = ev.value;
            }
            at += 4096;
        }
        check(exact, "every event carries the lane's value at its own sample, bit for bit (" +
                         std::to_string(static_cast<int>(rate)) + " Hz)");
        check(onGrid, "and sits at a block's start or on the grid");
        check(rising, "a rising ramp sends rising values, none repeated");
    }
}

void testStepsLandWhereDrawn() {
    section("ADR-0165 d1 -- a step lands on its own sample, not the next grid line");
    Emitter e(laneModel({{0, 0.2, 0}, {1000, 0.8, 0}}, 48000.0), 48000.0);
    const std::vector<Event> ev = e.block(4096);
    check(ev.size() == 2, "a held lane with one step sends two events in the block: got " + std::to_string(ev.size()));
    check(ev.size() == 2 && ev[0].frame == 0 && ev[0].value == 0.2, "the value at the block's start");
    check(ev.size() == 2 && ev[1].frame == 1000 && ev[1].value == 0.8,
          "and the step at sample 1000 exactly, between grid lines 960 and 1056");
    check(e.block(4096).empty(), "after it, a held value sends nothing");
}

void testFlatAndParked() {
    section("ADR-0165 d1-d2 -- a flat lane sends once; a parked playhead is one position");
    Emitter flat(laneModel({{0, 0.5}}, 48000.0), 48000.0);
    std::size_t total = 0;
    for (int b = 0; b < 50; ++b) total += flat.block(512).size();
    check(total == 1, "fifty blocks of a flat lane: one event, the chase: got " + std::to_string(total));

    Emitter parked(laneModel({{0, 0.0}, {48000, 1.0}}, 48000.0), 48000.0);
    parked.transport.play(false);
    parked.transport.locate(24000);
    const auto first = parked.block(512);
    check(first.size() == 1 && first[0].frame == 0 && first[0].value == valueAt(parked.lane(), 24000),
          "parked at 0.5 s: one event, the value at the playhead");
    check(parked.block(512).empty() && parked.block(4096).empty(), "and nothing more while it stays there");
    parked.transport.locate(36000);
    const auto moved = parked.block(512);
    check(moved.size() == 1 && moved[0].value == valueAt(parked.lane(), 36000),
          "a locate while parked chases: one event with the new position's value");
}

void testLoopWrapChases() {
    section("ADR-0165 d2 -- a loop wrap inside a block re-sends the value at the loop's start");
    Emitter e(laneModel({{0, 0.0}, {1000, 1.0}}, 48000.0), 48000.0);
    e.transport.loop(0, 1000);
    e.transport.locate(900);
    const std::vector<Event> ev = e.block(256);
    bool wrapped = false;
    for (const Event& x : ev)
        if (x.frame == 100 && x.value == valueAt(e.lane(), 0)) wrapped = true;
    check(wrapped, "at frame 100, where the loop wraps, the lane's value at sample 0");
    check(!ev.empty() && ev.front().frame == 0 && ev.front().value == valueAt(e.lane(), 900),
          "and the block still starts with the value at 900");
}

void testCompensatedInputClock() {
    section("DF-E21 -- addressed automation uses the device's input clock");
    Emitter e(laneModel({{0, 0.2, 0}, {500, 0.8, 0}}, 48000.0), 48000.0);
    e.transport.loop(0, 1536);
    e.transport.locate(1400);
    const auto first = e.block(512, 1024);
    check(first.size() == 2 && first[0].frame == 0 && first[0].value == 0.2 &&
              first[1].frame == 124 && first[1].value == 0.8,
          "one automation step follows the delayed samples and ignores the global wrap");
    const auto next = e.block(1024, 1024);
    check(next.size() == 1 && next[0].frame == 648 && next[0].value == 0.2,
          "the next callback chases at the receiving device's own wrap");

    // SC-685: when Loop turns off just after the playhead wraps, a delayed device's automation
    // block still splits at the prior loop end rather than running past it.
    Emitter off(laneModel({{0, 0.2, 0}, {500, 0.8, 0}}, 48000.0), 48000.0);
    off.transport.loop(0, 1536);
    off.transport.locate(1400);
    const auto beforeOff = off.block(512, 1024);
    check(beforeOff.size() == 2 && beforeOff[1].value == 0.8,
          "SC-685: delayed automation advances past 500 before Loop turns off");
    off.transport.editLoop(0, 1536, false);
    const auto afterOff = off.block(1024, 1024);
    check(afterOff.size() == 1 && afterOff[0].frame == 648 && afterOff[0].value == 0.2,
          "SC-685: turning Loop off just after a wrap still splits delayed device automation at the prior loop end");
}

void testFullListAndAudit() {
    section("ADR-0165 d4 -- a full list refuses and counts; nothing on the path allocates");
    Emitter e(laneModel({{0, 0.0}, {48000, 1.0}}, 48000.0), 48000.0, 4);
    const auto ev = e.block(4096);
    check(ev.size() == 4 && e.device->dropped() > 0,
          "four fit, the rest are refused and counted: dropped " + std::to_string(e.device->dropped()));
    check(ev.size() == 4 && ev[0].frame == 0 && ev[3].frame == 3 * e.device->interval(),
          "and what fits is the earliest, in time order");
    const auto next = e.block(4096);
    check(!next.empty() && next[0].frame == 0 && next[0].value == valueAt(e.lane(), 4096),
          "the next block starts afresh, with its own start value");

    // A flat lane speaks once; if the list is full at that moment, the value
    // must not be lost for ever by being remembered as sent.
    Emitter flat(laneModel({{0, 0.5}}, 48000.0), 48000.0, 4);
    flat.list.clear();
    for (int i = 0; i < 4; ++i) {
        Event f;
        f.type = EventType::ParamValue;
        f.paramId = 99;
        flat.list.push(f);
    }
    {
        audio::CallbackScope scope;
        flat.device->emit(flat.list, 512);
    }
    flat.transport.advance(512);
    check(flat.device->dropped() == 6,
          "a flat lane refused by a full list is offered again at every grid line of the block: "
          "0, 96 ... 480, six refusals, each counted");
    const auto retry = flat.block(512);
    check(retry.size() == 1 && retry[0].value == 0.5,
          "and sent in the next block: a refused event is never remembered as sent");

    g_allocations = 0;
    Emitter big(laneModel({{0, 0.0}, {480000, 1.0}}, 48000.0), 48000.0);
    big.transport.loop(0, 30000);
    for (int b = 0; b < 200; ++b) big.block(b % 3 == 0 ? 4096 : 257);
    check(g_allocations.load() == 0, "200 blocks, looping, at two sizes: no allocation on the audio thread");
}

void testDeterministic() {
    section("ADR-0165 -- the same program, the same events, byte for byte");
    const auto m = laneModel({{0, 0.1}, {3000, 0.9, 0}, {9000, 0.3}, {20000, 0.6}}, 48000.0);
    Emitter a(m, 48000.0), b(m, 48000.0);
    bool same = true;
    for (int i = 0; i < 12; ++i) {
        const auto x = a.block(1024), y = b.block(1024);
        same = same && x.size() == y.size();
        for (std::size_t k = 0; same && k < x.size(); ++k)
            same = x[k].frame == y[k].frame && x[k].value == y[k].value && x[k].paramId == y[k].paramId;
    }
    check(same, "two emitters over one program agree on every frame and value");
}

void testBinding() {
    section("ADR-0165 d3 -- what is refused, named");
    {
        Transport t;
        const auto p = compileAutomation(laneModel({{0, 0.5}}, 48000.0, "7", "real"), 48000.0);
        const auto b = bindDeviceAutomation(p, {}, t, 48000.0);
        check(b->byDevice.empty() && !b->problems.empty() &&
                  b->problems[0].find("must be normalized") != std::string::npos,
              "a real-valued device lane is not played: the plug-in's mapping is the host's");
    }
    {
        Transport t;
        const auto p = compileAutomation(laneModel({{0, 0.5}}, 48000.0, "cutoff"), 48000.0);
        const auto b = bindDeviceAutomation(p, {}, t, 48000.0);
        check(b->byDevice.empty() && !b->problems.empty() &&
                  b->problems[0].find("is not a plug-in parameter id") != std::string::npos,
              "a param_ref that is not a numeric id is named");
    }
    {
        Transport t;
        const auto p = compileAutomation(laneModel({{0, 0.5}}, 48000.0), 48000.0);
        const auto b = bindDeviceAutomation(p, {1}, t, 48000.0);
        check(b->byDevice.empty() && b->laneFor.count({1, "7"}) == 1,
              "an overridden lane is known, so an edit can be matched, and not bound");
    }
    {
        // DF-E53: laneFor is keyed on the parsed canonical id so "001" is found by "1".
        for (const char* legacy : {"001", "00000000001"}) {
            Transport t;
            const auto p = compileAutomation(laneModel({{0, 0.5}}, 48000.0, legacy), 48000.0);
            const auto b = bindDeviceAutomation(p, {}, t, 48000.0);
            check(b->problems.empty() && b->byDevice.count(1) == 1 && b->byDevice.at(1)->laneCount() == 1,
                  std::string("a legacy non-canonical '") + legacy + "' lane still binds");
            check(b->laneFor.count({1, "1"}) == 1 && b->laneFor.at({1, "1"}) == 1 &&
                      b->laneFor.count({1, legacy}) == 0,
                  std::string("laneFor keys a legacy '") + legacy + "' lane under canonical '1'");
        }
    }
    {
        // DF-E53: two lanes "001" and "1" collide on the same parsed parameter id.
        for (const bool leadingFirst : {true, false}) {
            rows::Model m;
            for (int idx = 0; idx < 2; ++idx) {
                rows::AutomationLane l;
                l.id = idx + 1;
                l.ownerKind = "device";
                l.ownerId = 1;
                l.paramRef = (idx == 0) == leadingFirst ? "001" : "1";
                l.timeBase = 1;
                l.valueDomain = "normalized";
                m.automationLanes.push_back(l);
                rows::AutomationData d;
                d.laneId = l.id;
                d.blob = aaut({{0, idx == 0 ? 0.2 : 0.8}}, 48000.0);
                m.automationData.push_back(d);
            }
            Transport t;
            const auto p = compileAutomation(m, 48000.0);
            const auto b = bindDeviceAutomation(p, {}, t, 48000.0);
            check(b->byDevice.count(1) == 1 && b->byDevice.at(1)->laneCount() == 1,
                  "two lanes ('001' and '1') bind only once, never fighting");
            check(b->laneFor.size() == 1 && b->laneFor.count({1, "1"}) == 1 && b->laneFor.at({1, "1"}) == 1,
                  "laneFor retains the first lane under canonical '1'");
            check(b->problems.size() == 1 &&
                      b->problems[0].find("automation_lanes#2: a second lane") != std::string::npos,
                  "and the second lane is reported in problems");
        }
    }
}

// --- through the graph ------------------------------------------------------

/// A device that records every ParamValue it is handed, with the segment it
/// arrived in, and passes audio through.
struct Recorder final : device::DeviceInstance {
    struct Seen {
        std::int64_t sample;
        std::int32_t frame;
        std::int32_t segmentStart;
        std::uint32_t paramId;
        double value;
    };
    device::DeviceIdentity id;
    std::vector<Seen> seen;   // reserved before any render
    std::vector<device::ParamDescriptor> declared;
    std::int64_t clock = 0;
    double gain = 1.0;
    int calls = 0;
    std::int32_t latency = 0;   // a delay it reports, as a look-ahead plug-in does
    bool position = false;      // told the song position, as every hosted plug-in is
    const device::DeviceIdentity& identity() const noexcept override { return id; }
    std::int32_t latencySamples() const noexcept override { return latency; }
    bool wantsDeviceTransport() const noexcept override { return position; }
    bool loaded() const noexcept override { return true; }
    std::int32_t paramCount() const noexcept override { return static_cast<std::int32_t>(declared.size()); }
    const device::ParamDescriptor* paramAt(std::int32_t index) const noexcept override {
        return index >= 0 && static_cast<std::size_t>(index) < declared.size() ? &declared[static_cast<std::size_t>(index)] : nullptr;
    }
    void process(const NodeIo& io) noexcept override {
        ++calls;
        for (const Event& e : io.events)
            if (e.type == EventType::ParamValue && seen.size() < seen.capacity())
                seen.push_back({clock + e.frame, e.frame, io.blockOffset, e.paramId, e.value});
        for (std::int32_t c = 0; c < io.channels; ++c) {
            float* out = io.out[c] + io.blockOffset;
            const float* in = io.in != nullptr ? io.in[c] + io.blockOffset : nullptr;
            for (std::int32_t i = 0; i < io.frames; ++i)
                out[i] = in ? in[i] * static_cast<float>(gain) : 0.0f;
        }
    }
};

struct Project {
    adi::test::TempDirectory temp;
    std::unique_ptr<Store> store;
    Session session;
    Recorder* rec = nullptr;
    std::vector<device::ParamDescriptor> declared;
    std::int64_t clock = 0;
    double rate;
    std::int32_t block;
    Project(const char* name, double r, std::int32_t b) : temp("param_automation", name), rate(r), block(b) {
        StoreError e{};
        store = Store::createEmpty(temp.path() / "p.adi", e);
        if (!store) throw std::runtime_error("create");
        store->db().exec(
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','A',0),(9,'master','Master',1);"
            "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.rec','Rec','effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Rec')");
    }
    void lane(std::int64_t id, const std::vector<Pt>& pts, const char* param = "7", const char* domain = "normalized",
              std::int64_t device = 1) {
        SQLite::Statement q(store->db(),
            "INSERT INTO automation_lanes(id, owner_kind, owner_id, param_ref, time_base, value_domain) "
            "VALUES (?, 'device', ?, ?, 1, ?)");
        q.bind(1, id);
        q.bind(2, device);
        q.bind(3, param);
        q.bind(4, domain);
        q.exec();
        if (!store->putAutomationData(id, std::nullopt, aaut(pts, rate))) throw std::runtime_error("AAUT");
    }
    void load() {
        SessionSpec spec;
        spec.sampleRate = rate;
        spec.maxFrames = block;
        const bool ok = session.load(
            *store,
            [this](const DeviceRequest&, std::string&) -> std::unique_ptr<device::DeviceInstance> {
                auto r = std::make_unique<Recorder>();
                r->seen.reserve(200000);
                r->declared = declared;
                rec = r.get();
                return r;
            },
            spec);
        if (!ok) throw std::runtime_error(session.error());
        session.transport().play();
    }
    void refresh() {
        if (!session.refresh(*store)) throw std::runtime_error(session.error());
    }
    float render(std::int32_t frames) {
        std::vector<float> l(static_cast<std::size_t>(frames)), r(static_cast<std::size_t>(frames));
        float* out[2] = {l.data(), r.data()};
        AudioIo io;
        io.out = out;
        io.numOut = 2;
        io.frames = frames;
        if (rec) rec->clock = clock;
        session.process(io);
        clock += frames;
        return l.empty() ? 0.0f : l.back();
    }
    void play(std::int64_t frames) {
        for (std::int64_t done = 0; done < frames; done += block) render(block);
    }
    [[nodiscard]] bool mentions(const std::string& needle) const {
        for (const auto& p : session.problems())
            if (p.find(needle) != std::string::npos) return true;
        return false;
    }
};

struct OldParameter {
    int id;
    double low, high, first, last;
    bool stepped = false;
};

// A v1 song as written before a built-in parameter range change. The recorder
// observes the actual event stream, including values interpolated between breakpoints.
void checkReopenedBuiltin(const std::string& name, std::initializer_list<OldParameter> parameters,
                          int expectedVersion = 1) {
    const auto uid = "org.adidaw.builtin." + name;
    const auto canvas = builtinDeclarations(uid);
    if (canvas.empty()) return; // no Pd in this build
    const auto declarations = device::parsePdDeclarations(canvas);
    Project p(name.c_str(), 48000., 512);
    {
        SQLite::Statement reference(p.store->db(), "UPDATE plugin_refs SET format='internal', uid=?, version='1'");
        reference.bind(1, uid);
        reference.exec();
    }
    p.store->db().exec("INSERT INTO macros(id,device_id,ord) VALUES(1,1,0)");
    for (const auto& old : parameters) {
        p.lane(old.id, {{0, old.first}, {480, old.last}}, std::to_string(old.id).c_str());
        SQLite::Statement map(p.store->db(), "INSERT INTO macro_mappings(id,macro_id,target_device_id,"
                              "target_param_ref,range_min,range_max,inverted) VALUES(?,1,1,?,?,?,1)");
        map.bind(1, old.id);
        map.bind(2, std::to_string(old.id));
        map.bind(3, old.first);
        map.bind(4, old.last);
        map.exec();
        SQLite::Statement saved(p.store->db(), "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(1,?,?)");
        saved.bind(1, std::to_string(old.id));
        saved.bind(2, old.first);
        saved.exec();
        if (old.stepped) {
            device::ParamDescriptor menu;
            menu.id = std::to_string(old.id);
            menu.shape = device::ParamShape::Menu;
            menu.automatable = true;
            const auto& target = declarations.params.at(static_cast<std::size_t>(old.id - 1));
            menu.stepCount = static_cast<std::int32_t>(target.max - target.min + 1);
            p.declared.push_back(menu);
        }
    }
    // Trim the first continuous segment by 10%. The original source and
    // progress must survive even if the device's normalized range changed.
    for (const auto& old : parameters) {
        if (old.stepped) continue;
        SQLite::Statement slice(p.store->db(), "INSERT INTO automation_segment_ranges(data_id,record_index,"
            "progress_begin,progress_end,source_first,source_last) SELECT id,0,.1,1,?,? FROM automation_data WHERE lane_id=?");
        slice.bind(1, (old.first - .1 * old.last) / .9);
        slice.bind(2, old.last);
        slice.bind(3, old.id);
        slice.exec();
        break;
    }
    const auto normalized = [&](const OldParameter& old, double position) {
        const auto& target = declarations.params.at(static_cast<std::size_t>(old.id - 1));
        const double real = target.curve == device::PdCurve::Log
            ? old.low * std::pow(old.high / old.low, position)
            : old.low + position * (old.high - old.low);
        return device::builtin_values::normalized(target, real);
    };
    // Last minor before fade metadata. Older minor opened read-only must apply
    // range migration only in TEMP on this connection.
    p.store->db().exec("PRAGMA user_version=1023");
    p.store.reset();
    StoreError readError{};
    p.store = Store::open(p.temp.path() / "p.adi", readError, true);
    check(p.store && p.store->db().execAndGet("SELECT version FROM plugin_refs").getInt() == expectedVersion &&
          p.store->db().execAndGet("SELECT version FROM main.plugin_refs").getInt() == 1,
          name + " read-only open migrates in TEMP and leaves the file unchanged");
    if (p.store) {
        for (const auto& old : parameters) {
            const auto expected = [&](double position) { return normalized(old, position); };
            SQLite::Statement roParam(p.store->db(), "SELECT t.normalized_value,m.normalized_value FROM plugin_params t"
                                      " JOIN main.plugin_params m USING(device_id,param_id) WHERE t.device_id=1 AND t.param_id=?");
            roParam.bind(1, std::to_string(old.id));
            check(roParam.executeStep() && std::abs(roParam.getColumn(0).getDouble() - expected(old.first)) < 1.e-8 &&
                  roParam.getColumn(1).getDouble() == old.first, name + " read-only open migrates plugin_params only in TEMP");
            SQLite::Statement roMap(p.store->db(), "SELECT range_min, range_max FROM macro_mappings WHERE id=?");
            roMap.bind(1, old.id);
            check(roMap.executeStep() && std::abs(roMap.getColumn(0).getDouble() - expected(old.first)) < 1.e-8 &&
                  std::abs(roMap.getColumn(1).getDouble() - expected(old.last)) < 1.e-8,
                  name + " read-only older-minor open migrates macro_mappings in TEMP");
        }
    }
    p.store.reset();
    {
        SQLite::Database file((p.temp.path() / "p.adi").string(), SQLite::OPEN_READWRITE);
        file.exec("PRAGMA user_version=" + std::to_string(kUserVersion));
    }
    for (int pass = 0; pass < 2; ++pass) {
        p.store.reset();
        StoreError error{};
        p.store = Store::open(p.temp.path() / "p.adi", error);
        if (!p.store) throw std::runtime_error("reopen " + name);
    }
    p.load();
    p.play(512);
    for (const auto& old : parameters) {
        const auto expected = [&](double position) { return normalized(old, position); };
        int count = 0;
        bool same = true;
        for (const auto& event : p.rec->seen) {
            if (event.paramId != static_cast<std::uint32_t>(old.id)) continue;
            const auto progress = old.stepped ? (event.sample < 480 ? 0. : 1.) : static_cast<double>(event.sample) / 480.;
            const auto wanted = expected(old.first + progress * (old.last - old.first));
            same &= std::abs(event.value - wanted) < 1.e-8;
            ++count;
        }
        const auto label = name + " parameter " + std::to_string(old.id);
        check(same && count >= (old.stepped ? 2 : 3), label + " plays its original curve after two opens");
        SQLite::Statement saved(p.store->db(), "SELECT normalized_value FROM plugin_params WHERE device_id=1 AND param_id=?");
        saved.bind(1, std::to_string(old.id));
        check(saved.executeStep() && std::abs(saved.getColumn(0).getDouble() - expected(old.first)) < 1.e-8,
              label + " keeps the saved plugin_params value after two opens");
        SQLite::Statement mapping(p.store->db(), "SELECT range_min, range_max, inverted FROM macro_mappings WHERE id=?");
        mapping.bind(1, old.id);
        check(mapping.executeStep() && std::abs(mapping.getColumn(0).getDouble() - expected(old.first)) < 1.e-8 &&
              std::abs(mapping.getColumn(1).getDouble() - expected(old.last)) < 1.e-8 && mapping.getColumn(2).getInt() == 1,
              label + " keeps its inverted macro range");
    }
}

void testThroughTheGraph() {
    section("ADR-0165 -- through the graph: every event on its own segment, at every rate and block size");
    g_allocations = 0;
    audio::callbackFileIo = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0, 768000.0}) {
        for (const std::int32_t block : {64, 257, 512, 4096}) {
            Project p("graph", rate, block);
            const auto second = static_cast<std::int64_t>(rate);
            p.lane(1, {{0, 0.0}, {second, 1.0}});
            p.load();
            p.play(second / 4);
            const std::string at = " (" + std::to_string(static_cast<int>(rate)) + " Hz, " +
                                   std::to_string(block) + " frames)";
            const AutomationLaneProgram* lane = p.session.deviceAutomation() &&
                                                        p.session.deviceAutomation()->program
                                                    ? p.session.deviceAutomation()->program->lane(1)
                                                    : nullptr;
            bool values = lane != nullptr, segments = true, rising = true;
            double prev = -1.0;
            for (const auto& s : p.rec->seen) {
                values = values && s.paramId == 7 && s.value == std::clamp(valueAt(*lane, s.sample), 0.0, 1.0);
                segments = segments && s.segmentStart == s.frame;
                rising = rising && s.value > prev;
                prev = s.value;
            }
            check(!p.rec->seen.empty() && values, "the device hears the lane's value at each event's sample" + at);
            check(segments, "each event opens its own segment, so the plug-in hears it on its sample" + at);
            check(rising, "rising, never repeated" + at);
            const auto expected = second / 4 / automationInterval(rate);
            check(static_cast<std::int64_t>(p.rec->seen.size()) >= expected,
                  "at least one event per grid line: " + std::to_string(p.rec->seen.size()) + " for " +
                      std::to_string(expected) + at);
        }
    }
    check(g_allocations.load() == 0, "no callback in any of those twenty sessions allocated");
    check(audio::callbackFileIo.load() == 0, "and none touched a file");
}

void testLegacySteppedDeviceLanes() {
    section("SC-352 -- existing linear streams follow exact resolved switch and menu descriptors");
    Project p("legacy_stepped", 48000.0, 512);
    device::ParamDescriptor toggle, menu, unknownCount;
    toggle.id = "7";
    toggle.shape = device::ParamShape::Switch;
    toggle.automatable = true;
    menu.id = "9";
    menu.shape = device::ParamShape::Menu;
    menu.stepCount = 5;
    menu.automatable = true;
    unknownCount.id = "11";
    unknownCount.shape = device::ParamShape::Menu;
    unknownCount.automatable = true;
    p.declared = {toggle, menu, unknownCount};
    p.lane(1, {{0, .2}, {100, .8}, {250, .2}}, "007");
    p.lane(2, {{0, .24}, {80, .61}, {245, .81}}, "9");
    p.lane(3, {{0, .29}, {170, .68}}, "11");
    p.lane(4, {{0, .1}, {480, .9}}, "85");
    const auto bytes = p.store->getAutomationData(1, {});
    g_allocations = 0;
    p.load();
    p.play(512);

    const auto sent = [&](std::uint32_t id) {
        std::vector<std::pair<std::int64_t, double>> events;
        for (const auto& event : p.rec->seen)
            if (event.paramId == id)
                events.emplace_back(event.sample, event.value);
        return events;
    };
    check(sent(7) == std::vector<std::pair<std::int64_t, double>>{{0, 0}, {100, 1}, {250, 0}},
          "the switch holds between authored points and quantizes to 0 or 1");
    check(sent(9) == std::vector<std::pair<std::int64_t, double>>{{0, .25}, {80, .5}, {245, .75}},
          "the menu holds and quantizes to its five normalized positions");
    check(sent(11) == std::vector<std::pair<std::int64_t, double>>{{0, .29}, {170, .68}},
          "the declared menu of unknown count holds its original normalized values");
    const auto unresolved = sent(85);
    check(unresolved.size() > 2 && unresolved[1].second > .1 && unresolved[1].second < .9,
          "an unresolved parameter keeps the legacy continuous path");
    check(bytes && p.store->getAutomationData(1, {}) == bytes &&
              StreamReader<AutomationPoint>(*bytes, FourCC::Automation).at(0)->curve == 1,
          "rebuild and playback leave the original linear AAUT bytes untouched");
    check(g_allocations.load() == 0, "stepped playback allocates nothing during a callback");
}

void testDeviceActivator() {
    section("SC-353 -- host Activator switches output and chases the plug-in without writing its row");
    struct Tone final : Node {
        void process(const NodeIo& io) noexcept override {
            for (std::int32_t c = 0; c < io.channels; ++c)
                std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.25f);
        }
    } tone;
    Project p("device-activator", 48000.0, 64);
    p.session.setSourcesFor([&](std::int64_t track) {
        return track == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    p.store->db().exec("UPDATE devices SET enabled = 0 WHERE id = 1");
    p.lane(1, {{0, 1.0}, {100, 0.0}, {290, 1.0}}, "enabled", "enum");
    p.lane(2, {{0, 0.2}, {240, 0.75}, {1000, 0.75}});
    p.load();
    p.rec->gain = 2.0;
    g_allocations = 0;
    const auto wet = p.render(64);
    std::array<float, 64> left{}, right{};
    float* out[] = {left.data(), right.data()};
    AudioIo io;
    io.out = out;
    io.numOut = 2;
    io.frames = 48;
    p.rec->clock = p.clock;
    bool rendered = false;
    {
        auto block = p.session.beginRender();
        const bool first = block.process(io);
        out[0] += 48;
        out[1] += 48;
        io.frames = 16;
        rendered = block.process(io) && first;
    }
    p.clock += 64;
    check(rendered && p.session.deviceActivatorAvailable(1) &&
          p.session.deviceActivatorPlaying(1) == true && wet == 0.5f &&
          std::all_of(left.begin(), left.end(), [wet](float value) { return value == wet; }),
          "On runs an otherwise disabled audio effect across both slices of the physical block");

    const auto calls = p.rec->calls;
    const auto previousEvents = p.rec->seen.size();
    const auto dry = p.render(64);
    p.render(64);
    p.render(64);
    check(p.session.deviceActivatorPlaying(1) == false && dry == 0.25f &&
          p.rec->calls == calls && p.rec->seen.size() == previousEvents,
          "Off passes dry audio and stops device DSP and parameter delivery");

    check(p.render(64) == wet && p.session.deviceActivatorPlaying(1) == true &&
          p.rec->seen.size() > previousEvents && p.rec->seen[previousEvents].frame == 0 &&
          p.rec->seen[previousEvents].paramId == 7 && p.rec->seen[previousEvents].value == 0.75,
          "the first On block chases the parameter change that occurred while Off");
    SQLite::Statement saved(p.store->db(), "SELECT enabled FROM devices WHERE id = 1");
    check(p.session.devices().nodeAt(0).bypassed() &&
          p.session.model().devices.front().enabled == false &&
          saved.executeStep() && saved.getColumn(0).getInt() == 0,
          "playback leaves manual device state intact");

    check(p.session.overrideDeviceActivator(1) && p.session.overriddenLanes().contains(1) &&
          p.render(64) == dry && !p.session.deviceActivatorPlaying(1),
          "manual override restores the saved switch state");
    check(p.session.reenableAutomation(1) && p.render(64) == wet,
          "Re-Enable chases the authored state");
    check(g_allocations.load() == 0, "Activator playback and parameter chase allocate nothing in a callback");

    struct SlowPass final : device::DeviceInstance {
        device::DeviceIdentity id{"vst3", "test.slow", "Slow", "", "1"};
        const device::DeviceIdentity& identity() const noexcept override { return id; }
        bool loaded() const noexcept override { return true; }
        std::int32_t latencySamples() const noexcept override { return 256; }
        void process(const NodeIo& io) noexcept override {
            for (std::int32_t c = 0; c < io.channels; ++c) {
                float* dst = io.out[c] + io.blockOffset;
                const float* src = io.in != nullptr ? io.in[c] + io.blockOffset : nullptr;
                if (src) std::copy_n(src, io.frames, dst);
                else std::fill_n(dst, io.frames, 0.0f);
            }
        }
    };
    Project parked("parked-pdc-activator", 48000.0, 64);
    parked.session.setSourcesFor([&](std::int64_t track) {
        return track == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    parked.store->db().exec(
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(2,'vst3','test.slow','Slow','effect');"
        "UPDATE devices SET ord = 1, enabled = 0 WHERE id = 1;"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(10,1,0,2,'Slow')");
    parked.lane(1, {{0, 0.0, 0}, {512, 1.0, 0}}, "enabled", "enum", 1);
    parked.lane(2, {{0, 0.2, 0}, {512, 0.8, 0}}, "7", "normalized", 1);
    {
        SessionSpec spec;
        spec.sampleRate = parked.rate;
        spec.maxFrames = parked.block;
        const bool loaded = parked.session.load(
            *parked.store,
            [&](const DeviceRequest& req, std::string&) -> std::unique_ptr<device::DeviceInstance> {
                if (req.ref && req.ref->uid == "test.slow") return std::make_unique<SlowPass>();
                auto r = std::make_unique<Recorder>();
                r->seen.reserve(1024);
                r->gain = 2.0;
                parked.rec = r.get();
                return r;
            },
            spec);
        check(loaded, "parked PDC activator project loads");
    }
    parked.session.transport().play(false);
    parked.session.transport().locate(512);
    float parkedWet = 0.0f;
    for (int i = 0; i < 6; ++i) parkedWet = parked.render(64);
    check(parked.session.deviceActivatorPlaying(1) == true && parkedWet == 0.5f &&
              parked.rec && !parked.rec->seen.empty() && parked.rec->seen.front().paramId == 7 &&
              parked.rec->seen.front().value == 0.8,
          "parked device behind upstream PDC evaluates Device Activator and chases parameters at the playhead");

    Project instrument("instrument-activator", 48000.0, 64);
    instrument.store->db().exec("UPDATE plugin_refs SET subtype = 'instrument' WHERE id = 1");
    instrument.lane(1, {{0, 0.0}}, "enabled", "enum");
    instrument.load();
    instrument.render(64);
    check(!instrument.session.deviceActivatorAvailable(1) && !instrument.session.deviceActivatorPlaying(1) &&
          instrument.mentions("Device Activator is available for loaded audio effects"),
          "an instrument Activator is retained and reports its unsupported playback");
}

void testOverrideAndReenable() {
    section("ADR-0162 for a plug-in's parameter -- an edit overrides its lane, re-enable chases");
    Project p("override", 48000.0, 512);
    p.lane(3, {{0, 0.0}, {48000, 1.0}});
    p.load();
    p.play(4800);
    const std::size_t before = p.rec->seen.size();
    check(before > 0 && !p.session.automationOverridden(), "the lane plays, nothing overridden");

    // A knob moved: in the plug-in's window (ParamOps turns the gesture into
    // an op) or in ADI -- either way the stored value changes.
    p.store->db().exec("INSERT INTO plugin_params(device_id, param_id, name, normalized_value) VALUES (1, '7', 'P', 0.3)");
    p.refresh();
    check(p.session.automationOverridden() && p.session.overriddenLanes().count(3) == 1,
          "a stored value for the automated parameter overrides its lane: Re-Enable lights");
    const std::size_t atOverride = p.rec->seen.size();
    p.play(9600);
    check(p.rec->seen.size() == atOverride, "and the lane sends nothing more: the value just set stands");

    p.store->db().exec("UPDATE plugin_params SET normalized_value = 0.4 WHERE device_id = 1 AND param_id = '7'");
    p.refresh();
    check(p.session.overriddenLanes().size() == 1, "a second edit leaves it overridden, once");

    const std::int64_t playhead = p.clock;
    check(p.session.reenableAutomation(3) && !p.session.automationOverridden(), "re-enabled");
    p.render(512);
    const auto* lane = p.session.deviceAutomation()->program->lane(3);
    check(p.rec->seen.size() > atOverride && p.rec->seen[atOverride].frame == 0 &&
              p.rec->seen[atOverride].value == valueAt(*lane, playhead),
          "the first block after re-enabling starts with the lane's value at the playhead");
}

void testNamedAndPlaceholders() {
    section("ADR-0165 d3 -- refused lanes and unreachable devices are named in the session's problems");
    Project p("named", 48000.0, 512);
    p.lane(1, {{0, 0.5}}, "7", "real");
    p.lane(2, {{0, 0.5}}, "cutoff");
    // Device 1 is an ordinary effect. A child chain needs a rack owner.
    p.store->db().exec("INSERT INTO device_chains(id,parent_device_id) VALUES(2,1);"
                       "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(5,2,0,1,'Nested')");
    p.lane(3, {{0, 0.5}}, "9", "normalized", 5);
    p.load();
    check(p.mentions("automation_lanes#1: a device lane must be normalized"), "a real lane is named");
    check(p.mentions("automation_lanes#2: param_ref 'cutoff'"), "a non-numeric parameter is named");
    check(p.mentions("devices#5: has automation but is in no chain"), "a device in no chain is named");
}

void testNestedRackAutomation() {
    section("DEV-01 -- a hosted device inside nested racks hears its own automation");
    Project p("nested", 48000.0, 64);
    p.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(20,1,1,'Outer',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id) VALUES(21,20);"
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(30,21,0,'Inner',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id) VALUES(31,30);"
        "UPDATE devices SET chain_id=31 WHERE id=1");
    p.lane(1, {{0, 0.125}, {512, 0.625}});
    p.load();
    p.play(512);
    check(p.rec && p.session.instanceFor(1) == p.rec && !p.rec->seen.empty() &&
              p.rec->seen.front().paramId == 7 && p.rec->seen.front().value == 0.125 &&
              p.rec->seen.back().value > 0.5 && !p.mentions("in no chain"),
          "nested leaf receives its stored addressed lane at the native process entry point");
}

void testRepublishedUnderTheCallback() {
    section("ADR-0165 d5 -- a graph republished while the callback renders: no crash, no stale source");
    Project p("concurrent", 48000.0, 64);
    p.lane(1, {{0, 0.0}, {480000, 1.0}});
    p.load();
    g_allocations = 0;
    std::atomic<bool> stop{false};
    std::thread driver([&] {
        while (!stop.load()) {
            p.render(64);
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });
    for (int i = 0; i < 12; ++i) {
        p.store->db().exec(i % 2 ? "UPDATE automation_lanes SET enabled = 1" : "UPDATE automation_lanes SET enabled = 0");
        p.refresh();
        p.session.graph().collect();
    }
    stop = true;
    driver.join();
    check(g_allocations.load() == 0, "twelve republications under a running callback: the callback allocated nothing");
    p.session.graph().collect();
    const std::size_t n = p.rec->seen.size();
    p.play(4096);   // in the session's own 64-frame blocks
    check(p.rec->seen.size() > n, "and the lane, enabled again, still plays");
}

void testNonCanonicalLegacyOverrideAndDuplicate() {
    section("DF-E53 -- a legacy '001' lane is overridden by '1' and never fights a '1' lane");
    {
        Project p("legacy_override", 48000.0, 512);
        p.lane(3, {{0, 0.0}, {48000, 1.0}}, "001");
        p.load();
        p.play(4800);
        check(!p.rec->seen.empty() && p.rec->seen.front().paramId == 1 && !p.session.automationOverridden(),
              "legacy '001' lane plays on parameter id 1");

        // An edit stored under canonical '1' overrides the legacy '001' lane.
        p.store->db().exec(
            "INSERT INTO plugin_params(device_id, param_id, name, normalized_value) VALUES (1, '1', 'P', 0.3)");
        p.refresh();
        check(p.session.automationOverridden() && p.session.overriddenLanes().count(3) == 1,
              "stored edit on canonical '1' overrides legacy '001' lane");
        const std::size_t atOverride = p.rec->seen.size();
        p.play(4800);
        check(p.rec->seen.size() == atOverride, "overridden legacy '001' lane stops emitting");

        check(p.session.reenableAutomation(3) && !p.session.automationOverridden(),
              "re-enabling legacy '001' lane clears override");
        check(p.session.overrideDeviceAutomation(1, "1") && p.session.overriddenLanes().count(3) == 1,
              "direct overrideDeviceAutomation(1, '1') also finds the legacy '001' lane");
    }
    {
        Project p("legacy_dup", 48000.0, 512);
        p.lane(1, {{0, 0.2}}, "001");
        p.lane(2, {{0, 0.8}}, "1");
        p.load();
        p.play(2048);
        check(p.mentions("automation_lanes#2: a second lane for devices#1 parameter 1"),
              "session reports '1' after '001' as a second lane for parameter 1");
        bool onlyFirst = !p.rec->seen.empty();
        for (const auto& s : p.rec->seen) {
            if (s.paramId != 1 || s.value != 0.2) onlyFirst = false;
        }
        check(onlyFirst, "only the first lane (0.2) plays; the duplicate never fights it");
    }
}


// The lead's answer of 29 December: built-in devices and hosted plug-ins agree. While the song stands
// still, both read their lanes at the playhead, whatever their arrival. Playing, both read at their
// own arrival (SC-702). A built-in here is the recorder as the engine sees a built-in that is not
// told the song position; the hosted plug-in is the same recorder told it, as CLAP and VST3 are.
void testParkedDevicesReadAtThePlayhead() {
    section("29 December -- parked, a built-in and a hosted plug-in read their lanes at the playhead");
    constexpr std::int32_t slow = 1024;
    constexpr std::int64_t at = 24000;
    for (const bool hosted : {false, true}) {
        for (const bool activator : {false, true}) {
            const std::string who = std::string(hosted ? "a hosted plug-in" : "a built-in") +
                                    (activator ? " with its Device Activator drawn" : "");
            Project p(hosted ? (activator ? "parked-hosted-activator" : "parked-hosted")
                             : (activator ? "parked-builtin-activator" : "parked-builtin"),
                      48000.0, 512);
            // A slow device first on the track, so the recorder's audio arrives `slow` samples late.
            p.store->db().exec(
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(2,'vst3','test.slow','Slow','effect');"
                "UPDATE devices SET ord=1 WHERE id=1;"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,1,0,2,'Slow')");
            p.lane(1, {{0, 0.0}, {48000, 1.0}});
            // Off until half the arrival before the playhead, on from there: on at the playhead, off at
            // the playhead less the arrival.
            if (activator) p.lane(2, {{0, 0.0, 0}, {at - slow / 2, 1.0, 0}}, "enabled", "enum");
            SessionSpec spec;
            spec.sampleRate = 48000.0;
            spec.maxFrames = 512;
            const bool loaded = p.session.load(
                *p.store,
                [&](const DeviceRequest& request, std::string&) -> std::unique_ptr<device::DeviceInstance> {
                    auto r = std::make_unique<Recorder>();
                    r->seen.reserve(4096);
                    if (request.ref && request.ref->uid == "test.slow") {
                        r->latency = slow;
                        return r;
                    }
                    r->position = hosted;
                    p.rec = r.get();
                    return r;
                },
                spec);
            check(loaded && p.rec != nullptr && p.session.graph().delayCompensation(), who + ": loaded: " + p.session.error());
            if (!loaded || !p.rec) continue;
            const AutomationLaneProgram* lane = p.session.deviceAutomation() && p.session.deviceAutomation()->program
                                                    ? p.session.deviceAutomation()->program->lane(1)
                                                    : nullptr;
            check(lane != nullptr, who + ": the lane is bound");
            if (!lane) continue;
            const auto firstEvent = [&](std::size_t from) -> std::optional<Recorder::Seen> {
                for (std::size_t i = from; i < p.rec->seen.size(); ++i)
                    if (p.rec->seen[i].paramId == 7) return p.rec->seen[i];
                return std::nullopt;
            };
            const auto firstValue = [&](std::size_t from) -> std::optional<double> {
                const auto event = firstEvent(from);
                return event ? std::optional<double>(event->value) : std::nullopt;
            };

            p.session.transport().play(false);
            p.session.transport().locate(at);
            p.render(512);
            p.render(512);
            const auto parked = firstValue(0);
            check(parked && std::abs(*parked - std::clamp(valueAt(*lane, at), 0.0, 1.0)) < 1e-9,
                  who + ", parked at " + std::to_string(at) + ": reads its lane at the playhead (" +
                      std::to_string(valueAt(*lane, at)) + "), not " + std::to_string(slow) +
                      " samples before it (" + std::to_string(valueAt(*lane, at - slow)) + "): got " +
                      (parked ? std::to_string(*parked) : std::string("nothing")));
            if (activator)
                check(p.session.deviceActivatorPlaying(1) == true, who + ", parked: the Activator reads On at the playhead");

            const auto playedFrom = p.rec->seen.size();
            p.session.transport().locate(at);
            p.session.transport().play(true);
            p.render(512);
            if (activator) {
                // At its arrival the Activator is still Off, so the device is not run, as before.
                check(p.session.deviceActivatorPlaying(1) == false && !firstValue(playedFrom),
                      who + ", playing from " + std::to_string(at) + ": the Activator reads Off at its own arrival");
                continue;
            }
            // The first event the block sends, at whatever frame, carries the lane's value at that frame's
            // input sample, `slow` samples behind the transport.
            const auto playing = firstEvent(playedFrom);
            check(playing &&
                      std::abs(playing->value - std::clamp(valueAt(*lane, at - slow + playing->frame), 0.0, 1.0)) <
                          1e-9,
                  who + ", playing from " + std::to_string(at) + ": reads its lane at its own arrival, " +
                      std::to_string(slow) + " samples back, as before: got " +
                      (playing ? std::to_string(playing->value) + " at frame " + std::to_string(playing->frame)
                               : std::string("nothing")));
        }
    }
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("adi_param_automation_tests -- plug-in parameter automation, the engine side (ADR-0165)\n\n");
    try {
        testGridAndValues();
        testStepsLandWhereDrawn();
        testFlatAndParked();
        testLoopWrapChases();
        testCompensatedInputClock();
        testFullListAndAudit();
        testDeterministic();
        testBinding();
        checkReopenedBuiltin("utility", {{3, 0, 3, 1./3, 1., true}, {11, -120, 35, .5, .9}});
        testThroughTheGraph();
        checkReopenedBuiltin("vocoder", {{12, 0, 4, .25, 1., true}, {25, -60, 0, .15, 1.}}, 2);
        checkReopenedBuiltin("overdrive", {{1, 50, 12000, .2, 1.}, {2, .1, 6, .15, 1.}}, 2);
        checkReopenedBuiltin("echo", {{13, -24, 24, .2, 1.}, {15, 0, 95, .15, 1.}, {24, .01, 20, .25, 1.}}, 2);
        checkReopenedBuiltin("phaser-flanger", {{2, 1., 8., .5, 1.}}, 2);
        testLegacySteppedDeviceLanes();
        checkReopenedBuiltin("eq-eight", {{4, -15, 15, .15, .85}});
        testDeviceActivator();
        testParkedDevicesReadAtThePlayhead();
        testOverrideAndReenable();
        checkReopenedBuiltin("resonators", {{8, 0, 72, .25, 1., true}, {9, -100, 100, .25, .75},
                                              {28, 0, 200, .1, .95}}, 2);
        testNamedAndPlaceholders();
        testNestedRackAutomation();
        testRepublishedUnderTheCallback();
        testNonCanonicalLegacyOverrideAndDuplicate();
    } catch (const std::exception& e) {
        check(false, std::string("exception: ") + e.what());
    }
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
