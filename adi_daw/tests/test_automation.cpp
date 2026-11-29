// SPDX-License-Identifier: GPL-3.0-or-later
//
// Automation read into the engine (ADR-0159, part two): placement in session
// samples, validation that refuses a whole lane, and valueAt/fill evaluated
// through SPEC §6.3.2's curves without allocating.
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/engine/automation.hpp"
#include "adi/engine/curves.hpp"
#include "adi/engine/session.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

// Allocation counter: fill and valueAt must not allocate.
namespace {
std::atomic<long> allocations{0};
std::atomic<bool> counting{false};
}  // namespace
void* operator new(std::size_t n) {
    if (counting.load(std::memory_order_relaxed)) allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
using namespace adi;
using namespace adi::engine;

int checks = 0, failures = 0;
void check(bool ok, const std::string& name) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL %s\n", name.c_str()); }
}

constexpr std::int64_t kQuarter = 5765760;   // ticks per quarter (SPEC §4.2)

AutomationPoint pt(std::int64_t time, double value, std::uint8_t curve = 1, float tension = 0.0f) {
    AutomationPoint p{};
    p.time = time;
    p.value = value;
    p.curve = curve;
    p.tension = tension;
    return p;
}

std::vector<std::byte> stream(const std::vector<AutomationPoint>& points, bool nanos) {
    std::uint32_t flags = StreamFlags::SortedByTime | (nanos ? StreamFlags::TimeIsNanos : 0u);
    return writeStream<AutomationPoint>(FourCC::Automation, std::span<const AutomationPoint>(points), 1, flags);
}

rows::AutomationLane laneRow(std::int64_t id, std::int64_t timeBase, std::string owner = "track") {
    rows::AutomationLane l;
    l.id = id;
    l.ownerKind = std::move(owner);
    l.ownerId = 7;
    l.paramRef = "volume";
    l.timeBase = timeBase;
    l.valueDomain = "real";
    l.defaultValue = -6.0;
    return l;
}

void add(rows::Model& m, rows::AutomationLane lane, const std::vector<AutomationPoint>& points) {
    rows::AutomationData d;
    d.laneId = lane.id;
    d.blob = stream(points, lane.timeBase == 1);
    m.automationLanes.push_back(std::move(lane));
    m.automationData.push_back(std::move(d));
}

bool hasProblem(const AutomationProgram& p, const std::string& a, const std::string& b = "") {
    for (const auto& s : p.problems())
        if (s.find(a) != std::string::npos && s.find(b) != std::string::npos) return true;
    return false;
}

// --- placement --------------------------------------------------------------------------

void placement() {
    const std::array<double, 6> rates{44100.0, 48000.0, 96000.0, 192000.0, 384000.0, 768000.0};
    bool ticks = true, nanos = true, tempo = true;
    for (double rate : rates) {
        rows::Model m;   // no tempo rows: 120 BPM
        add(m, laneRow(1, 0), {pt(0, 0.0), pt(kQuarter, 1.0), pt(3 * kQuarter, 2.0)});
        add(m, laneRow(2, 1), {pt(0, 0.0), pt(1250000000, 1.0)});
        AutomationProgram prog(m, rate);
        const auto* t = prog.lane(1);
        const auto* n = prog.lane(2);
        ticks = ticks && t && t->points.size() == 3 && t->points[1].sample == std::llround(0.5 * rate) &&
                t->points[2].sample == std::llround(1.5 * rate);
        nanos = nanos && n && n->points[1].sample == std::llround(1.25 * rate);

        rows::Model changed;   // 120 BPM for a quarter, then 60
        changed.tempo = {{0, 120.0, 0, 0.0}, {kQuarter, 60.0, 0, 0.0}};
        add(changed, laneRow(1, 0), {pt(0, 0.0), pt(2 * kQuarter, 1.0)});
        AutomationProgram p2(changed, rate);
        tempo = tempo && p2.lane(1) && p2.lane(1)->points[1].sample == std::llround(1.5 * rate) &&
                p2.problems().empty();
    }
    check(ticks, "time_base 0: ticks placed through the tempo map, 44.1 to 768 kHz");
    check(nanos, "time_base 1: nanoseconds placed at the session rate, 44.1 to 768 kHz");
    check(tempo, "a tempo change moves a later point: a quarter at 120 then a quarter at 60 is 1.5 s");

    rows::Model ramp;
    ramp.tempo = {{0, 90.0, 1, 0.0}, {4 * kQuarter, 210.0, 0, 0.0}};
    add(ramp, laneRow(1, 0), {pt(0, 0.0), pt(2 * kQuarter, 1.0)});
    AutomationProgram pr(ramp, 48000.0);
    const auto* rampLane = pr.lane(1);
    check(pr.problems().empty() && rampLane && rampLane->points.size() == 2 && rampLane->points[1].sample == 49039,
          "a musical automation point lands on the integrated midpoint of the tempo ramp");
}

void savedBezierEndpoint() {
    constexpr auto halfDb = -6.020599913279624;
    struct Reading { std::uint32_t rate; double bpm; std::int64_t sample; };
    // For shape +1 and b -> 2b, the endpoint is rate * 60 * (pi/2 - log(2)) / b.
    // The independent results are 22073.499999999998980, 24003.499999999999304,
    // and 48001.499999999997318. Binary64 multiplication alone yields three apparent ties.
    const std::array readings{Reading{44100,0x1.a4d2b64890dfbp+6,22073},
                              Reading{48000,0x1.a535cd49f7b30p+6,24003},
                              Reading{96000,0x1.a54228329711cp+6,48001}};
    for (const auto& reading : readings) {
        const test::TempDirectory scratch("automation","bezier-endpoint");
        const auto path = scratch.path()/"end.adi";
        StoreError error{};
        auto store = Store::createEmpty(path,error);
        if (!store) throw std::runtime_error("create Bézier endpoint fixture");
        auto& db = store->db();
        db.exec("DELETE FROM tempo_map;"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Track',0),(9,'master','Main',1);"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                " VALUES(1,'bezier-end-fixture','end.wav','wav',44100,2,256);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value)"
                " VALUES(1,'track',1,'volume',0,'real',0)");
        {
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,?,2,1),(?,?,0,0)");
            tempo.bind(1,reading.bpm);
            tempo.bind(2,kQuarter);
            tempo.bind(3,2*reading.bpm);
            tempo.exec();
            SQLite::Statement media(db,"UPDATE media_files SET sample_rate=? WHERE id=1");
            media.bind(1,static_cast<int>(reading.rate));
            media.exec();
        }
        const auto nanos = [&](std::int64_t frames) {
            return (frames*1'000'000'000+reading.rate/2)/reading.rate;
        };
        const auto clipStart = reading.sample-64;
        {
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns)"
                                      " VALUES(1,1,'audio',1,?,?)");
            clip.bind(1,nanos(clipStart));
            clip.bind(2,nanos(clipStart+256)-nanos(clipStart));
            clip.exec();
            db.exec("INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(1,1,256)");
        }
        const auto save = [&](std::int64_t knot, bool physical) {
            if (!store->putAutomationData(1,std::nullopt,stream({pt(0,0,0),pt(knot,halfDb,0)},physical)))
                throw std::runtime_error("save Bézier endpoint automation");
        };
        save(kQuarter,false);
        for (const auto& request : std::array{
                 std::pair{"cue.setOutput",Payload{{"first",2}}},
                 std::pair{"transport.setMetronome",Payload{{"on",true}}}}) {
            OpRequest op;
            op.opType=request.first;
            op.payload=request.second;
            if (!OpJournal(*store).commit(op).ok) throw std::runtime_error("save separated Cue metronome");
        }
        std::array<float,512> input{};
        for (std::size_t i=0; i<input.size(); i+=2) {
            input[i]=.5f;
            input[i+1]=-.25f;
        }
        {
            audio::WavWriter writer(scratch.path()/"end.wav",reading.rate,2,audio::WavFormat::Float32);
            writer.write(input.data(),256);
            writer.close();
        }
        if (!store->close()) throw std::runtime_error("close saved Bézier endpoint");
        store.reset();
        store=Store::open(path,error);
        if (!store) throw std::runtime_error("reopen saved Bézier endpoint");
        const auto compiled = compileAutomation(rows::readModel(*store),reading.rate);
        const auto* lane = compiled->lane(1);
        const auto placed = lane && lane->points.size()==2 ? lane->points[1].sample : -1;
        const auto render = [&] {
            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store,{}, {2,static_cast<double>(reading.rate),128})) throw std::runtime_error(session.error());
            const auto grid = session.beginRender().sampleAtTick(kQuarter);
            session.transport().locate(clipStart);
            session.transport().play();
            if (!session.clips()->prime(std::chrono::seconds(10))) throw std::runtime_error("prime Bézier endpoint source");
            std::array<std::array<float,128>,4> pcm{};
            auto first = clipStart;
            for (const auto last : {reading.sample-1,reading.sample,reading.sample+1,clipStart+128}) {
                const auto offset = first-clipStart;
                float* out[]{pcm[0].data()+offset,pcm[1].data()+offset,pcm[2].data()+offset,pcm[3].data()+offset};
                session.process({out,nullptr,4,0,static_cast<std::int32_t>(last-first),offset});
                first=last;
            }
            return std::pair{grid,pcm};
        };
        const auto [grid,actual] = render();
        store->db().exec("UPDATE automation_lanes SET time_base=1 WHERE id=1");
        save(nanos(reading.sample),true);
        const auto reference = render().second;
        const auto cue = clipStart+(std::find_if(actual[2].begin(),actual[2].end(),
                                                [](float value) { return value!=0; })-actual[2].begin());
        const auto audible = clipStart+(std::find_if(actual[0].begin(),actual[0].end(),
                                                    [](float value) { return value!=.5f; })-actual[0].begin());
        std::printf("Bézier endpoint %u Hz: grid %lld, first click waveform %lld, placed %lld, audible %lld\n",
                    static_cast<unsigned>(reading.rate),static_cast<long long>(grid),static_cast<long long>(cue),
                    static_cast<long long>(placed),static_cast<long long>(audible));
        check(grid==reading.sample && cue==reading.sample+1 && actual[2]==actual[3],
              "the rolling click triggers at the independent Bézier endpoint");
        check(placed==reading.sample && audible==reading.sample && actual==reference &&
                  actual[1][63]==-.25f && actual[1][64]>-.25f && actual[1][64]<0,
              "the musical endpoint automation matches the independent physical signed PCM");
    }
    rows::Model tied;
    tied.tempo = {{0,67.5,0,0}};
    // 9/64 of a quarter at 67.5 BPM is exactly 1/8 s, or 5512.5 frames at 44.1 kHz.
    add(tied,laneRow(1,0),{pt(0,0,0),pt(9*kQuarter/64,halfDb,0)});
    const AutomationProgram program(tied,44100);
    const auto* tiedLane = program.lane(1);
    check(tiedLane && tiedLane->points.size()==2 && tiedLane->points[1].sample==5513,
          "a genuine half frame on the floating musical clock rounds to the later sample");
}

void savedMusicalHalfFrame() {
    constexpr std::int64_t heldTie = 37'180, heldSample = 228;
    constexpr std::int64_t stepTie = 5'836'688, stepSample = 22'593, stepAt = 22'050;
    constexpr auto rate = 44'100u;
    static_assert(2 * heldTie * 60 * rate == (2 * heldSample - 1) * kQuarter * 75);
    static_assert(2 * (stepTie-kQuarter) * rate == (2 * (stepSample-stepAt) - 1) * kQuarter);
    constexpr auto halfDb = -6.020599913279624;
    const auto nanos = [](std::int64_t frames) { return (frames*1'000'000'000+rate/2)/rate; };
    enum class Clock { Held, Ramp, MixedStep };
    for (const auto clock : {Clock::Held,Clock::Ramp,Clock::MixedStep}) {
        const auto mixed = clock == Clock::MixedStep;
        const auto ramp = clock == Clock::Ramp;
        const auto tie = mixed ? stepTie : heldTie;
        const auto sample = mixed ? stepSample : heldSample;
        const auto laterTick = mixed ? kQuarter+kQuarter/64 : 3*kQuarter;
        const std::int64_t clipStart = mixed ? 22'300 : 0;
        for (const auto neighbor : {-1,0,1}) {
            const test::TempDirectory scratch("automation","held-half-frame");
            const auto path = scratch.path()/"half.adi";
            StoreError error{};
            auto store = Store::createEmpty(path,error);
            if (!store) throw std::runtime_error("create saved half-frame automation");
            store->db().exec("DELETE FROM tempo_map;"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(11531520,75,0);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Track',0),(9,'master','Main',1);"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                " VALUES(1,'held-fixture','half.wav','wav',44100,2,512);"
                "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,100000000);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(1,1,512);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value)"
                " VALUES(1,'track',1,'volume',0,'real',0)");
            if (ramp) store->db().exec("UPDATE tempo_map SET curve=1;"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(23063040,150,0)");
            if (mixed) {
                store->db().exec("DELETE FROM tempo_map;"
                    "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(5765760,60,0)");
                SQLite::Statement clip(store->db(),"UPDATE clips SET pos_ns=?,length_ns=? WHERE id=1");
                clip.bind(1,nanos(clipStart));
                clip.bind(2,nanos(clipStart+512)-nanos(clipStart));
                clip.exec();
            }
            const auto knot = tie+neighbor;
            if (!store->putAutomationData(1,std::nullopt,stream({pt(0,0,0),pt(knot,halfDb,0),pt(laterTick,0,0)},false)))
                throw std::runtime_error("save the held step and later musical knot");
            std::array<float,1024> input{};
            for (std::size_t i=0; i<input.size(); i+=2) {
                input[i] = .5f;
                input[i+1] = -.25f;
            }
            {
                audio::WavWriter writer(scratch.path()/"half.wav",rate,2,audio::WavFormat::Float32);
                writer.write(input.data(),512);
                writer.close();
            }
            if (!store->close()) throw std::runtime_error("close saved half-frame automation");
            store.reset();
            store = Store::open(path,error);
            if (!store) throw std::runtime_error("reopen saved half-frame automation");
            const auto expected = sample-(neighbor<0 ? 1 : 0);
            const auto later = mixed ? stepAt+((laterTick-kQuarter)*rate+kQuarter/2)/kQuarter
                : std::llround(rate * (ramp ? 1.6 + 1.6 * std::log1p(.5) : 2.4));
            const auto program = compileAutomation(rows::readModel(*store),rate);
            const auto* lane = program->lane(1);
            const auto placed = lane && lane->points.size()==3 ? lane->points[1].sample : -1;
            check(lane && lane->points.size()==3 && lane->points[2].sample==later &&
                  valueAt(*lane,later-1)==halfDb && valueAt(*lane,later)==0,
                  "the later automation boundary preserves the authored clock");

            const auto render = [&] {
                Session session;
                session.graph().setFadeFrames(0);
                if (!session.load(*store,{}, {2,rate,512})) throw std::runtime_error(session.error());
                session.transport().locate(clipStart);
                session.transport().play();
                if (!session.clips()->prime(std::chrono::seconds(10))) throw std::runtime_error("prime half-frame source");
                std::array<std::array<float,512>,2> pcm{};
                auto first = clipStart;
                for (const auto last : {expected-1,expected,expected+1,clipStart+512}) {
                    const auto offset = first-clipStart;
                    float* out[]{pcm[0].data()+offset,pcm[1].data()+offset};
                    session.process({out,nullptr,2,0,static_cast<std::int32_t>(last-first),offset});
                    first = last;
                }
                return pcm;
            };
            const auto actual = render();
            store->db().exec("UPDATE automation_lanes SET time_base=1 WHERE id=1");
            if (!store->putAutomationData(1,std::nullopt,
                stream({pt(0,0,0),pt(nanos(expected),halfDb,0),pt(nanos(later),0,0)},true)))
                throw std::runtime_error("save the independent physical reference");
            const auto reference = render();
            const auto firstChange = [](const auto& left) {
                return std::find_if(left.begin(),left.end(),[](float value) { return value != .5f; }) - left.begin();
            };
            const auto actualChange = clipStart+firstChange(actual[0]);
            const auto expectedChange = clipStart+firstChange(reference[0]);
            std::printf("Musical automation clock %d tick %lld: placed %lld/%lld, audible %lld/%lld\n",
                        static_cast<int>(clock),static_cast<long long>(knot),static_cast<long long>(placed),
                        static_cast<long long>(expected),static_cast<long long>(actualChange),
                        static_cast<long long>(expectedChange));
            const auto localKnot = static_cast<std::size_t>(expected-clipStart);
            const bool signedStep = !mixed || (expectedChange==expected &&
                reference[1][localKnot-1]==-.25f && reference[1][localKnot]>-.25f && reference[1][localKnot]<0);
            check(placed==expected && actual==reference && signedStep && expectedChange>=expected &&
                  expectedChange<clipStart+static_cast<std::int64_t>(reference[0].size()),
                  "the reopened automation step reaches exact signed stereo at the half-frame sample");
        }
    }
}

// --- evaluation ------------------------------------------------------------------------

void evaluation() {
    rows::Model m;
    add(m, laneRow(1, 1), {pt(0, 2.0), pt(1000000000, 2.0, 0), pt(1000000000, 5.0), pt(2000000000, 9.0)});
    add(m, laneRow(2, 1), {});
    add(m, laneRow(3, 1), {pt(500000000, 4.0)});
    AutomationProgram prog(m, 48000.0);
    const auto& a = *prog.lane(1);
    check(valueAt(a, -100) == 2.0 && valueAt(a, 0) == 2.0, "before the first point: the first value");
    check(valueAt(a, 47999) == 2.0 && valueAt(a, 48000) == 5.0, "two points at one time are a step: the later value from that sample on");
    check(valueAt(a, 72000) == 7.0, "linear halfway between 5 and 9");
    check(valueAt(a, 96000) == 9.0 && valueAt(a, 1000000000) == 9.0, "at and after the last point: the last value");
    check(valueAt(*prog.lane(2), 12345) == -6.0, "a lane with no points reads its default_value");
    check(valueAt(*prog.lane(3), 0) == 4.0 && valueAt(*prog.lane(3), 99999) == 4.0, "a lane with one point reads it everywhere");

    // Every curve shape through SPEC 6.3.2's evaluator.
    bool shapes = true;
    for (std::uint8_t c = 0; c <= 5; ++c)
        for (float t : {-1.0f, -0.4f, 0.0f, 0.6f, 1.0f}) {
            rows::Model s;
            add(s, laneRow(9, 1), {pt(0, -1.0, c, t), pt(1000000000, 3.0)});
            AutomationProgram ps(s, 48000.0);
            for (std::int64_t k = 0; k <= 48000; k += 1500)
                shapes = shapes && valueAt(*ps.lane(9), k) ==
                                       curveValue(-1.0, 3.0, static_cast<double>(k) / 48000.0, c, static_cast<double>(t));
        }
    check(shapes, "every curve shape and tension evaluates through the curve formulas");

    // fill agrees with valueAt at every stride, and allocates nothing.
    std::vector<double> buf(4096);
    bool agree = true;
    for (std::int64_t stride : {1, 7, 64, 0, -3}) {
        const std::int64_t first = stride < 0 ? 120000 : -500;
        fill(a, first, stride, buf.size(), buf.data());
        for (std::size_t k = 0; k < buf.size(); ++k)
            agree = agree && buf[k] == valueAt(a, first + static_cast<std::int64_t>(k) * stride);
    }
    check(agree, "fill agrees with valueAt: strides 1, 7, 64, 0 and backwards");
    allocations.store(0);
    counting.store(true);
    fill(a, 0, 1, buf.size(), buf.data());
    fill(a, -10, 33, buf.size(), buf.data());
    double sum = 0.0;
    for (std::int64_t k = 0; k < 1000; ++k) sum += valueAt(a, k * 97);
    counting.store(false);
    check(allocations.load() == 0 && std::isfinite(sum), "fill and valueAt allocate nothing");
}

// --- refusals ---------------------------------------------------------------------------

void refusals() {
    struct Case { const char* what; const char* expect; std::vector<AutomationPoint> points; };
    AutomationPoint reserved = pt(20, 1.0);
    reserved.reserved = 1;
    const std::vector<Case> cases = {
        {"times out of order", "out of order", {pt(0, 0.0), pt(100, 1.0), pt(50, 0.5), pt(200, 1.0)}},
        {"a non-finite value", "not finite", {pt(0, 0.0), pt(10, std::numeric_limits<double>::quiet_NaN())}},
        {"an infinite value", "not finite", {pt(0, 0.0), pt(10, std::numeric_limits<double>::infinity())}},
        {"a value below min_value", "below min_value", {pt(0, 0.0), pt(10, -1.5)}},
        {"a value above max_value", "above max_value", {pt(0, 0.0), pt(10, 12.5)}},
        {"curve above 5", "above 5", {pt(0, 0.0, 6), pt(10, 1.0)}},
        {"non-zero reserved bytes", "reserved bytes", {pt(0, 0.0), reserved}},
        {"a time before the project start", "before the project start", {pt(-10, 0.0), pt(10, 1.0)}},
    };
    for (const auto& c : cases) {
        rows::Model m;
        auto bad = laneRow(4, 0);
        bad.minValue = -1.0;
        bad.maxValue = 12.0;
        add(m, bad, c.points);
        add(m, laneRow(5, 0), {pt(0, 1.0), pt(kQuarter, 2.0)});   // a good lane beside it
        AutomationProgram prog(m, 48000.0);
        check(prog.lane(4) == nullptr && hasProblem(prog, "automation_lanes#4: refused", c.expect) && prog.lane(5) != nullptr,
              std::string("refused whole, with a named problem: ") + c.what);
    }

    // Header-level refusals.
    rows::Model m;
    rows::AutomationData flags;
    flags.laneId = 6;
    flags.blob = writeStream<AutomationPoint>(FourCC::Automation, std::vector<AutomationPoint>{pt(0, 0.0)}, 1,
                                              StreamFlags::SortedByTime | (1u << 5));
    m.automationLanes.push_back(laneRow(6, 0));
    m.automationData.push_back(flags);
    add(m, laneRow(7, 0), {pt(0, 0.0)});
    m.automationData.back().blob = stream({pt(0, 0.0)}, true);   // says ns; the lane says ticks
    rows::AutomationData notAut;
    notAut.laneId = 8;
    notAut.blob = writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>(1));
    m.automationLanes.push_back(laneRow(8, 0));
    m.automationData.push_back(notAut);
    AutomationProgram prog(m, 48000.0);
    check(!prog.lane(6) && hasProblem(prog, "#6: refused", "reserved header flags"), "refused: reserved header flag bits");
    check(!prog.lane(7) && hasProblem(prog, "#7: refused", "time unit"), "refused: a stream in ns on a lane in ticks");
    check(!prog.lane(8) && hasProblem(prog, "#8: refused", "not readable"), "refused: a stream that is not AAUT");

    // A bad point late in a long lane: nothing of it is kept.
    rows::Model late;
    std::vector<AutomationPoint> many;
    for (int k = 0; k < 100; ++k) many.push_back(pt(k * 1000, k));
    many[97].value = std::numeric_limits<double>::quiet_NaN();
    add(late, laneRow(11, 0), many);
    AutomationProgram lp(late, 48000.0);
    check(lp.lane(11) == nullptr && lp.lanes().empty() && hasProblem(lp, "#11: refused", "point 97"),
          "a bad point 97 of 100 refuses the whole lane, never the first 97");

    bool twoAtOnce = true;
    rows::Model step;
    add(step, laneRow(12, 0), {pt(0, 0.0), pt(kQuarter, 0.0), pt(kQuarter, 1.0)});
    AutomationProgram sp(step, 48000.0);
    twoAtOnce = sp.lane(12) != nullptr && sp.problems().empty();
    check(twoAtOnce, "two points at one time are a step, allowed");

    AutomationProgram noRate(step, 0.0);
    check(noRate.lanes().empty() && hasProblem(noRate, "session rate"), "a session rate of 0 compiles nothing, and says so");
}

void notPlayedYet() {
    rows::Model m;
    add(m, laneRow(1, 0, "project"), {pt(0, 1.0)});
    add(m, laneRow(2, 0, "routing"), {pt(0, 1.0)});
    add(m, laneRow(3, 0, "clip"), {pt(0, 1.0)});
    add(m, laneRow(4, 0, "device"), {pt(0, 1.0)});
    rows::AutomationData env;
    env.laneId = 4;
    env.clipId = 77;
    env.blob = stream({pt(0, 0.5)}, false);
    m.automationData.push_back(env);
    AutomationProgram prog(m, 48000.0);
    check(!prog.lane(1) && hasProblem(prog, "#1", "owner 'project' not played yet"), "a 'project' lane is reported as not played yet");
    check(!prog.lane(2) && hasProblem(prog, "#2", "routing target is not an existing track send"), "a routing lane without a real send is refused explicitly");
    check(!prog.lane(3) && hasProblem(prog, "#3", "owner 'clip' not played yet"), "a clip-owned lane is reported as not played yet");
    check(prog.lane(4) && prog.lane(4)->points.size() == 1 && valueAt(*prog.lane(4), 0) == 1.0 &&
              hasProblem(prog, "#4", "clip envelope (clips#77): missing clip"),
          "a clip envelope is reported and never mixed into its lane's arrangement stream");
}

// --- the rows, through a real store ------------------------------------------------------

void throughTheStore() {
    const test::TempDirectory scratch("automation", "store");
    StoreError e = StoreError::Ok;
    const auto store = Store::createEmpty(scratch.path() / "auto.adi", e);
    check(store != nullptr, "a store to read from");
    if (!store) return;
    store->db().exec(
        "INSERT INTO automation_lanes(id, owner_kind, owner_id, param_ref, param_name, time_base, value_domain, "
        "unit, default_value, min_value, max_value, enabled) "
        "VALUES (3, 'track', 1, 'volume', 'Volume', 0, 'real', 'dB', -6.0, -70.0, 6.0, 0)");
    const auto blob = stream({pt(0, -12.0), pt(kQuarter, 0.0, 2, 0.5f)}, false);
    check(store->putAutomationData(3, std::nullopt, blob), "the lane's stream is stored");
    store->db().exec("INSERT INTO tracks(id, kind, name) VALUES (1, 'audio', 'Bass')");
    store->db().exec("INSERT INTO clips(id, track_id, kind, time_base, pos_ticks) VALUES (42, 1, 'midi', 0, 0)");
    const auto env = stream({pt(0, 1.0)}, false);
    check(store->putAutomationData(3, 42, env), "a clip envelope is stored beside it");
    const rows::Model m = rows::readModel(*store);
    const bool lane = m.automationLanes.size() == 1 && m.automationLanes[0].id == 3 &&
                      m.automationLanes[0].ownerKind == "track" && m.automationLanes[0].unit == "dB" &&
                      m.automationLanes[0].minValue == -70.0 && m.automationLanes[0].maxValue == 6.0 &&
                      !m.automationLanes[0].enabled && m.automationLanes[0].valueDomain == "real";
    check(lane, "readModel reads the lane row, nullable bounds included");
    check(m.automationData.size() == 2 && m.automationData[0].blob == blob && !m.automationData[0].clipId &&
              m.automationData[1].clipId == 42,
          "readModel reads each stream's bytes, the arrangement stream first");
    AutomationProgram prog(m, 48000.0);
    check(prog.problems().size() == 1 && hasProblem(prog, "#3", "clip envelope (clips#42)"),
          "the stored clip envelope is reported, the only problem");
    const auto* l = prog.lane(3);
    check(l && !l->enabled && l->points.size() == 2 && l->points[1].sample == 24000 && l->points[1].curve == 2,
          "compiled from the store: placed, and a disabled lane keeps enabled = false");
}

void clipClockBeforeLateTempo() {
    const test::TempDirectory scratch("automation", "late-tempo");
    StoreError error = StoreError::Ok;
    const auto path = scratch.path() / "tempo.adi";
    auto store = Store::createEmpty(path, error);
    check(store != nullptr, "a store for a late first tempo row");
    if (!store) return;
    auto& db = store->db();
    db.exec("INSERT INTO tracks(id, kind, name) VALUES (1, 'audio', 'Automation')");
    db.exec("DELETE FROM tempo_map");
    db.exec("INSERT INTO tempo_map(pos_ticks, bpm) VALUES (11531520, 60), (23063040, 120)");
    db.exec("INSERT INTO automation_lanes(id, owner_kind, owner_id, param_ref, time_base, value_domain, default_value) "
            "VALUES (1, 'track', 1, 'volume', 0, 'real', -6), (2, 'track', 1, 'pan', 1, 'real', -6)");
    db.exec("INSERT INTO clips(id, track_id, kind, time_base, pos_ticks, length_ticks) "
            "VALUES (11, 1, 'midi', 0, 2882880, 5765760), (12, 1, 'midi', 0, 11531520, 11531520)");
    db.exec("INSERT INTO clips(id, track_id, kind, time_base, pos_ns, length_ns) "
            "VALUES (13, 1, 'midi', 1, 0, 35000000)");
    check(store->putAutomationData(1, 11, stream({pt(0, -12.0, 0), pt(kQuarter / 2, -3.0, 0)}, false)) &&
              store->putAutomationData(1, 12, stream({pt(0, -12.0, 0), pt(kQuarter, -3.0, 0)}, false)) &&
              store->putAutomationData(2, 13, stream({pt(0, -12.0, 0), pt(20000000, -3.0, 0)}, true)),
          "the musical and absolute clip envelopes are stored");

    constexpr double rate = 44100.0;
    for (const bool ramp : {false, true}) {
        if (ramp) db.exec("UPDATE tempo_map SET curve = 1 WHERE pos_ticks = 11531520");
        const auto program = compileAutomation(rows::readModel(*store), rate);
        const auto* musical = program->lane(1);
        const auto* absolute = program->lane(2);
        const std::string label = ramp ? "linear ramp" : "stepped tempo";
        check(musical && absolute && program->problems().empty(), label + " compiles both saved envelope time bases");
        if (!musical || !absolute) continue;
        check(valueAt(*musical, 22049) == -6.0 && valueAt(*musical, 22050) == -12.0 &&
                  valueAt(*musical, 44099) == -12.0 && heldValueAt(*musical, 44100, -6.0) == -3.0 &&
                  valueAt(*musical, 66149) == -3.0 && valueAt(*musical, 66150) == -6.0,
              label + " uses the first saved 60 BPM before its authored tick");
        const auto midpoint = std::llround(rate * (ramp ? 2.0 + 2.0 * std::log(1.5) : 3.0));
        check(valueAt(*musical, 88199) == -6.0 && valueAt(*musical, 88200) == -12.0 &&
                  valueAt(*musical, midpoint - 1) == -12.0 && valueAt(*musical, midpoint) == -3.0,
              label + " keeps the authored timing beyond the first tempo row");
        check(valueAt(*absolute, 881) == -12.0 && valueAt(*absolute, 882) == -3.0 &&
                  valueAt(*absolute, 1543) == -3.0 && valueAt(*absolute, 1544) == -6.0,
              label + " preserves absolute point placement and half-sample end rounding");
    }
}

// --- concurrency: an immutable program read from many threads ---------------------------

void savedClipEnvelopeBezierBoundary() {
    constexpr auto width=kQuarter/256;
    constexpr auto halfDb=-6.020599913279624;
    struct Reading { std::uint32_t rate; double bpm; std::int64_t start, middle, edge, end; };
    // For shape +1 from b to 2b, use x=2s-s² and the independent
    // integral (60*rate/b)*(2*atan(s)-log(1+s²)). The first endpoint is
    // 29649.499999999997934536...; even an extended multiply hides its residual.
    constexpr std::array readings{
        Reading{44100,0x1.394b81b8042d2p+6,29581,29616,29649,29715},
        Reading{48000,0x1.a535cd49f7b30p+6,23948,23976,24003,24057},
        Reading{96000,0x1.a54228329711cp+6,47890,47946,48001,48108}};
    enum class Edge { Start, End, Knot, Wrap };
    for (const auto& reading : readings) for (const auto edge : {Edge::Start,Edge::End,Edge::Knot,Edge::Wrap}) {
        const bool entering=edge==Edge::Start;
        const bool exiting=edge==Edge::End;
        const bool wrapping=edge==Edge::Wrap;
        const auto in=entering ? reading.edge : reading.start;
        const auto out=exiting ? reading.edge : reading.end;
        const auto locate=reading.start-16;
        const auto nanos=[&](std::int64_t frame) {
            return (frame*1'000'000'000+reading.rate/2)/reading.rate;
        };
        const test::TempDirectory folder("automation","clip-bezier-edge");
        const auto path=folder.path()/"clip.adi";
        StoreError error{};
        auto store=Store::createEmpty(path,error);
        if(!store) throw std::runtime_error("create saved Bézier clip envelope");
        {
            auto& db=store->db();
            db.exec("DELETE FROM tempo_map;"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Track',0),(9,'master','Main',1);"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format,channels,frames)"
                " VALUES(1,'clip-bezier-fixture','tone.wav','wav',2,256);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value)"
                " VALUES(1,'track',1,'volume',0,'real',0)");
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,?,2,1),(?,?,0,0)");
            tempo.bind(1,reading.bpm);
            tempo.bind(2,kQuarter);
            tempo.bind(3,2*reading.bpm);
            tempo.exec();
            SQLite::Statement media(db,"UPDATE media_files SET sample_rate=? WHERE id=1");
            media.bind(1,static_cast<int>(reading.rate));
            media.exec();
            SQLite::Statement audioClip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns)"
                                           " VALUES(1,1,'audio',1,?,?)");
            audioClip.bind(1,nanos(locate));
            audioClip.bind(2,nanos(locate+256)-nanos(locate));
            audioClip.exec();
            db.exec("INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(1,1,256)");
            // A silent musical clip controls the track without moving its PCM source.
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks,"
                                      "loop_enabled,loop_start_ticks,loop_len_ticks) VALUES(2,1,'midi',0,?,?,?,0,?)");
            clip.bind(1,entering ? kQuarter : kQuarter-width);
            clip.bind(2,(entering || exiting) ? width : 2*width);
            clip.bind(3,wrapping ? 1 : 0);
            if(wrapping) clip.bind(4,width); else clip.bind(4);
            clip.exec();
        }
        const auto points=entering || exiting ? stream({pt(0,halfDb,0)},false)
            : stream({pt(0,0,0),pt(wrapping ? width/2 : width,halfDb,0)},false);
        if(!store->putAutomationData(1,2,points)) throw std::runtime_error("write the saved Bézier clip envelope");
        std::array<float,512> input{};
        for(std::size_t i=0;i<input.size();i+=2) {
            input[i]=.5f;
            input[i+1]=-.25f;
        }
        {
            audio::WavWriter writer(folder.path()/"tone.wav",reading.rate,2,audio::WavFormat::Float32);
            writer.write(input.data(),256);
            writer.close();
        }
        if(!store->close()) throw std::runtime_error("close the saved clip envelope");
        store.reset();
        store=Store::open(path,error);
        if(!store) throw std::runtime_error("reopen the saved clip envelope");

        const auto program=compileAutomation(rows::readModel(*store),reading.rate);
        const auto* lane=program->lane(1);
        if(!lane || lane->clipEnvelopes.size()!=1 || !program->problems().empty())
            throw std::runtime_error("compile the reopened Bézier clip program");
        const auto boundary=automationBoundaryAfter(*lane,reading.edge-1);
        const auto& envelope=lane->clipEnvelopes.front();
        const auto before=valueAt(*lane,reading.edge-1), after=valueAt(*lane,reading.edge);
        const auto decreases=entering || edge==Edge::Knot;
        check(envelope.begin==in && envelope.end==out && boundary==reading.edge &&
                  before==(decreases ? 0 : halfDb) && after==(decreases ? halfDb : 0),
              "saved clip bounds and held values use the shared nearest Bézier sample");

        const auto render=[&] {
            Session session;
            session.graph().setFadeFrames(0);
            if(!session.load(*store,{}, {2,static_cast<double>(reading.rate),256}))
                throw std::runtime_error(session.error());
            session.transport().locate(locate);
            session.transport().play();
            if(!session.clips()->prime(std::chrono::seconds(10)))
                throw std::runtime_error("prime the physical envelope source");
            std::array<std::array<float,256>,2> pcm{};
            auto first=locate;
            for(const auto last : {reading.start,reading.edge-1,reading.edge,reading.edge+1,reading.edge+8}) {
                const auto offset=first-locate;
                float* channels[]{pcm[0].data()+offset,pcm[1].data()+offset};
                session.process({channels,nullptr,2,0,static_cast<std::int32_t>(last-first),offset});
                first=last;
            }
            return pcm;
        };
        const auto actual=render();
        store->db().exec("UPDATE automation_lanes SET time_base=1 WHERE id=1; DELETE FROM automation_data WHERE clip_id=2");
        const auto physicalStart=decreases ? reading.edge : (wrapping ? reading.middle : reading.start);
        const auto physicalEnd=decreases ? reading.end : reading.edge;
        if(!store->putAutomationData(1,std::nullopt,
                stream({pt(0,0,0),pt(nanos(physicalStart),halfDb,0),pt(nanos(physicalEnd),0,0)},true)))
            throw std::runtime_error("save the independent literal envelope reference");
        const auto expected=render();
        const auto at=static_cast<std::size_t>(reading.edge-locate);
        std::printf("Clip envelope Bézier %u Hz variant %d: edge %lld expected %lld; signed actual %+.7f/%+.7f expected %+.7f/%+.7f\n",
                    static_cast<unsigned>(reading.rate),static_cast<int>(edge),static_cast<long long>(boundary),
                    static_cast<long long>(reading.edge),static_cast<double>(actual[0][at]),static_cast<double>(actual[1][at]),
                    static_cast<double>(expected[0][at]),static_cast<double>(expected[1][at]));
        check(actual==expected && expected[0][at]>0 && expected[1][at]<0 && expected[0][at]!=expected[0][at-1],
              "reopened clip envelope matches the independent signed stereo transition at the Bézier edge");
    }
}

void clipEnvelopeLargeHeldRange() {
    constexpr std::int64_t limit=std::int64_t{1}<<50;
    constexpr std::int64_t rate=65536;
    constexpr auto ticks=kQuarter*(limit/rate);
    rows::Model model;
    model.tempo={{0,60,0,0}};
    rows::Clip clip;
    clip.id=1;
    clip.trackId=7;
    clip.kind="midi";
    clip.posTicks=ticks-kQuarter;
    clip.lengthTicks=kQuarter;
    model.clips.push_back(clip);
    add(model,laneRow(1,0),{pt(0,-12,0)});
    model.automationData.back().clipId=1;
    const AutomationProgram exact(model,rate);
    const auto* lane=exact.lane(1);
    check(exact.problems().empty() && lane && lane->clipEnvelopes.size()==1 &&
              lane->clipEnvelopes.front().begin==limit-rate && lane->clipEnvelopes.front().end==limit,
          "a large exact held clip keeps its accepted exclusive sample at the projection limit");
    model.clips.front().lengthTicks=2*kQuarter;
    const AutomationProgram outside(model,rate);
    const auto* rejected=outside.lane(1);
    check(rejected && rejected->clipEnvelopes.empty() && hasProblem(outside,"clip time outside supported range"),
          "a large placement beyond the exact held projection remains refused");
}

void clipEnvelopeHeldHalfFrame() {
    constexpr std::int64_t tie = 37180, exact = 228;
    constexpr auto rate = 44100;
    static_assert(2 * tie * 60 * rate == (2 * exact - 1) * kQuarter * 75);
    for (const auto neighbor : {-1,0,1}) {
        const test::TempDirectory scratch("automation","clip-held-half-frame");
        const auto path = scratch.path()/"half-clip.adi";
        StoreError error{};
        auto store = Store::createEmpty(path,error);
        if (!store) throw std::runtime_error("create saved clip-envelope project");
        auto& db = store->db();
        db.exec("DELETE FROM tempo_map;"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,75,0),(11531520,75,1),(23063040,150,0);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Knot',0),"
                  "(2,'midi','Start',1),(3,'midi','End',2);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value)"
                  " VALUES(1,'track',1,'volume',0,'real',0),(2,'track',2,'volume',0,'real',0),"
                   "(3,'track',3,'volume',0,'real',0);");
        const auto tick = tie+neighbor;
        const auto expected = exact-(neighbor<0 ? 1 : 0);
        {
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks)"
                                       " VALUES(?,?,'midi',0,?,?)");
            const auto addClip = [&](int id, std::int64_t begin, std::int64_t length) {
                clip.bind(1,id); clip.bind(2,id); clip.bind(3,begin); clip.bind(4,length); clip.exec(); clip.reset();
            };
            addClip(1,0,kQuarter);
            addClip(2,tick,kQuarter);
            addClip(3,0,tick);
        }
        const auto flat = stream({pt(0,-6.0,0)},false);
        if (!store->putAutomationData(1,1,stream({pt(0,0,0),pt(tick,-6.0,0)},false)) ||
            !store->putAutomationData(2,2,flat) || !store->putAutomationData(3,3,flat))
            throw std::runtime_error("write the three saved envelope boundaries");
        if (!store->close()) throw std::runtime_error("close the saved clip envelopes");
        store.reset();
        store=Store::open(path,error);
        if (!store) throw std::runtime_error("reopen the saved clip envelopes");
        const auto program = compileAutomation(rows::readModel(*store),rate);
        const auto* knot = program->lane(1);
        const auto* start = program->lane(2);
        const auto* end = program->lane(3);
        if (!knot || !start || !end || !program->problems().empty())
            throw std::runtime_error("compile the reopened clip envelopes");
        const auto before = expected-1;
        std::printf("Clip envelope held tick %lld: knot %lld, start %lld, end %lld, expected %lld\n",
                    static_cast<long long>(tick),static_cast<long long>(automationBoundaryAfter(*knot,0)),
                    static_cast<long long>(automationBoundaryAfter(*start,0)),
                    static_cast<long long>(automationBoundaryAfter(*end,0)),static_cast<long long>(expected));
        check(automationBoundaryAfter(*knot,0)==expected &&
              valueAt(*knot,before)==0 && valueAt(*knot,expected)==-6,
              "a saved nonloop musical envelope knot uses the exact held sample");
        check(automationBoundaryAfter(*start,0)==expected &&
              valueAt(*start,before)==0 && valueAt(*start,expected)==-6,
              "a saved clip envelope begins on the same held sample as its clip");
        check(automationBoundaryAfter(*end,0)==expected &&
              valueAt(*end,before)==-6 && valueAt(*end,expected)==0,
              "a saved clip envelope gives up the exclusive held End sample");
    }
}

void clipEnvelopeHeldLoopHalfFrame() {
    constexpr auto tie = std::int64_t{37180};
    constexpr auto rate = 44100;
    constexpr auto rounded = 228;
    static_assert(2*tie*60*rate==(2*rounded-1)*kQuarter*75);
    for (const auto neighbor : {-1,0,1}) {
        const test::TempDirectory scratch("automation","clip-loop-half-frame");
        const auto path = scratch.path()/"half-loop.adi";
        StoreError error{};
        auto store=Store::createEmpty(path,error);
        if (!store) throw std::runtime_error("create the saved half-frame loop");
        auto& db=store->db();
        db.exec("DELETE FROM tempo_map;"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,75,0),(11531520,75,1),(23063040,150,0);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Loop boundary',0),"
                 "(2,'midi','Loop knot',1);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value)"
                 " VALUES(1,'track',1,'volume',0,'real',0),(2,'track',2,'volume',0,'real',0);");
        const auto tick=tie+neighbor;
        const auto first=rounded-(neighbor<0 ? 1 : 0);
        {
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks,"
                                      "loop_enabled,loop_start_ticks,loop_len_ticks) VALUES(?,?,'midi',0,0,5765760,1,0,?)");
            const auto add=[&](int id,std::int64_t loop) {
                clip.bind(1,id); clip.bind(2,id); clip.bind(3,loop); clip.exec(); clip.reset();
            };
            add(1,tick);
            add(2,2*tie);
        }
        if (!store->putAutomationData(1,1,stream({pt(0,0,0),pt(tie/2,-6,0)},false)) ||
            !store->putAutomationData(2,2,stream({pt(0,0,0),pt(tick,-6,0)},false)))
            throw std::runtime_error("save the wrapping controls and the interior knot");
        if (!store->close()) throw std::runtime_error("close the saved half-frame loop");
        store.reset();
        store=Store::open(path,error);
        if (!store) throw std::runtime_error("reopen the saved half-frame loop");
        const auto program=compileAutomation(rows::readModel(*store),rate);
        const auto* wrap=program->lane(1);
        const auto* knot=program->lane(2);
        if (!wrap || !knot || !program->problems().empty())
            throw std::runtime_error("compile the reopened looping envelopes");
        std::printf("Clip envelope held loop tick %lld: wrap %lld, knot %lld, exact %d\n",
                    static_cast<long long>(tick),static_cast<long long>(automationBoundaryAfter(*wrap,200)),
                    static_cast<long long>(automationBoundaryAfter(*knot,200)),first);
        check(automationBoundaryAfter(*wrap,200)==first &&
              valueAt(*wrap,first-1)==-6 && valueAt(*wrap,first)==0,
              "a held loop envelope uses the exact first wrap sample");
        check(automationBoundaryAfter(*knot,200)==first &&
              valueAt(*knot,first-1)==0 && valueAt(*knot,first)==-6 &&
              automationBoundaryAfter(*knot,655)==455+first &&
              valueAt(*knot,454+first)==0 && valueAt(*knot,455+first)==-6,
              "the held musical knot stays exact on both loops");
        check(automationBoundaryAfter(*wrap,400)==455 && valueAt(*wrap,454)==-6 && valueAt(*wrap,455)==0,
              "the second loop boundary still uses the independent integral sample");
    }
}

void clipEnvelopeMixedStepHalfFrame() {
    constexpr auto rate = 44'100;
    constexpr std::int64_t originFrame = 22'050, localTie = 134'992, first = 23'083, lap = 2065;
    static_assert(2*localTie*rate==(2*(first-originFrame)-1)*kQuarter);
    static_assert(2*localTie*rate==lap*kQuarter);
    for (const auto neighbor : {-1,0,1}) {
        const auto tick = localTie+neighbor;
        const auto at = first-(neighbor<0 ? 1 : 0);
        const test::TempDirectory scratch("automation","clip-mixed-step");
        const auto path = scratch.path()/"mixed.adi";
        StoreError error{};
        auto store = Store::createEmpty(path,error);
        if (!store) throw std::runtime_error("create the mixed-step clip envelope project");
        auto& db=store->db();
        db.exec("DELETE FROM tempo_map;"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(5765760,60,0);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Knot',0),"
                "(2,'midi','Start',1),(3,'midi','End',2),(4,'midi','Wrap',3),(5,'midi','Recurring knot',4)");
        {
            SQLite::Statement lane(db,"INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value)"
                                      " VALUES(?,'track',?,'volume',0,'real',0)");
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks,"
                                      "loop_enabled,loop_start_ticks,loop_len_ticks) VALUES(?,?,'midi',0,?,?,?,0,?)");
            const auto add = [&](int id, std::int64_t begin, std::int64_t length, std::int64_t loop = 0) {
                lane.bind(1,id); lane.bind(2,id); lane.exec(); lane.reset();
                clip.bind(1,id); clip.bind(2,id); clip.bind(3,begin); clip.bind(4,length);
                clip.bind(5,loop>0 ? 1 : 0);
                if (loop>0) clip.bind(6,loop);
                else clip.bind(6);
                clip.exec(); clip.reset();
            };
            add(1,kQuarter,kQuarter);
            add(2,kQuarter+tick,kQuarter);
            add(3,kQuarter,tick);
            add(4,kQuarter,kQuarter,tick);
            add(5,kQuarter,kQuarter,2*localTie);
        }
        const auto flat = stream({pt(0,-6,0)},false);
        const auto knot = stream({pt(0,0,0),pt(tick,-6,0)},false);
        const auto middle = stream({pt(0,0,0),pt(localTie/2,-6,0)},false);
        if (!store->putAutomationData(1,1,knot) || !store->putAutomationData(2,2,flat) ||
            !store->putAutomationData(3,3,flat) || !store->putAutomationData(4,4,middle) ||
            !store->putAutomationData(5,5,knot))
            throw std::runtime_error("save the mixed-step envelope boundaries and recurring points");
        if (!store->close()) throw std::runtime_error("close the mixed-step clip envelope project");
        store.reset();
        store=Store::open(path,error);
        if (!store) throw std::runtime_error("reopen the mixed-step clip envelope project");

        const auto program = compileAutomation(rows::readModel(*store),rate);
        const auto* one = program->lane(1);
        const auto* start = program->lane(2);
        const auto* end = program->lane(3);
        const auto* wrap = program->lane(4);
        const auto* repeating = program->lane(5);
        if (!one || !start || !end || !wrap || !repeating || !program->problems().empty())
            throw std::runtime_error("compile the reopened mixed-step envelopes");
        const auto change = [&](const auto& lane) { return automationBoundaryAfter(lane,at-2); };
        const auto held = [](const auto& lane,std::int64_t sample) { return heldValueAt(lane,sample,0); };
        std::printf("Mixed-step envelope tick %lld: knot %lld start %lld end %lld wrap %lld repeated knot %lld expected %lld\n",
            static_cast<long long>(kQuarter+tick),static_cast<long long>(change(*one)),static_cast<long long>(change(*start)),
            static_cast<long long>(change(*end)),static_cast<long long>(change(*wrap)),
            static_cast<long long>(change(*repeating)),static_cast<long long>(at));
        check(change(*one)==at && held(*one,at-1)==0 && held(*one,at)==-6,
              "the reopened musical knot publishes its held value at the exact mixed-step sample");
        check(change(*start)==at && held(*start,at-1)==0 && held(*start,at)==-6,
              "the reopened clip envelope starts on the exact mixed-step sample");
        check(change(*end)==at && held(*end,at-1)==-6 && held(*end,at)==0,
              "the reopened clip envelope gives up its exclusive mixed-step end");
        check(change(*wrap)==at && held(*wrap,at-1)==-6 && held(*wrap,at)==0,
              "the reopened looping envelope resets its value at the exact mixed-step wrap");
        check(change(*repeating)==at && held(*repeating,at-1)==0 && held(*repeating,at)==-6 &&
              automationBoundaryAfter(*repeating,originFrame+lap)==at+lap &&
              held(*repeating,at+lap-1)==0 && held(*repeating,at+lap)==-6,
              "the reopened musical envelope publishes the exact mixed-step knot on both laps");
    }
}

void clipEnvelopeFractionalTempoLoop() {
    constexpr double rate=48000.0, firstBpm=.005, lastBpm=.025, delta=lastBpm-firstBpm;
    constexpr double timePerTick=60.0/static_cast<double>(kQuarter);
    constexpr double finalTickFrames=rate*timePerTick/lastBpm;
    for (const auto& [curve,tension,knot,label] :
         {std::tuple{1,0.,std::int64_t{291667},"linear"},
          std::tuple{1,0.,std::int64_t{281250},"linear half-sample"},
          std::tuple{2,.75,std::int64_t{281250},"Bézier half-sample"}}) {
        const test::TempDirectory directory("automation","fractional-tempo-loop");
        const auto path=directory.path()/"automation.adi";
        StoreError error=StoreError::Ok;
        auto store=Store::createEmpty(path,error);
        check(store!=nullptr,std::string(label)+" creates a saved project");
        if (!store) return;
        {
            auto& db=store->db();
            db.exec("INSERT INTO tracks(id,kind,name) VALUES (1,'audio','Envelope'),(2,'audio','Control');"
                "DELETE FROM tempo_map;"
                "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(1,0.025);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value) "
                "VALUES(1,'track',1,'volume',1,'real',-6),(2,'track',1,'pan',1,'real',-6),"
                "(3,'track',2,'volume',0,'real',-6);"
                "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks,loop_enabled,loop_len_ticks) "
                "VALUES(11,1,'midi',0,0,8,1,4),(13,2,'midi',0,0,8,1,4);"
                "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) "
                "VALUES(12,1,'midi',1,156250,1000000);");
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,0.005,?,?)");
            tempo.bind(1,curve);
            tempo.bind(2,tension);
            tempo.exec();
            check(store->putAutomationData(1,11,stream({pt(0,-12.),pt(knot,-3.,0)},true)) &&
                store->putAutomationData(2,12,stream({pt(0,-12.,0),pt(125000,-3.,0)},true)) &&
                store->putAutomationData(3,13,stream({pt(0,-12.,0),pt(1,-3.,0)},false)),
                std::string(label)+" persists loop and alignment controls");
        }
        store.reset();
        store=Store::open(path,error);
        check(store!=nullptr,std::string(label)+" reopens the untouched saved envelope");
        if (!store) return;
        const auto compiled=compileAutomation(rows::readModel(*store),rate);
        const auto* loop=compiled->lane(1);
        const auto* absolute=compiled->lane(2);
        const auto* musical=compiled->lane(3);
        check(loop && absolute && musical && compiled->problems().empty(),std::string(label)+" compiles the three lanes");
        if (!loop || !absolute || !musical) continue;

        // Independent Bézier clock oracle: integrate dt/ds numerically in
        // curve-parameter space. The straight ramp uses its analytic inverse.
        const auto xAt=[tension](double s) { return (1+tension)*s-tension*s*s; };
        const auto integrate=[&](double end) {
            constexpr int steps=1024;
            const auto ds=end/steps;
            double sum=0;
            for (int i=0; i<=steps; ++i) {
                const auto s=static_cast<double>(i)*ds;
                const auto bpm=firstBpm+delta*((1-tension)*s+tension*s*s);
                const auto weight=i==0 || i==steps ? 1 : i%2==0 ? 2 : 4;
                sum+=weight*(1+tension-2*tension*s)/bpm;
            }
            return sum*ds*timePerTick/3;
        };
        const auto invert=[](const auto& function,double value) {
            double lo=0, hi=1;
            for (int i=0; i<46; ++i) {
                const auto mid=(lo+hi)/2;
                if (function(mid)<value) lo=mid; else hi=mid;
            }
            return (lo+hi)/2;
        };
        const auto timeAtTick=[&](double tick) {
            return curve==1 ? timePerTick*std::log1p(delta*tick/firstBpm)/delta
                            : integrate(invert(xAt,tick));
        };
        const auto storedSeconds=static_cast<double>(knot)/1e9;
        const auto phase=curve==1 ? firstBpm/delta*std::expm1(delta*storedSeconds/timePerTick)
                                  : xAt(invert(integrate,storedSeconds));
        const auto rampFrames=timeAtTick(1)*rate;
        const auto first=(knot*48000+500000000)/1000000000;
        const auto wrap=std::llround(rampFrames+3*finalTickFrames);
        const auto second=std::llround(rampFrames+(3+phase)*finalTickFrames);
        const auto interior=wrap+1;
        const auto tickAtInterior=(static_cast<double>(interior)-rampFrames)/finalTickFrames-3;
        const auto wanted=-12.+9.*timeAtTick(tickAtInterior)/storedSeconds;
        const auto got=valueAt(*loop,interior);
        auto actualSecond=wrap;
        while (actualSecond<wrap+20 && heldValueAt(*loop,actualSecond,-6.)==-12.) ++actualSecond;
        auto actualFirst=first-1;
        while (actualFirst<first+3 && heldValueAt(*loop,actualFirst,-6.)==-12.) ++actualFirst;
        const auto absoluteBefore=heldValueAt(*absolute,13,-6.);
        const auto absoluteFirst=heldValueAt(*absolute,14,-6.);
        std::printf("Fractional envelope %s: first %lld/%lld, wrap %lld, second %lld/%lld, source shape %.9f/%.9f, absolute 13/14 %.1f/%.1f\n",
            label,static_cast<long long>(actualFirst),static_cast<long long>(first),wrap,actualSecond,second,got,wanted,absoluteBefore,absoluteFirst);
        check(heldValueAt(*loop,first-1,-6.)==-12. && heldValueAt(*loop,first,-6.)==-3. &&
            heldValueAt(*loop,wrap,-6.)==-12.,std::string(label)+" keeps the stored first knot and the tick-loop wrap");
        check(actualSecond==second && std::binary_search(loop->changes.begin(),loop->changes.end(),second),
            std::string(label)+" maps the second held knot and owner boundary through the integrated ramp");
        check(interior<second && std::abs(got-wanted)<1e-6,
            std::string(label)+" projects the continuous intra-lap source time through the integrated ramp");
        const auto firstFraction=static_cast<double>((7.L/48000*1e9L)/static_cast<long double>(knot));
        check(valueAt(*loop,7)==curveValue(-12.,-3.,firstFraction,1,0.),
            std::string(label)+" keeps literal first-lap nanosecond interpolation at zero source offset");
        check(absoluteBefore==-12. && absoluteFirst==-3. &&
            std::binary_search(absolute->changes.begin(),absolute->changes.end(),14) &&
            valueAt(*absolute,55)==-3. && valueAt(*absolute,56)==-6.,
            std::string(label)+" preserves zero-offset linear placement and both half-sample ties");
        const auto musicalKnot=std::llround(rampFrames+4*finalTickFrames);
        check(heldValueAt(*musical,musicalKnot-1,-6.)==-12. && heldValueAt(*musical,musicalKnot,-6.)==-3.,
            std::string(label)+" preserves the integer-tick knot on the second lap");
    }
}

void concurrent() {
    rows::Model m;
    std::vector<AutomationPoint> points;
    for (int k = 0; k < 500; ++k) points.push_back(pt(static_cast<std::int64_t>(k) * 10000000, k % 7, static_cast<std::uint8_t>(k % 6), 0.3f));
    add(m, laneRow(1, 1), points);
    const auto program = compileAutomation(m, 96000.0);
    std::atomic<int> mismatches{0};
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r)
        readers.emplace_back([&, r] {
            std::array<double, 512> buf{};
            const auto* lane = program->lane(1);
            for (int round = 0; round < 50; ++round) {
                const std::int64_t first = static_cast<std::int64_t>(round) * 9000 + r;
                fill(*lane, first, 5, buf.size(), buf.data());
                for (std::size_t k = 0; k < buf.size(); k += 37)
                    if (buf[k] != valueAt(*lane, first + static_cast<std::int64_t>(k) * 5)) mismatches.fetch_add(1);
            }
        });
    const auto other = compileAutomation(m, 48000.0);   // a new generation built meanwhile
    for (auto& t : readers) t.join();
    check(mismatches.load() == 0 && other->lane(1) != nullptr, "four threads read one program while another compiles");
}
}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        const auto only = argc==2 ? std::string(argv[1]) : std::string{};
        if (only=="--mixed-clip-only") {
            clipEnvelopeMixedStepHalfFrame();
        } else if (only=="--bezier-clip-envelope-only") {
            savedClipEnvelopeBezierBoundary();
            clipEnvelopeLargeHeldRange();
        } else if (only=="--bezier-endpoint-only") {
            savedBezierEndpoint();
        } else {
            placement();
            savedMusicalHalfFrame();
            savedBezierEndpoint();
            evaluation();
            refusals();
            notPlayedYet();
            throughTheStore();
            clipClockBeforeLateTempo();
            savedClipEnvelopeBezierBoundary();
            clipEnvelopeLargeHeldRange();
            clipEnvelopeHeldHalfFrame();
            clipEnvelopeHeldLoopHalfFrame();
            clipEnvelopeMixedStepHalfFrame();
            clipEnvelopeFractionalTempoLoop();
            concurrent();
        }
    } catch (const std::exception& ex) {
        check(false, std::string("unexpected exception: ") + ex.what());
    }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
