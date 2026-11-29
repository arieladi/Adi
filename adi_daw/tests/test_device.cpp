// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests for the audio-device core — ADR-0049, ADR-0042 decision 5, ADR-0010.
//
// None of these needs a sound card, which is the point: CI has none, and a test
// that needs one is a test that does not run. `DeviceCore` includes no JUCE, so
// every check here runs on all seven ABIs rather than only in the JUCE job.
//
// The synthetic frame sequence is copied in shape from test_engine.cpp and for
// the same reason: {4096, 4096, 1, 512, 4095, 4096} exercises a driver handing
// over fewer frames than the maximum, which anything sizing work from
// `maxFrames` at call time survives right up until it meets the one driver that
// varies.

#include "juce/device_core.hpp"
#include "adi/audio/floating_point_control.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_gestures.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/render_workers.hpp"
#include "adi/engine/session.hpp"
#include "adi/media/blake3.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// --- allocation counter -------------------------------------------------
// ADR-0010 says process() must not allocate. That is a claim, and this is what
// turns it into a test: global operator new is replaced for this binary and
// counted, so "did not allocate" is observed rather than asserted.
namespace {
std::atomic<long> g_allocs{0};
std::atomic<bool> g_counting{false};
}  // namespace

void* operator new(std::size_t n) {
    if (g_counting.load(std::memory_order_relaxed))
        g_allocs.fetch_add(1, std::memory_order_relaxed);
    void* p = std::malloc(n == 0 ? 1 : n);
    if (p == nullptr) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const char* what) {
    ++g_checks;
    if (!cond) { ++g_failures; std::printf("  FAIL  %s\n", what); }
}
void eq(long got, long want, const char* what) {
    ++g_checks;
    if (got != want) {
        ++g_failures;
        std::printf("  FAIL  %s\n          got %ld, want %ld\n", what, got, want);
    }
}
void section(const char* s) { std::printf("[%s]\n", s); }

using adi::device::DeviceCore;
using adi::device::OpenResult;
using adi::engine::SilenceProcessor;

/// Output buffers a fake driver would hand over, poisoned so that "the callback
/// wrote silence" is distinguishable from "the callback wrote nothing".
struct Buffers {
    std::vector<std::vector<float>> chans;
    std::vector<float*> ptrs;

    Buffers(int numChans, int frames, float poison) {
        chans.assign(static_cast<std::size_t>(numChans),
                     std::vector<float>(static_cast<std::size_t>(frames), poison));
        for (auto& c : chans) ptrs.push_back(c.data());
    }
    float* const* out() { return ptrs.data(); }
    bool allZero(int frames) const {
        for (const auto& c : chans)
            for (int i = 0; i < frames; ++i)
                if (c[static_cast<std::size_t>(i)] != 0.0f) return false;
        return true;
    }
};

// --- ADR-0049 ---------------------------------------------------------------
void testGrantedIsTheOnlySize() {
    section("ADR-0049 -- the granted size is the only size that exists");
    SilenceProcessor sp;
    DeviceCore core;

    // The exact case the probe found on CoreAudio: ask 8192, get 4096.
    const OpenResult r = core.open(sp, 48000.0, 8192, 4096);
    check(r.opened, "the device opens on the granted size");
    eq(sp.maxFrames(), 4096, "prepare receives the GRANTED size, never the requested one");
    eq(core.granted(), 4096, "and the core records it");
    eq(core.requested(), 8192, "while remembering what was asked for");

    // Reported, not silently corrected. Running at a quarter of the requested
    // size while the preference still reads 4096 is an afternoon lost to a
    // dropout with an obvious cause.
    check(r.sizeMismatch(), "the mismatch is reported");
    const OpenResult ok = core.open(sp, 48000.0, 2048, 2048);
    check(!ok.sizeMismatch(), "and not reported when the driver obliged");
}

// --- the varying driver -----------------------------------------------------
void testVaryingFrames() {
    section("a driver may hand over fewer frames than it granted");
    SilenceProcessor sp;
    DeviceCore core;
    core.open(sp, 48000.0, 4096, 4096);

    const int seq[] = {4096, 4096, 1, 512, 4095, 4096};
    long total = 0;
    for (int frames : seq) {
        Buffers b(2, frames, 0.5f);
        core.process(b.out(), 2, nullptr, 0, frames);
        check(b.allZero(frames), "every callback wrote its whole block");
        total += frames;
    }
    eq(static_cast<long>(sp.callbacks()), 6, "all six callbacks reached the processor");
    eq(static_cast<long>(sp.frames()), total, "and every frame was accounted for");
    eq(static_cast<long>(core.streamTime()), total, "the stream clock followed them");
    eq(static_cast<long>(core.oversizeRefusals()), 0, "none was refused");
}

// --- the overrun ------------------------------------------------------------
void testOversizeIsRefused() {
    section("more frames than were prepared is refused, not absorbed");
    SilenceProcessor sp;
    DeviceCore core;
    core.open(sp, 48000.0, 512, 512);

    Buffers b(2, 1024, 0.5f);
    core.process(b.out(), 2, nullptr, 0, 1024);

    // The processor allocated for 512. Processing 1024 writes past everything
    // it owns -- exactly the overrun ADR-0049 exists to prevent.
    eq(static_cast<long>(sp.callbacks()), 0, "the processor is not asked to overrun");
    eq(static_cast<long>(core.oversizeRefusals()), 1, "the refusal is counted, not silent");
    check(b.allZero(1024), "and silence is written across the WHOLE block");
    eq(static_cast<long>(core.streamTime()), 0, "a refused callback does not advance the clock");
}

// --- ADR-0042 decision 5 ----------------------------------------------------
void testBlockSizeChangeKeepsTheSession() {
    section("ADR-0042 -- block size changes mid-session without reloading");
    SilenceProcessor sp;
    DeviceCore core;
    core.open(sp, 48000.0, 4096, 4096);

    Buffers big(2, 4096, 0.5f);
    core.process(big.out(), 2, nullptr, 0, 4096);
    core.process(big.out(), 2, nullptr, 0, 4096);
    const long before = static_cast<long>(core.streamTime());
    eq(before, 8192, "two blocks at 4096");

    // Playback at 4096, then down to 256 to overdub -- the workflow the
    // decision exists for.
    const OpenResult r = core.changeBlockSize(48000.0, 256, 256);
    check(r.opened, "the reconfiguration succeeds");
    eq(core.granted(), 256, "the new granted size is in force");
    eq(static_cast<long>(sp.prepareCount()), 2, "the processor was re-prepared");
    eq(static_cast<long>(sp.releaseCount()), 0,
       "and NOT released -- the project, graph and undo history survive");

    // The clock is the part most likely to be wrong. A driver restart makes its
    // own frame counter begin at zero; a transport following that jumps
    // backwards mid-session.
    eq(static_cast<long>(core.streamTime()), before,
       "the stream clock is continuous across the change");
    Buffers small(2, 256, 0.5f);
    core.process(small.out(), 2, nullptr, 0, 256);
    eq(static_cast<long>(core.streamTime()), before + 256,
       "and carries on from where it was");
    eq(static_cast<long>(core.reconfigurations()), 1, "the change is counted");

    // What was legal before must now be refused: the processor is sized for 256.
    core.process(big.out(), 2, nullptr, 0, 4096);
    eq(static_cast<long>(core.oversizeRefusals()), 1,
       "a block at the OLD size is refused after the change");
}

// --- lifecycle --------------------------------------------------------------
void testLifecycle() {
    section("prepare, release and the swap");
    {
        SilenceProcessor sp;
        DeviceCore core;
        core.open(sp, 44100.0, 512, 512);
        core.close();
        eq(static_cast<long>(sp.prepareCount()), 1, "one prepare");
        eq(static_cast<long>(sp.releaseCount()), 1, "one release");
        check(!core.isOpen(), "and the core knows it is closed");
    }
    {
        // process.hpp: release may be called without a preceding prepare, and a
        // device that fails to open takes exactly that path.
        SilenceProcessor sp;
        DeviceCore core;
        const OpenResult r = core.open(sp, 48000.0, 512, 0);
        check(!r.opened, "a granted size of zero is refused");
        check(r.error != nullptr, "with a reason");
        eq(static_cast<long>(sp.prepareCount()), 0, "and nothing was prepared");
        core.close();                       // must be safe
        eq(static_cast<long>(sp.releaseCount()), 0, "closing an unopened core releases nothing");
    }
    {
        // Installing silence while a project loads, per process.hpp.
        SilenceProcessor a, b;
        DeviceCore core;
        core.open(a, 48000.0, 256, 256);
        check(core.setProcessor(b), "the processor can be swapped on a live stream");
        Buffers buf(2, 256, 0.5f);
        core.process(buf.out(), 2, nullptr, 0, 256);
        eq(static_cast<long>(a.callbacks()), 0, "the old processor stops being called");
        eq(static_cast<long>(b.callbacks()), 1, "the new one starts");

        DeviceCore closed;
        SilenceProcessor c;
        check(!closed.setProcessor(c), "and there is nothing to swap within when closed");
    }
    {
        SilenceProcessor sp;
        DeviceCore core;
        const OpenResult r = core.changeBlockSize(48000.0, 256, 256);
        check(!r.opened, "reconfiguring a closed core fails");
        check(r.error != nullptr, "with a reason");
    }
}

// --- ADR-0010 ---------------------------------------------------------------
void testProcessDoesNotAllocate() {
    section("ADR-0010 -- process() allocates nothing, observed not asserted");
    SilenceProcessor sp;
    DeviceCore core;
    core.open(sp, 48000.0, 4096, 4096);
    // Sized for the LARGEST frame count this test passes, including the
    // oversize one below. A fixture that declares more frames than the
    // buffer holds is an input no driver can produce, and the overrun is
    // then the test's rather than the product's.
    Buffers b(2, 8192, 0.5f);           // allocated BEFORE counting starts

    const int seq[] = {4096, 1, 512, 4095, 4096};

    g_allocs.store(0);
    g_counting.store(true);
    for (int frames : seq) core.process(b.out(), 2, nullptr, 0, frames);
    core.process(b.out(), 2, nullptr, 0, 8192);    // the refusal path too
    g_counting.store(false);

    eq(g_allocs.load(), 0, "not one allocation across six callbacks");

    // The counter itself must work, or the check above is theatre. This is the
    // same discipline as planting the bug: prove it can fail before trusting it.
    g_allocs.store(0);
    g_counting.store(true);
    { std::vector<float> deliberate(16); (void)deliberate.size(); }
    g_counting.store(false);
    check(g_allocs.load() > 0, "and the counter does observe an allocation when one happens");
}

struct DenormalProbe final : adi::engine::BlockProcessor {
    struct Result {
        float floatInput = 0, floatOutput = 0;
        double doubleInput = 0, doubleOutput = 0;
        int rounding = 0;
        bool flushed() const noexcept {
            return floatInput == 0 && floatOutput == 0 && doubleInput == 0 && doubleOutput == 0;
        }
    };
    Result driver, worker;
    adi::engine::RenderWorkers workers{1};
    bool completed = false;

    static Result observe() noexcept {
        const volatile auto tinyFloat = std::numeric_limits<float>::denorm_min();
        const volatile auto normalFloat = std::numeric_limits<float>::min();
        const volatile auto tinyDouble = std::numeric_limits<double>::denorm_min();
        const volatile auto normalDouble = std::numeric_limits<double>::min();
        return {tinyFloat * 0x1p126f, normalFloat * 0.5f,
                tinyDouble * 0x1p1022, normalDouble * 0.5, std::fegetround()};
    }
    void prepare(double, std::int32_t) override {}
    void release() override {}
    void process(const adi::engine::AudioIo&) noexcept override {
        driver = observe();
        const auto mask = workers.start(1, [](void* p, std::size_t) noexcept {
            static_cast<DenormalProbe*>(p)->worker = observe();
        }, this);
        completed = mask == 1 && workers.finish(mask) == mask;
    }
};

void testCallbackFlushesDenormals() {
    using Control = adi::audio::FloatingPointControl;
    if constexpr (Control::denormalMask == 0) return;
    section("ADR-0042 decision 6: driver and render worker floating-point modes");
    DenormalProbe probe;
    DeviceCore core;
    Buffers buffers(2, 4096, 1.0f);
    check(core.open(probe, 48000.0, 4096, 4096).opened, "open the real driver preparation seam");
    const auto original = Control::read();
    const auto oldRound = std::fegetround();
    check(std::fesetround(FE_UPWARD) == 0, "seed a nondefault caller rounding mode");
    Control::write(Control::read() & ~Control::denormalMask);
    const auto caller = Control::read();
    const auto unflushed = DenormalProbe::observe();
    check(unflushed.floatInput != 0 && unflushed.floatOutput != 0 &&
              unflushed.doubleInput != 0 && unflushed.doubleOutput != 0,
          "the caller can produce and consume float and double denormals before the callback");
    const auto expected = Control::read(); // arithmetic can set sticky flags

    core.process(buffers.out(), 2, nullptr, 0, 4096);
    check(probe.driver.flushed(), "driver callback flushes float and double denormal inputs and results");
    check(probe.completed && probe.worker.flushed(), "a dispatched render worker inherits denormal flushing");
    check(probe.driver.rounding == FE_UPWARD && probe.worker.rounding == FE_UPWARD,
          "callback and worker preserve the caller's rounding mode");
    check(Control::read() == expected && std::fegetround() == FE_UPWARD,
          "returning from the callback restores the original caller control");
    Control::write((caller & ~Control::denormalMask) | Control::flushDenormals);
    const auto flushOnEntry = Control::read();
    core.process(buffers.out(), 2, nullptr, 0, 137);
    check(probe.driver.flushed() && probe.completed && probe.worker.flushed() && Control::read() == flushOnEntry,
          "a short callback preserves flushing that the caller already enabled");
    std::fesetround(oldRound);
    Control::write(original);
    core.close();
}

class GrantProbe final : public adi::engine::Node {
public:
    void prepare(double, std::int32_t) override {
        if (failPreparation) throw std::runtime_error("injected device graph preparation failure");
    }
    void process(const adi::engine::NodeIo& io) noexcept override {
        lastRate = io.sampleRate;
        ++blocks;
        for (std::int32_t channel=0;channel<io.channels;++channel)
            for (std::int32_t frame=0;frame<io.frames;++frame)
                io.out[channel][io.blockOffset+frame] = channel == 0 ? .25f : -.125f;
    }
    bool failPreparation = false;
    double lastRate = 0;
    int blocks = 0;
};

bool readySession(const adi::engine::BlockProcessor& proc, double rate, std::int32_t capacity) noexcept {
    return static_cast<const adi::engine::Session&>(proc).deviceFormatReady(rate,capacity);
}

enum class GrantLifecycle { Fresh, InPlace, Reopen };

void testExactGraphGrant(GrantLifecycle lifecycle,double rate,std::int32_t capacity) {
    adi::test::TempDirectory folder{"device-grant","project"};
    adi::StoreError error{};
    auto store = adi::Store::createEmpty(folder.path()/"grant.adi",error);
    check(static_cast<bool>(store),"create the real parked Session fixture");
    if (!store) return;
    store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Grant',48000);"
                    "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(9,'master','Main');");
    GrantProbe probe;
    adi::engine::Session session;
    session.setSourcesFor([&](std::int64_t track) -> std::vector<adi::engine::Node*> {
        return track == 1 ? std::vector<adi::engine::Node*>{&probe} : std::vector<adi::engine::Node*>{};
    });
    const auto loaded = session.load(*store,{},adi::engine::SessionSpec{2,48000.0,64});
    check(loaded && session.deviceFormatReady(48000.0,64),"the real initial graph publishes its prepared rate and capacity");
    if (!loaded) return;
    DeviceCore core;
    if (lifecycle != GrantLifecycle::Fresh) {
        check(core.open(session,48000.0,128,64,readySession).opened,"open the exact prior graph");
        if (lifecycle == GrantLifecycle::Reopen) {
            core.close();
            check(!session.deviceFormatReady(48000.0,64),"device release clears the grant stamp before releasing the graph");
        }
    }
    probe.failPreparation = true;
    const auto grant = lifecycle == GrantLifecycle::InPlace
        ? core.changeBlockSize(rate,256,capacity) : core.open(session,rate,256,capacity,readySession);
    check(grant.opened && core.sampleRate() == rate && core.granted() == capacity && !session.error().empty(),
          "the device accepts its grant while its actual graph preparation fails");
    check(!session.deviceFormatReady(rate,capacity),"a failed rebuild cannot publish the requested format as prepared");

    session.transport().locate(127139);
    session.transport().play();
    constexpr auto frames = 32; // fits the previous capacity as well as the grant
    Buffers blocked(2,frames,.875f);
    const auto oldDeviceTime = core.streamTime();
    const auto oldSessionBlocks = session.graph().stats().blocks;
    const auto oldRevision = session.transport().revision();
    const auto fileIo = adi::audio::callbackFileIo.load();
    g_allocs.store(0);
    g_counting.store(true);
    { adi::audio::CallbackScope callback; core.process(blocked.out(),2,nullptr,0,frames); }
    g_counting.store(false);
    check(blocked.allZero(frames) && session.transport().position() == 127139 &&
          session.transport().revision() == oldRevision && session.graph().stats().blocks == oldSessionBlocks,
          "the accepted hardware block is silent before Session rendering or transport advance");
    check(probe.blocks == 0 && core.streamTime() == oldDeviceTime+frames &&
          g_allocs.load() == 0 && adi::audio::callbackFileIo.load() == fileIo,
          "the device clock keeps counting without invoking the graph or creating callback work");

    probe.failPreparation = false;
    session.prepare(rate,capacity); // recover without reopening or reissuing the hardware grant
    check(session.deviceFormatReady(rate,capacity) && !session.deviceFormatReady(rate,capacity+1),
          "a same-grant retry publishes the real capacity and reopens admission");
    Buffers recovered(2,frames,.875f);
    core.process(recovered.out(),2,nullptr,0,frames);
    check(!recovered.allZero(frames) && probe.lastRate == rate && probe.blocks > 0 &&
          session.transport().position() == 127139+frames,
          "the same device resumes only on the newly prepared rate at the held sample");
    const auto rebuilds = session.stats().rebuilds;
    check(core.changeBlockSize(rate,256,capacity).opened && session.stats().rebuilds == rebuilds,
          "an unchanged successful grant keeps the prepared generation");
    core.close();
}


using namespace adi;
using namespace adi::engine;

struct ArrangementRateProbe final : Node {
    std::function<void(double)> onPrepare;
    std::optional<DeviceTransport> clock;
    unsigned blocks = 0;
    double rate = 0;

    void prepare(double sampleRate, std::int32_t) override {
        if (onPrepare)
            onPrepare(sampleRate);
    }
    bool wantsDeviceTransport() const noexcept override { return true; }
    void process(const NodeIo& io) noexcept override {
        ++blocks;
        rate = io.sampleRate;
        if (io.deviceTransport) clock = *io.deviceTransport;
        for (int channel = 0; channel < io.channels; ++channel)
            std::fill_n(io.out[channel] + io.blockOffset, io.frames, 0.0f);
    }
};

struct ArrangementRateDriver final : BlockProcessor {
    explicit ArrangementRateDriver(Session& session) : session_(session) {}
    Session& session_;
    bool useWorkers = false;
    bool playNext = false;
    bool readyOnPlay = false;
    bool rendered = false;
    void prepare(double rate, std::int32_t frames) override {
        if (useWorkers)
            session_.prepareWithGraphWorkers(rate, frames, 1, 1);
        else
            session_.prepare(rate, frames);
    }
    void release() override { session_.release(); }
    void process(const AudioIo& io) noexcept override {
        auto block = session_.beginRender();
        if (playNext) {
            readyOnPlay = block.sourcesReadyAt(session_.transport().position(), io.frames, false);
            if (readyOnPlay) session_.transport().play();
            playNext = false;
        }
        rendered = block.process(io);
    }
    static bool ready(const BlockProcessor& processor, double rate, std::int32_t frames) noexcept {
        return static_cast<const ArrangementRateDriver&>(processor).session_.deviceFormatReady(rate, frames);
    }
};

struct ArrangementRateFixture {
    ArrangementRateProbe probe;
    Session session;
    ArrangementRateDriver driver{session};
    device::DeviceCore core;
    std::array<std::array<float, 32>, 2> pcm{};
    explicit ArrangementRateFixture(Store& source, double rate = 48000) {
        session.setSourcesFor([this](std::int64_t track) -> std::vector<Node*> {
            return track == 1 ? std::vector<Node*>{&probe} : std::vector<Node*>{};
        });
        session.graph().setFadeFrames(0);
        if (!session.load(source, {}, {2, rate, 64}))
            throw std::runtime_error(session.error());
        if (!core.open(driver, rate, 128, 64, ArrangementRateDriver::ready).opened)
            throw std::runtime_error("open fixture DeviceCore");
    }
    ~ArrangementRateFixture() { core.close(); }
    void render(bool play = false, std::int32_t frames = 32) {
        float* channels[] = {pcm[0].data(), pcm[1].data()};
        pcm[0].fill(.875f);
        pcm[1].fill(-.875f);
        driver.playNext = play;
        driver.rendered = false;
        const audio::CallbackScope callback;
        core.process(channels, 2, nullptr, 0, frames);
    }
};

std::unique_ptr<Store> makeArrangementRateProject(const std::filesystem::path& directory, int curve,
                                                   bool savedLoop = false) {
    constexpr std::uint32_t count = 320000;
    std::vector<float> interleaved(static_cast<std::size_t>(count) * 2);
    for (std::uint32_t frame = 0; frame < count; ++frame) {
        const auto i = static_cast<std::size_t>(frame) * 2;
        interleaved[i] = static_cast<float>(.25 * std::sin(.031 * frame) + .06 * std::sin(.073 * frame));
        interleaved[i + 1] = static_cast<float>(-.19 * std::cos(.047 * frame) + .08 * std::sin(.101 * frame));
    }
    const auto wav = directory / "source.wav";
    {
        audio::WavWriter writer(wav, 48000, 2, audio::WavFormat::Float32);
        writer.write(interleaved.data(), count);
        writer.close();
    }
    const auto hash = media::blake3File(wav);
    if (!hash) throw std::runtime_error("hash WAV");
    StoreError error{};
    auto store = Store::createEmpty(directory / "rate.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    {
        auto& db = store->db();
        db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Rate',48000);"
                "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(9,'master','Main');"
                "DELETE FROM tempo_map;");
        SQLite::Statement tempo(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,90,?,.375),(?,140,0,0)");
        tempo.bind(1, curve);
        tempo.bind(2, 16 * textproj::kPPQ);
        tempo.exec();
        SQLite::Statement file(db, "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                                  " VALUES(1,?,'source.wav','wav',48000,2,?)");
        file.bind(1, hash.hex);
        file.bind(2, count);
        file.exec();
        SQLite::Statement clip(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'audio',0,?)");
        clip.bind(1, 16 * textproj::kPPQ);
        clip.exec();
        if (savedLoop) {
            SQLite::Statement loop(db, "INSERT INTO session_state(key,value) VALUES('transport.loop',?)");
            loop.bind(1, std::string("{\"on\":true,\"start\":") + std::to_string(textproj::kPPQ) +
                         ",\"end\":" + std::to_string(5 * textproj::kPPQ) + "}");
            loop.exec();
        }
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled)"
                " VALUES(7,1,0,320000,0);"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns)"
                " VALUES(7,0,6666666667);");
    }
    store.reset();
    store = Store::open(directory / "rate.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    return store;
}

enum class ArrangementRatePath { Success, Reopen, Refused, RefusedLocate, RefusedLateLocate, RefusedLoop, RefusedPlayStop, LateLocate, SameSampleLocate, Fallback, SavedLoop };

void warmArrangementRateCursor(ArrangementRateFixture& fixture) {
    auto run = fixture.session.transport();
    run.play();
    if (!fixture.session.clips()->primeAt(run, std::chrono::seconds(3)))
        throw std::runtime_error("warm the held Arrangement reference");
}

DeviceTransport checkArrangementRateFirstBlock(ArrangementRateFixture& test, Store& store,
                                               double rate, std::int64_t expected, bool checkLoop = false) {
    ArrangementRateFixture reference(store, rate);
    reference.session.transport().locate(expected);
    reference.render();
    if (!reference.probe.clock) throw std::runtime_error("missing new-rate reference clock");
    const auto refClock = *reference.probe.clock;
    warmArrangementRateCursor(reference);
    reference.render(true);
    check(reference.driver.readyOnPlay && reference.driver.rendered &&
          reference.pcm[0] != std::array<float, 32>{} &&
          reference.pcm[1] != std::array<float, 32>{},
          "explicit new-rate reference plays distinct nonzero stereo media");
    test.render(true);
    check(test.driver.readyOnPlay && test.driver.rendered && test.probe.clock &&
          test.probe.clock->sample == expected && test.probe.rate == rate,
          "the first physical block admits the ready media at the projected or explicitly located sample");
    check(test.probe.clock && std::abs(test.probe.clock->quarterNotes - refClock.quarterNotes) < 1e-12 &&
          test.pcm == reference.pcm && test.session.transport().position() == expected + 32,
          "actual hosted phase and every stereo sample match the independent new-rate reference");
    if (checkLoop)
        check(test.session.transport().looping() && reference.session.transport().looping() &&
              test.session.transport().loopBegin() == reference.session.transport().loopBegin() &&
              test.session.transport().loopEnd() == reference.session.transport().loopEnd(),
              "the saved loop is projected from the selected new-rate graph without relocating the held cursor");
    return refClock;
}

void testArrangementRatePath(Store& store, ArrangementRatePath path) {
    constexpr std::int64_t origin = 127139;
    constexpr std::int64_t projection = 254278;
    constexpr std::int64_t explicitTarget = 480013;
    const char* label = "";
    switch (path) {
    case ArrangementRatePath::Success: label = "ordinary hardware grant"; break;
    case ArrangementRatePath::Reopen: label = "release and reopen hardware grant"; break;
    case ArrangementRatePath::Refused: label = "refused then identical retry"; break;
    case ArrangementRatePath::RefusedLocate: label = "refused then explicit locate"; break;
    case ArrangementRatePath::RefusedLateLocate: label = "late locate then refusal and retry"; break;
    case ArrangementRatePath::LateLocate: label = "locate during preparation"; break;
    case ArrangementRatePath::SameSampleLocate: label = "same-frame locate during preparation"; break;
    case ArrangementRatePath::RefusedLoop: label = "refused then loop revision"; break;
    case ArrangementRatePath::RefusedPlayStop: label = "refused then Play and Stop"; break;
    case ArrangementRatePath::SavedLoop: label = "reproject saved Arrangement loop"; break;
    case ArrangementRatePath::Fallback: label = "parallel first failure then serial fallback"; break;
    }
    section(label);
    ArrangementRateFixture test(store);
    test.session.transport().locate(origin);
    test.render();
    if (!test.probe.clock) throw std::runtime_error("missing old clock");
    const auto before = *test.probe.clock;
    const auto beforeRevision = test.session.transport().revision();
    const auto beforeLocate = test.session.transport().lastLocateRevision();
    const auto oldGraph = test.session.graph().currentGraph();
    const auto oldPublications = test.session.graph().stats().published;
    const auto oldBlocks = test.probe.blocks;
    const auto oldSources = test.session.clips();
    const auto oldFormat = test.session.spec();
    const bool refuses = path == ArrangementRatePath::Refused || path == ArrangementRatePath::RefusedLocate ||
        path == ArrangementRatePath::RefusedLateLocate || path == ArrangementRatePath::RefusedLoop ||
        path == ArrangementRatePath::RefusedPlayStop;
    const bool failFirst = refuses || path == ArrangementRatePath::Fallback;
    const auto expected = path == ArrangementRatePath::SameSampleLocate ? origin
                        : path == ArrangementRatePath::RefusedLocate || path == ArrangementRatePath::RefusedLateLocate || path == ArrangementRatePath::LateLocate
                            ? explicitTarget : projection;
    int preparations = 0;
    test.driver.useWorkers = path == ArrangementRatePath::Fallback;
    test.probe.onPrepare = [&](double rate) {
        if (rate != 96000) return;
        ++preparations;
        if (preparations != 1) return;
        if (path == ArrangementRatePath::LateLocate || path == ArrangementRatePath::SameSampleLocate || path == ArrangementRatePath::RefusedLateLocate)
            test.session.transport().locate(expected);
        if (failFirst) throw std::runtime_error("deliberate grant preparation failure");
    };

    if (path == ArrangementRatePath::Reopen) test.core.close();
    const auto grant = path == ArrangementRatePath::Reopen ? test.core.open(test.driver, 96000, 512, 64, ArrangementRateDriver::ready)
                                          : test.core.changeBlockSize(96000, 512, 64);
    check(grant.opened && grant.granted == 64 && grant.sampleRate == 96000,
          "real DeviceCore accepts the independently granted hardware format");
    if (refuses) {
        const auto held = path == ArrangementRatePath::RefusedLateLocate ? explicitTarget : origin;
        const auto revision = path == ArrangementRatePath::RefusedLateLocate ? beforeRevision + 1 : beforeRevision;
        check(!test.session.deviceFormatReady(96000, 64) && !test.session.error().empty() &&
              test.session.graph().currentGraph() == oldGraph &&
              test.session.clips() == oldSources &&
              test.session.spec().sampleRate == oldFormat.sampleRate &&
              test.session.spec().maxFrames == oldFormat.maxFrames &&
              test.session.graph().stats().published == oldPublications &&
              test.session.transport().position() == held &&
              test.session.transport().revision() == revision,
              "refusal leaves the old publication and the latest authoritative cursor");
        const auto streamAt = test.core.streamTime();
        const auto callbackIo = audio::callbackFileIo.load();
        g_allocs.store(0);
        g_counting.store(true);
        test.render();
        g_counting.store(false);
        check(!test.driver.rendered && test.probe.blocks == oldBlocks &&
              test.pcm == decltype(test.pcm){} && g_allocs.load() == 0 &&
              audio::callbackFileIo.load() == callbackIo &&
              test.core.streamTime() == streamAt + static_cast<int>(test.pcm[0].size()),
              "the refused grant remains silent without dispatch while physical stream advances");
        if (path == ArrangementRatePath::RefusedLocate)
            test.session.transport().locate(explicitTarget); // In the hardware-accepted frame domain.
        if (path == ArrangementRatePath::RefusedLoop)
            test.session.transport().loop(4000, 330000, true);
        if (path == ArrangementRatePath::RefusedPlayStop) {
            test.session.transport().play(true);
            test.session.transport().play(false);
        }
        if (path == ArrangementRatePath::RefusedLoop || path == ArrangementRatePath::RefusedPlayStop)
            check(test.session.transport().position() == origin && test.session.transport().revision() > beforeRevision &&
                  test.session.transport().lastLocateRevision() == beforeLocate,
                  "a real non-locate transport change leaves the held frame's rate provenance in place");
        test.driver.prepare(96000, 64);
    }
    if (path == ArrangementRatePath::Fallback)
        check(test.session.graph().currentGraph()->renderWorkerCount() == 0,
              "worker-policy retry built the same hardware format serially");
    check(preparations == (failFirst ? 2 : 1), "expected attempts through the real graph preparation");
    const auto revisionIncrement = path == ArrangementRatePath::RefusedLoop ? 2u
        : path == ArrangementRatePath::RefusedPlayStop ? 3u : 1u;
    check(test.session.deviceFormatReady(96000, 64) &&
          test.session.graph().stats().published == oldPublications + 1 &&
          test.session.transport().position() == expected &&
          test.session.transport().revision() == beforeRevision + revisionIncrement,
          "one matching publication opens admission at the finalized stopped revision");
    check((test.session.transport().lastLocateRevision() == beforeLocate) == (expected == projection),
          "rate projection and ordinary transport revisions preserve explicit Locate provenance");

    const auto refClock = checkArrangementRateFirstBlock(test, store, 96000, expected,
                                                            path == ArrangementRatePath::SavedLoop);
    if (expected == projection)
        check(std::abs(before.quarterNotes - refClock.quarterNotes) < 1e-12,
              "physical remap retains continuous authored musical phase");

    const auto rebuilt = test.session.graph().stats().published;
    const auto at = test.session.transport().position();
    test.session.transport().play(false);
    const auto stoppedRevision = test.session.transport().revision();
    test.driver.useWorkers = false;
    test.probe.onPrepare = {};
    check(test.core.changeBlockSize(96000, 512, 128).opened &&
          test.session.deviceFormatReady(96000,128) &&
          test.session.graph().stats().published == rebuilt + 1 &&
          test.session.transport().position() == at &&
          test.session.transport().revision() == stoppedRevision,
          "same-rate capacity prepare preserves the exact cursor and revision");
}

void testStoppedRateDirections(Store& store) {
    struct Transition {
        double oldRate, newRate;
        std::int64_t oldSample, newSample;
    };
    constexpr std::array transitions{
        Transition{96000, 48000, 254279, 127140},
        Transition{48000, 44100, 127139, 116809},
        Transition{44100, 48000, 116809, 127139},
    };
    for (const auto& change : transitions) {
        section("stopped Arrangement rate-down and fractional hardware grids");
        ArrangementRateFixture test(store, change.oldRate);
        auto& transport = test.session.transport();
        transport.locate(change.oldSample);
        test.render();
        const auto revision = transport.revision();
        const auto locate = transport.lastLocateRevision();
        const auto before = test.session.graph().stats().published;
        check(test.core.changeBlockSize(change.newRate, 512, 64).opened &&
              test.session.deviceFormatReady(change.newRate, 64) &&
              test.session.graph().stats().published == before + 1 &&
              !transport.playing() && transport.position() == change.newSample &&
              transport.revision() == revision + 1 && transport.lastLocateRevision() == locate,
              "the stopped cursor installs once at the independently rounded destination frame");

        const auto oldRate = static_cast<std::int64_t>(change.oldRate);
        const auto newRate = static_cast<std::int64_t>(change.newRate);
        const auto residual = transport.position() * oldRate - change.oldSample * newRate;
        check(2 * std::abs(residual) <= oldRate, "projection is within half of a new device frame");
        checkArrangementRateFirstBlock(test, store, change.newRate, change.newSample);
    }
}

void testStoppedRateDistinctGrants(Store& store) {
    enum class Seek { None, AfterFirst, AfterSecond };
    struct Recovery {
        Seek seek;
        double rate;
        std::int64_t sample;
    };
    constexpr std::array recoveries{
        Recovery{Seek::None, 44100, 116809},
        Recovery{Seek::AfterFirst, 44100, 220506},
        Recovery{Seek::AfterSecond, 44100, 220500},
        Recovery{Seek::None, 48000, 127139},
    };
    for (const auto& recovery : recoveries) {
        section("successive distinct incompatible grants and explicit recovery");
        ArrangementRateFixture test(store);
        auto& transport = test.session.transport();
        transport.locate(127139);
        test.render();
        const auto* oldGraph = test.session.graph().currentGraph();
        const auto* oldClips = test.session.clips();
        const auto before = test.session.graph().stats().published;
        const auto calls = test.probe.blocks;
        test.probe.onPrepare = [](double sampleRate) {
            if (sampleRate == 96000 || sampleRate == 88200)
                throw std::runtime_error("deliberate successive rate refusal");
        };
        for (const double refused : {96000.0, 88200.0}) {
            const auto position = transport.position();
            const auto revision = transport.revision();
            const auto locate = transport.lastLocateRevision();
            check(test.core.changeBlockSize(refused, 512, 64).opened &&
                  test.core.sampleRate() == refused && !test.session.deviceFormatReady(refused, 64) &&
                  !test.session.deviceFormatReady(48000, 64) &&
                  test.session.graph().currentGraph() == oldGraph && test.session.clips() == oldClips &&
                  test.session.graph().stats().published == before && test.session.spec().sampleRate == 48000 &&
                  transport.position() == position && transport.revision() == revision &&
                  transport.lastLocateRevision() == locate,
                  "a refused distinct grant keeps the installed graph, sources and held seek provenance");
            const auto stream = test.core.streamTime();
            test.render(true);
            check(!test.driver.rendered && test.pcm == decltype(test.pcm){} && test.probe.blocks == calls &&
                  test.core.streamTime() == stream + 32 && transport.position() == position &&
                  transport.revision() == revision,
                  "a refused physical callback stays silent and advances only the hardware stream");

            // Direct test locates are explicitly expressed in the most recent
            // accepted hardware rate, which stays known even if its graph failed.
            if (refused == 96000 && recovery.seek == Seek::AfterFirst)
                transport.locate(480013);
            if (refused == 88200 && recovery.seek == Seek::AfterSecond)
                transport.locate(440999);
        }
        const auto revision = transport.revision();
        const auto locate = transport.lastLocateRevision();
        const auto rebase = recovery.sample != transport.position();
        const auto preparingOldRate = recovery.rate == 48000;
        bool prepared = false;
        test.probe.onPrepare = [&](double rate) { if (rate == recovery.rate) prepared = true; };
        check(test.core.changeBlockSize(recovery.rate, 512, 64).opened &&
              prepared && test.session.deviceFormatReady(recovery.rate, 64) &&
              !test.session.deviceFormatReady(96000, 64) && !test.session.deviceFormatReady(88200, 64) &&
              test.session.graph().stats().published == before + 1 &&
              (!preparingOldRate || test.session.graph().currentGraph() != oldGraph) &&
              transport.position() == recovery.sample && transport.lastLocateRevision() == locate &&
              transport.revision() == revision + (rebase ? 1u : 0u),
              "recovery projects only the authoritative rate and reprepares the old grant if restored");
        checkArrangementRateFirstBlock(test, store, recovery.rate, recovery.sample);
    }
}

void testStoppedRateCursorPrecision(Store& store) {
    section("stopped Arrangement hardware grants round distant cursors exactly");
    struct Transition {
        double oldRate, newRate;
        std::int64_t oldSample, newSample;
    };
    constexpr auto last = std::numeric_limits<std::int64_t>::max();
    constexpr std::array transitions{
        Transition{44100, 48000, 35184372087925, 38295915197741},
        Transition{96000, 44100, 35184372087840, 16162820927852},
        Transition{48000, 44100, last - 71, 8473973058860325207},
        Transition{48000, 96000, last / 2, last - 1},
        Transition{48000, 96000, last / 2 + 1, last},
        Transition{96000, 48000, last, last / 2 + 1},
    };
    for (const auto& change : transitions) {
        ArrangementRateFixture test(store, change.oldRate);
        auto& transport = test.session.transport();
        transport.locate(change.oldSample);
        const auto revision = transport.revision();
        const auto locate = transport.lastLocateRevision();
        check(test.core.changeBlockSize(change.newRate, 512, 64).opened &&
              test.session.deviceFormatReady(change.newRate, 64) && !transport.playing() &&
              transport.position() == change.newSample && transport.revision() == revision + 1 &&
              transport.lastLocateRevision() == locate,
              "format acceptance projects the exact saturated frame without creating a new locate");
    }
}

void testStoppedRateColdAdmission(Store& store) {
    section("cold changed-rate Arrangement waits before the first audible WAV block");
    ArrangementRateFixture test(store);
    auto& transport = test.session.transport();
    transport.locate(127139);
    test.render();
    const auto* oldClips = test.session.clips();
    bool stalledCandidate = false;
    test.probe.onPrepare = [&](double rate) {
        if (rate == 96000 && test.session.clips() && test.session.clips() != oldClips) {
            test.session.clips()->stallForTest(true);
            stalledCandidate = true;
        }
    };
    check(test.core.changeBlockSize(96000, 512, 64).opened && stalledCandidate &&
          test.session.deviceFormatReady(96000, 64) && transport.position() == 254278,
          "the exact granted graph can be installed while its new WAV pages are still cold");

    const auto revision = transport.revision();
    const auto fileIo = audio::callbackFileIo.load();
    g_allocs.store(0);
    g_counting.store(true);
    test.render(true);
    g_counting.store(false);
    check(test.driver.rendered && !test.driver.readyOnPlay && !transport.playing() &&
          test.probe.rate == 96000 && test.pcm == decltype(test.pcm){} &&
          transport.position() == 254278 && transport.revision() == revision &&
          g_allocs.load() == 0 && audio::callbackFileIo.load() == fileIo,
          "the cold play request holds the projected cursor without PCM or callback allocation");

    auto* source = test.session.clips();
    source->stallForTest(false);
    auto requested = transport;
    requested.play();
    if (!source->primeAt(requested, std::chrono::seconds(3)))
        throw std::runtime_error("warm the held new-rate WAV crop");
    checkArrangementRateFirstBlock(test, store, 96000, 254278);
}

void testMixedProjectRateCursor() {
    section("a successful grant projects the song cursor with a genuine paused Session run");
    test::TempDirectory directory{"arrangement-rate", "held-slot"};
    auto store = makeArrangementRateProject(directory.path(), 1);
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Slot',1);"
            "INSERT INTO scenes(id,ord,name) VALUES(10,0,'Held');");
    SQLite::Statement slot(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks)"
                              " VALUES(8,2,'audio',0,?)");
    slot.bind(1, 16 * textproj::kPPQ);
    slot.exec();
    db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled)"
            " VALUES(8,1,0,320000,0);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(2,10,8);"
            "INSERT INTO clip_launch(clip_id,launch_quant,ram_mode) VALUES(8,1,1);");

    ArrangementRateFixture test(*store);
    auto& transport = test.session.transport();
    transport.locate(127107);
    test.render();
    const auto incarnation = test.session.launchIncarnation();
    const std::array launch{LaunchRequest{LaunchRequestKind::SlotPress, 2, 10, 8, incarnation}};
    if (!incarnation || !test.session.postLaunchGesture(launch))
        throw std::runtime_error("post persisted immediate Session slot");
    test.render();
    std::array<LaunchTrackStatus, 2> tracks{};
    LaunchStatusHeader status;
    const auto heldSlot = [&] {
        if (!test.session.readLaunchStatus(tracks, status))
            throw std::runtime_error("read the actual launched track");
        const auto found = std::ranges::find(tracks, 2, &LaunchTrackStatus::track);
        if (found == tracks.end()) throw std::runtime_error("read the Session slot track");
        return *found;
    };
    const auto playing = heldSlot();
    check(test.driver.rendered && transport.playing() && playing.clip == 8 && playing.run != 0 &&
          playing.source == LaunchTrackSource::Session && test.pcm[0] != std::array<float, 32>{},
          "the saved Session slot emits media and owns a completed launch run");
    transport.play(false);
    test.render();
    const auto held = heldSlot();
    const auto cursor = transport.position();
    check(!transport.playing() && !status.transportPlaying && held.run == playing.run &&
          held.clip == playing.clip && cursor == 127139,
          "global pause leaves a real Session run at the old Arrangement clock");

    check(test.core.changeBlockSize(96000, 512, 64).opened &&
          test.session.deviceFormatReady(96000, 64) && transport.position() == cursor*2 &&
          !transport.playing(),
          "successful rate acceptance maps the old paused song position into new physical samples");
    test.render();
    check(test.driver.rendered && test.probe.clock && test.probe.rate == 96000 &&
          test.probe.clock->sample == cursor*2 && !transport.playing() && transport.position() == cursor*2,
          "the exact hardware graph sees the same held song time in the new rate domain");
}

enum class PausedPagedRateCase { Unchanged, Replace, Stop, Locate, RefreshBeforeAdoption, RefreshAfterAdoption, ReplaceAtRefresh };

enum class PausedPagedRateDirection { Up, Down, DownOddAge, DownOddSong, LatticeUp, LatticeDown };
enum class PausedPagedRateLattice { Integral, OffAge, OffSong };

void testPausedPagedRatePhase(PausedPagedRateCase mode,
        PausedPagedRateDirection direction = PausedPagedRateDirection::Up,
        PausedPagedRateLattice proof = PausedPagedRateLattice::Integral) {
    using Case = PausedPagedRateCase;
    using Direction = PausedPagedRateDirection;
    const bool lattice = direction == Direction::LatticeUp || direction == Direction::LatticeDown;
    const bool down = direction != Direction::Up && direction != Direction::LatticeUp;
    const bool offAge = direction == Direction::DownOddAge || proof == PausedPagedRateLattice::OffAge;
    const bool offSong = direction == Direction::DownOddSong || proof == PausedPagedRateLattice::OffSong;
    switch (mode) {
    case Case::Unchanged: section("paused paged rate grant keeps exact phase and End"); break;
    case Case::Replace: section("paused paged rate grant with a replaced WAV"); break;
    case Case::Stop: section("paused Stop wins before the renewed source"); break;
    case Case::Locate: section("same-sample explicit Locate revokes the paused source"); break;
    case Case::RefreshBeforeAdoption: section("paused rate offer survives a refresh before adoption"); break;
    case Case::RefreshAfterAdoption: section("paused rate cue survives an adopted refresh before Play"); break;
    case Case::ReplaceAtRefresh: section("incompatible refresh cannot relabel the paused rate cue"); break;
    }
    const bool replaceSource = mode == Case::Replace || mode == Case::ReplaceAtRefresh;
    constexpr auto clip = std::int64_t{7};
    // One shared unit is exactly 147 frames at 44.1 kHz and 160 at 48 kHz.
    const auto start = std::int64_t{lattice ? 15 : 2400};
    const auto age = std::int64_t{lattice ? 5 : 512};
    const auto extent = age + (lattice ? 1 : 48);
    const auto held = std::int64_t{lattice ? 794 : 127139};
    constexpr auto block = std::int64_t{32};
    const auto fromRate = lattice ? (down ? 48000 : 44100) : (down ? 96000 : 48000);
    const auto toRate = lattice ? (down ? 44100 : 48000) : (down ? 48000 : 96000);
    const auto fromScale = lattice ? (down ? 160 : 147) : (down ? 2 : 1);
    const auto toScale = lattice ? (down ? 147 : 160) : (down ? 1 : 2);
    const auto fromSong = held * fromScale - static_cast<int>(offSong);
    const auto toSong = held * toScale - static_cast<int>(lattice && offSong);
    const auto fromAge = lattice ? age*fromScale-static_cast<int>(offAge) :
        offAge ? age-1 : offSong ? age : age*fromScale;
    const auto toAge = age*toScale;
    const auto fromRemain = fromScale*extent-fromAge;
    const auto toRemain = toScale*(extent-age);
    const auto unitsPerSecond = lattice ? 300 : 48000;
    const auto ns = [unitsPerSecond](std::int64_t units) { return (units*1'000'000'000+unitsPerSecond/2)/unitsPerSecond; };
    test::TempDirectory directory{"paused-paged-rate", "source"};
    auto store = makeArrangementRateProject(directory.path(), 0);
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO scenes(id,ord,name) VALUES(10,0,'Held');"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,10,7);"
            "INSERT INTO clip_launch(clip_id,launch_quant,clip_fade,ram_mode) VALUES(7,1,0,0);");
    {
        SQLite::Statement row(db,"UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=?"
                                 " WHERE id=7");
        row.bind(1,ns(extent));
        row.exec();
        SQLite::Statement pins(db,"UPDATE clip_playback_details SET content_offset_ns=?,source_end_ns=?"
                                  " WHERE clip_id=7");
        pins.bind(1,ns(start));pins.bind(2,ns(start+extent));pins.exec();
    }
    const auto saved=directory.path()/"reopened.adi";
    if (!store->saveAs(saved).ok) throw std::runtime_error("save the paged Session rate fixture");
    StoreError error{};
    store.reset();
    store=Store::open(saved,error);
    if (!store) throw std::runtime_error(toString(error));

    const auto media=readClipProject(*store,rows::readModel(*store),true);
    TempoMap tempo;
    tempo.events={{0,120,0}};
    {
        const std::array rates{static_cast<std::uint32_t>(fromRate),static_cast<std::uint32_t>(toRate)};
        const std::array scales{fromScale,toScale};
        std::array<std::shared_ptr<const LaunchAudioProject>,2> banks;
        std::array<LaunchPagedAudio*,2> readers{};
        for (std::size_t i=0;i<rates.size();++i) {
            std::vector<std::string> problems;
            banks[i]=prepareStoredLaunchProject(*media,tempo,rates[i],2,64,1,problems);
            const auto* source=banks[i] ? banks[i]->clip(clip) : nullptr;
            if (!source || !source->pageReader() || !problems.empty() || source->latencySamples()!=0)
                throw std::runtime_error("admit the ordinary zero-delay saved slot through the real paged worker at both rates");
            readers[i]=source->pageReader();
            const auto view=banks[i]->view();
            const auto& slot=view.slots.front();
            if (!readers[i]->hasPreparedNativeRawRevision(clip) || !readers[i]->allPhysicalPhasesPrimed(clip) ||
                slot.physicalStartFrame!=start*scales[i] || slot.physicalFrames!=extent*scales[i] ||
                !readers[i]->retainsRange(clip,start*scales[i],(start+extent)*scales[i]))
                throw std::runtime_error("both independently prepared pagers own exact saved native Start and exclusive End");
        }
        if (!readers[0]->samePausedRateBacking(clip,*readers[1]))
            throw std::runtime_error("both physical rates parse the same current opened WAV revision");
    }
    const auto launch=[&](ArrangementRateFixture& fixture,std::int64_t position) {
        fixture.session.transport().locate(position);
        fixture.render();
        const auto incarnation=fixture.session.launchIncarnation();
        const std::array requests{LaunchRequest{LaunchRequestKind::SlotPress,1,10,clip,incarnation}};
        if (!incarnation || !fixture.session.postLaunchGesture(requests))
            throw std::runtime_error("launch the saved direct paged source");
    };
    const auto status=[](ArrangementRateFixture& fixture,LaunchStatusHeader& header) {
        std::array<LaunchTrackStatus,1> tracks;
        if (!fixture.session.readLaunchStatus(tracks,header) || header.trackCount!=tracks.size() || tracks[0].track!=1)
            throw std::runtime_error("read the real Session slot and run state");
        return tracks[0];
    };
    using Pcm=decltype(ArrangementRateFixture::pcm);
    const auto blocks=std::max<std::int64_t>(4,(toRemain+block-1)/block+1);
    std::vector<Pcm> reference(static_cast<std::size_t>(blocks));
    Pcm oldAgeAtNewRate{};
    {
        ArrangementRateFixture fresh(*store,toRate);
        launch(fresh,toSong-toAge);
        for (auto i=std::int64_t{0};i<toAge;i+=block) {
            fresh.render(false,static_cast<std::int32_t>(std::min(block,toAge-i)));
            if (i==age) oldAgeAtNewRate=fresh.pcm;
        }
        LaunchStatusHeader header;
        const auto selected=status(fresh,header);
        if (!selected.run || selected.clip!=clip || fresh.session.transport().position()!=toSong ||
            selected.remainingSamples!=toRemain)
            throw std::runtime_error("the independently loaded target-rate reference reaches the exact pre-End phase");
        for (auto& pcm:reference) {
            fresh.render();
            pcm=fresh.pcm;
        }
        const auto lastAudible = static_cast<std::size_t>((toRemain-1)/block);
        if (reference[0]==Pcm{} || reference[lastAudible]==Pcm{} || reference[lastAudible+1]!=Pcm{} ||
            (!lattice && !down && (oldAgeAtNewRate==Pcm{} || oldAgeAtNewRate==reference[0])) ||
            status(fresh,header).clip!=0 || fresh.session.graph().renderedLatency()!=0)
            throw std::runtime_error("fresh reference is audible through the exact natural End, then goes silent");
    }

    ArrangementRateFixture actual(*store,fromRate);
    launch(actual,fromSong-fromAge);
    for (auto i=std::int64_t{0};i<fromAge;i+=block)
        actual.render(false,static_cast<std::int32_t>(std::min(block,fromAge-i)));
    actual.session.transport().play(false);
    actual.render();
    LaunchStatusHeader oldHeader;
    const auto old=status(actual,oldHeader);
    const auto oldPosition=actual.session.transport().position();
    const auto oldLocate=actual.session.transport().lastLocateRevision();
    if (oldPosition!=fromSong || old.clip!=clip || !old.run || oldHeader.transportPlaying ||
        old.remainingSamples!=fromRemain || actual.session.graph().renderedLatency()!=0)
        throw std::runtime_error("old device holds a real nonzero-age paged run with no mixer compensation");

    const auto replaceFile = [&] {
        const auto temporary=directory.path()/"replacement.wav";
        const auto selected=directory.path()/"source.wav";
        constexpr std::uint32_t count=320000;
        std::vector<float> replacement(static_cast<std::size_t>(count)*2);
        for (std::uint32_t frame=0;frame<count;++frame) {
            replacement[static_cast<std::size_t>(frame)*2]=-.61f;
            replacement[static_cast<std::size_t>(frame)*2+1]=.69f;
        }
        {
            audio::WavWriter writer(temporary,48000,2,audio::WavFormat::Float32);
            writer.write(replacement.data(),count);
            writer.close();
        }
        std::filesystem::rename(temporary,selected);
    };
    if (mode == Case::Replace) replaceFile();
    const auto grant=actual.core.changeBlockSize(toRate,512,64);
    const auto grantedLocate=actual.session.transport().lastLocateRevision();
    check(grant.opened && actual.session.deviceFormatReady(toRate,64) &&
          actual.session.transport().position()==toSong &&
          !actual.session.transport().playing(),
          "the compatible graph carries the held song cursor and remains paused");
    check(grantedLocate==oldLocate,"the hardware clock rebase preserves the last explicit Locate receipt");
    const auto refresh = [&] {
        const auto publication = actual.session.graph().stats().published;
        check(actual.session.refresh(*store) && actual.session.graph().stats().published == publication + 1,
              "ordinary refresh publishes a new exact-rate graph before Play");
    };
    if (mode == Case::Locate) actual.session.transport().locate(toSong);
    if (mode == Case::RefreshBeforeAdoption) refresh();
    actual.render();
    if (mode == Case::RefreshAfterAdoption || mode == Case::ReplaceAtRefresh) {
        if (mode == Case::ReplaceAtRefresh) replaceFile();
        refresh();
        actual.render();
    }
    LaunchStatusHeader newHeader;
    const auto after=status(actual,newHeader);
    if (mode == Case::Stop) {
        const auto incarnation=actual.session.launchIncarnation();
        const std::array requests{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}};
        if (!actual.session.postLaunchGesture(requests))
            throw std::runtime_error("post the Stop before requesting Play");
    }
    const auto fileIo=audio::callbackFileIo.load();
    g_allocs.store(0);
    g_counting.store(true);
    actual.render(true);
    g_counting.store(false);
    check(actual.driver.rendered && actual.driver.readyOnPlay && actual.probe.clock &&
          actual.probe.clock->sample==toSong && actual.probe.rate==toRate && g_allocs.load()==0 &&
          audio::callbackFileIo.load()==fileIo,
          "the first resumed device callback consumes no allocations or file I/O at the real new rate");

    auto sounding=status(actual,newHeader);
    std::printf("Paused paged rate: %d→%d, substituted %d, old age %lld, song %lld→%lld, Locate %llu→%llu, same run %d, "
                "actual and expected first stereo (%.7f,%.7f)/(%.7f,%.7f), physical remainder old %lld "
                "first resumed %lld, matches obsolete age %d\n",fromRate,toRate,replaceSource,static_cast<long long>(fromAge),
                static_cast<long long>(fromSong),static_cast<long long>(actual.session.transport().position()-block),
                static_cast<unsigned long long>(oldLocate),static_cast<unsigned long long>(grantedLocate),
                after.run==old.run,actual.pcm[0][0],actual.pcm[1][0],reference[0][0][0],reference[0][1][0],
                static_cast<long long>(old.remainingSamples),static_cast<long long>(sounding.remainingSamples),
                actual.pcm==oldAgeAtNewRate);
    if (offAge || offSong) {
        check(!after.run && !sounding.run && sounding.source==LaunchTrackSource::Silence && actual.pcm==Pcm{},
              "an unrepresentable old-rate sample or run age retires the unrepresentable old phase before it can sound");
        return;
    }
    if (mode == Case::Stop) {
        check(after.run==old.run && !sounding.run && sounding.source==LaunchTrackSource::Silence && actual.pcm==Pcm{},
              "a Stop posted while held precedes explicit Play even with the global grid");
        return;
    }
    if (mode == Case::Locate) {
        check(actual.session.transport().lastLocateRevision()!=oldLocate && !after.run &&
              !sounding.run && sounding.source==LaunchTrackSource::Silence && actual.pcm==Pcm{},
              "an explicit Locate at the same sample retires this old run without auditioning new-rate PCM");
        return;
    }
    if (replaceSource) {
        check(after.clip==0 && sounding.clip==0 && actual.pcm==Pcm{},
              "an unproven replaced backing retires the old run and frames stay silent until an explicit fresh launch");
        const auto incarnation=actual.session.launchIncarnation();
        const std::array requests{LaunchRequest{LaunchRequestKind::SlotPress,1,10,clip,incarnation}};
        if (!actual.session.postLaunchGesture(requests)) throw std::runtime_error("post the explicit fresh source launch");
        actual.render();
        sounding=status(actual,newHeader);
        check(sounding.clip==clip && sounding.run && sounding.run!=old.run &&
              actual.pcm[0][0]<-.5F && actual.pcm[1][0]>.5F,
              "the replacement WAV sounds only on a fresh run");
        return;
    }

    check(after.run==old.run && sounding.run==old.run && sounding.remainingSamples==toRemain-block &&
          actual.pcm==reference[0],
          "the preserved raw runtime starts at the exact projected age with the same run and no silent lead-in");
    std::int64_t audibleEnd=-1;
    const auto observeAudibleEnd=[&]{
        for (auto frame=std::int64_t{0};frame<block;++frame) {
            if (actual.pcm[0][static_cast<std::size_t>(frame)]!=0.F ||
                actual.pcm[1][static_cast<std::size_t>(frame)]!=0.F)
                audibleEnd=actual.session.transport().position()-block+frame+1;
        }
    };
    observeAudibleEnd();
    bool exact=true;
    for (std::size_t i=1;i<reference.size();++i) {
        actual.render();
        observeAudibleEnd();
        exact=exact && actual.pcm==reference[i];
    }
    check(exact && status(actual,newHeader).clip==0 &&
          actual.session.transport().position()==toSong+blocks*block,
          "the signed remainder reaches its exact natural End without a retrigger or extra silent frames after End");
    while (status(actual,newHeader).clip!=0 && actual.session.transport().position()<toSong+20*block) {
        actual.render();
        observeAudibleEnd();
    }
    std::printf("Paused paged rate: rendered audible End %lld, expected %lld, retired run %d\n",
                static_cast<long long>(audibleEnd),static_cast<long long>(toSong+toRemain),
                status(actual,newHeader).clip==0);
    check(audibleEnd==toSong+toRemain,"the last nonzero signed frame is immediately before the projected exclusive End");
}

void testPausedPagedRateLatticeGrants() {
    using Case = PausedPagedRateCase;
    using Direction = PausedPagedRateDirection;
    using Proof = PausedPagedRateLattice;
    for (const auto direction : {Direction::LatticeUp,Direction::LatticeDown}) {
        try {
            testPausedPagedRatePhase(Case::Unchanged,direction);
            testPausedPagedRatePhase(Case::Stop,direction);
            testPausedPagedRatePhase(Case::Unchanged,direction,Proof::OffAge);
            testPausedPagedRatePhase(Case::Unchanged,direction,Proof::OffSong);
        } catch (const std::exception& error) {
            std::printf("Paused paged lattice fixture: %s\n",error.what());
            check(false,"construct the exact-lattice Session source");
        }
    }
}

void testPausedPagedRateDownGrants() {
    using Case = PausedPagedRateCase;
    using Direction = PausedPagedRateDirection;
    try {
        testPausedPagedRatePhase(Case::Unchanged,Direction::Down);
        testPausedPagedRatePhase(Case::Stop,Direction::Down);
        testPausedPagedRatePhase(Case::Unchanged,Direction::DownOddAge);
        testPausedPagedRatePhase(Case::Unchanged,Direction::DownOddSong);
    } catch (const std::exception& error) {
        std::printf("Paused paged down-rate Session fixture: %s\n",error.what());
        check(false,"construct the rate-down Session source");
    }
}

void testPausedPagedRateGrants() {
    using Case = PausedPagedRateCase;
    try {
        for (const auto mode : {Case::Unchanged,Case::Stop,Case::Locate,
                                Case::RefreshBeforeAdoption,Case::RefreshAfterAdoption})
            testPausedPagedRatePhase(mode);
#if !defined(_WIN32)
        testPausedPagedRatePhase(Case::Replace);
        testPausedPagedRatePhase(Case::ReplaceAtRefresh);
#endif
    } catch (const std::exception& error) {
        std::printf("Paused paged Session fixture: %s\n",error.what());
        check(false,"construct the paused Session source");
    }
}

void testStoppedArrangementRatePdc() {
    section("stopped Arrangement rate change clears and reprimes real mixer compensation");
    test::TempDirectory directory{"arrangement-rate", "compensated"};
    auto store = makeArrangementRateProject(directory.path(), 1);
    // ADR-0172. An early second strip reports positive latency at the
    // mixer. Its silent path makes the dry WAV arrive through real main PDC.
    store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Silent early strip',1);"
                     "INSERT INTO mixer_strip(track_id,delay_samples) VALUES(2,-17);");

    constexpr auto oldDelay = 17;
    constexpr auto newDelay = 34;
    constexpr std::int64_t held = 127139, expected = 254278;
    ArrangementRateFixture test(*store);
    auto& transport = test.session.transport();
    transport.locate(held - 32);
    warmArrangementRateCursor(test);
    test.render(true);
    const auto hasOldAudio = std::ranges::any_of(test.pcm[0], [](float sample) { return sample != 0.f; });
    check(test.driver.readyOnPlay && test.driver.rendered && hasOldAudio && transport.position() == held &&
          test.session.graph().renderedLatency() == oldDelay &&
          std::ranges::all_of(test.pcm[0] | std::views::take(oldDelay), [](float sample) { return sample == 0.f; }),
          "the old 17-frame line renders part of the crop and still has queued WAV input");
    transport.play(false); // Pause between callbacks without draining the old line.
    const auto revision = transport.revision();
    const auto locate = transport.lastLocateRevision();
    const auto carried = test.session.graph().stats().historyCarried;
    check(test.core.changeBlockSize(96000, 512, 64).opened && test.session.deviceFormatReady(96000, 64) &&
          !transport.playing() && transport.position() == expected && transport.revision() == revision + 1 &&
          transport.lastLocateRevision() == locate &&
          test.session.graph().currentGraph()->latencySamples() == newDelay,
          "the new hardware graph holds physical time and doubles actual mixer compensation");

    ArrangementRateFixture reference(*store, 96000);
    reference.session.transport().locate(expected);
    warmArrangementRateCursor(reference);
    ArrangementRateFixture dry(*store, 96000);
    if (!dry.session.setDelayCompensation(false))
        throw std::runtime_error("build independent uncompensated stereo reference");
    dry.session.transport().locate(expected);
    warmArrangementRateCursor(dry);

    constexpr std::size_t cropFrames = 128;
    const auto capture = [&](ArrangementRateFixture& fixture) {
        std::array<std::array<float, cropFrames>, 2> output{};
        std::optional<DeviceTransport> firstClock;
        const auto blockFrames = fixture.pcm[0].size();
        bool wrote = true;
        for (std::size_t offset = 0; offset < cropFrames; offset += blockFrames) {
            const auto previousBlocks = fixture.probe.blocks;
            fixture.render(offset == 0);
            if (offset == 0 && fixture.probe.blocks > previousBlocks) firstClock = fixture.probe.clock;
            wrote = wrote && fixture.driver.rendered;
            for (std::size_t channel = 0; channel < output.size(); ++channel)
                std::copy(fixture.pcm[channel].begin(), fixture.pcm[channel].end(), output[channel].data() + offset);
        }
        check(fixture.driver.readyOnPlay && wrote && firstClock && firstClock->sample == expected &&
              fixture.probe.rate == 96000 && fixture.session.transport().position() == expected + static_cast<std::int64_t>(cropFrames),
              "the 96 kHz crop starts from the ready held clock and renders without a separate pre-roll callback");
        return std::pair{output, firstClock};
    };

    const auto [actual, clock] = capture(test);
    const auto [compensated, referenceClock] = capture(reference);
    const auto [uncompensated, dryClock] = capture(dry);
    check(test.session.graph().renderedLatency() == newDelay && reference.session.graph().renderedLatency() == newDelay &&
          dry.session.graph().renderedLatency() == 0 && test.session.graph().stats().historyCarried == carried,
          "the selected PDC line uses only newly prepared 96 kHz history");
    check(clock && referenceClock && dryClock && clock->quarterNotes == referenceClock->quarterNotes &&
          clock->quarterNotes == dryClock->quarterNotes && actual == compensated,
          "all 128 stereo frames and initial hosted phase match a separately loaded exact-rate graph");

    bool followsDry = true;
    for (std::size_t channel = 0; channel < actual.size(); ++channel)
        for (std::size_t i = 0; i < cropFrames; ++i) {
            const auto expectedSample = i < newDelay ? 0.f : uncompensated[channel][i - newDelay];
            followsDry = followsDry && actual[channel][i] == expectedSample;
        }
    check(followsDry && uncompensated[0][0] > 0.f && uncompensated[1][0] < 0.f &&
          actual[0][newDelay] > 0.f && actual[1][newDelay] < 0.f,
          "both channels stay silent for exactly 34 frames, then play the signed WAV from the held physical cursor");
}

void testStoppedArrangementRate() {
    test::TempDirectory linear{"arrangement-rate", "linear"};
    test::TempDirectory complex{"arrangement-rate", "complex"};
    test::TempDirectory looped{"arrangement-rate", "looped"};
    auto first = makeArrangementRateProject(linear.path(), 1);
    auto third = makeArrangementRateProject(looped.path(), 1, true);
    auto second = makeArrangementRateProject(complex.path(), 2);
    for (const auto path : {ArrangementRatePath::Success, ArrangementRatePath::Reopen, ArrangementRatePath::Refused,
                           ArrangementRatePath::RefusedLocate, ArrangementRatePath::RefusedLateLocate,
                           ArrangementRatePath::RefusedLoop, ArrangementRatePath::RefusedPlayStop,
                           ArrangementRatePath::LateLocate, ArrangementRatePath::SameSampleLocate,
                           ArrangementRatePath::Fallback})
        testArrangementRatePath(*first, path);
    testArrangementRatePath(*second, ArrangementRatePath::Success);
    testArrangementRatePath(*third, ArrangementRatePath::SavedLoop);
    testStoppedRateDirections(*first);
    testStoppedRateDistinctGrants(*first);
    testStoppedRateCursorPrecision(*first);
    testStoppedRateColdAdmission(*first);
    testStoppedArrangementRatePdc();
    testMixedProjectRateCursor();
    testPausedPagedRateGrants();
    testPausedPagedRateDownGrants();
    testPausedPagedRateLatticeGrants();
}

}  // namespace

int main(int argc, char** argv) {
    // Unbuffered, so the last line before a crash survives. On Windows a
    // crashing test binary loses its whole block-buffered stdout, and the
    // harness then reports a blank line where a failure should be -- which
    // is how this suite's own segfault first looked like a harness glitch.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc==2 && std::string_view(argv[1])=="--paused-paged-rate") {
        testPausedPagedRateGrants();
        std::printf("focused paused paged rate: %d checks, %d failure(s)\n",g_checks,g_failures);
        return g_failures ? 1 : 0;
    }
    std::printf("adi_device_tests -- the audio device core\n\n");
    testGrantedIsTheOnlySize();
    testVaryingFrames();
    testOversizeIsRefused();
    testBlockSizeChangeKeepsTheSession();
    testLifecycle();
    testProcessDoesNotAllocate();
    testCallbackFlushesDenormals();
    testExactGraphGrant(GrantLifecycle::Fresh,96000.0,64);
    testExactGraphGrant(GrantLifecycle::InPlace,96000.0,64);
    testExactGraphGrant(GrantLifecycle::Reopen,96000.0,64);
    testExactGraphGrant(GrantLifecycle::InPlace,48000.0,128);
    try {
        testStoppedArrangementRate();
    } catch (const std::exception& error) {
        std::printf("Stopped Arrangement fixture: %s\n", error.what());
        check(false, "construct the stopped Arrangement media reference");
    }
    std::printf("\n%s -- %d checks, %d failure(s)\n",
                g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
