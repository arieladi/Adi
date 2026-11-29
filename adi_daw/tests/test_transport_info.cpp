// SPDX-License-Identifier: GPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "adi/textproj_store.hpp"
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
#include <stdexcept>
#include <string_view>
#include <sstream>
#include <thread>

using namespace adi;
using namespace adi::engine;
namespace { std::atomic<unsigned> allocations{0}; }
void* operator new(std::size_t n) {
    if (audio::onAudioThread) ++allocations;
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return operator new(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try { return operator new(n); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t n, const std::nothrow_t& t) noexcept { return operator new(n, t); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }

namespace {
constexpr auto ppq = textproj::kPPQ; // SPEC 4.2
int checks = 0, failures = 0;
void check(bool ok, const char* label) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL %s\n", label); }
}
bool same(const TransportInfo& a, const TransportInfo& b) {
    return a.playing == b.playing && a.timelineSample == b.timelineSample && a.bpm == b.bpm &&
           a.timeSigNumerator == b.timeSigNumerator && a.timeSigDenominator == b.timeSigDenominator &&
           a.bar == b.bar && a.beat == b.beat && a.ticksInQuarter == b.ticksInQuarter;
}
bool parsePosition(const std::string& position, long long& bar, long long& beat) {
    std::istringstream input(position);
    char a = 0, b = 0;
    long long remainder = 0;
    return static_cast<bool>(input >> bar >> a >> beat >> b >> remainder) && a == '|' && b == '|';
}
struct Capture final : Node {
    TransportInfo last{};
    const TransportInfo* expected = nullptr;
    int calls = 0, nulls = 0;
    bool pointerMatches = true;
    bool wantsClock = false;
    std::optional<DeviceTransport> deviceClock;
    [[nodiscard]] bool wantsDeviceTransport() const noexcept override { return wantsClock; }
    // Enabled before the render thread starts; checked only on that thread.
    bool concurrent = false;
    std::atomic<int> observedBpm{0};
    std::atomic<unsigned> badViews{0};
    void process(const NodeIo& io) noexcept override {
        ++calls;
        if (expected) pointerMatches = pointerMatches && io.transport == expected;
        if (io.deviceTransport) deviceClock = *io.deviceTransport;
        if (!io.transport) ++nulls;
        else {
            last = *io.transport; // Never retain the callback's pointer.
            if (concurrent) {
                // At 24000 samples / 48 kHz: 120 BPM = 1q, 240 BPM = 2q.
                const bool valid = !last.playing && last.timelineSample == 24000 &&
                    last.bar == 1 && last.ticksInQuarter == 0 &&
                    last.timeSigNumerator == 4 && last.timeSigDenominator == 4 &&
                    ((last.bpm == 120 && last.beat == 2) || (last.bpm == 240 && last.beat == 3));
                if (!valid) ++badViews;
                observedBpm.store(static_cast<int>(last.bpm), std::memory_order_release);
            }
        }
        for (int c = 0; c < io.channels; ++c)
            std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.0f);
    }
};
struct Fixture {
    test::TempDirectory dir{"transport_info", "session"};
    std::unique_ptr<Store> store;
    Capture capture; // Outlive the session and all its published graphs.
    Session session;
    explicit Fixture() {
        StoreError error{};
        store = Store::createEmpty(dir.path() / "transport.adi", error);
        if (!store) throw std::runtime_error("create transport fixture");
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                        "(1,'audio','Capture',0),(9,'master','Master',1);");
        session.setSourcesFor([this](std::int64_t id) {
            return id == 1 ? std::vector<Node*>{&capture} : std::vector<Node*>{};
        });
        session.graph().setFadeFrames(0);
    }
    void load(int block = 4096, double rate = 48000) {
        if (!session.load(*store, {}, {2, rate, block})) throw std::runtime_error(session.error());
    }
    void refresh() {
        if (!session.refresh(*store)) throw std::runtime_error(session.error());
    }
    TransportInfo render(int frames) {
        std::array<float, 8192> out{};
        float* channels[] = {out.data(), out.data() + 4096};
        AudioIo io{channels, nullptr, 2, 0, frames, 987654321};
        session.process(io);
        return capture.last;
    }
    void tempoAndMeters() {
        // Tempo changes after one 4/4 bar; the first meter change truncates
        // the second bar. Later changes exercise eighth- and half-note beats.
        store->db().exec("DELETE FROM tempo_map; DELETE FROM time_signature_map;");
        store->db().exec("INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(" +
                        std::to_string(4 * ppq) + ",60,0);");
        store->db().exec("INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES"
                        "(0,4,4),(" + std::to_string(6 * ppq) + ",3,8),(" +
                        std::to_string(21 * ppq / 2) + ",2,2),(" +
                        std::to_string(14 * ppq) + ",7,16);");
    }
    TempoMap tempo() const { return TempoMap::fromRows(session.model().tempo); }
};

void boundaries() {
    Fixture f;
    f.tempoAndMeters();
    f.load();
    f.session.transport().play();
    const auto tempo = f.tempo();
    const auto meters = textproj::metersOf(f.session.model().signatures);
    // Every meter change and each adjacent sample; also both sides of tempo.
    for (const auto ticks : std::array<std::int64_t,5>{0, 4*ppq, 6*ppq, 21*ppq/2, 14*ppq}) {
        const auto sample = std::llround(tempo.ticksToSeconds(ticks) * 48000);
        for (const int delta : {-1,0,1}) {
            if (sample + delta < 0) continue;
            const auto first = sample + delta;
            f.session.transport().locate(first);
            const auto info = f.render(32);
            const auto inverseTick = tempo.secondsToTicks(static_cast<double>(first) / 48000);
            // The scheduled tempo or meter takes effect on its rounded sample.
            // Adjacent samples still use the continuous clock inverse.
            const auto expectedTick = delta == 0 ? std::max(inverseTick,ticks) : inverseTick;
            long long bar = 0, beat = 0;
            const auto position = textproj::renderPosition(expectedTick, meters);
            check(parsePosition(position, bar, beat),
                  "projection oracle parses");
            check(info.bar == bar && info.beat == beat, "bar/beat agree with projection around every change");
            check(info.timelineSample == first && info.playing, "timeline is block start, independent of stream clock");
            // TM-TT-01: the authored linear ramp plays; BPM falls linearly in
            // ticks from 120 to 60 and holds 60 from the change on.
            const double rampBpm = expectedTick < 4*ppq
                ? 120.0 - 60.0 * static_cast<double>(expectedTick) / static_cast<double>(4*ppq) : 60.0;
            check(std::abs(info.bpm - rampBpm) <= 1e-9 * rampBpm,
                  "stored linear ramp reports its instantaneous BPM including change boundary");
            const auto active = std::find_if(meters.rbegin(), meters.rend(), [expectedTick](const auto& m) {
                return m.start_ticks <= expectedTick;
            });
            check(active != meters.rend() && info.timeSigNumerator == active->numerator &&
                  info.timeSigDenominator == active->denominator, "current meter at change boundary");
            check(info.ticksInQuarter == expectedTick % ppq && info.ticksInQuarter >= 0 &&
                  info.ticksInQuarter < ppq &&
                  static_cast<std::int64_t>(static_cast<float>(info.ticksInQuarter)) == info.ticksInQuarter,
                  "quarter remainder is bounded and exact as Pd float");
        }
    }
    // The 120 to 60 BPM linear ramp over four quarters lasts
    // 60*4/(120-60)*ln(120/60) = 4 ln 2 seconds; 60 BPM holds after it.
    // Each locate is the first sample at or after the musical position,
    // which at 60 BPM is less than 120 ticks past it.
    const double rampSeconds = 4.0 * std::log(2.0);
    const auto firstSampleAt = [](double seconds) { return static_cast<std::int64_t>(std::ceil(seconds * 48000)); };
    const auto changeSample = firstSampleAt(rampSeconds);
    check(changeSample == static_cast<std::int64_t>(std::ceil(tempo.ticksToSeconds(4*ppq) * 48000)),
          "tempo map integrates the stored linear ramp exactly");
    constexpr std::int64_t sampleTicks = ppq / 48000 + 1; // ticks per sample at 60 BPM, rounded up
    f.session.transport().locate(changeSample); // 4q at the tempo change
    auto info = f.render(64);
    check(info.bar == 2 && info.beat == 1 && info.bpm == 60, "known bar/beat at tempo change");
    f.session.transport().locate(firstSampleAt(rampSeconds + 2.0)); // 6q; incomplete 4/4 bar counts
    info = f.render(64);
    check(info.bar == 3 && info.beat == 1 && info.timeSigNumerator == 3 && info.timeSigDenominator == 8,
          "known bar/beat at truncated-bar meter change");
    const auto quarterSample = firstSampleAt(rampSeconds + 2.75); // 6.75q: quarter ticks are NOT beat-local ticks
    f.session.transport().locate(quarterSample);
    info = f.render(64);
    const auto quarterTicks = tempo.secondsToTicks(static_cast<double>(quarterSample) / 48000);
    check(quarterTicks >= 27*ppq/4 && quarterTicks - 27*ppq/4 <= sampleTicks &&
          info.ticksInQuarter == quarterTicks % ppq && info.beat == 2,
          "quarter remainder independent of signature denominator");
}

void defaultsAndBlocks() {
    Fixture f;
    f.store->db().exec("DELETE FROM tempo_map; DELETE FROM time_signature_map;");
    f.load();
    f.session.transport().locate(120000); // 5q, default 120 BPM and 4/4
    const auto stopped = f.render(32);
    check(!stopped.playing && stopped.bar == 2 && stopped.beat == 2 && stopped.bpm == 120 &&
          stopped.timeSigNumerator == 4 && stopped.timeSigDenominator == 4, "empty maps mean 120 BPM, 4/4 from zero");
    check(same(stopped, f.render(4096)) && f.session.transport().position() == 120000,
          "stopped callbacks preserve transport");
    f.session.transport().play();
    for (const int frames : {32,64,128,256,512,1024,2048,4096}) {
        f.session.transport().locate(120000);
        auto expected = stopped; expected.playing = true;
        check(same(expected, f.render(frames)), "all block sizes 32..4096 see identical start values");
        check(f.session.transport().position() == 120000 + frames, "transport advances once after rendering");
        f.session.transport().loop(24000, 24000 + 2*frames);
        f.session.transport().locate(24000 + frames);
        check(f.render(frames).timelineSample == 24000 + frames, "last pre-wrap block retains its first sample");
        const auto wrapped = f.render(frames);
        check(wrapped.timelineSample == 24000 && wrapped.bar == 1 && wrapped.beat == 2,
              "block following loop wrap starts exactly at loop start");
        f.session.transport().loop(0,0,false);
    }
    // metersOf prepends default 4/4 when the first stored event is later.
    f.store->db().exec("INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(" +
                      std::to_string(6*ppq) + ",3,4);");
    f.refresh();
    const auto meters = textproj::metersOf(f.session.model().signatures);
    for (const std::int64_t sample : {143999,144000,144001}) {
        f.session.transport().locate(sample);
        const auto info = f.render(32);
        const auto ticks = f.tempo().secondsToTicks(static_cast<double>(sample)/48000);
        long long bar=0, beat=0;
        const auto position = textproj::renderPosition(ticks, meters);
        check(parsePosition(position, bar, beat) &&
              info.bar == bar && info.beat == beat, "missing initial signature agrees with metersOf default");
    }
}

void nullableAndSegments() {
    Capture capture;
    Graph graph;
    const auto node = graph.addNode(capture);
    graph.setOutput(node);
    graph.prepare(48000,256);
    std::array<float,256> l{}, r{};
    float* out[] = {l.data(),r.data()};
    AudioIo io{out,nullptr,2,0,256,0};
    graph.process(io);
    check(capture.calls == 1 && capture.nulls == 1, "standalone graph delivers null transport");
    TransportInfo transport;
    transport.timelineSample = 12345;
    transport.bpm = 87;
    io.transport = &transport;
    capture.expected = &transport;
    Event event; event.type = EventType::ParamValue; event.frame = 100;
    check(graph.pushInputEvent(node,event), "event forces a second segment");
    graph.process(io);
    check(capture.calls == 3 && capture.pointerMatches && same(capture.last,transport),
          "every segment receives the exact block-start pointer and values");
}

void hostedRampSamplePosition() {
    constexpr std::int64_t width = 1000, originSample = 48'000;
    constexpr double rate = 96'000;
    for (const bool bezier : {false,true}) {
        Fixture fixture;
        fixture.capture.wantsClock = true;
        fixture.store->db().exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,120,0,0),(" +
            std::to_string(ppq) + (bezier ? ",120,2,1),(" : ",120,1,0),(") +
            std::to_string(ppq + width) + ",240,0,0);");
        StoreError error{};
        fixture.store.reset();
        fixture.store = Store::open(fixture.dir.path()/"transport.adi",error);
        if (!fixture.store) throw std::runtime_error("reopen the independently sampled tempo ramp");
        fixture.load(32,rate);
        fixture.session.transport().play();

        // At tension +1, musical progress is 2s-s² and tempo is 120+120s².
        // Integrating 60/BPM along that progress gives these elapsed quarters.
        const auto bezierTime = [](long double s) { return std::atan(s)-std::log1p(s*s)/2; };
        const long double duration = bezier ? bezierTime(1) : std::log(2.0L)/2;
        const auto spanFrames = duration*width*rate/ppq;
        const auto end = originSample+std::llround(spanFrames);
        {
            const auto block = fixture.session.beginRender();
            check(block.sampleAtTick(ppq)==originSample && block.sampleAtTick(ppq+width)==end &&
                  ((static_cast<long double>(end-originSample)<spanFrames)==bezier),
                  "authored ramp start and end have independent nearest-frame ownership");
        }
        for (const auto sample : std::array<std::int64_t,7>{originSample-1,originSample,originSample+1,
                                                           originSample+3,end-1,end,end+1}) {
            fixture.session.transport().locate(sample);
            fixture.capture.deviceClock.reset();
            const auto transport = fixture.render(1);
            if (!fixture.capture.deviceClock) throw std::runtime_error("hosted device did not receive its transport");
            const auto& hosted = *fixture.capture.deviceClock;
            check(hosted.sample==sample && transport.timelineSample==sample,
                  "hosted transport and block owner observe the actual requested sample");
            if (sample<=originSample || sample>=end) {
                const auto bpm = sample<=originSample ? 120.0 : 240.0;
                check(hosted.bpm==bpm && (sample<end || hosted.quarterNotes>=1+width/static_cast<double>(ppq)),
                      "held tempo and rounded ramp-end ownership remain exact");
                continue;
            }

            const long double elapsed = static_cast<long double>(sample-originSample)*ppq/(rate*width);
            auto progress = std::expm1(2*elapsed);
            auto expectedBpm = 120*(1+progress);
            if (bezier) {
                long double low = 0, high = 1;
                for (int i=0; i<80; ++i) {
                    const auto middle = (low+high)/2;
                    if (bezierTime(middle)<elapsed) low=middle;
                    else high=middle;
                }
                const auto s=(low+high)/2;
                progress=2*s-s*s;
                expectedBpm=120*(1+s*s);
            }
            const auto expectedQuarters = 1+progress*width/ppq;
            const auto phaseMatches = std::abs(hosted.quarterNotes-expectedQuarters)<1e-11L;
            const auto bpmMatches = std::abs(hosted.bpm-expectedBpm)<1e-7L;
            if (!phaseMatches || !bpmMatches)
                std::printf("Hosted %s ramp sample %lld: phase %.15f / %.15Lf BPM %.12f / %.12Lf\n",
                            bezier ? "Bezier" : "linear",static_cast<long long>(sample),
                            hosted.quarterNotes,expectedQuarters,hosted.bpm,expectedBpm);
            check(phaseMatches,"hosted musical phase agrees with the independent active ramp integral");
            check(bpmMatches,"hosted tempo is evaluated at that same physical point inside the ramp");
        }
    }
}

void fallingTempoRampEndpoint() {
    constexpr double low = 1e-18;
    // Independent 90-digit log integral of the saved 120 to low BPM line.
    // The last authored tick has a finite endpoint even though the BPM
    // difference alone is indistinguishable from a difference to zero.
    struct Probe { double rate; std::int64_t middle, previous, end; };
    using Probes = std::array<Probe,3>;
    const auto run = [&](int curve, double tension, std::int64_t width, const Probes& probes) {
        for (const auto& probe : probes) {
            Fixture f;
            {
                auto& db = f.store->db();
                db.exec("DELETE FROM tempo_map;");
                SQLite::Statement start(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,120,?,?)");
                start.bind(1,curve); start.bind(2,tension); start.exec();
                SQLite::Statement end(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,?)");
                end.bind(1,width); end.bind(2,low); end.exec();
            }
            StoreError error{};
            f.store.reset();
            f.store=Store::open(f.dir.path()/"transport.adi",error);
            if (!f.store) throw std::runtime_error("reopen the falling tempo ramp");
            f.load(32,probe.rate);
            const auto map = f.tempo();
            const auto seconds = map.ticksToSeconds(width);
            check(std::isfinite(seconds) && std::abs(seconds*probe.rate-static_cast<double>(probe.end))<.5,
                  "the saved falling ramp ends at its independently integrated finite sample");
            {
                const auto block = f.session.beginRender();
                check(block.sampleAtTick(width/2)==probe.middle && block.sampleAtTick(width-1)==probe.previous &&
                      block.sampleAtTick(width)==probe.end,
                      "the same finite endpoint clock places the middle, preceding tick, and actual End");
            }
            f.session.transport().play();
            f.session.transport().locate(probe.end-1);
            const auto previous=f.render(1);
            const auto boundary=f.render(1);
            check(previous.timelineSample==probe.end-1 && previous.bpm>low &&
                  boundary.timelineSample==probe.end && boundary.bpm==low,
                  "the driver changes to the saved terminal BPM on the independently rounded sample");
        }
    };
    constexpr Probes linear{{
        {44'100,15'284,343'262,1'019'460},
        {48'000,16'636,373'619,1'109'617},
        {96'000,33'271,747'237,2'219'233}
    }};
    run(1,0,ppq,linear);
    run(2,0,ppq,linear);
    // Independent parametric quadrature of dx / BPM gives these Bézier positions.
    run(2,1,ppq,Probes{{
        {44'100,11'329,30'559,30'568},
        {48'000,12'330,33'261,33'271},
        {96'000,24'661,66'522,66'542}
    }});
    run(2,-1,1000,Probes{{
        {44'100,9,15'228,131'611'102'744},
        {48'000,10,16'574,143'250'179'858},
        {96'000,20,33'149,286'500'359'716}
    }});
    run(2,.375,ppq,Probes{{
        {44'100,13'006,168'553,483'818},
        {48'000,14'156,183'459,526'605},
        {96'000,28'312,366'918,1'053'210}
    }});
}

void hostedStronglyFallingRamp() {
    struct Probe { double rate; std::int64_t sample; double quarters, bpm; };
    // Solve x=s^2, BPM=low+(120-low)*(1-s)^2 at each physical
    // sample against its independent parametric clock integral.
    constexpr std::array probes{
        Probe{44100,32902775686,.00017343767336122678128,6.82842707323210e-18},
        Probe{44100,65805551372,.00017343767340600819572,1.99999999573194e-18},
        Probe{44100,98708327058,.00017343767342455726499,1.17157287472974e-18},
        Probe{48000,35812544964,.00017343767336122678128,6.82842707335999e-18},
        Probe{48000,71625089928,.00017343767340600819572,1.99999999576297e-18},
        Probe{48000,107437634893,.00017343767342455726499,1.17157287473039e-18},
        Probe{96000,71625089928,.00017343767336122678128,6.82842707335999e-18},
        Probe{96000,143250179857,.00017343767340600819572,1.99999999574104e-18},
        Probe{96000,214875269786,.00017343767342455726499,1.17157287473039e-18}
    };
    for (const auto& probe : probes) {
        Fixture f;
        f.store->db().exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,120,2,-1),(1000,1e-18,0,0)");
        StoreError error{};
        f.store.reset();
        f.store=Store::open(f.dir.path()/"transport.adi",error);
        if (!f.store) throw std::runtime_error("reopen the strongly falling tempo ramp");
        f.capture.wantsClock = true;
        f.load(32,probe.rate);
        f.session.transport().play();
        f.session.transport().locate(probe.sample);
        f.render(1);
        if (!f.capture.deviceClock) throw std::runtime_error("hosted strongly falling tempo clock is absent");
        const auto& clock = *f.capture.deviceClock;
        std::printf("Hosted %.0f Hz sample %lld: phase %.18g / %.18g BPM %.12g / %.12g\n",
                    probe.rate,static_cast<long long>(probe.sample),clock.quarterNotes,probe.quarters,clock.bpm,probe.bpm);
        check(clock.sample==probe.sample && std::abs(clock.quarterNotes-probe.quarters)<3e-18,
              "near a strongly falling Bézier End, the hosted musical phase follows the parametric integral");
        check(std::abs(clock.bpm/probe.bpm-1)<.001,
              "near a strongly falling Bézier End, the hosted tempo retains positive fractional BPM");
    }
}

void hostedStronglyRisingLinearRamp() {
    struct Point { std::int64_t sample; double quarters, bpm; };
    struct Probe { double rate; std::array<Point,3> points; std::int64_t end; };
    // Independent integration of dt = 60 d(quarter notes) / BPM and
    // a log-domain inverse at each rounded physical sample.
    constexpr std::array probes{
        Probe{44100,{{{15697489,.125000524411159025,15.0000629293390830},
                       {15728057,.500006844564780054,60.0008213477736064},
                       {15740396,.874991020651817871,104.998922478218145}}},15743341},
        Probe{48000,{{{17085702,.124998894596352593,14.9998673515623112},
                       {17118973,.499994231172527233,59.9993077407032680},
                       {17132404,.874997965052554757,104.999755806306571}}},17135609},
        Probe{96000,{{{34171404,.124998894596352593,14.9998673515623112},
                       {34237947,.500004647827516440,60.0005577393019728},
                       {34264808,.874997965052554757,104.999755806306571}}},34271218}
    };
    for (const int curve : {1,2}) for (const auto& probe : probes) {
        Fixture f;
        {
            auto& db = f.store->db();
            db.exec("DELETE FROM tempo_map;");
            SQLite::Statement start(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,1e-308,?)");
            start.bind(1,curve); start.exec();
            SQLite::Statement end(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,120)");
            end.bind(1,ppq); end.exec();
        }
        StoreError error{};
        f.store.reset();
        f.store = Store::open(f.dir.path()/"transport.adi",error);
        if (!f.store) throw std::runtime_error("reopen the strongly rising tempo ramp");
        f.capture.wantsClock = true;
        f.load(32,probe.rate);
        {
            const auto block = f.session.beginRender();
            check(block.sampleAtTick(ppq/8)==probe.points[0].sample &&
                  block.sampleAtTick(ppq/2)==probe.points[1].sample &&
                  block.sampleAtTick(7*ppq/8)==probe.points[2].sample && block.sampleAtTick(ppq)==probe.end,
                  "the rising ramp has finite exact rounded placements throughout and at End");
        }
        f.session.transport().play();
        for (const auto& point : probe.points) {
            f.session.transport().locate(point.sample);
            f.render(1);
            if (!f.capture.deviceClock) throw std::runtime_error("hosted strongly rising tempo clock is absent");
            const auto& clock = *f.capture.deviceClock;
            std::printf("Hosted rising %d %.0f Hz sample %lld: phase %.15g / %.15g BPM %.12g / %.12g\n",
                        curve,probe.rate,static_cast<long long>(point.sample),clock.quarterNotes,point.quarters,clock.bpm,point.bpm);
            check(clock.sample==point.sample && std::abs(clock.quarterNotes-point.quarters)<5e-12 &&
                  std::abs(clock.bpm-point.bpm)<6e-10,
                  "the hosted tempo and phase remain finite at each independently integrated sample");
        }
    }
}

void concurrentEdits() {
    Fixture f;
    f.store->db().exec("DELETE FROM tempo_map; DELETE FROM time_signature_map;"
                      "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);");
    f.load(32);
    f.session.transport().locate(24000);
    f.capture.concurrent = true;
    std::atomic<bool> stop{false};
    std::thread renderer([&] {
        while (!stop.load(std::memory_order_acquire)) f.render(32);
    });
    bool sawEveryEdit = true;
    try {
        for (int i = 0; i < 20; ++i) {
            const int bpm = i % 2 == 0 ? 240 : 120;
            f.store->db().exec("UPDATE tempo_map SET bpm=" + std::to_string(bpm));
            f.refresh();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (f.capture.observedBpm.load(std::memory_order_acquire) != bpm &&
                   std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            sawEveryEdit = sawEveryEdit && f.capture.observedBpm.load(std::memory_order_acquire) == bpm;
            f.session.tick(i); // Collect retired views while audio is rendering.
        }
    } catch (...) {
        stop.store(true,std::memory_order_release); renderer.join(); throw;
    }
    stop.store(true,std::memory_order_release);
    renderer.join();
    check(sawEveryEdit, "render thread observes every published tempo edit");
    check(f.capture.badViews.load() == 0 && f.capture.calls > 0, "concurrent refresh never exposes a torn tempo/meter view");
}
} // namespace

int main(int argc,char** argv) {
    try {
        if (argc==2 && std::string_view(argv[1])=="--strongly-rising-bpm") {
            hostedStronglyRisingLinearRamp();
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures == 0 ? 0 : 1;
        } else if (argc==2 && std::string_view(argv[1])=="--strongly-falling-bpm") {
            hostedStronglyFallingRamp();
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures == 0 ? 0 : 1;
        } else if (argc==2 && std::string_view(argv[1])=="--falling-ramp-only") {
            fallingTempoRampEndpoint();
            std::printf("%d checks, %d failures\n",checks,failures);
            return failures == 0 ? 0 : 1;
        }
        boundaries(); defaultsAndBlocks(); nullableAndSegments(); hostedRampSamplePosition(); fallingTempoRampEndpoint(); hostedStronglyFallingRamp();
        hostedStronglyRisingLinearRamp(); concurrentEdits();
        check(allocations.load() == 0, "zero allocations in Session::process including live edits");
        check(audio::callbackFileIo.load() == 0, "zero file I/O in Session::process");
    } catch (const std::exception& e) {
        ++failures; std::printf("FAIL exception: %s\n",e.what());
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
