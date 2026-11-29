// SPDX-License-Identifier: AGPL-3.0-or-later
#include "replace_operator_new.hpp"
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/clip_fade.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_capture.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/launch_warp_source.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/transport_settings.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace adi::engine {
struct TimedSceneOverlayTestAccess {
    static const LaunchAudioProject* audibleBank(const Session& session) noexcept {
        return at(session.graph_.adoptedTransportState(),session.transport_.position());
    }
    static const LaunchAudioProject* publishedBank(const Session& session) noexcept {
        return at(session.graph_.currentTransportState(),session.transport_.position());
    }
private:
    static const LaunchAudioProject* at(const GraphTransportState* state,std::int64_t sample) noexcept {
        const auto* timing = dynamic_cast<const Session::TimingView*>(state);
        return timing && timing->launchAudio ? timing->launchAudio->mediaAt(sample).get() : nullptr;
    }
};
}

namespace adi::engine {
struct LaunchAudioCarryTestAccess {
    static const LaunchPagedAudio* bodyReader(const LaunchAudioRuntime& runtime,std::size_t index) noexcept {
        const auto& ranges=runtime.ranges_[index];
        for (const auto& range : std::span(ranges.items).first(ranges.size))
            if (range.pcm) return range.pcm->pageReader();
        return nullptr;
    }
    static const LaunchPagedAudio* tailReader(const LaunchAudioRuntime& runtime,std::size_t index,
                                               std::int32_t& frames,std::int32_t& age) noexcept {
        frames=0;
        age=-1;
        const auto& ranges=runtime.ranges_[index];
        if (ranges.tailCount != 1) return nullptr;
        const auto& tail=ranges.tails.front().range;
        frames=tail.frames;
        age=static_cast<std::int32_t>(tail.fadeElapsed);
        return tail.pcm->pageReader();
    }
    static bool hasCarriedStop(const LaunchAudioRuntime& runtime,std::size_t track) noexcept {
        return runtime.ranges_[track].carriedFade.has_value();
    }
    static bool observedStop(const LaunchAudioRuntime& runtime,const LaunchAudioClip* clip,
                             const LaunchWarpSource& pages,std::uint64_t& run) noexcept {
        for (const auto& endpoint : runtime.observedStopEndpoint_)
            if (endpoint && endpoint->clip==clip && endpoint->reader==&pages) {
                run=endpoint->run;
                return true;
            }
        run=0;
        return false;
    }
    static unsigned pairedCarry(const LaunchAudioRuntime& runtime,bool captured) noexcept {
        const auto bit = [captured](const auto& ranges) {
            return captured ? ranges.carriedFade.has_value() : ranges.warpCuePages != nullptr && ranges.carryFadeAt == 6000;
        };
        return (bit(runtime.ranges_.front()) ? 1u : 0u) | (bit(runtime.ranges_.back()) ? 2u : 0u);
    }
    static bool hasOlderPairTail(const LaunchAudioRuntime& runtime) noexcept {
        const auto& ranges = runtime.ranges_.back();
        if (ranges.tailCount == 0) return false;
        const auto& tail = ranges.tails.front();
        return tail.range.pcm && tail.range.pcm->clip() == 108 &&
            tail.range.offset == 0 && tail.range.frames == 128 &&
            tail.range.fadeElapsed == 64 && tail.fadeInAtExit == 236;
    }
    static bool firstTrackHasCarryCapacity(const LaunchAudioRuntime& runtime, LaunchAudioDriver& driver) noexcept {
        return runtime.hasCarriedFadeCapacity(driver,runtime.ranges_.front());
    }
    static bool firstTrackLeasedWarpCue(const LaunchAudioRuntime& runtime) noexcept {
        return runtime.ranges_.front().warpCuePages != nullptr;
    }
    static std::int32_t heldTailFrames(const LaunchAudioRuntime& runtime) noexcept {
        const auto& ranges = runtime.ranges_.front();
        return ranges.carriedFade && ranges.tailCount == 1 && ranges.carriedFade->rangeIndex == 0
            ? ranges.tails.front().range.frames : 0;
    }
    static bool lastTrackLeasedWarpCue(const LaunchAudioRuntime& runtime) noexcept {
        return runtime.ranges_.back().warpCuePages != nullptr;
    }
    static bool hasUnrelatedFadeWithoutCarriedAdmission(const LaunchAudioRuntime& runtime) noexcept {
        const auto& ranges = runtime.ranges_.front();
        if (ranges.tailCount == 0 || ranges.carryFadeAt >= 0) return false;
        const auto& earlier = ranges.tails.front().range;
        return earlier.pcm && earlier.pcm->clip() == 103 && earlier.offset == 0 && earlier.frames == 152;
    }
    static bool refusedPeerFade(const LaunchAudioRuntime& runtime) noexcept {
        return runtime.ranges_.front().carryFadeAt < 0;
    }
    static bool hasPeerTail(const LaunchAudioRuntime& runtime) noexcept {
        const auto& peer = runtime.ranges_.back();
        if (peer.tailCount != 1) return false;
        const auto& tail = peer.tails.front().range;
        return tail.pcm && tail.pcm->clip() == 107 && tail.offset == 0 && tail.frames == 152;
    }
};
}

namespace { std::atomic<unsigned> allocations{0}; }
void adi::test::countReplacedNew() noexcept { if (adi::audio::onAudioThread) ++allocations; }

namespace {
using namespace adi;
using namespace adi::engine;
constexpr std::int32_t blockSize = 257;
constexpr std::int64_t barFrames = 96'000;

void require(bool success, const std::string& message) {
    if (!success) throw std::runtime_error(message);
}

struct Fixture {
    test::TempDirectory directory{"session_launch_persisted", "song"};
    std::unique_ptr<Store> store;

    Fixture() {
        StoreError error{};
        store = Store::createEmpty(directory.path() / "song.adi", error);
        require(static_cast<bool>(store), "create persisted Session fixture");
        test::applySessionSchema(store->db());
        write("raw.wav", 44100, 176400, 0.125f, 0.25f);
        write("warp.wav", 48000, 12000, -0.25f, -0.25f);
        store->db().exec(
            "INSERT INTO project(id,name,sample_rate) VALUES(1,'Persisted launch',48000);"
            "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Slot source',0),(9,'master','Main',1);"
            "INSERT INTO scenes(id,ord,name) VALUES(10,0,'Resample'),(20,1,'Warp');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'raw','raw.wav','wav'),(2,'warp','warp.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,gain_db) VALUES"
            "(101,1,'audio',0,46126080,6.020599913279624),(102,1,'audio',0,5765760,0);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,channel_mode) VALUES(101,1,176400,2);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,10,101),(1,20,102);"
            "INSERT INTO clip_launch(clip_id,ram_mode) VALUES(101,1),(102,1);");
        const auto anchors = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {12000, textproj::kPPQ}}, 12000);
        require(static_cast<bool>(anchors), "encode the fixed-tempo Warp map");
        SQLite::Statement warp(store->db(), "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                                          "VALUES(102,2,12000,1,'re-pitch',?)");
        warp.bind(1, anchors.bytes.data(), static_cast<int>(anchors.bytes.size()));
        warp.exec();
    }

    void write(const char* name, std::uint32_t rate, std::uint32_t frames, float left, float right) const {
        std::vector<float> samples(static_cast<std::size_t>(frames) * 2);
        for (std::size_t i = 0; i < frames; ++i) {
            samples[2 * i] = left;
            samples[2 * i + 1] = right;
        }
        audio::WavWriter wav(directory.path() / name, rate, 2, audio::WavFormat::Float32);
        wav.write(samples.data(), frames);
        wav.close();
    }
};

OpRequest scene(std::int64_t id, std::uint64_t stamp) {
    OpRequest command;
    command.opType = "session.launchScene";
    command.payload = {{"scene", id}, {"incarnation", stamp}};
    return command;
}

struct Render {
    Session& session;
    std::int64_t stream = 0;
    std::array<LaunchTransition, 4> edges{};
    std::size_t size = 0;
    std::array<float, blockSize> left{}, right{};

    void block() {
        float* output[]{left.data(), right.data()};
        AudioIo io{output, nullptr, 2, 0, blockSize, stream};
        bool rendered = false;
        {
            auto driver = session.beginRender();
            driver.observeLaunchTransitions(this, [](void* user, const LaunchTransition& edge, std::int64_t) noexcept {
                auto& self = *static_cast<Render*>(user);
                if (self.size < self.edges.size()) self.edges[self.size++] = edge;
            });
            rendered = driver.process(io);
        }
        require(rendered, "render persisted Session graph");
        stream += blockSize;
    }
};

void persisted(Fixture& fixture) {
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*fixture.store, {}, SessionSpec{2, 48000, blockSize}))
        throw std::runtime_error(session.error());
    const auto incarnation = session.launchIncarnation();
    require(incarnation != 0 && session.problems().empty(), "stored clips are prepared through the native source reader");
    Render render{session};
    const auto actions = [&](std::int64_t id, std::uint64_t stamp) {
        const auto commands = std::array{scene(id, stamp)};
        const auto result = OpJournal(*fixture.store).commit(commands);
        require(result.ok, "admit reserved scene operation");
    };
    actions(10, incarnation + 1);
    render.block();
    require(!session.transport().playing() && render.size == 0, "stale scene press cannot start transport");
    actions(10, incarnation);
    render.block();
    require(session.transport().playing() && render.size == 1 && render.edges[0].sample == 0 &&
        render.edges[0].newClip == 101, "valid scene starts playback from stopped through the driver");
    require(std::abs(render.left.back() - 0.5f) < 0.0005f && render.left.back() == render.right.back(),
        "44.1 kHz slot resamples to 48 kHz with source channel mode and clip gain");
    require(session.setDelayCompensation(false) && session.launchIncarnation() == incarnation,
        "ordinary graph rebuild keeps persisted launch incarnation");
    render.block();
    require(render.size == 1 && std::abs(render.left.back() - 0.5f) < 0.0005f,
        "same run survives ordinary graph rebuild");
    actions(20, incarnation);
    while (session.transport().position() < barFrames + 1024) render.block();
    require(render.size == 2 && render.edges[1].sample == barFrames && render.edges[1].newClip == 102,
        "second persisted scene changes exactly at frame 96000");
    require(std::abs(render.left.back() + 0.25f) < 0.0005f && render.left.back() == render.right.back(),
        "Warp prepared the second clip at the Song tempo");
    while (session.transport().position() < barFrames + 16'000) render.block();
    require(render.left.back() < -0.249f,
        "fixed-tempo Warp remains audible after the unstretched 12000-frame source ends");
    require(allocations == 0 && audio::callbackFileIo == 0, "launch callback allocates and reads no files");
    std::printf("PASS -- persisted scenes switch at %lld, 44.1 kHz source converted and 2x Warp verified, "
                "0 callback allocations/file calls\n", static_cast<long long>(render.edges[1].sample));
}

void saveLaunchRamp(Fixture& fixture, int curve) {
    constexpr auto quarter = textproj::kPPQ;
    fixture.store->db().exec(
        "DELETE FROM tempo_map; UPDATE clip_launch SET launch_quant=8 WHERE clip_id=101;"
        "UPDATE media_files SET sample_rate=44100,channels=2,frames=176400 WHERE id=1;"
        "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=4000000000 WHERE id=101");
    {
        SQLite::Statement ramp(fixture.store->db(),
            "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(?,90,?,?),(?,210,0,0)");
        ramp.bind(1,quarter/2);
        ramp.bind(2,curve);
        ramp.bind(3,curve == 2 ? 1.0 : 0.0);
        ramp.bind(4,quarter/2 + 4*quarter);
        ramp.exec();
    }
    fixture.store.reset();
    StoreError error{};
    fixture.store = Store::open(fixture.directory.path()/"song.adi",error);
    require(static_cast<bool>(fixture.store),"reopen the saved launch ramp");
}

void launchQuantizeOnSavedRamp() {
    constexpr auto quarter = textproj::kPPQ;
    struct Reading {
        int curve;
        double rate;
        std::int64_t secondQuarter, thirdQuarter;
    };
    // Independently integrate 60/BPM from the saved 90 BPM lead-in and
    // through the ramp that starts at half a quarter, then round to frames.
    constexpr std::array readings{
        Reading{1,44100,50462,68161}, Reading{1,48000,54925,74189}, Reading{1,96000,109849,148378},
        Reading{2,44100,58017,84317}, Reading{2,48000,63148,91774}, Reading{2,96000,126296,183547},
    };
    for (const auto& reading : readings) {
        Fixture fixture;
        saveLaunchRamp(fixture,reading.curve);

        for (const auto delta : {-1,0,1}) {
            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*fixture.store,{}, {2,reading.rate,blockSize}))
                throw std::runtime_error(session.error());
            const auto start = reading.secondQuarter + delta;
            const auto due = delta <= 0 ? reading.secondQuarter : reading.thirdQuarter;
            session.transport().locate(start);
            session.transport().play();
            OpRequest press;
            press.opType = "session.launchClip";
            press.payload = {{"track",1},{"scene",10},{"clip",101},{"incarnation",session.launchIncarnation()}};
            require(OpJournal(*fixture.store).commit(press).ok,"queue a saved Quarter clip on the ramp");

            Render render{session};
            auto blockStart = start;
            while (blockStart <= due) {
                render.block();
                const auto prefix = std::min<std::int64_t>(blockSize,due-blockStart);
                require(render.left == render.right && std::all_of(render.left.data(),render.left.data()+prefix,
                    [](float sample) { return sample == 0.f; }),"the rounded launch grid preserves the silent prefix");
                if (prefix == blockSize) require(render.size == 0,"a press after the rounded sample waits for the next quarter");
                blockStart += blockSize;
            }
            const auto& edge = render.edges[0];
            require(render.size == 1 && edge.newClip == 101 && edge.sample == due &&
                edge.tick == (delta <= 0 ? 2 : 3)*quarter && render.left.back() > .4f,
                "the stored clip starts on the exact integrated physical frame and authored grid tick");
        }
        std::printf("PASS -- saved launch curve %d at %.0f Hz, second/third quarters %lld/%lld\n",
            reading.curve,reading.rate,static_cast<long long>(reading.secondQuarter),static_cast<long long>(reading.thirdQuarter));
    }
    require(allocations == 0 && audio::callbackFileIo == 0,"the saved ramp launch callback allocates and reads no files");
}

void launchQuantizeOnPerformedRamp() {
    constexpr auto quarter = textproj::kPPQ;
    for (const auto tempo : {70.0,150.0}) {
        Fixture fixture;
        saveLaunchRamp(fixture,1);
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*fixture.store,{}, {2,48000,blockSize}))
            throw std::runtime_error(session.error());
        constexpr std::int64_t start = 42500, oldDue = 54925;
        // Keep the integrated prefix through 1.5 quarters, then add a half
        // quarter at the external rate to get the new second-quarter sample.
        const std::int64_t due = tempo == 70.0 ? 64189 : 53217;
        session.transport().locate(start);
        session.transport().play();
        OpRequest press;
        press.opType = "session.launchClip";
        press.payload = {{"track",1},{"scene",10},{"clip",101},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*fixture.store).commit(press).ok,"queue the clip before the performed clock exists");
        Render render{session};
        render.block();
        const auto originalDeadline = session.beginRender().sampleAtTick(2*quarter);
        require(render.size == 0 && originalDeadline == oldDue,"the original ramp leaves an outstanding launch");
        if (!session.setExternalTempoAt(*fixture.store,tempo,3*quarter/2))
            throw std::runtime_error(session.error());
        for (auto at = start+blockSize; at <= due; at += blockSize) {
            render.block();
            const auto prefix = std::min<std::int64_t>(blockSize,due-at);
            require(render.left == render.right && std::all_of(render.left.data(),render.left.data()+prefix,
                [](float sample) { return sample == 0.f; }),"the performed tempo keeps the entire prelaunch prefix silent");
        }
        const auto& edge = render.edges[0];
        require(render.size == 1 && edge.sample == due && edge.tick == 2*quarter && edge.newClip == 101 &&
            render.left.back() > 0.4f,"the queued launch retains its authored tick and follows the performed deadline");
        require(fixture.store->db().execAndGet("SELECT count(*) FROM tempo_map").getInt() == 2 &&
            fixture.store->db().execAndGet("SELECT count(*) FROM tempo_map WHERE "
                "(pos_ticks=2882880 AND bpm=90 AND curve=1) OR (pos_ticks=25945920 AND bpm=210 AND curve=0)").getInt() == 2,
            "the saved ramp keeps both authored rows through the performed retime");
        std::printf("PASS -- performed %.0f BPM projects queued quarter from %lld to %lld\n",tempo,
            static_cast<long long>(oldDue),static_cast<long long>(due));
    }
    require(allocations == 0 && audio::callbackFileIo == 0,"the performed launch callback allocates and reads no files");
}

void tempoSceneFromArrangementLoop(bool startsAtEnd) {
    constexpr auto loopEnd = 2 * textproj::kPPQ;
    Fixture fixture;
    fixture.store->db().exec("UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20");
    OpRequest loop;
    loop.opType = "transport.setLoop";
    loop.payload = {{"on", true}, {"start", 0}, {"end", loopEnd}};
    require(OpJournal(*fixture.store).commit(loop).ok, "save the Arrangement Loop brace");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*fixture.store, {}, {2, 48'000, blockSize})) throw std::runtime_error(session.error());
    bool started;
    {
        auto block = session.beginRender();
        started = block.startPlayback(startsAtEnd ? loopEnd : loopEnd - textproj::kPPQ, false);
    }
    require(started, "use the Arrangement playback entry point");
    Render render{session};
    render.block();
    require(session.transport().looping() != startsAtEnd, "observe the effective loop after starting playback");
    const auto launch = scene(20, session.launchIncarnation());
    require(OpJournal(*fixture.store).commit(launch).ok, "submit a saved tempo scene");
    const auto end = (startsAtEnd ? barFrames / 2 : barFrames) + 1024;
    while (render.stream < end) render.block();
    const auto bpm = session.beginRender().bpmAtTick(4 * textproj::kPPQ);
    if (startsAtEnd) {
        require(render.size == 1 && render.edges[0].sample == barFrames && render.edges[0].newClip == 102 &&
            std::abs(render.left.back() + 0.25f) < 0.0005f,
            "bypassed Loop brace permits an audible tempo scene on the next bar");
        require(bpm == 140, "scene clock performs at the bar");
    } else {
        require(render.size == 0 && session.transport().looping() && bpm == 120,
            "active Loop brace keeps its clock when the scene bar is unreachable");
    }
}

void tempoScenesWithArrangementLoop() {
    constexpr auto quarter = textproj::kPPQ;
    constexpr auto loopEnd = 2 * quarter;
    struct Scenario {
        std::int64_t startTick, expectedBar; // zero when the driver must refuse
        bool loopBeforeStart;
        std::optional<bool> pendingLoopEdit;
    };
    const std::array cases{
        Scenario{quarter, 0, true, {}},
        Scenario{loopEnd, 1, true, {}},
        Scenario{3 * quarter, 1, true, {}},
        Scenario{4 * quarter - quarter / 128, 2, true, {}},
        Scenario{quarter, 0, false, true},
        Scenario{quarter, 0, true, false},
    };
    for (const auto& item : cases) {
        Fixture fixture;
        fixture.store->db().exec("UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20");
        const auto saveLoop = [&](bool on) {
            OpRequest loop;
            loop.opType = "transport.setLoop";
            loop.payload = {{"on", on}, {"start", 0}, {"end", loopEnd}};
            require(OpJournal(*fixture.store).commit(loop).ok, "save the Arrangement Loop brace");
        };
        saveLoop(item.loopBeforeStart);

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*fixture.store, {}, {2, 48'000, blockSize})) throw std::runtime_error(session.error());
        bool started = false;
        {
            auto block = session.beginRender();
            started = block.startPlayback(item.startTick, false);
        }
        require(started, "use the Arrangement playback entry point");
        const auto driverHasLoop = item.loopBeforeStart && item.startTick < loopEnd;
        require(session.transport().looping() == driverHasLoop, "observe the effective loop at the playback start");
        if (item.pendingLoopEdit) {
            saveLoop(*item.pendingLoopEdit);
            require(session.refresh(*fixture.store), "publish an Arrangement loop edit to the owner");
            require(session.transport().looping() == driverHasLoop, "driver still reports the previous loop state");
        }
        require(OpJournal(*fixture.store).commit(scene(20, session.launchIncarnation())).ok, "audit a saved tempo scene");

        Render render{session};
        const auto due = item.expectedBar * barFrames;
        const auto frames = due ? due - session.transport().position() + 1024 : 2 * barFrames + 1024;
        while (render.stream < frames) render.block();
        const auto boundary = std::max(item.expectedBar, std::int64_t{1}) * 4 * quarter;
        double bpmAtBoundary, bpmBeforeBoundary;
        {
            const auto clock = session.beginRender();
            bpmAtBoundary = clock.bpmAtTick(boundary);
            bpmBeforeBoundary = clock.bpmAtTick(boundary - 1);
        }
        if (item.expectedBar != 0) {
            require(render.size == 1 && render.edges[0].sample == due && render.edges[0].newClip == 102 &&
                std::abs(render.left.back() + 0.25f) < 0.0005f,
                "a bypassed Loop brace permits an audible tempo scene at the reachable bar");
            require(bpmAtBoundary == 140 && bpmBeforeBoundary == 120,
                "tempo starts at the exact admitted bar, including when the previous bar is too close");
        } else {
            require(render.size == 0 && session.transport().looping() == item.pendingLoopEdit.value_or(driverHasLoop) &&
                bpmAtBoundary == 120,
                "an active or unacknowledged Loop brace keeps scene audio and tempo unchanged");
        }
    }
    require(allocations == 0 && audio::callbackFileIo == 0, "loop-aware scene callbacks allocate and read no files");
    std::printf("PASS -- audited tempo scenes keep active loops and play at the reachable bar at or beyond Loop End\n");
}

struct PagedRender {
    static constexpr std::uint32_t rate = 48'000;
    LaunchAudioRuntime runtime;
    LaunchAudioDriver driver{1};
    Transport transport;
    const TempoMap& clock;
    std::array<float, blockSize> left{}, right{};
    std::array<LaunchTransition, 4> edges{};
    std::size_t count = 0;

    PagedRender(const std::shared_ptr<const LaunchAudioProject>& program, const TempoMap& tempo)
        : runtime(program, {1}, blockSize), clock(tempo) { transport.play(); }

    void block(LaunchAudioRuntime* replacement = nullptr) {
        auto& activeRuntime = replacement ? *replacement : runtime;
        LaunchBlock block;
        block.frames = blockSize;
        block.clock = &clock;
        block.tickAtSample = [](const void* state, std::int64_t sample) noexcept {
            return static_cast<const TempoMap*>(state)->secondsToTicks(static_cast<double>(sample) / rate);
        };
        block.sampleAtTick = [](const void* state, std::int64_t tick) noexcept -> std::int64_t {
            return std::llround(static_cast<const TempoMap*>(state)->ticksToSeconds(tick) * rate);
        };
        float* channels[]{left.data(), right.data()};
        NodeIo io;
        io.out = channels;
        io.channels = 2;
        io.frames = blockSize;
        io.sampleRate = rate;
        left.fill(0.0f);
        right.fill(0.0f);
        {
            audio::CallbackScope scope;
            activeRuntime.begin(driver, block, transport, transport.position(), this,
                [](void* data, const LaunchTransition& edge, std::int64_t) noexcept {
                    auto& rendered = *static_cast<PagedRender*>(data);
                    if (rendered.count < rendered.edges.size()) rendered.edges[rendered.count++] = edge;
                });
            activeRuntime.overlay(1, io);
            activeRuntime.finish();
        }
        transport.advance(blockSize);
    }
};

void pagedLegato(Fixture& fixture) {
    constexpr std::uint32_t rate = 48'000;
    constexpr std::int64_t targetId = 105;
    constexpr std::int64_t sceneId = 50;
    constexpr std::uint64_t incarnation = 88;
    const auto valueAt = [](std::int64_t frame) { return 0.125f + static_cast<float>(frame % 4096) / 8192.0f; };
    {
        std::vector<float> waveform(static_cast<std::size_t>(barFrames * 2));
        for (std::size_t frame = 0; frame < waveform.size(); ++frame)
            waveform[frame] = valueAt(static_cast<std::int64_t>(frame));
        audio::WavWriter wave(fixture.directory.path() / "legato.wav", rate, 1, audio::WavFormat::Float32);
        wave.write(waveform.data(), static_cast<std::uint32_t>(waveform.size()));
        wave.close();
    }
    fixture.store->db().exec(
        "INSERT INTO scenes(id,ord,name) VALUES(50,9,'Far paged Legato');"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(5,'legato','legato.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(105,1,'audio',0,46126080);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(105,5,192000);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,50,105);"
        "INSERT INTO clip_launch(clip_id,legato,ram_mode) VALUES(105,1,0);");

    struct WorkerProbe {
        std::atomic<bool> requested{false}, served{false};
    } worker;
    // The page containing frame 96,000 lies well outside all original
    // launch-start pages. Wait for the real disk worker while transport holds.
    constexpr auto farPage = barFrames / 8192;
    const ClipPlayback::RequestSnapshotProbeForTest probe{&worker,
        [](void* context, std::int64_t first) noexcept {
            static_cast<WorkerProbe*>(context)->requested.store(first == farPage, std::memory_order_relaxed);
        }, [](void* context) noexcept {
            auto& state = *static_cast<WorkerProbe*>(context);
            if (state.requested.load(std::memory_order_relaxed)) state.served.store(true, std::memory_order_release);
        }};
    const auto model = rows::readModel(*fixture.store);
    const auto source = readClipProject(*fixture.store, model, true);
    std::vector<std::string> problems;
    TempoMap clock;
    clock.events.push_back({0, 120, 0});
    const auto program = prepareStoredLaunchProject(*source, clock, rate, 2, blockSize, incarnation, problems);
    const auto* target = program ? program->clip(targetId) : nullptr;
    require(target && target->pageReader() && problems.empty(), "prepare Legato source with RAM Off");
    auto& pages = *target->pageReader();
    pages.setRequestSnapshotProbeForTest(&probe);
    // The stored bank owns one driver, as it does when loaded by Session.
    PagedRender render(program, clock);
    const auto post = [&](std::int64_t id) {
        const std::array requests{LaunchRequest{LaunchRequestKind::ScenePress, {}, id, {}, incarnation}};
        require(render.driver.post(requests), "queue one literal Legato test scene");
    };
    post(10);
    render.block();
    post(sceneId);
    render.block();
    require(render.count == 1 && render.left.back() > 0.49f,
        "the old run still plays before the Legato boundary");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!worker.served.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(worker.served.load(std::memory_order_acquire), "queue the future Legato source page before take-over");
    while (render.transport.position() <= barFrames) render.block();
    const auto offset = static_cast<std::size_t>(barFrames - (render.transport.position() - blockSize));
    require(render.count == 2 && render.edges[1].newClip == targetId && render.edges[1].sample == barFrames &&
        render.edges[1].sourceTick == 4 * textproj::kPPQ,
        "Legato adopts the due source phase at exactly frame 96000");
    for (std::size_t i = offset; i < render.left.size(); ++i)
        require(render.left[i] == valueAt(barFrames + static_cast<std::int64_t>(i - offset)),
            "the first far paged Legato samples match the prepared native source");
    require(pages.underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
        "Legato queues bounded pages without underrun or callback work");
    LaunchStatusHeader header;
    std::array<LaunchTrackStatus, 1> status{};
    require(render.driver.readStatus(status, header) && status[0].run != 0,
        "read the long paged clip's active run");
    const LaunchClipRegionEdit cold{1, targetId, incarnation, status[0].run,
        {4 * textproj::kPPQ, 6 * textproj::kPPQ}, ClipUpdateRate::Sixteenth};
    require(!render.runtime.postRegionEdit(render.driver, cold, render.transport.position()),
        "refuse a live paged edit without guaranteed retained coverage");
    std::printf("PASS -- far paged Legato takes over at frame %lld with zero underruns\n",
        static_cast<long long>(barFrames));
}

void nativePagedLegato(std::string_view mode, bool looping = false) {
    constexpr std::uint32_t rate = 48'000;
    constexpr std::int64_t targetId = 106, targetScene = 60;
    constexpr std::int64_t coldDue = 24'000, warmDue = 48'000;
    constexpr auto ppq = textproj::kPPQ;
    constexpr auto ticksForFrames = [](std::int64_t frames) { return (frames * ppq + 12'000) / 24'000; };
    constexpr auto loopTail = ticksForFrames(48);
    constexpr auto loopBegin = 5 * ppq + loopTail;
    constexpr auto loopLength = ppq;
    constexpr auto loopCue = 6 * ppq;
    constexpr auto loopHeadPage = (120'048 + 239'000) / 8192;
    constexpr auto oneShotColdPage = 48'000 / 8192;
    constexpr std::uint64_t incarnation = 89;
    Fixture fixture;
    {
        const std::uint32_t frames = looping ? 623'000 : 384'000;
        std::vector<float> waveform(frames);
        for (std::size_t index = 0; index < waveform.size(); ++index)
            waveform[index] = .125f + static_cast<float>(index % 9323) / 32768.f;
        audio::WavWriter wave(fixture.directory.path() / "native-legato.wav",rate,1,audio::WavFormat::Float32);
        wave.write(waveform.data(),frames);
        wave.close();
        std::vector<WarpMarker> geometry{{0,0}};
        if (looping) {
            // Requesting a block here touches all eight raw pages and
            // displaces the separately primed loop head.
            geometry.push_back({60'000,ticksForFrames(60'000)});
            geometry.push_back({300'000,ticksForFrames(61'000)});
        }
        geometry.push_back({frames,16*ppq});
        const auto markers = audio::writeWarpMap(geometry,frames);
        require(static_cast<bool>(markers),"encode the long native Warp markers");
        auto& db = fixture.store->db();
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(60,9,'Native Legato'),(61,10,'Tempo cue');"
                "UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=61;"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(6,'native-legato','native-legato.wav','wav');"
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,content_offset_ticks)"
                " VALUES(106,1,'audio',0,86486400,5765760);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,60,106);"
                "INSERT INTO clip_launch(clip_id,legato,ram_mode) VALUES(106,1,0)");
        if (looping) {
            SQLite::Statement clip(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=?,loop_enabled=1,"
                                      "loop_start_ticks=?,loop_len_ticks=? WHERE id=106");
            clip.bind(1,static_cast<std::int64_t>(5*ppq));
            clip.bind(2,static_cast<std::int64_t>(11*ppq));
            clip.bind(3,static_cast<std::int64_t>(loopBegin));
            clip.bind(4,static_cast<std::int64_t>(loopLength));
            clip.exec();
        }
        SQLite::Statement row(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers)"
                                 " VALUES(106,6,?,1,?,?)");
        row.bind(1,static_cast<std::int64_t>(frames));
        row.bind(2,std::string(mode));
        row.bind(3,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
        row.exec();
    }

    struct Gate {
        const std::int64_t page;
        std::atomic<bool> evicted{false}, held{false}, resume{false};
    } gate{looping ? loopHeadPage : oneShotColdPage};
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&gate,
        .beforePageClaim=[](void* raw,std::int64_t,std::int64_t page) noexcept {
            auto& state = *static_cast<Gate*>(raw);
            if (page != state.page || state.resume.load(std::memory_order_acquire)) return;
            state.held.store(true,std::memory_order_release);
            while (!state.resume.load(std::memory_order_acquire)) std::this_thread::yield();
        },
        .afterPageClaimAttempt=[](void* raw,std::int64_t oldPage,std::int64_t requestedPage,bool claimed) noexcept {
            auto& state = *static_cast<Gate*>(raw);
            if (claimed && oldPage == state.page && requestedPage != state.page)
                state.evicted.store(true,std::memory_order_release);
        }};
    TempoMap clock;
    clock.events.push_back({0,120,0});
    if (looping) clock.events.push_back({2*ppq,125,0});
    const auto sampleAt = [&](std::int64_t tick) { return std::llround(clock.ticksToSeconds(tick)*rate); };
    const auto warmSourceTick = looping ? loopCue : 3*ppq;
    const LaunchWarpPosition warmCue{warmDue,2*ppq,warmSourceTick};
    const auto warmHead = looping
        ? std::optional<LaunchWarpPosition>{{sampleAt(2*ppq+loopTail),2*ppq+loopTail,loopBegin}}
        : std::nullopt;
    const auto prepare = [&] {
        const auto model = rows::readModel(*fixture.store);
        const auto project = readClipProject(*fixture.store,model,true);
        std::vector<std::string> problems;
        auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockSize,incarnation,problems,
            kSessionResidentPcmBudget,looping ? std::optional<double>{120} : std::nullopt);
        require(bank && problems.empty(),"prepare the persisted native Legato source");
        return bank;
    };
    const auto bank = prepare();
    fixture.store->db().exec("UPDATE clip_launch SET ram_mode=1 WHERE clip_id=106");
    const auto referenceBank = prepare();
    const auto* target = bank->clip(targetId);
    const auto* reference = referenceBank->clip(targetId);
    require(target && target->warpPageReader() && target->followsTempo() &&
            !target->warpPageReader()->wholeSourceFitsPageCache() &&
            reference && reference->followsTempo() && !reference->usesPages(),
            "compare the long native page worker to a resident source using the same Warp mode");
    auto& pages = *target->warpPageReader();
    struct ResumeOnExit {
        Gate& gate;
        ~ResumeOnExit() { gate.resume.store(true,std::memory_order_release); }
    } resume{gate};
    ClipPlayback::setWarpRequestSnapshotProbeForTest(pages,&probe);

    LaunchAudioRuntime runtime(bank,{1},blockSize);
    LaunchAudioDriver driver(1);
    Transport transport;
    transport.play();
    struct Output {
        std::array<float,blockSize> left{}, right{};
        std::array<LaunchTransition,4> edges{};
        std::size_t count = 0;
    } output;
    const auto render = [&] {
        LaunchBlock block;
        block.frames = blockSize;
        block.global = LaunchQuantization::Quarter;
        block.clock = &clock;
        block.tickAtSample = [](const void* state,std::int64_t sample) noexcept {
            return static_cast<const TempoMap*>(state)->secondsToTicks(static_cast<double>(sample) / rate);
        };
        block.sampleAtTick = [](const void* state,std::int64_t tick) noexcept -> std::int64_t {
            return std::llround(static_cast<const TempoMap*>(state)->ticksToSeconds(tick)*rate);
        };
        float* channels[]{output.left.data(),output.right.data()};
        NodeIo io;
        io.out = channels;
        io.channels = 2;
        io.frames = blockSize;
        io.sampleRate = rate;
        {
            const audio::CallbackScope scope;
            runtime.begin(driver,block,transport,transport.position(),&output,
                [](void* data,const LaunchTransition& edge,std::int64_t) noexcept {
                    auto& current = *static_cast<Output*>(data);
                    if (current.count < current.edges.size()) current.edges[current.count++] = edge;
                });
            runtime.overlay(1,io);
            runtime.finish(driver);
        }
        transport.advance(blockSize);
    };
    const auto post = [&](std::int64_t sceneId,std::int64_t clipId) {
        const std::array requests{LaunchRequest{LaunchRequestKind::SlotPress,1,sceneId,clipId,incarnation}};
        require(driver.post(requests),"queue the manual quantized slot press");
    };
    const auto wait = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };

    if (looping) {
        constexpr auto denseSource = ticksForFrames(60'110);
        constexpr auto denseTick = 3*ppq;
        {
            const audio::CallbackScope scope;
            target->prefetchWarp({sampleAt(denseTick),denseTick,denseSource});
        }
        require(wait([&] { return gate.evicted.load(std::memory_order_acquire); }),
                "the dense request displaces the saved loop-head page");
    }
    post(10,101);
    render();
    require(output.count == 1 && output.edges[0].newClip == 101,"start the outgoing resident source");
    post(targetScene,targetId);
    render();
    require(wait([&] { return gate.held.load(std::memory_order_acquire); }),
            "the real worker asks for the exact far cue and is held before claiming its page");
    if (looping) {
        bool tailReady = false;
        {
            const audio::CallbackScope scope;
            tailReady = target->reserveWarpCue({coldDue,ppq,loopCue},blockSize);
            if (tailReady) pages.releaseCue();
        }
        require(tailReady,"the disjoint launch tail alone is fully resident while the loop head is held");
    }
    while (transport.position() <= coldDue) render();
    require(output.count == 1 && pages.underrunSamples() == 0,
            "cold scheduled native Legato preserves the old run and never starts an underrun");
    for (const auto sample : output.left)
        require(std::abs(sample - .5f) < .0005f,"outgoing PCM remains audible through the refused cue");
    gate.resume.store(true,std::memory_order_release);

    post(targetScene,targetId);
    render();
    require(wait([&] {
        const audio::CallbackScope scope;
        if (!target->reserveWarpCue(warmCue,blockSize,warmHead ? std::span<const LaunchWarpPosition>(&*warmHead,1)
                                                          : std::span<const LaunchWarpPosition>{})) return false;
        pages.releaseCue();
        return true;
    }),"the second scheduled forecast fills its exact native pages");
    while (transport.position() <= warmDue) render();
    const auto offset = static_cast<std::int32_t>(warmDue - (transport.position() - blockSize));
    require(output.count == 2 && output.edges[1].newClip == targetId &&
            output.edges[1].sample == warmDue && output.edges[1].sourceTick == warmSourceTick &&
            output.edges[1].offset == offset,
            "the warmed cue changes run at the exact sample and trimmed musical phase");
    std::array<float,blockSize> expectedLeft{}, expectedRight{};
    float* channels[]{expectedLeft.data(),expectedRight.data()};
    const AudioIo expected{channels,nullptr,2,0,blockSize,0};
    const auto firstFrames = warmHead ? static_cast<std::int32_t>(warmHead->frame - warmDue) : blockSize-offset;
    renderLaunchAudio(expected,offset,firstFrames,reference,0,1.0f,-1,warmCue);
    if (warmHead) {
        require(firstFrames == 46 && offset + firstFrames < blockSize,
                "the effective 125 BPM clock puts the reanchored head inside the actual warm callback");
        renderLaunchAudio(expected,offset+firstFrames,blockSize-offset-firstFrames,reference,0,1.0f,-1,*warmHead);
    }
    bool audible = false;
    for (auto frame = std::int32_t{0}; frame < blockSize; ++frame) {
        const auto index = static_cast<std::size_t>(frame);
        if (frame < offset) {
            require(std::abs(output.left[index] - .5f) < .0005f,"the warm cue leaves the pre-boundary PCM intact");
            continue;
        }
        audible |= std::abs(expectedLeft[index]) > .05f;
        require(output.left[index] == expectedLeft[index] && output.right[index] == expectedRight[index],
                "each warm cue sample equals the resident native Warp reference");
    }
    require(audible && pages.underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
            "the warm native cue is audible with zero misses, callback allocations or callback file reads");
    std::printf("PASS -- native %.*s %s refused the cold cue at %lld and matched every warm sample at %lld\n",
                static_cast<int>(mode.size()),mode.data(),looping ? "loop" : "one-shot",
                static_cast<long long>(coldDue),static_cast<long long>(warmDue));
}

void repeatedBeatsLegato() {
    constexpr std::uint32_t rate = 48'000;
    constexpr std::int32_t framesPerBlock = 1024;
    constexpr std::int64_t targetId = 106, targetScene = 60;
    constexpr std::uint64_t incarnation = 90;
    constexpr auto ppq = textproj::kPPQ;
    constexpr auto ticksForFrames = [](std::int64_t frames) { return (frames * ppq + 12'000) / 24'000; };
    constexpr auto authoredOnset = ticksForFrames(120'000);
    constexpr auto loopBegin = authoredOnset + ticksForFrames(16);
    constexpr auto lapTicks = ppq / 96;  // 250 frames at 120 BPM
    constexpr auto initialTail = ticksForFrames(48);
    constexpr auto cueTick = loopBegin + lapTicks - initialTail;
    constexpr std::int64_t pageBoundary = 12 * 8192;
    constexpr auto coldPage = pageBoundary / 8192 - 1;

    Fixture fixture;
    {
        constexpr std::uint32_t frames = 384'000;
        std::vector<float> waveform(frames);
        for (std::size_t index = 0; index < waveform.size(); ++index)
            waveform[index] = .2f + .1f * static_cast<float>(index) / static_cast<float>(frames);
        audio::WavWriter wave(fixture.directory.path() / "beats-loop.wav",rate,1,audio::WavFormat::Float32);
        wave.write(waveform.data(),frames);
        wave.close();
        // The same authored onset yields P+4 at a slow head and P-4 at
        // the faster one. Only the latter needs the preceding raw page.
        const auto markers = audio::writeWarpMap(std::array{WarpMarker{0,0},
            WarpMarker{pageBoundary-12,authoredOnset},
            WarpMarker{pageBoundary+18'000,ticksForFrames(120'400)},WarpMarker{frames,16*ppq}},frames);
        require(static_cast<bool>(markers),"encode the Beats loop's authored onsets");
        auto& db = fixture.store->db();
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(60,9,'Repeated Beats Legato'),(61,10,'Tempo cue');"
                "UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=61;"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(6,'beats-loop','beats-loop.wav','wav');"
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(106,1,'audio',0,86486400);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,60,106);"
                "INSERT INTO clip_launch(clip_id,legato,ram_mode) VALUES(106,1,0)");
        SQLite::Statement clip(db,"UPDATE clips SET content_offset_ticks=?,loop_enabled=1,"
                                  "loop_start_ticks=?,loop_len_ticks=? WHERE id=106");
        clip.bind(1,static_cast<std::int64_t>(cueTick));
        clip.bind(2,static_cast<std::int64_t>(loopBegin));
        clip.bind(3,static_cast<std::int64_t>(lapTicks));
        clip.exec();
        SQLite::Statement row(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers)"
                                 " VALUES(106,6,384000,1,'beats',?)");
        row.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
        row.exec();
    }
    TempoMap clock;
    clock.events.push_back({0,120,0});
    for (const auto due : {ppq,2*ppq}) {
        const auto thirdHead = due + initialTail + 2*lapTicks;
        clock.events.push_back({thirdHead-ticksForFrames(16),240,0});
        clock.events.push_back({thirdHead+ticksForFrames(30),120,0});
    }
    const auto sampleAt = [&](std::int64_t tick) -> std::int64_t { return std::llround(clock.ticksToSeconds(tick)*rate); };
    const auto coldDue = sampleAt(ppq);
    const auto warmDue = sampleAt(2*ppq);
    // The previous callback ends on a rounded physical sample. Its inverse
    // tick supplies the outgoing phase at a cue on the next block's edge.
    const auto warmSourceTick = loopBegin + (cueTick - loopBegin +
        clock.secondsToTicks(static_cast<double>(warmDue)/rate)) % lapTicks;
    const auto wrapPositions = [&](std::int64_t tick,std::int64_t sourceTick) {
        std::array<LaunchWarpPosition,4> wraps;
        for (std::size_t index = 0; index < wraps.size(); ++index) {
            const auto at = tick + loopBegin + lapTicks - sourceTick + static_cast<std::int64_t>(index)*lapTicks;
            wraps[index] = {sampleAt(at),at,loopBegin};
        }
        return wraps;
    };
    const auto coldWraps = wrapPositions(ppq,cueTick);
    const auto warmWraps = wrapPositions(2*ppq,warmSourceTick);
    require(coldWraps[0].frame == coldDue+48 && coldWraps[2].frame == coldDue+540 &&
            coldWraps[3].frame == coldDue+775 && sampleAt(ppq+initialTail+4*lapTicks) == coldDue+1025,
            "the tempo burst changes only the interior Beats head inside the four-wrap buffer");

    struct Gate {
        std::atomic<bool> held{false}, resume{false};
    } gate;
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&gate,
        .beforePageClaim=[](void* raw,std::int64_t,std::int64_t page) noexcept {
            auto& state = *static_cast<Gate*>(raw);
            if (page != coldPage || state.resume.load(std::memory_order_acquire)) return;
            state.held.store(true,std::memory_order_release);
            while (!state.resume.load(std::memory_order_acquire)) std::this_thread::yield();
        }};
    const auto prepare = [&] {
        const auto model = rows::readModel(*fixture.store);
        const auto project = readClipProject(*fixture.store,model,true);
        std::vector<std::string> problems;
        auto bank = prepareStoredLaunchProject(*project,clock,rate,2,framesPerBlock,incarnation,
                                               problems,kSessionResidentPcmBudget,120);
        require(bank && problems.empty(),"prepare the repeated Beats Loop");
        return bank;
    };
    const auto bank = prepare();
    fixture.store->db().exec("UPDATE clip_launch SET ram_mode=1 WHERE clip_id=106");
    const auto referenceBank = prepare();
    const auto* target = bank->clip(targetId);
    const auto* reference = referenceBank->clip(targetId);
    require(target && target->warpPageReader() && !target->warpPageReader()->wholeSourceFitsPageCache() &&
            reference && reference->followsTempo() && !reference->usesPages(),
            "compare the long paged Beats source to resident Beats");
    auto& pages = *target->warpPageReader();
    struct ResumeOnExit {
        Gate& gate;
        ~ResumeOnExit() { gate.resume.store(true,std::memory_order_release); }
    } resume{gate};
    ClipPlayback::setWarpRequestSnapshotProbeForTest(pages,&probe);

    LaunchAudioRuntime runtime(bank,{1},framesPerBlock);
    LaunchAudioDriver driver(1);
    Transport transport;
    transport.play();
    struct Output {
        std::array<float,framesPerBlock> left{}, right{};
        std::array<LaunchTransition,4> edges{};
        std::size_t count = 0;
    } output;
    const auto render = [&] {
        LaunchBlock block;
        block.frames = framesPerBlock;
        for (const auto due : {coldDue,warmDue}) {
            if (transport.position() < due && due-transport.position() < block.frames)
                block.frames = static_cast<std::int32_t>(due-transport.position());
        }
        block.global = LaunchQuantization::Quarter;
        block.clock = &clock;
        block.tickAtSample = [](const void* state,std::int64_t sample) noexcept {
            return static_cast<const TempoMap*>(state)->secondsToTicks(static_cast<double>(sample) / rate);
        };
        block.sampleAtTick = [](const void* state,std::int64_t tick) noexcept -> std::int64_t {
            return std::llround(static_cast<const TempoMap*>(state)->ticksToSeconds(tick)*rate);
        };
        float* channels[]{output.left.data(),output.right.data()};
        NodeIo io;
        io.out = channels;
        io.channels = 2;
        io.frames = block.frames;
        io.sampleRate = rate;
        {
            const audio::CallbackScope scope;
            runtime.begin(driver,block,transport,transport.position(),&output,
                [](void* data,const LaunchTransition& edge,std::int64_t) noexcept {
                    auto& current = *static_cast<Output*>(data);
                    if (current.count < current.edges.size()) current.edges[current.count++] = edge;
                });
            runtime.overlay(1,io);
            runtime.finish(driver);
        }
        transport.advance(block.frames);
    };
    const auto post = [&](std::int64_t sceneId,std::int64_t clipId) {
        const std::array requests{LaunchRequest{LaunchRequestKind::SlotPress,1,sceneId,clipId,incarnation}};
        require(driver.post(requests),"queue a manual Beats Legato press");
    };
    const auto wait = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    const auto ready = [&](LaunchWarpPosition position,std::int32_t frames,
                          std::span<const LaunchWarpPosition> wraps = {}) {
        const audio::CallbackScope scope;
        if (!target->reserveWarpCue(position,frames,wraps)) return false;
        pages.releaseCue();
        return true;
    };

    post(10,101);
    render();
    require(output.count == 1 && output.edges[0].newClip == 101,"the outgoing run starts normally");
    post(targetScene,targetId);
    render();
    require(wait([&] { return gate.held.load(std::memory_order_acquire); }),
            "the worker asks for the raw page touched only by the interior Beats head");
    require(ready({coldDue,ppq,cueTick},48) && ready(coldWraps[0],250),
            "the initial cue and first complete lap are warm with the interior page still held");
    while (transport.position() <= coldDue) render();
    require(output.count == 1 && pages.underrunSamples() == 0 &&
            std::ranges::all_of(output.left,[](const float sample) { return std::abs(sample-.5f) < .0005f; }),
            "the missing interior lap keeps the entire cold callback on the old run");
    gate.resume.store(true,std::memory_order_release);

    post(targetScene,targetId);
    render();
    const LaunchWarpPosition warmCue{warmDue,2*ppq,warmSourceTick};
    require(wait([&] { return ready(warmCue,framesPerBlock,warmWraps); }),
            "the worker fills the union of all projected Beats lap windows");
    while (transport.position() <= warmDue) render();
    require(output.count == 2 && output.edges[1].newClip == targetId && output.edges[1].sample == warmDue &&
            output.edges[1].sourceTick == warmSourceTick && output.edges[1].offset == 0,
            "the warmed cue commits at the exact grid sample and saved Legato phase");

    std::array<float,framesPerBlock> expectedLeft{}, expectedRight{};
    float* channels[]{expectedLeft.data(),expectedRight.data()};
    const AudioIo expected{channels,nullptr,2,0,framesPerBlock,0};
    auto position = warmCue;
    const auto referenceThrough = [&](std::int64_t end) {
        const auto from = static_cast<std::int32_t>(position.frame-warmDue);
        const auto count = static_cast<std::int32_t>(end-position.frame);
        renderLaunchAudio(expected,from,count,reference,0,1.0f,-1,position);
    };
    for (const auto wrap : warmWraps) {
        referenceThrough(wrap.frame);
        position = wrap;
    }
    referenceThrough(warmDue+framesPerBlock);
    require(output.left == expectedLeft && output.right == expectedRight && output.left[540] > .1f &&
            pages.underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
            "all 1024 stereo samples, including the fast interior head, match resident Beats");
    std::printf("PASS -- Beats Legato leases four exact wraps, including the tempo-burst interior head\n");
}

enum class NativeLegatoGesture {
    Immediate, HeldImmediate, HeldQuantized, HeldQuantizedAfterWrap, HeldDeferred, HeldImmediateDeferred,
    HeldTwoGridResets, HeldThreeGridResets, HeldFourGridResets, HeldFiveGridResets, HeldSixGridResets,
    HeldOneEndReset, HeldTwoEndResets, HeldThreeEndResets, HeldFourEndResets, HeldFiveEndResets, HeldSixEndResets,
    HeldOneLoopEndReset, HeldSixLoopEndResets, HeldFiveGridLoopResets, HeldSixGridLoopResets, HeldTwoGridLoopResetsAfterWrap, HeldThreeGridLoopResetsAfterWrap, HeldFourGridLoopResetsAfterWrap,
    HeldFiveGridLoopResetsAfterWrap, HeldSixGridLoopResetsAfterWrap,
    HeldFiveGridLoopResetsAfterTwoWraps, HeldSixGridLoopResetsAfterTwoWraps,
    HeldFiveGridLoopResetsAfterFourWraps, HeldSixGridLoopResetsAfterSixWraps,
    HeldSixGridResetsAtLoopEnd, HeldSixGridResetsFromLoopEnd,
    HeldSixGridResetsTiedAfterOneWrap, HeldSixGridResetsTiedAfterFourWraps,
    HeldSixGridOneShotEndResets, HeldSixGridOneShotRestartsAfterEnd, HeldSixGridOneShotInitialGap,
    HeldOneGridOneShotInitialGap, HeldSixGridOneShotInitialGapThenEndTies,
    HeldSixFadedGridOneShotInitialGapThenEndTies, HeldSixFadedGridOneShotInitialGapWithSpill,
    HeldSixFadedGridOneShotInitialGapBeforeSavedEnd, HeldSixFadedGridOneShotBeforeSavedEndWithSpill,
    HeldFiveFadedGridOneShotBeforeSavedEnd, HeldFiveFadedGridOneShotBeforeSavedEndWithSpill,
    HeldSixFadedGridOneShotRestartsAfterEnd, HeldSixFadedGridOneShotGapsWithOverlap, HeldSixFadedGridOneShotGapsWithSpill,
    HeldOneFadedGridOneShotRestartsAfterEnd, HeldOneFadedGridOneShotGapsWithSpill,
    HeldTwoFadedGridOneShotRestartsAfterEnd, HeldThreeFadedGridOneShotRestartsAfterEnd, HeldFourFadedGridOneShotRestartsAfterEnd,
    HeldTwoGridOneShotInitialGap, HeldThreeGridOneShotInitialGap, HeldFourGridOneShotInitialGap,
    HeldOneGridOneShotRestartsAfterEnd, HeldTwoGridOneShotRestartsAfterEnd,
    HeldThreeGridOneShotRestartsAfterEnd, HeldFourGridOneShotRestartsAfterEnd,
    HeldOneGridOneShotInitialGapThenEndTies, HeldTwoGridOneShotInitialGapThenEndTies,
    HeldThreeGridOneShotInitialGapThenEndTies, HeldFourGridOneShotInitialGapThenEndTies,
    HeldSixFadedGridOneShotEndResets, HeldSixFadedGridOneShotEndResetsAcrossCut,
    HeldSixFadedGridOneShotEndResetsWithPriorTail, HeldSixFadedGridOneShotEndResetsWithPairedBank,
    HeldSixFadedEndResets, HeldSixFadedLoopEndResets, HeldSixFadedLoopResetsAcrossCut, HeldSixFadedLoopResetsWithPriorFade, HeldOneFadedLoopResetAcrossCut
};

enum class CarriedFadePeer { None, Stop, SavedFade, LiveFade, PriorTail };

void injectedBankCarryCapacity() {
    LaunchSlot peer;
    peer.track = 2;
    peer.scene = 1;
    peer.clip = 1;
    peer.endTick = 1;
    peer.fade = true;
    const auto bank = std::make_shared<const LaunchAudioProject>(1,120.0,std::vector<std::int64_t>{1,2},
        std::vector{peer},std::vector<std::int64_t>{peer.scene},
        std::vector{LaunchAudioClip::fromSamples(peer.clip,48000,2,{.25f,-.125f})});
    LaunchAudioDriver driver(2);
    const LaunchAudioRuntime single(bank,{1},1), pair(bank,{1,2},1);
    require(LaunchAudioCarryTestAccess::firstTrackHasCarryCapacity(single,driver) &&
            !LaunchAudioCarryTestAccess::firstTrackHasCarryCapacity(pair,driver),
            "only the sole-track capacity rule applies to an injected bank");
    std::puts("PASS -- two-track carried Fade requires a stored bank");
}

enum class ExplicitEndStop {
    None, AfterWarmBody, WideOnlyBody, SplitStop, BeforeEnd, ColdLastRead, NonUnitGain, StopAll, StreamGap, ChangedRun,
    SettledHalf, SettledFiveEighthsWide, PendingGain, PendingGainResident, SplitBody, ActiveLaunchFade
};

struct NativeContinuation {
    std::span<const std::int32_t> blocks{};
    bool coldSavedBody = false;
    ExplicitEndStop explicitEndStop = ExplicitEndStop::None;
};

void nativeManualLegato(std::string_view mode, NativeLegatoGesture gesture = NativeLegatoGesture::Immediate,
                        bool cropAtLoopEnd = false, CarriedFadePeer peer = CarriedFadePeer::None,
                        std::int32_t nativeSpillFrames = 1,
                        NativeContinuation nativeContinuation = {}) {
    const bool repeat = gesture != NativeLegatoGesture::Immediate;
    const bool afterWrap = gesture == NativeLegatoGesture::HeldQuantizedAfterWrap;
    const bool deferred = gesture == NativeLegatoGesture::HeldDeferred;
    const bool immediateDeferred = gesture == NativeLegatoGesture::HeldImmediateDeferred;
    const bool laterRepeat = deferred || immediateDeferred;
    const auto gridCarriesFade = gesture == NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut;
    const auto gridCarryPriorTail = gesture == NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsWithPriorTail;
    const auto gridCarryPairedBank = gesture == NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsWithPairedBank;
    const auto gridFadeSpills = gridCarriesFade || gridCarryPriorTail || gridCarryPairedBank;
    const auto nativeEndpointMode = mode == "beats" || mode == "texture";
    const auto nativeLongCarry = nativeEndpointMode && nativeSpillFrames > 1 && nativeSpillFrames < 192;
    const auto coldSavedBody = nativeContinuation.coldSavedBody;
    const auto endStop = nativeContinuation.explicitEndStop;
    const auto activeRampStop = endStop == ExplicitEndStop::ActiveLaunchFade;
    const auto pendingGain = endStop == ExplicitEndStop::PendingGain || endStop == ExplicitEndStop::PendingGainResident;
    const auto residentPendingGain = endStop == ExplicitEndStop::PendingGainResident;
    const auto splitBody = endStop == ExplicitEndStop::SplitBody;
    const auto settledWide = endStop == ExplicitEndStop::SettledFiveEighthsWide;
    const auto settledGain = endStop == ExplicitEndStop::SettledHalf || settledWide || pendingGain || splitBody;
    const auto nativeEndpointCarry = nativeEndpointMode && gridCarriesFade && peer == CarriedFadePeer::None &&
        (nativeSpillFrames == 1 || nativeLongCarry);
    const auto beatsCarried = mode == "beats" && nativeEndpointCarry;
    const auto textureCarried = mode == "texture" && nativeEndpointCarry;
    const auto otherNativeFadeSpill = nativeEndpointMode && gridCarriesFade && !nativeEndpointCarry;
    const auto priorFade = gridCarryPriorTail || gesture == NativeLegatoGesture::HeldSixFadedLoopResetsWithPriorFade;
    const auto singleCarriedFade = gesture == NativeLegatoGesture::HeldOneFadedLoopResetAcrossCut;
    const auto crossTail = (gridCarriesFade && !otherNativeFadeSpill) || singleCarriedFade || (priorFade && !gridCarryPriorTail) ||
        gesture == NativeLegatoGesture::HeldSixFadedLoopResetsAcrossCut;
    const bool twoTracks = peer != CarriedFadePeer::None;
    const bool peerStop = peer == CarriedFadePeer::Stop;
    const bool oldPeerBank = peer == CarriedFadePeer::LiveFade || peer == CarriedFadePeer::PriorTail;
    constexpr std::int64_t peerTrack = 2, peerClip = 107, peerScene = 60;
    constexpr float peerLeft = .25f, peerRight = -.125f;
    const auto fadedLoopRepeat = (crossTail && !gridCarriesFade) || gesture == NativeLegatoGesture::HeldSixFadedLoopEndResets;
    const auto endLoopHold = fadedLoopRepeat || gesture == NativeLegatoGesture::HeldOneLoopEndReset ||
        gesture == NativeLegatoGesture::HeldSixLoopEndResets;
    const auto twoOrdinaryWraps = gesture == NativeLegatoGesture::HeldFiveGridLoopResetsAfterTwoWraps ||
        gesture == NativeLegatoGesture::HeldSixGridLoopResetsAfterTwoWraps;
    const auto firstGridTiesAfterOneWrap = gesture == NativeLegatoGesture::HeldSixGridResetsTiedAfterOneWrap;
    const auto firstGridTiesAfterFourWraps = gesture == NativeLegatoGesture::HeldSixGridResetsTiedAfterFourWraps;
    const auto firstGridAtOrdinaryEnd = firstGridTiesAfterOneWrap || firstGridTiesAfterFourWraps;
    const auto gridAtLoopEnd = firstGridTiesAfterFourWraps || gesture == NativeLegatoGesture::HeldSixGridResetsAtLoopEnd;
    const auto inheritedGridAtLoopEnd = gesture == NativeLegatoGesture::HeldSixGridResetsFromLoopEnd;
    const auto midBodyFadeSpill = gesture == NativeLegatoGesture::HeldFiveFadedGridOneShotBeforeSavedEndWithSpill;
    const auto midBodyFadeWithoutGap = midBodyFadeSpill ||
        gesture == NativeLegatoGesture::HeldFiveFadedGridOneShotBeforeSavedEnd;
    const auto midBodyFade = midBodyFadeWithoutGap ||
        gesture == NativeLegatoGesture::HeldSixFadedGridOneShotInitialGapBeforeSavedEnd ||
        gesture == NativeLegatoGesture::HeldSixFadedGridOneShotBeforeSavedEndWithSpill;
    const auto fadedGapSpill = gesture == NativeLegatoGesture::HeldSixFadedGridOneShotInitialGapWithSpill ||
        gesture == NativeLegatoGesture::HeldSixFadedGridOneShotBeforeSavedEndWithSpill;
    const auto fadedInitialGap = (midBodyFade && !midBodyFadeWithoutGap) || fadedGapSpill ||
        gesture == NativeLegatoGesture::HeldSixFadedGridOneShotInitialGapThenEndTies;
    const auto fadedBodyGapOverlap = gesture == NativeLegatoGesture::HeldSixFadedGridOneShotGapsWithOverlap;
    const auto singleFadedBodyGap = gesture == NativeLegatoGesture::HeldOneFadedGridOneShotRestartsAfterEnd ||
        gesture == NativeLegatoGesture::HeldOneFadedGridOneShotGapsWithSpill;
    const auto fadedBodyGapSpill = gesture == NativeLegatoGesture::HeldSixFadedGridOneShotGapsWithSpill ||
        gesture == NativeLegatoGesture::HeldOneFadedGridOneShotGapsWithSpill;
    const auto shortFadedGapBurst = gesture >= NativeLegatoGesture::HeldTwoFadedGridOneShotRestartsAfterEnd &&
        gesture <= NativeLegatoGesture::HeldFourFadedGridOneShotRestartsAfterEnd;
    const auto fadedBodyGaps = singleFadedBodyGap || shortFadedGapBurst || fadedBodyGapOverlap || fadedBodyGapSpill ||
        gesture == NativeLegatoGesture::HeldSixFadedGridOneShotRestartsAfterEnd;
    const auto fadedGridAtOneShotEnd = gridFadeSpills || fadedInitialGap || midBodyFadeWithoutGap || fadedBodyGaps ||
        gesture == NativeLegatoGesture::HeldSixFadedGridOneShotEndResets;
    const auto beatsScheduledFade = fadedGridAtOneShotEnd && mode == "beats";
    const auto textureScheduledFade = fadedGridAtOneShotEnd && mode == "texture";
    const auto shortSilentGapBurst = gesture >= NativeLegatoGesture::HeldOneGridOneShotRestartsAfterEnd &&
        gesture <= NativeLegatoGesture::HeldFourGridOneShotRestartsAfterEnd;
    const auto gridAfterOneShotEnd = shortSilentGapBurst || fadedBodyGaps ||
        gesture == NativeLegatoGesture::HeldSixGridOneShotRestartsAfterEnd;
    const auto singleGridGap = gesture == NativeLegatoGesture::HeldOneGridOneShotInitialGap;
    const auto shortGapEndTie = gesture >= NativeLegatoGesture::HeldOneGridOneShotInitialGapThenEndTies &&
        gesture <= NativeLegatoGesture::HeldFourGridOneShotInitialGapThenEndTies;
    const auto firstGapEndTie = shortGapEndTie || (fadedInitialGap && !midBodyFade) ||
        gesture == NativeLegatoGesture::HeldSixGridOneShotInitialGapThenEndTies;
    const auto shortGapBurst = gesture >= NativeLegatoGesture::HeldTwoGridOneShotInitialGap &&
        gesture <= NativeLegatoGesture::HeldFourGridOneShotInitialGap;
    const auto firstGapOnly = singleGridGap || firstGapEndTie || shortGapBurst || (midBodyFade && !midBodyFadeWithoutGap) ||
        gesture == NativeLegatoGesture::HeldSixGridOneShotInitialGap;
    const auto croppedGridOneShot = gridAfterOneShotEnd || firstGapOnly || fadedGridAtOneShotEnd ||
        gesture == NativeLegatoGesture::HeldSixGridOneShotEndResets;
    const auto checkedGridWindow = gridAtLoopEnd || inheritedGridAtLoopEnd || firstGridAtOrdinaryEnd || croppedGridOneShot;
    const auto manyOrdinaryWraps = gridAtLoopEnd || gesture == NativeLegatoGesture::HeldFiveGridLoopResetsAfterFourWraps ||
        gesture == NativeLegatoGesture::HeldSixGridLoopResetsAfterSixWraps;
    const auto gridLoopAfterWrap = firstGridAtOrdinaryEnd || twoOrdinaryWraps || manyOrdinaryWraps ||
        (gesture >= NativeLegatoGesture::HeldTwoGridLoopResetsAfterWrap &&
         gesture <= NativeLegatoGesture::HeldSixGridLoopResetsAfterWrap);
    const auto initialWrapCount = firstGridTiesAfterFourWraps ? 4u : gridAtLoopEnd ? 5u : manyOrdinaryWraps ?
        (gesture == NativeLegatoGesture::HeldFiveGridLoopResetsAfterFourWraps ? 4u : 6u) :
        twoOrdinaryWraps ? 2u : gridLoopAfterWrap ? 1u : 0u;
    const auto gridLoopHold = inheritedGridAtLoopEnd || gridLoopAfterWrap ||
        gesture == NativeLegatoGesture::HeldFiveGridLoopResets ||
        gesture == NativeLegatoGesture::HeldSixGridLoopResets;
    const auto loopHold = endLoopHold || gridLoopHold;
    const auto fadedEndRepeat = fadedGridAtOneShotEnd || fadedLoopRepeat || gesture == NativeLegatoGesture::HeldSixFadedEndResets;
    const auto endDriven = (fadedEndRepeat && !fadedGridAtOneShotEnd) || endLoopHold ||
        (gesture >= NativeLegatoGesture::HeldOneEndReset && gesture <= NativeLegatoGesture::HeldSixEndResets);
    const auto singleEnd = gesture == NativeLegatoGesture::HeldOneEndReset || gesture == NativeLegatoGesture::HeldOneLoopEndReset;
    const auto gridBurst = gesture >= NativeLegatoGesture::HeldTwoGridResets && gesture <= NativeLegatoGesture::HeldSixGridResets;
    const auto expectedResets = midBodyFadeWithoutGap ? 5u : singleGridGap || singleFadedBodyGap ? 1u : shortFadedGapBurst
        ? static_cast<unsigned>(gesture)-static_cast<unsigned>(NativeLegatoGesture::HeldTwoFadedGridOneShotRestartsAfterEnd)+2 :
        shortGapBurst
        ? static_cast<unsigned>(gesture)-static_cast<unsigned>(NativeLegatoGesture::HeldTwoGridOneShotInitialGap)+2 :
        shortSilentGapBurst
        ? static_cast<unsigned>(gesture)-static_cast<unsigned>(NativeLegatoGesture::HeldOneGridOneShotRestartsAfterEnd)+1 :
        shortGapEndTie
        ? static_cast<unsigned>(gesture)-static_cast<unsigned>(NativeLegatoGesture::HeldOneGridOneShotInitialGapThenEndTies)+1 :
        firstGridAtOrdinaryEnd || croppedGridOneShot ? 6u :
        singleCarriedFade ? 1u :
        fadedEndRepeat ? 6u : manyOrdinaryWraps ? (initialWrapCount == 4 ? 5u : 6u) : twoOrdinaryWraps ?
        (gesture == NativeLegatoGesture::HeldFiveGridLoopResetsAfterTwoWraps ? 5u : 6u) : gridLoopAfterWrap
        ? static_cast<unsigned>(gesture)-static_cast<unsigned>(NativeLegatoGesture::HeldTwoGridLoopResetsAfterWrap)+2
        : gridLoopHold ? (gesture == NativeLegatoGesture::HeldFiveGridLoopResets ? 5u : 6u) :
        endLoopHold ? (singleEnd ? 1u : 6u) : endDriven
        ? static_cast<unsigned>(gesture)-static_cast<unsigned>(NativeLegatoGesture::HeldOneEndReset)+1
        : gridBurst ? static_cast<unsigned>(gesture)-static_cast<unsigned>(NativeLegatoGesture::HeldTwoGridResets)+2 : 0u;
    const auto shortAfterWrap = gridLoopAfterWrap && expectedResets <= kMaximumLaunchWarpCueWraps;
    const auto exactRepeatWindow = firstGapOnly || gridAfterOneShotEnd || endDriven || gridLoopAfterWrap ||
        expectedResets > kMaximumLaunchWarpCueWraps;
    const auto nonloopRapid = exactRepeatWindow && !loopHold;
    const bool quantized = gesture == NativeLegatoGesture::HeldQuantized || afterWrap || deferred ||
        (expectedResets != 0 && !endDriven);
    constexpr std::int32_t maxFrames = 4096;
    const auto framesPerBlock = nativeEndpointMode && (gridCarriesFade || gridCarryPriorTail) ? 3792-nativeSpillFrames :
        gridFadeSpills || fadedGapSpill || midBodyFadeSpill ? 3791 : fadedBodyGapSpill ? (singleFadedBodyGap ? 3491 : 4091) :
        beatsScheduledFade || textureScheduledFade ? 3792 : priorFade ? 3656 :
        crossTail ? 3736 : quantized || endDriven ? maxFrames : blockSize;
    constexpr std::uint32_t rate = 48'000;
    const auto fadeLength = static_cast<std::int32_t>(launchFadeFrames(rate));
    constexpr std::int64_t targetId = 106, targetScene = 60;
    constexpr std::uint64_t incarnation = 91;
    constexpr auto ppq = textproj::kPPQ;
    const std::int64_t framesPerBeat = priorFade ? 4800 : endDriven ? 5760 : expectedResets == 6 ? 4800 : expectedResets == 5 ? 5760 :
        expectedResets == 4 ? 7200 : expectedResets == 3 ? 9000 : expectedResets == 2 ? 12000 : 24000;
    const auto endPeriod = midBodyFadeWithoutGap ? 1000 : singleGridGap ? 4000 : firstGapEndTie ? static_cast<std::int32_t>(framesPerBeat/8) :
        shortGapBurst ? static_cast<std::int32_t>(framesPerBeat/6) :
        firstGapOnly ? 800 : fadedBodyGapOverlap ? 410 : fadedBodyGaps ? 300 :
        shortSilentGapBurst ? 400 : gridAfterOneShotEnd ? 420 :
        gridAtLoopEnd || croppedGridOneShot ? 600 : inheritedGridAtLoopEnd ? 2995 :
        firstGridTiesAfterOneWrap ? 2420 :
        singleCarriedFade ? 3860 : priorFade ? 600 :
        twoOrdinaryWraps || manyOrdinaryWraps ? (expectedResets == 5 ? 2920 : 2420) :
        gridLoopAfterWrap ? std::array{3500,2800,2300,3200,2600}[expectedResets-2] : gridLoopHold ? 3800 : endDriven ? std::array{5000,2100,1500,1100,900,720}[expectedResets-1] : 0;
    const auto bpm = rate * 60.0 / static_cast<double>(framesPerBeat);
    const auto ticksForFrames = [framesPerBeat](std::int64_t frames) {
        return (frames * ppq + framesPerBeat / 2) / framesPerBeat;
    };
    const auto start = ticksForFrames(2'000);
    const auto loopEnd = (endDriven || gridLoopHold || croppedGridOneShot) ? start+ticksForFrames(endPeriod) :
        nonloopRapid ? start+7*ppq :
        ticksForFrames(deferred ? 51'000 : immediateDeferred ? 15'000 : afterWrap ? 16'000 : quantized ? 17'000 : 14'000);
    const auto ordinaryLap = gridAtLoopEnd ? 125 : firstGridTiesAfterOneWrap ? 400 :
        manyOrdinaryWraps ? (initialWrapCount == 4 ? 220 : 110) :
        (expectedResets == 5 ? 400 : 300);
    const auto ordinaryBeginFrames = firstGridAtOrdinaryEnd || twoOrdinaryWraps || manyOrdinaryWraps ? endPeriod-ordinaryLap :
        shortAfterWrap ? framesPerBeat/8+400 : 1200;
    const auto loopBegin = loopHold ? start+ticksForFrames(gridLoopAfterWrap ? ordinaryBeginFrames : gridLoopHold ? 1800 : endPeriod/2) :
        repeat ? ticksForFrames(deferred ? 10'000 : immediateDeferred ? 4'000 : afterWrap ? 14'500 : quantized ? 15'000 : 10'000)
               : start;
    constexpr std::int64_t cueAge = 11'952;
    const std::int32_t restartOffset = singleCarriedFade ? framesPerBlock-96 :
        priorFade && !gridCarryPriorTail ? endPeriod-40 : endDriven ? 40 :
        expectedResets != 0 ? static_cast<std::int32_t>(framesPerBeat/8) :
        deferred ? 6000 : immediateDeferred ? 1048 : quantized ? 3000 : 48;
    const auto repeatPeriod = endDriven ? endPeriod : restartOffset;
    constexpr std::int64_t coldPage = 1;
    const std::int64_t startPage = cropAtLoopEnd || fadedEndRepeat ? 20 : endDriven || (gridLoopHold && !gridLoopAfterWrap) ? 1 : 0;
    const std::int64_t loopBeginPage = cropAtLoopEnd ? 23 : 2;
    Fixture fixture;
    {
        const std::uint32_t frames = repeat ? 431'000 : 192'000;
        const std::uint16_t channels = afterWrap || immediateDeferred || expectedResets != 0 ? 2 : 1;
        std::vector<float> waveform(static_cast<std::size_t>(frames)*channels);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            const auto at = static_cast<float>(frame) / 20'000.f;
            waveform[frame*channels] = .1f + .3f*at;
            if (channels == 2) waveform[frame*channels+1] = -.2f + (fadedEndRepeat || croppedGridOneShot ? -.1f : .1f)*at;
        }
        audio::WavWriter wave(fixture.directory.path() / "immediate-native.wav",rate,channels,audio::WavFormat::Float32);
        wave.write(waveform.data(),frames);
        wave.close();
        std::vector<WarpMarker> geometry{{0,0}};
        if (singleGridGap) {
            geometry.push_back({150'000,ticksForFrames(1000)});
            geometry.push_back({160'000,ticksForFrames(1600)});
            geometry.push_back({164'340,start});
            geometry.push_back({170'000,start+ticksForFrames(600)});
            geometry.push_back({180'000,start+ticksForFrames(1096)});
            geometry.push_back({196'000,start+ticksForFrames(1400)});
            geometry.push_back({201'000,start+ticksForFrames(2100)});
            geometry.push_back({207'700,start+ticksForFrames(3250)});
            geometry.push_back({210'000,loopEnd});
            geometry.push_back({230'000,loopEnd+ticksForFrames(1800)});
        } else if (midBodyFade) {
            // The body and inherited suffix leave page 21 to the actual
            // outgoing Fade after each subdivision in the saved body.
            geometry.push_back({150'000,ticksForFrames(1000)});
            geometry.push_back({160'000,ticksForFrames(1600)});
            geometry.push_back({164'340,start});
            geometry.push_back({169'500,start+ticksForFrames(midBodyFadeWithoutGap ? 820 : 625)});
            geometry.push_back({183'650,start+ticksForFrames(midBodyFadeWithoutGap ? 940 : 760)});
            geometry.push_back({184'800,loopEnd});
            geometry.push_back({195'000,loopEnd+ticksForFrames(1800)});
        } else if (firstGapEndTie || shortGapBurst) {
            geometry.push_back({150'000,ticksForFrames(1000)});
            geometry.push_back({160'000,ticksForFrames(1600)});
            geometry.push_back({164'340,start});
            geometry.push_back({168'340,start+ticksForFrames(200)});
            geometry.push_back({176'000,start+ticksForFrames(350)});
            geometry.push_back({185'490,start+ticksForFrames(445)});
            geometry.push_back({185'490+2*(endPeriod-445),loopEnd});
            geometry.push_back({195'000,loopEnd+ticksForFrames(1800)});
        } else if (firstGapOnly) {
            geometry.push_back({150'000,ticksForFrames(1000)});
            geometry.push_back({160'000,ticksForFrames(1600)});
            geometry.push_back({164'340,start});
            geometry.push_back({170'000,start+ticksForFrames(200)});
            geometry.push_back({182'000,start+ticksForFrames(600)});
            geometry.push_back({184'500,start+ticksForFrames(650)});
            geometry.push_back({188'000,loopEnd});
            geometry.push_back({195'000,loopEnd+ticksForFrames(1800)});
        } else if (textureScheduledFade) {
            // The last sample uses the grain centered at 3,900. The
            // saved attack does not reach that grain's separate raw page.
            geometry.push_back({145'000,ticksForFrames(350)});
            geometry.push_back({149'000,ticksForFrames(780)});
            geometry.push_back({160'500,ticksForFrames(1000)});
            geometry.push_back({168'000,start});
            geometry.push_back({174'000,loopEnd});
            geometry.push_back({176'000,ticksForFrames(3600)});
            geometry.push_back({184'624,ticksForFrames(3900)});
            geometry.push_back({185'100,ticksForFrames(4280)});
        } else if (fadedEndRepeat || croppedGridOneShot) {
            geometry.push_back({150'000,ticksForFrames(1000)});
            geometry.push_back({160'000,ticksForFrames(1600)});
            geometry.push_back({164'340,start});
            geometry.push_back({174'300,loopEnd-ticksForFrames(100)});
            geometry.push_back({174'500,loopEnd});
            geometry.push_back({178'100,loopEnd+ticksForFrames(1800)});
        } else if (cropAtLoopEnd) {
            // An earlier valid source phase can evict the launch pages
            // without extending the private reader past its saved End.
            geometry.push_back({150'000,ticksForFrames(1000)});
            geometry.push_back({160'000,ticksForFrames(1600)});
            geometry.push_back({164'340,start});
            geometry.push_back({165'640,start+ticksForFrames(gridAtLoopEnd ? 250 : 780)});
            const auto rawLoopBegin = gridAtLoopEnd ? 184'400 : 196'316;
            geometry.push_back({rawLoopBegin,loopBegin});
            geometry.push_back({rawLoopBegin+1700,loopBegin+ticksForFrames(50)});
            geometry.push_back({rawLoopBegin+1700+2*(ordinaryLap-50),loopEnd});
            geometry.push_back({211'000,loopEnd+ticksForFrames(1800)});
        } else if (manyOrdinaryWraps) {
            geometry.push_back({4200,start});
            geometry.push_back({5500,start+ticksForFrames(780)});
            geometry.push_back({24'300,loopBegin});
            geometry.push_back({26'000,loopBegin+ticksForFrames(50)});
            geometry.push_back({26'000+2*(ordinaryLap-50),loopEnd});
            geometry.push_back({39'000,loopEnd+ticksForFrames(1800)});
        } else if (twoOrdinaryWraps) {
            geometry.push_back({4200,start});
            geometry.push_back({5500,start+ticksForFrames(780)});
            geometry.push_back({23'300,loopBegin});
            geometry.push_back({28'480,loopEnd});
            geometry.push_back({39'000,loopEnd+ticksForFrames(2000)});
        } else if (gridLoopAfterWrap) {
            // Put initial PCM, ordinary Loop Begin, and saved Start on disjoint raw pages.
            geometry.push_back({4200,start});
            geometry.push_back({5500,start+ticksForFrames(780)});
            if (shortAfterWrap) geometry.push_back({7100,start+ticksForFrames(repeatPeriod)});
            geometry.push_back({18'000,loopBegin});
            // Keep the cold probe's inherited interval off the Loop Begin page.
            const auto inheritedMarker = framesPerBeat/4-75;
            const auto headFrames = shortAfterWrap ? (inheritedMarker-ordinaryBeginFrames)/2 : 550;
            const auto inheritedFrames = shortAfterWrap ? endPeriod-inheritedMarker : 720;
            geometry.push_back({19'100,loopBegin+ticksForFrames(headFrames)});
            geometry.push_back({25'600,loopEnd-ticksForFrames(inheritedFrames)});
            geometry.push_back({28'480,loopEnd});
            geometry.push_back({39'000,loopEnd+ticksForFrames(2000)});
        } else if (endDriven || gridLoopHold) {
            geometry.push_back({16'300,start});
            const auto rawEnd = 16'300+4*endPeriod;
            geometry.push_back({rawEnd,loopEnd});
            if (singleEnd) {
                geometry.push_back({rawEnd+4,loopEnd+ticksForFrames(1)});
                geometry.push_back({rawEnd+4+20*499,loopEnd+ticksForFrames(500)});
            }
        }
        if (repeat && !cropAtLoopEnd && !fadedEndRepeat && !croppedGridOneShot) {
            // A dense span away from both phases lets the existing worker
            // displace the initially warmed saved Start without test-only eviction.
            for (std::int64_t frame = 60'000; frame <= 61'000; frame += 20)
                geometry.push_back({60'000 + 240*(frame-60'000),ticksForFrames(frame)});
        }
        geometry.push_back({frames,endDriven || expectedResets > 2 ? ticksForFrames(96'000) : 8*ppq});
        const auto markers = audio::writeWarpMap(geometry,frames);
        require(static_cast<bool>(markers),"encode the immediate native Warp map");
        auto& db = fixture.store->db();
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(60,9,'Immediate Native Legato'),(61,10,'Tempo cue');"
                "UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=61;"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(6,'immediate-native','immediate-native.wav','wav');"
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(106,1,'audio',0,40360320);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,60,106);"
                "INSERT INTO clip_launch(clip_id,legato,ram_mode) VALUES(106,1,0)");
        if (twoTracks) {
            fixture.write("peer.wav",rate,24'000,peerLeft,peerRight);
            db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Independent track',2);"
                    "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(7,'peer','peer.wav','wav',48000,2,24000);"
                    "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
                    "(107,2,'audio',0,46126080),(108,2,'audio',0,46126080);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(107,7,24000),(108,7,24000);"
                    "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(2,60,107),(2,20,108);"
                    "INSERT INTO clip_launch(clip_id,clip_fade,ram_mode) VALUES(107,0,1),(108,0,1);"
                    "UPDATE clip_launch SET launch_quant=1 WHERE clip_id=106;");
            if (peer == CarriedFadePeer::SavedFade)
                db.exec("UPDATE clip_launch SET clip_fade=1 WHERE clip_id=108");
            if (peer == CarriedFadePeer::PriorTail)
                db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=107");
        }
        if (priorFade) {
            db.exec("INSERT INTO scenes(id,ord,name) VALUES(62,11,'Unrelated Fade');"
                    "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(103,1,'audio',0,46126080);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,channel_mode) VALUES(103,1,176400,1);"
                    "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,62,103);"
                    "INSERT INTO clip_launch(clip_id,clip_fade,ram_mode) VALUES(103,1,1)");
        }
        if (gridCarryPriorTail) {
            SQLite::Statement dryLoop(db,
                "UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=4000000000,"
                "loop_enabled=1,loop_start_ticks=0,loop_len_ticks=? WHERE id=101");
            dryLoop.bind(1,ticksForFrames(40));
            dryLoop.exec();
            db.exec("INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns)"
                    "VALUES(101,0,4000000000,0,833333)");
        }
        if (settledGain || activeRampStop) db.exec("UPDATE clips SET gain_db=-3.25 WHERE id=106");
        if (repeat) db.exec("UPDATE clip_launch SET launch_mode=3 WHERE clip_id=106");
        if (expectedResets != 0) {
            SQLite::Statement tempo(db,"UPDATE tempo_map SET bpm=? WHERE pos_ticks=0");
            tempo.bind(1,bpm);
            tempo.exec();
        }
        if (deferred) db.exec("UPDATE clip_launch SET launch_quant=12 WHERE clip_id=106");
        else if (quantized) db.exec("UPDATE clip_launch SET launch_quant=14 WHERE clip_id=106");
        if (fadedEndRepeat) db.exec("UPDATE clip_launch SET clip_fade=1 WHERE clip_id=106");
        else if (exactRepeatWindow) db.exec("UPDATE clip_launch SET clip_fade=0 WHERE clip_id=106");
        if (endDriven || gridLoopHold || croppedGridOneShot) {
            SQLite::Statement duration(db,"UPDATE clips SET length_ticks=? WHERE id=106");
            duration.bind(1,loopEnd-start);
            duration.exec();
        }
        SQLite::Statement clip(db,nonloopRapid ? "UPDATE clips SET content_offset_ticks=? WHERE id=106"
            : "UPDATE clips SET content_offset_ticks=?,loop_enabled=1,loop_start_ticks=?,loop_len_ticks=? WHERE id=106");
        clip.bind(1,static_cast<std::int64_t>(start));
        if (!nonloopRapid) {
            clip.bind(2,static_cast<std::int64_t>(loopBegin));
            clip.bind(3,static_cast<std::int64_t>(loopEnd-loopBegin));
        }
        clip.exec();
        SQLite::Statement row(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers)"
                                 " VALUES(106,6,?,1,?,?)");
        row.bind(1,static_cast<std::int64_t>(frames));
        row.bind(2,std::string(mode));
        row.bind(3,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
        row.exec();
        if (cropAtLoopEnd || fadedEndRepeat || croppedGridOneShot) {
            SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(106,?)");
            end.bind(1,loopEnd);
            end.exec();
        }
    }
    TempoMap clock;
    clock.events.push_back({0,bpm,0});
    const auto tickAt = [&](std::int64_t frame) { return clock.secondsToTicks(static_cast<double>(frame) / rate); };
    const auto sampleAt = [&](std::int64_t tick) -> std::int64_t { return std::llround(clock.ticksToSeconds(tick)*rate); };
    const auto prepare = [&](bool ram) {
        SQLite::Statement launch(fixture.store->db(),"UPDATE clip_launch SET ram_mode=? WHERE clip_id=106");
        launch.bind(1,ram ? 1 : 0);
        launch.exec();
        const auto model = rows::readModel(*fixture.store);
        const auto project = readClipProject(*fixture.store,model,true);
        std::vector<std::string> problems;
        auto bank = prepareStoredLaunchProject(*project,clock,rate,2,framesPerBlock,incarnation,problems);
        require(bank && problems.empty(),"prepare the immediate native Warp slot");
        return bank;
    };
    const auto referenceBank = prepare(true);
    const auto* reference = referenceBank->clip(targetId);
    require(reference && reference->followsTempo() && !reference->usesPages(),"prepare independent resident Warp");
    const auto wait = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    enum class Attempt {
        Warm, ColdStart, ColdLoopBegin, ColdFadedEndpoint, Stop, ForecastOrder, ColdUnusedTail,
        EarlyCrop, LateEndTick, ResumeAcrossGap, StopInInitialGap, ReleaseInInitialGap, OverlapInitialFade
    };
    const auto run = [&](Attempt attempt) {
        const bool earlyCrop = attempt == Attempt::EarlyCrop;
        const bool lateEndTick = attempt == Attempt::LateEndTick;
        const auto overlapInitialFade = attempt == Attempt::OverlapInitialFade;
        const auto cancelInInitialGap = attempt == Attempt::StopInInitialGap || attempt == Attempt::ReleaseInInitialGap;
        const auto savedEndTick = loopEnd-(earlyCrop ? 1 : 0)+(lateEndTick ? 1 : 0);
        const auto coldLoopBegin = attempt == Attempt::ColdLoopBegin;
        const auto coldEndpoint = attempt == Attempt::ColdFadedEndpoint;
        const auto cold = attempt == Attempt::ColdStart || coldLoopBegin || coldEndpoint;
        const auto stopAfterBurst = attempt == Attempt::Stop;
        const auto forecastOrder = attempt == Attempt::ForecastOrder;
        const auto holdUnusedTail = attempt == Attempt::ColdUnusedTail;
        const auto cropReader = stopAfterBurst && endDriven;
        if (cropReader || earlyCrop || lateEndTick) {
            SQLite::Statement end(fixture.store->db(),"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(106,?) "
                "ON CONFLICT(clip_id) DO UPDATE SET end_marker_ticks=excluded.end_marker_ticks");
            end.bind(1,savedEndTick);
            end.exec();
        }
        struct Probe {
            const bool repeat;
            const std::int64_t heldPage, evictedPage, savedBodyPage;
            std::atomic<bool> armed{false}, held{false}, resume{false}, checked{false}, evicted{false};
            std::atomic<bool> evictedSavedBody{false};
            std::atomic<unsigned> snapshots{0}, coldClaims{0};
            std::atomic<std::int64_t> before{-1}, after{-1};
        };
        const auto coldSavedSuffix = singleGridGap || firstGapEndTie || shortGapBurst || midBodyFade;
        const auto endpointPage = textureScheduledFade ? 22 : 21;
        const auto gapPage = activeRampStop ? 22 : coldSavedSuffix ? 21 : firstGapOnly ? 20 :
            coldEndpoint || crossTail || croppedGridOneShot ? endpointPage : deferred ? 6 : startPage;
        const auto evictedPage = holdUnusedTail ? (singleGridGap ? 23 : 5) : coldLoopBegin ? loopBeginPage : gapPage;
        Probe state{repeat && !immediateDeferred,forecastOrder ? (gridLoopHold ? 4 : 2) : evictedPage,
                    evictedPage,mode == "beats" ? 20 : 18};
        const ClipPlayback::RequestSnapshotProbeForTest probe{
            .context=&state,
            .afterSnapshot=[](void* raw,std::int64_t page) noexcept {
                auto& gate = *static_cast<Probe*>(raw);
                if (gate.repeat || !gate.armed.load(std::memory_order_acquire)) return;
                const auto visit = gate.snapshots.fetch_add(1,std::memory_order_relaxed);
                if (visit == 0) {
                    gate.before.store(page,std::memory_order_relaxed);
                    gate.held.store(true,std::memory_order_release);
                    while (!gate.resume.load(std::memory_order_acquire)) std::this_thread::yield();
                } else if (visit == 1) {
                    gate.after.store(page,std::memory_order_relaxed);
                }
            },
            .afterService=[](void* raw) noexcept {
                auto& gate = *static_cast<Probe*>(raw);
                if (!gate.repeat && gate.armed.load(std::memory_order_acquire) &&
                    gate.snapshots.load(std::memory_order_relaxed) >= 2)
                    gate.checked.store(true,std::memory_order_release);
            },
            .beforePageClaim=[](void* raw,std::int64_t,std::int64_t page) noexcept {
                auto& gate = *static_cast<Probe*>(raw);
                if (!gate.armed.load(std::memory_order_acquire)) return;
                if (!gate.repeat && page == coldPage) gate.coldClaims.fetch_add(1,std::memory_order_relaxed);
                if (gate.repeat && page == gate.heldPage) {
                    gate.held.store(true,std::memory_order_release);
                    while (!gate.resume.load(std::memory_order_acquire)) std::this_thread::yield();
                }
            },
            .afterPageClaimAttempt=[](void* raw,std::int64_t oldPage,std::int64_t page,bool claimed) noexcept {
                auto& gate = *static_cast<Probe*>(raw);
                if (gate.repeat && claimed && oldPage != page) {
                    if (oldPage == gate.evictedPage) gate.evicted.store(true,std::memory_order_release);
                    if (oldPage == gate.savedBodyPage) gate.evictedSavedBody.store(true,std::memory_order_release);
                }
            }};
        const auto bank = prepare(false);
        const auto* target = bank->clip(targetId);
        require(target && target->warpPageReader(),"prepare the RAM-off native source");
        auto& pages = *target->warpPageReader();
        if (cropReader || cropAtLoopEnd || fadedEndRepeat || croppedGridOneShot)
            require(pages.player().launchAt(0,0).endFrame == sampleAt(loopEnd),
                    "the prepared reader itself ends at the exact saved End");
        if (earlyCrop)
            require(!pages.player().sourceEndAtLeast(loopEnd),
                    "a reader cropped a tick before authored End still projects that same exclusive sample");
        if (lateEndTick)
            require(pages.player().sourceEndsAt(savedEndTick) && !pages.player().sourceEndsAt(loopEnd),
                    "the later authored natural End shares the exact rounded grid sample");
        if (exactRepeatWindow) {
            const auto view = bank->view();
            const auto saved = std::ranges::find(view.slots,targetId,&LaunchSlot::clip);
            require(saved != view.slots.end() && saved->fade == fadedEndRepeat && saved->startTick == start &&
                    saved->endTick == savedEndTick &&
                    (loopHold ? saved->loopStartTick == loopBegin && saved->loopEndTick == loopEnd : saved->loopEndTick == 0),
                    "the stored Repeat has the selected Start, End, Loop and Fade geometry");
        }
        struct ResumeOnExit {
            Probe& state;
            ~ResumeOnExit() { state.resume.store(true,std::memory_order_release); }
        } resume{state};
        ClipPlayback::setWarpRequestSnapshotProbeForTest(pages,&probe);

        const auto dryStart = midBodyFadeWithoutGap ? 2792 : midBodyFade ? 1610 : overlapInitialFade ? 2210 : singleGridGap ? 8750 :
            firstGapEndTie || shortGapBurst ? 4*restartOffset-endPeriod+150 :
            firstGapOnly ? 1750 : gridCarryPriorTail ? 560 :
            firstGridTiesAfterFourWraps ? 100 : firstGridTiesAfterOneWrap ? 180 :
            checkedGridWindow ? 5 : cold ? std::int64_t{0} : priorFade ? 255 : manyOrdinaryWraps ? 5 :
            gridLoopAfterWrap ? (shortAfterWrap ? 250 : 255) : blockSize;
        const auto due = gridAtLoopEnd || gridCarryPriorTail ? restartOffset : endDriven ? dryStart+repeatPeriod-restartOffset :
            gridLoopHold || croppedGridOneShot ? (shortAfterWrap ? 2 : 4)*restartOffset :
            expectedResets != 0 ? 12'000-12'000%restartOffset :
            deferred ? 48'000 : quantized ? 12'000 : dryStart+cueAge;
        const auto relativePhase = tickAt(due)-tickAt(dryStart);
        if (croppedGridOneShot && !gridCarryPriorTail && !firstGapOnly && !midBodyFadeWithoutGap)
            require(relativePhase >= savedEndTick-start,
                    "the outgoing Legato phase is beyond the one-shot and returns to its saved Start");
        const auto sourceTick = croppedGridOneShot && !firstGapOnly && !midBodyFadeWithoutGap ? start : start+relativePhase;
        const LaunchWarpPosition cue{due,tickAt(due),sourceTick};
        const auto ordinaryEnd = cue.anchorTick + loopEnd-sourceTick;
        const auto inheritedFramesAtCut = sampleAt(ordinaryEnd)-due;
        const auto headTick = quantized ? tickAt(due+restartOffset) : ordinaryEnd;
        const std::array starts{LaunchWarpPosition{sampleAt(ordinaryEnd),ordinaryEnd,loopBegin},
                                LaunchWarpPosition{sampleAt(headTick),headTick,start}};
        std::array<LaunchWarpPosition,12> repeatStarts;
        const auto repeatPlacements = std::span(repeatStarts).first(expectedResets+initialWrapCount);
        const auto ordinaryPlacements = repeatPlacements.first(initialWrapCount);
        for (std::size_t index = 0; index < ordinaryPlacements.size(); ++index) {
            const auto wrap = ordinaryEnd+static_cast<std::int64_t>(index)*(loopEnd-loopBegin);
            ordinaryPlacements[index] = {sampleAt(wrap),wrap,loopBegin};
        }
        const auto gridPlacements = repeatPlacements.subspan(initialWrapCount);
        for (std::size_t index = 0; index < gridPlacements.size(); ++index) {
            const auto gridTick = tickAt(due+restartOffset+static_cast<std::int64_t>(index)*repeatPeriod);
            gridPlacements[index] = {sampleAt(gridTick),gridTick,start};
        }
        const std::span<const LaunchWarpPosition> wraps = expectedResets != 0 ? repeatPlacements :
            deferred ? std::span(starts).first(1) : std::span(starts).last(immediateDeferred ? 0 : afterWrap ? 2 : 1);
        require(starts.back().frame-due == restartOffset &&
                (laterRepeat ? restartOffset > framesPerBlock : restartOffset < framesPerBlock),
                "the saved-Start deadline is on the expected callback");
        if (deferred) {
            require(wraps.front().frame == due+(cold ? 1000 : 1257) &&
                    wraps.front().frame < due+framesPerBlock,
                    "ordinary Wrap is in the first callback and Repeat is deferred");
        } else if (afterWrap) {
            const auto firstWrap = due + (cold ? 2000 : 2257);
            require(wraps.front().frame == firstWrap && firstWrap < wraps.back().frame &&
                    sampleAt(ordinaryEnd+loopEnd-loopBegin) > wraps.back().frame,
                    "exactly one ordinary wrap precedes the frozen saved-Start retrigger");
        } else if (expectedResets != 0) {
            const auto lastReset = due+restartOffset+static_cast<std::int64_t>(expectedResets-1)*repeatPeriod;
            const auto nextReset = sampleAt(tickAt(lastReset+repeatPeriod));
            const auto savedEnd = sampleAt(headTick+loopEnd-start);
            if (gridLoopAfterWrap) {
                const auto& lastOrdinary = ordinaryPlacements.back();
                const auto afterOrdinaryLap = lastOrdinary.anchorTick+loopEnd-loopBegin;
                require(due < ordinaryPlacements.front().frame && lastOrdinary.frame < starts.back().frame &&
                        (firstGridAtOrdinaryEnd ? starts.back().anchorTick == afterOrdinaryLap :
                                                  starts.back().frame < sampleAt(afterOrdinaryLap)) &&
                        (gridAtLoopEnd ? starts.back().frame+repeatPeriod == savedEnd :
                                         starts.back().frame+repeatPeriod < savedEnd),
                        "the projected ordinary Loop Ends precede the held grid, and each saved reset owns its exact boundary");
            } else if (gridLoopHold) {
                require((inheritedGridAtLoopEnd ? starts.back().anchorTick == ordinaryEnd
                                                : starts.back().frame < sampleAt(ordinaryEnd)) &&
                        starts.back().frame+repeatPeriod < savedEnd,
                        "the inherited first grid reaches its expected boundary and later grids precede Loop End");
            }
            if (shortAfterWrap) {
                const auto finalInterval = due+framesPerBlock-lastReset;
                require(finalInterval > 0 && finalInterval < repeatPeriod &&
                        sampleAt(gridPlacements.front().anchorTick+ticksForFrames(finalInterval)) ==
                            gridPlacements.front().frame+finalInterval,
                        "the final partial interval fits the exact representative saved Start read");
            }
            if (gridAfterOneShotEnd)
                require(starts.back().frame-sampleAt(ordinaryEnd) == repeatPeriod-endPeriod &&
                        savedEnd == starts.back().frame+endPeriod,
                        "each cropped one-shot body ends before the next exact subdivision");
            if (midBodyFadeWithoutGap)
                require(inheritedFramesAtCut == repeatPeriod+fadeLength && savedEnd == starts.back().frame+endPeriod &&
                        (midBodyFadeSpill ? due+framesPerBlock == lastReset+fadeLength-1
                                          : due+framesPerBlock >= lastReset+fadeLength),
                        "the inherited End owns the complete first unrolled Fade and the saved grids have the claimed spill");
            if (firstGapOnly)
                require(inheritedFramesAtCut == (midBodyFade ? 10 : overlapInitialFade ? 410 : singleGridGap ? 750 : 150) &&
                        savedEnd == starts.back().frame+endPeriod &&
                        (firstGapEndTie ? endPeriod == repeatPeriod : endPeriod > repeatPeriod),
                        "the inherited suffix ends early and each later grid meets its exact saved body");
            require((gridAfterOneShotEnd || firstGapOnly || gridLoopAfterWrap || starts.back().frame <= sampleAt(ordinaryEnd)) &&
                    gridPlacements.back().frame == lastReset &&
                    lastReset < due+framesPerBlock && nextReset == lastReset+repeatPeriod && due+framesPerBlock < nextReset &&
                    (endDriven || croppedGridOneShot ? savedEnd == starts.back().frame+
                         (gridAfterOneShotEnd || firstGapOnly || midBodyFadeWithoutGap ? endPeriod : repeatPeriod) :
                     gridLoopHold ? lastReset+savedEnd-starts.back().frame >= due+framesPerBlock : savedEnd >= due+framesPerBlock),
                    "all saved-Start resets fit, and the next reset lies outside the callback");
        } else if (quantized) {
            require(cold ? sampleAt(ordinaryEnd) == wraps.back().frame : sampleAt(ordinaryEnd) > wraps.back().frame,
                    "the frozen Repeat grid lands exactly at End when cold and before it when warm");
        }
        const auto windowReady = [&](LaunchWarpPosition position,std::int32_t frames,
                                     std::span<const LaunchWarpPosition> after = {}) {
            const audio::CallbackScope scope;
            if (!target->reserveWarpCue(position,frames,after)) return false;
            pages.releaseCue();
            return true;
        };
        struct RawReads {
            std::array<std::int64_t,32> frames{};
            std::size_t count = 0;
            bool operator==(const RawReads&) const = default;
        };
        const auto readsAt = [&](LaunchWarpPosition at) {
            const auto& player = pages.player();
            RawReads result;
            const auto placement = player.launchAt(static_cast<double>(at.anchorTick),
                                                    static_cast<double>(at.anchorSourceTick));
            const audio::WarpStreamInput input{&result,[](void* raw,std::int64_t frame,std::uint16_t) noexcept {
                auto& reads = *static_cast<RawReads*>(raw);
                if (reads.count < reads.frames.size()) reads.frames[reads.count] = frame;
                ++reads.count;
                return .45f;
            }};
            std::array<float,2> pcm{};
            require(player.renderFrame(placement,at.frame,input,pcm) &&
                    result.count > 0 && result.count <= result.frames.size(),"record the actual raw source reads");
            return result;
        };
        const auto usesRawPage = [](const RawReads& reads,std::int64_t page) {
            constexpr std::int64_t pageFrames = 8192;
            return std::ranges::any_of(std::span(reads.frames).first(reads.count),[&](std::int64_t frame) {
                return frame >= 0 && frame/pageFrames == page;
            });
        };
        const auto usesHeldPage = [&](const RawReads& reads) {return usesRawPage(reads,state.heldPage);};
        if (manyOrdinaryWraps) {
            const auto& firstOrdinary = ordinaryPlacements.front();
            const auto& lastOrdinary = ordinaryPlacements.back();
            if (cropAtLoopEnd) {
                const auto reader = pages.player().launchAt(static_cast<double>(firstOrdinary.anchorTick),
                                                            static_cast<double>(firstOrdinary.anchorSourceTick));
                require(reader.endFrame == ordinaryPlacements[1].frame,
                        "the reader ends at the exact exclusive sample of the full representative lap");
            }
            const auto partialFrames = starts.back().frame-lastOrdinary.frame;
            require(partialFrames > 0 && (firstGridAtOrdinaryEnd ? partialFrames == ordinaryLap : partialFrames < ordinaryLap),
                    "the last ordinary interval has the expected length within the representative lap");
            const auto sourceRanges = [&](LaunchWarpPosition position,std::int64_t frames) {
                std::array<std::pair<std::int64_t,std::int64_t>,8> ranges{};
                std::size_t size = 0;
                const auto placement = pages.player().launchAt(static_cast<double>(position.anchorTick),
                                                               static_cast<double>(position.anchorSourceTick));
                pages.player().sourceRanges(placement,position.frame,position.frame+frames-1,
                    [&](audio::WarpSourceRange range) {
                        if (size < ranges.size()) ranges[size] = {range.first,range.last};
                        ++size;
                    });
                require(size > 0 && size <= ranges.size(),"collect bounded native raw page coordinates");
                return ranges;
            };
            require(sourceRanges(firstOrdinary,partialFrames) == sourceRanges(lastOrdinary,partialFrames),
                    "the actual final ordinary partial reads the same raw coordinates as the representative prefix");
            const LaunchWarpPosition representativeStart{firstOrdinary.frame+ordinaryLap,
                firstOrdinary.anchorTick+loopEnd-loopBegin,start};
            require(sourceRanges(representativeStart,repeatPeriod) == sourceRanges(gridPlacements.front(),repeatPeriod),
                    "the compressed saved Start coordinates match the actual first grid restart");
        }
        const auto inheritedFrames = gridLoopAfterWrap ? static_cast<std::int32_t>(starts.front().frame-due) : restartOffset;
        const auto ordinaryFrames = [&](std::size_t index) {
            const auto end = index+1 == ordinaryPlacements.size() ? starts.back().frame : ordinaryPlacements[index+1].frame;
            return static_cast<std::int32_t>(end-ordinaryPlacements[index].frame);
        };
        const auto initialReady = [&] {
            if (!windowReady(cue,inheritedFrames)) return false;
            for (std::size_t index = 0; index < ordinaryPlacements.size(); ++index)
                if (!windowReady(ordinaryPlacements[index],ordinaryFrames(index))) return false;
            return true;
        };
        auto savedContinuation = starts.back();
        savedContinuation.frame += repeatPeriod;
        if (midBodyFade && attempt == Attempt::Warm) {
            constexpr std::int64_t rawPageFrames = 8192;
            const auto& player = pages.player();
            std::array<std::int64_t,8> order{};
            std::size_t count = 0;
            bool overflow = false;
            const auto record = [&](LaunchWarpPosition at,std::int64_t length) {
                const auto placed = player.launchAt(static_cast<double>(at.anchorTick),static_cast<double>(at.anchorSourceTick));
                player.sourceRanges(placed,at.frame,at.frame+length-1,[&](audio::WarpSourceRange range) {
                    if (range.first >= range.last) return;
                    for (auto page=range.first/rawPageFrames; page<=(range.last-1)/rawPageFrames; ++page) {
                        const auto requested = std::span(order).first(count);
                        if (std::ranges::find(requested,page) != requested.end()) continue;
                        if (count < order.size()) order[count++] = page;
                        else overflow = true;
                    }
                });
            };
            record(cue,inheritedFramesAtCut);
            record(starts.back(),repeatPeriod+fadeLength);
            require(count > 0 && !overflow,"representative body and unrolled Fade fit the existing eight pages");
            std::printf("Native unrolled Fade reservation pages");
            for (const auto page : std::span(order).first(count))
                std::printf(" %lld",static_cast<long long>(page));
            std::puts("");
        }
        const auto ready = [&] {
            if (midBodyFade) {
                const auto needed = restartOffset+repeatPeriod+fadeLength;
                return windowReady(cue,needed,wraps.first(1));
            }
            const auto afterReset = std::min(repeatPeriod,framesPerBlock-restartOffset);
            return exactRepeatWindow ? initialReady() && windowReady(gridPlacements.front(),afterReset)
                : windowReady(cue,framesPerBlock,wraps);
        };
        if (!repeat || immediateDeferred)
            require(!ready(),"the inherited cue is outside the owner's saved Start and loop pages");

        const std::vector<std::int64_t> tracks = twoTracks ? std::vector<std::int64_t>{1,peerTrack}
                                                            : std::vector<std::int64_t>{1};
        LaunchAudioDriver driver(twoTracks ? tracks.size() : crossTail && !nativeLongCarry ? kMaximumStoredLaunchTracks : 1);
        const auto pairedBank = gridCarryPairedBank ? prepare(false) : nullptr;
        if (gridCarryPairedBank)
            require(pairedBank && pairedBank->stored() && pairedBank->clip(targetId) &&
                    pairedBank->clip(targetId)->warpPageReader() != target->warpPageReader(),
                    "the paired runtime owns a distinct later stored Warp bank");
        LaunchAudioRuntime runtime(pairedBank ? pairedBank : bank,tracks,framesPerBlock,
                                   pairedBank ? bank : nullptr,pairedBank ? due+framesPerBlock+repeatPeriod : 0);
        auto* rendering = &runtime;
        std::unique_ptr<LaunchAudioRuntime> oldRuntime, peerReplacement;
        if (oldPeerBank) {
            auto& db = fixture.store->db();
            db.exec("UPDATE clip_launch SET clip_fade=1 WHERE clip_id=107");
            oldRuntime = std::make_unique<LaunchAudioRuntime>(prepare(false),tracks,framesPerBlock,nullptr,0,0,&driver);
            if (peer == CarriedFadePeer::PriorTail)
                peerReplacement = std::make_unique<LaunchAudioRuntime>(prepare(false),tracks,framesPerBlock,nullptr,0,0,&driver);
            db.exec("UPDATE clip_launch SET clip_fade=0 WHERE clip_id=107");
        }
        Transport transport;
        if (checkedGridWindow && (cold || overlapInitialFade || midBodyFadeWithoutGap)) transport.locate(dryStart);
        else if (firstGapOnly) transport.locate((firstGapEndTie ? 3 : 2)*restartOffset);
        transport.play();
        struct Output {
            std::array<float,maxFrames> left{}, right{}, peerL{}, peerR{};
            std::array<double,maxFrames> left64{}, right64{}, peerL64{}, peerR64{};
            std::array<LaunchTransition,24> edges{};
            std::array<LaunchTransition,3> peerEdges{};
            std::size_t count = 0, peerCount = 0;
            std::int32_t heldTailFrames = 0, observedStopFrames = 0;
            bool leasedWarpCue = false, peerLeasedWarpCue = false;
        } output;
        auto global = LaunchQuantization::None;
        std::int64_t streamBias = 0;
        bool wideOnlyBody = false, splitOrdinaryBody = false, inspectStop = false;
        const auto render = [&](std::int32_t frames) {
            LaunchBlock block;
            block.frames = frames;
            block.global = global;
            block.clock = &clock;
            block.tickAtSample = [](const void* raw,std::int64_t sample) noexcept {
                return static_cast<const TempoMap*>(raw)->secondsToTicks(static_cast<double>(sample) / rate);
            };
            block.sampleAtTick = [](const void* raw,std::int64_t tick) noexcept -> std::int64_t {
                return std::llround(static_cast<const TempoMap*>(raw)->ticksToSeconds(tick)*rate);
            };
            float* channels[]{output.left.data(),output.right.data()};
            double* channels64[]{output.left64.data(),output.right64.data()};
            NodeIo io;
            io.out = wideOnlyBody ? nullptr : channels;
            io.out64 = crossTail || activeRampStop ? channels64 : nullptr;
            io.channels = 2;
            io.frames = frames;
            io.sampleRate = rate;
            {
                const audio::CallbackScope scope;
                rendering->begin(driver,block,transport,transport.position()+streamBias,&output,
                    [](void* data,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& current = *static_cast<Output*>(data);
                        if (edge.track == 1) {
                            if (current.count < current.edges.size()) current.edges[current.count++] = edge;
                        } else if (current.peerCount < current.peerEdges.size()) {
                            current.peerEdges[current.peerCount++] = edge;
                        }
                    },nullptr,nullptr,nullptr,exactRepeatWindow ? static_cast<std::uint32_t>(bpm) : 0u);
                if (nativeLongCarry && nativeEndpointCarry && transport.position() >= due+framesPerBlock &&
                    transport.position() < due+framesPerBlock+nativeSpillFrames)
                    output.heldTailFrames = LaunchAudioCarryTestAccess::heldTailFrames(*rendering);
                if (checkedGridWindow && transport.position() == due) {
                    output.leasedWarpCue = LaunchAudioCarryTestAccess::firstTrackLeasedWarpCue(*rendering);
                    if (twoTracks)
                        output.peerLeasedWarpCue = LaunchAudioCarryTestAccess::lastTrackLeasedWarpCue(*rendering);
                }
                if (inspectStop)
                    output.observedStopFrames += LaunchAudioCarryTestAccess::heldTailFrames(*rendering);
                if (splitOrdinaryBody) {
                    io.frames = frames-1;
                    rendering->overlay(1,io);
                    io.blockOffset = frames-1;
                    io.frames = 1;
                    rendering->overlay(1,io);
                } else rendering->overlay(1,io);
                if (twoTracks) {
                    std::fill_n(output.peerL.data(),frames,0.0f);
                    std::fill_n(output.peerR.data(),frames,0.0f);
                    std::fill_n(output.peerL64.data(),frames,0.0);
                    std::fill_n(output.peerR64.data(),frames,0.0);
                    float* peerChannels[]{output.peerL.data(),output.peerR.data()};
                    double* peerChannels64[]{output.peerL64.data(),output.peerR64.data()};
                    io.out = peerChannels;
                    io.out64 = peerChannels64;
                    rendering->overlay(peerTrack,io);
                }
                rendering->finish(driver);
            }
            transport.advance(frames);
        };
        const auto post = [&](std::int64_t sceneId,std::int64_t clipId,std::int64_t trackId = 1) {
            const std::array requests{LaunchRequest{LaunchRequestKind::SlotPress,trackId,sceneId,clipId,incarnation}};
            require(driver.post(requests),"post the native slot gesture");
        };
        const auto stopPeer = [&] {
            const std::array requests{LaunchRequest{LaunchRequestKind::StopTrack,peerTrack,{},{},incarnation}};
            require(driver.post(requests),"post the independent track Stop");
        };
        if (peerStop) post(peerScene,peerClip,peerTrack);
        if (priorFade) {
            post(62,103);
            render(static_cast<std::int32_t>(dryStart));
            require(output.count == 1 && output.edges[0].newClip == 103,"start the unrelated saved Fade clip");
            require(wait(ready),"the earlier Fade case starts with ready native pages");
        } else if (overlapInitialFade || midBodyFadeWithoutGap) {
            {
                const audio::CallbackScope scope;
                target->prefetchWarp(cue,wraps.first(1),2*restartOffset+(midBodyFadeWithoutGap ? fadeLength : 0));
            }
            require(wait(ready),"the prepared owner holds both exact placements before the press");
        } else if (!cold) {
            post(targetScene,targetId);
            render(static_cast<std::int32_t>(dryStart-transport.position()));
            require(output.count == 1 && output.edges[0].newClip == targetId && output.edges[0].sourceTick == start,
                    "ordinary saved native playback reads the target's Start");
            if (!deferred)
                require(wait(ready),"normal native read-ahead fills the exact later cue and saved Start");
            if (singleEnd) require(wait([&] { return windowReady(cue,framesPerBlock,wraps); }),
                    "initial read-ahead includes the original wider inherited request");
        }
        const auto through = [&](std::int64_t end) {
            while (transport.position() < end)
                render(static_cast<std::int32_t>(std::min<std::int64_t>(framesPerBlock,end-transport.position())));
        };
        post(10,101);
        if (oldRuntime) {
            rendering = oldRuntime.get();
            post(peerScene,peerClip,peerTrack);
            if (peerReplacement) {
                through(due-40);
                require(oldRuntime->dropsPinnedPages(peerReplacement.get(),due-40,peerTrack,peerClip),
                        "prepare a real older paged reader that can be leased across the bank replacement");
                driver.retainPinnedRuns(*oldRuntime,*peerReplacement,transport,true);
                rendering = peerReplacement.get();
                stopPeer();
            }
        }
        const auto postLead = midBodyFadeWithoutGap ? 40 : gridCarryPriorTail ? 20 : overlapInitialFade ? 100 :
            firstGapEndTie ? 200 : firstGridTiesAfterFourWraps ? 256 : 512;
        through(quantized ? due-postLead : due);
        rendering = &runtime;
        if (oldRuntime) {
            require(output.peerCount >= 1 && output.peerEdges[0].newClip == peerClip && output.peerEdges[0].fade,
                    "the old stored bank has a real faded run on the later track");
        }
        std::array<LaunchTrackStatus,2> rows{};
        LaunchStatusHeader status{};
        require(driver.readStatus(rows,status) && rows[0].clip == 101,"observe the outgoing dry run");
        const auto runId = rows[0].run;
        if (cold && deferred) {
            require(!ready(),"the scheduled inherited native window is genuinely cold");
            state.armed.store(true,std::memory_order_release);
        } else if ((cold || forecastOrder || holdUnusedTail) && repeat && !immediateDeferred) {
            const auto usesEarlierSource = cropAtLoopEnd || fadedEndRepeat || croppedGridOneShot;
            const auto denseFrame = beatsScheduledFade ? 900 : usesEarlierSource ? 500 : 60'110;
            const auto denseTick = ticksForFrames(denseFrame);
            {
                const audio::CallbackScope scope;
                target->prefetchWarp({denseFrame,denseTick,denseTick},{},usesEarlierSource ? 500 : 0);
            }
            require(wait([&] { return state.evicted.load(std::memory_order_acquire); }),
                    holdUnusedTail ? "ordinary bounded requests evict the unused tail page" :
                    coldLoopBegin ? "ordinary bounded requests evict the disjoint Loop Begin page" :
                    coldEndpoint || croppedGridOneShot ? "ordinary bounded requests evict the exact endpoint page"
                                 : "ordinary bounded worker requests can evict the saved Repeat Start");
            if (forecastOrder) {
                const std::int64_t unusedFrame = gridLoopAfterWrap ? 2000+endPeriod+1500 : gridLoopHold ? 10'300 : 17'100;
                const auto unused = ticksForFrames(unusedFrame);
                require(wait([&] {
                    return !windowReady(starts.back(),restartOffset) && !windowReady({unusedFrame,unused,unused},1);
                }),"the saved Start and unused unrolled page are genuinely cold before the held subdivision press");
            }
            state.armed.store(true,std::memory_order_release);
            if (coldLoopBegin) {
                const auto& ordinary = starts.front();
                const std::array onlyRequiredOuterRanges{
                    LaunchWarpPosition{ordinary.frame,ordinary.anchorTick,start},
                    LaunchWarpPosition{ordinary.frame+repeatPeriod,ordinary.anchorTick+ticksForFrames(repeatPeriod),start}};
                {
                    const audio::CallbackScope scope;
                    target->prefetchWarp(cue,onlyRequiredOuterRanges,
                        static_cast<std::int32_t>(ordinary.frame-due)+repeatPeriod+1);
                }
                require(wait([&] { return state.held.load(std::memory_order_acquire); }),
                        "warm inherited PCM and saved Start before holding Loop Begin");
            } else if (holdUnusedTail && singleGridGap) {
                {
                    const audio::CallbackScope scope;
                    target->prefetchWarp(cue,wraps,framesPerBlock);
                }
                require(wait(ready),"fill both required regions before requesting the disjoint saved suffix");
                constexpr std::int32_t unusedOffset = 1250;
                const auto unusedTicks = ticksForFrames(unusedOffset);
                {
                    const audio::CallbackScope scope;
                    target->prefetchWarp({starts.back().frame+unusedOffset,headTick+unusedTicks,start+unusedTicks},{},1);
                }
            } else if (coldEndpoint || croppedGridOneShot) {
                {
                    const audio::CallbackScope scope;
                    if (midBodyFadeWithoutGap)
                        target->prefetchWarp(cue,wraps.first(1),2*restartOffset+fadeLength);
                    else if (firstGapOnly) target->prefetchWarp(cue,{},static_cast<std::int32_t>(inheritedFramesAtCut));
                    else if (croppedGridOneShot) target->prefetchWarp(cue,{},1);
                    else target->prefetchWarp(starts.back(),{},restartOffset);
                }
                require(wait([&] { return state.held.load(std::memory_order_acquire); }),
                        "hold the old endpoint after the saved-Start attack is warm");
            } else if (cropAtLoopEnd && cold) {
                // Keep the actual inherited and ordinary windows warm while
                // the worker reaches the saved Start gate on the cropped reader.
                {
                    const audio::CallbackScope scope;
                    if (inheritedGridAtLoopEnd || firstGridTiesAfterOneWrap)
                        target->prefetchWarp(cue,ordinaryPlacements,restartOffset);
                    else target->prefetchWarp(cue,ordinaryPlacements.first(2),
                        static_cast<std::int32_t>(ordinaryPlacements[1].frame-due)+1);
                }
                require(wait([&] { return state.held.load(std::memory_order_acquire); }),
                        "hold saved Start only after both actual ordinary windows are warm");
            } else if (holdUnusedTail) {
                auto continuation = wraps.front();
                ++continuation.frame;
                const std::array exact{wraps.front(),continuation};
                const audio::CallbackScope scope;
                target->prefetchWarp(cue,exact);
            } else if (!quantized) {
                const audio::CallbackScope scope;
                target->prefetchWarp(cue);
            }
        } else if (cold) {
            require(!ready(),"the private target cue is still genuinely cold before the press");
            state.armed.store(true,std::memory_order_release);
            require(wait([&] { return state.held.load(std::memory_order_acquire); }),
                    "observe and hold the worker's ordinary demand before the cold press");
        }

        post(targetScene,targetId);
        if (peerStop) {
            global = gridCarriesFade ? LaunchQuantization::Quarter : LaunchQuantization::ThirtySecond;
            stopPeer();
        }
        if (quantized) {
            if (gridCarriesFade && oldRuntime)
                rendering = peerReplacement ? peerReplacement.get() : oldRuntime.get();
            through(due);
            rendering = &runtime;
        }
        if (activeRampStop) {
            constexpr std::int32_t rampFrames = 192;
            constexpr std::int32_t gainLead = 18;
            constexpr float liveGain = .5f;
            const auto body = static_cast<std::int32_t>(inheritedFramesAtCut);
            require(body == 150 && body < rampFrames && state.heldPage == 22 &&
                    transport.position() == due && !twoTracks,
                    "use the actual short inherited source before its incoming Fade settles");
            {
                const audio::CallbackScope scope;
                target->prefetchWarp(cue,{},body);
            }
            require(wait([&] {return windowReady(cue,body);}),"prime the exact short inherited ordinary body");
            render(1);
            require(output.count > 0 && output.edges[output.count-1].newClip == targetId &&
                    output.edges[output.count-1].sample == due &&
                    driver.readStatus(rows,status) && rows[0].clip == targetId,
                    "the real incoming launch consumes the inherited short crop");
            const auto rampRun = rows[0].run;
            require(runtime.postGainEdit(driver,{1,targetId,incarnation,rampRun,liveGain,ClipUpdateRate::None}),
                    "apply the live multiplier before the terminal callback");
            const LaunchRequest release{LaunchRequestKind::SlotRelease,1,targetScene,targetId,incarnation};
            require(driver.post(std::array{release}),"release the held short run before its exact End");
            render(gainLead-1);
            std::array<float,blockSize> left{},right{};
            std::array<double,blockSize> left64{},right64{};
            float* channels[]{left.data(),right.data()};
            double* channels64[]{left64.data(),right64.data()};
            AudioIo oracle{channels,nullptr,2,0,blockSize,0};
            oracle.out64=channels64;
            auto current = cue;
            current.frame += gainLead;
            const auto remaining = body-gainLead;
            renderLaunchAudio(oracle,0,remaining,reference,0,liveGain,gainLead,current);
            render(remaining);
            const auto matches = [&](std::int32_t count) {
                const auto narrow = static_cast<std::size_t>(count)*sizeof(float), wide = static_cast<std::size_t>(count)*sizeof(double);
                return std::memcmp(output.left.data(),left.data(),narrow)==0 &&
                    std::memcmp(output.right.data(),right.data(),narrow)==0 &&
                    std::memcmp(output.left64.data(),left64.data(),wide)==0 &&
                    std::memcmp(output.right64.data(),right64.data(),wide)==0;
            };
            const auto deadline = due+body;
            const auto count = output.count;
            require(matches(remaining) && transport.position() == deadline && pages.underrunSamples()==0 &&
                    driver.readStatus(rows,status) && rows[0].run == rampRun,
                    "the actual ordinary endpoint matches the resident incoming Fade in both widths");
            auto endpoint = cue;
            endpoint.frame = deadline-1;
            const auto where = pages.player().launchAt(static_cast<double>(cue.anchorTick),static_cast<double>(cue.anchorSourceTick));
            bool usesHeld = false;
            pages.player().sourceRanges(where,endpoint.frame,endpoint.frame,[&](audio::WarpSourceRange range) {
                usesHeld |= range.first <= (state.heldPage+1)*8192-1 && range.last > state.heldPage*8192;
            });
            require(where.endFrame == deadline && usesHeld && windowReady(endpoint,1),
                    "the real exact End is still under the incoming ramp and owns its identified page");
            state.evicted.store(false,std::memory_order_relaxed);
            const auto denseTick = ticksForFrames(500);
            {
                const audio::CallbackScope scope;
                target->prefetchWarp({500,denseTick,denseTick},{},500);
            }
            require(wait([&] {return state.evicted.load(std::memory_order_acquire);}) && !windowReady(endpoint,1),
                    "independent reader traffic evicts that actual ramp endpoint page");
            state.armed.store(true,std::memory_order_release);
            {
                const audio::CallbackScope scope;
                target->prefetchWarp(endpoint,{},1);
            }
            require(wait([&] {return state.held.load(std::memory_order_acquire);}) && !windowReady(endpoint,1),
                    "park the worker before the real ramp endpoint refills");
            left.fill(0.f); right.fill(0.f); left64.fill(0.); right64.fill(0.);
            current.frame = deadline;
            constexpr auto stopFrames = rampFrames+23;
            mixLaunchAudioTail(oracle,0,stopFrames,*reference,0,liveGain,0,body,current);
            require(left[0]>0 && right[0]<0 && left64[0]>0 && right64[0]<0,
                    "the actual resident outgoing Fade is independently signed");
            global = LaunchQuantization::None;
            require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}}),
                    "post the exact End Stop while the previous incoming Fade was still active");
            inspectStop = true;
            render(stopFrames);
            const auto silent = [](const auto& channel) {
                return std::ranges::all_of(std::span(channel).first(stopFrames),[](auto value) {return value==0;});
            };
            require(output.count == count+1 && output.edges[count].sample == deadline &&
                    output.edges[count].oldRun == rampRun && output.edges[count].newClip == 0 &&
                    output.observedStopFrames == 0 && pages.underrunSamples() == rampFrames &&
                    silent(output.left) && silent(output.right) && silent(output.left64) && silent(output.right64),
                    "the exact Stop never uses terminal PCM from the active incoming ramp");
            state.resume.store(true,std::memory_order_release);
            require(wait([&] {return windowReady(endpoint,1);}),"rewarm the true ramp endpoint independently");
            render(stopFrames);
            require(output.count == count+1 && silent(output.left) && silent(output.right) &&
                    silent(output.left64) && silent(output.right64) && allocations == 0 && audio::callbackFileIo == 0,
                    "refill cannot replay the stopped short run");
            return false;
        }
        if (peerReplacement)
            require(output.peerCount == 2 && output.peerEdges[1].oldFade && output.peerEdges[1].newClip == 0 &&
                    output.peerEdges[1].sample == due-40,"the old bank's Stop leaves a real 152-frame Fade");
        if (holdUnusedTail) {
            const auto blocked = wait([&] { return state.held.load(std::memory_order_acquire); });
            const auto coldExtra = singleGridGap ? !windowReady(starts.back(),restartOffset)
                : !windowReady(cue,framesPerBlock,wraps);
            require(blocked && ready() && coldExtra,
                    "both actual windows are ready while an unused reader suffix remains genuinely cold");
        } else if (forecastOrder) {
            require(wait([&] { return state.held.load(std::memory_order_acquire); }) && ready(),
                    "the held Repeat forecast fills saved Start before the unused inherited tail stalls");
        } else if (cold && deferred) {
            require(wait([&] { return state.held.load(std::memory_order_acquire); }),
                    "the scheduled forecast reaches the actually cold inherited raw page");
            require(!ready() && windowReady(wraps.front(),framesPerBlock) &&
                    windowReady(starts.back(),framesPerBlock),
                    "ordinary head and later saved Start are ready while the inherited cue alone is cold");
        } else if (coldLoopBegin) {
            require(wait([&] { return state.held.load(std::memory_order_acquire); }) &&
                    windowReady(cue,static_cast<std::int32_t>(starts.front().frame-due)) &&
                    windowReady(starts.back(),restartOffset) &&
                    !windowReady(starts.front(),ordinaryFrames(0)),
                    "inherited PCM and saved Start are ready while ordinary Loop Begin is genuinely cold");
        } else if (midBodyFade && cold) {
            const auto& player = pages.player();
            const auto placed = player.launchAt(static_cast<double>(savedContinuation.anchorTick),
                                                static_cast<double>(savedContinuation.anchorSourceTick));
            const auto tape = [](void* raw,std::int64_t frame,std::uint16_t) noexcept {
                constexpr std::int64_t rawPageFrames = 8192;
                auto& used = *static_cast<bool*>(raw);
                used |= frame >= 0 && frame/rawPageFrames == 21;
                return .45f;
            };
            bool readsHeldPage = false;
            std::array<float,2> sample{};
            const audio::WarpStreamInput input{&readsHeldPage,tape};
            const auto proofOffset = midBodyFadeWithoutGap ? 150 : 80;
            require(player.renderFrame(placed,savedContinuation.frame+proofOffset,input,sample) && readsHeldPage,
                    "an actual unrolled saved Fade sample reads the held raw page");
            auto inheritedContinuation = cue;
            inheritedContinuation.frame += restartOffset;
            if (midBodyFadeWithoutGap) {
                const auto inherited = player.launchAt(static_cast<double>(cue.anchorTick),
                                                       static_cast<double>(cue.anchorSourceTick));
                readsHeldPage = false;
                require(player.renderFrame(inherited,inheritedContinuation.frame+80,input,sample) && readsHeldPage &&
                        !windowReady(inheritedContinuation,fadeLength),
                        "the outgoing inherited Fade also reads the genuinely cold raw page");
            }
            const auto inheritedBody = midBodyFadeWithoutGap ? restartOffset : static_cast<std::int32_t>(inheritedFramesAtCut);
            require(state.held.load(std::memory_order_acquire) &&
                    windowReady(cue,inheritedBody) && windowReady(starts.back(),repeatPeriod) &&
                    !windowReady(savedContinuation,fadeLength),
                    "both bodies are ready while the real unrolled Fade continuation is cold");
        } else if (firstGapOnly && cold) {
            const auto savedFrames = std::min(restartOffset,framesPerBlock-restartOffset);
            require(state.held.load(std::memory_order_acquire) &&
                    windowReady(cue,static_cast<std::int32_t>(inheritedFramesAtCut)) &&
                    (!coldSavedSuffix || windowReady(starts.back(),1)) &&
                    !windowReady(starts.back(),savedFrames),
                    "the full inherited suffix is readable while a required part of the saved-Start aperture is cold");
        } else if (coldEndpoint || (croppedGridOneShot && cold)) {
            const auto warmHead = croppedGridOneShot ? windowReady(cue,1) : windowReady(starts.back(),restartOffset);
            require(state.held.load(std::memory_order_acquire) && warmHead && !windowReady(cue,restartOffset),
                    "the actual endpoint is cold while the saved-Start attack can be read");
            if (beatsScheduledFade || textureScheduledFade) {
                auto endpoint = cue;
                endpoint.frame = starts.back().frame-1;
                const auto attackReads = readsAt(cue), endpointReads = readsAt(endpoint);
                require(!usesHeldPage(attackReads) && usesHeldPage(endpointReads) && !windowReady(endpoint,1),
                        "the actual End-1 reads the held raw page independently of the saved attack");
                for (const auto saved : gridPlacements) {
                    auto savedEndpoint = saved;
                    savedEndpoint.frame += restartOffset-1;
                    require(readsAt(saved) == attackReads && readsAt(savedEndpoint) == endpointReads,
                            "each actual saved placement repeats its attack and endpoint raw coordinates");
                }
            }
        } else if (cold && repeat && !immediateDeferred) {
            require(wait([&] { return state.held.load(std::memory_order_acquire); }),
                    "leave saved Start cold after filling the inherited Repeat cue");
            const auto beforeRepeats = wraps.first(wraps.size() - (expectedResets != 0 ? expectedResets : 1u));
            const auto beforeReady = gridLoopAfterWrap ? initialReady()
                : windowReady(cue,exactRepeatWindow ? restartOffset : framesPerBlock,beforeRepeats);
            require(beforeReady && !ready(),"the disjoint Repeat Start is the only cold required phase");
        } else if (deferred) {
            require(wait(ready),"the scheduled worker forecast fills the inherited cue before the due callback");
        }
        const auto active = [framesPerBlock](const auto& channel) {
            return std::span{channel}.first(static_cast<std::size_t>(framesPerBlock));
        };
        const auto matchesPcm = [&](const auto& outputChannel,const auto& expectedChannel) {
            const auto actual = active(outputChannel), expected = active(expectedChannel);
            return fadedEndRepeat ? std::memcmp(actual.data(),expected.data(),actual.size_bytes()) == 0
                                  : std::ranges::equal(actual,expected);
        };
        if (cancelInInitialGap) {
            const std::int32_t shortFrames = singleGridGap ? 1000 : fadedBodyGaps ? 550 : fadedInitialGap ? 400 : 200;
            const auto shortSize = static_cast<std::size_t>(shortFrames);
            std::array<float,1000> expectedLeft{}, expectedRight{};
            float* channels[]{expectedLeft.data(),expectedRight.data()};
            const AudioIo oracle{channels,nullptr,2,0,shortFrames,0};
            const auto body = static_cast<std::int32_t>(inheritedFramesAtCut);
            const auto withFade = fadedInitialGap || fadedBodyGaps;
            renderLaunchAudio(oracle,0,body,reference,0,1.0f,withFade ? 0 : -1,cue);
            if (withFade) {
                auto tail = cue;
                tail.frame += body;
                mixLaunchAudioTail(oracle,body,shortFrames-body,*reference,0,1,0,body,tail);
            }
            render(shortFrames);
            require(output.count == 4 && output.edges[2].newClip == targetId && output.edges[2].sample == due &&
                    output.edges[2].sourceTick == sourceTick && output.edges[3].newClip == 0 &&
                    output.edges[3].sample == due+inheritedFramesAtCut &&
                    std::ranges::equal(std::span(output.left).first(shortSize),std::span(expectedLeft).first(shortSize)) &&
                    std::ranges::equal(std::span(output.right).first(shortSize),std::span(expectedRight).first(shortSize)) &&
                    driver.readStatus(rows,status) && rows[0].clip == 0 &&
                    !LaunchAudioCarryTestAccess::firstTrackLeasedWarpCue(runtime),
                    "the short callback reaches the first gap with exact PCM and a released cue");
            global = LaunchQuantization::ThirtySecond;
            const auto request = attempt == Attempt::StopInInitialGap
                ? LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}
                : LaunchRequest{LaunchRequestKind::SlotRelease,1,targetScene,targetId,incarnation};
            require(driver.post(std::array{request}),"post Stop or Release in the first silent gap");
            for (unsigned block = 0; block < 2; ++block) {
                render(framesPerBlock);
                const auto silent = [](float value) { return value == 0.0f; };
                require(output.count == 4 && std::ranges::all_of(active(output.left),silent) &&
                        std::ranges::all_of(active(output.right),silent),
                        "a Stop or Release in the first gap cancels the first scheduled restart and all later grids");
            }
            require(pages.underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
                    "initial gap cancellation leaves no pending work on the callback");
            return false;
        }
        render(framesPerBlock);
        global = peerStop ? LaunchQuantization::None : global;
        if ((firstGapEndTie || shortGapBurst || midBodyFade) && (earlyCrop || lateEndTick)) {
            require(!output.leasedWarpCue && allocations == 0 && audio::callbackFileIo == 0,
                    "moving the authored End by one tick cannot certify the same rounded crop");
            return false;
        }
        if (twoTracks && !peerStop) {
            if (peerReplacement)
                require(LaunchAudioCarryTestAccess::hasPeerTail(runtime),
                        "the real old Fade survived the bank replacement and was wholly consumed into the peer ranges");
            require(output.count == 3 + expectedResets && output.edges[2].newClip == targetId &&
                    output.edges[2].sample == due && LaunchAudioCarryTestAccess::refusedPeerFade(runtime) &&
                    (!gridCarriesFade || !output.leasedWarpCue),
                    "another track's saved Fade, inherited live Fade or surviving tail excludes carried admission");
            require(allocations == 0 && audio::callbackFileIo == 0,"peer Fade rejection stays off the callback heap and disk");
            return false;
        }
        if (peerStop) {
            const auto grid = gridCarriesFade ? framesPerBeat : framesPerBeat/8;
            const auto deadline = (due+grid-1)/grid*grid;
            const auto offset = static_cast<std::size_t>(deadline-due);
            require(offset > 0 && offset < static_cast<std::size_t>(framesPerBlock) &&
                    (!gridCarriesFade || !output.peerLeasedWarpCue) &&
                    output.peerCount == 2 && output.peerEdges[0].newClip == peerClip && !output.peerEdges[0].fade &&
                    output.peerEdges[1].oldClip == peerClip && output.peerEdges[1].newClip == 0 &&
                    !output.peerEdges[1].oldFade && output.peerEdges[1].sample == deadline,
                    "the independent no-Fade track obeys its quantized Stop inside the held Repeat callback");
            const auto stoppedExactly = [&](const auto& buffer,auto value) {
                const auto samples = active(buffer);
                return std::ranges::all_of(samples.first(offset),[value](auto sample) { return sample == value; }) &&
                    std::ranges::all_of(samples.subspan(offset),[](auto pcm) { return pcm == 0; });
            };
            require(stoppedExactly(output.peerL,peerLeft) && stoppedExactly(output.peerR,peerRight) &&
                    stoppedExactly(output.peerL64,peerLeft) && stoppedExactly(output.peerR64,peerRight),
                    "the independent signed stereo body stops without a tail in both precisions");
        }
        if (priorFade) {
            require(output.count == 3 + expectedResets && output.edges[2].newClip == targetId &&
                    output.edges[2].sample == due && output.edges[2].sourceTick == sourceTick &&
                    (!gridCarryPriorTail || !output.leasedWarpCue) &&
                    LaunchAudioCarryTestAccess::hasUnrelatedFadeWithoutCarriedAdmission(runtime),
                    "the earlier saved Fade keeps its 152 remaining frames and excludes carried endpoint admission");
            require(allocations == 0 && audio::callbackFileIo == 0,"the earlier Fade case stays off the callback heap and disk");
            return false;
        }
        if (cold) {
            const auto oldPcm = [&](float sample) { return std::abs(sample-.5f) < .0005f; };
            const bool keptOldRun = output.count == 1 && pages.underrunSamples() == 0 &&
                (!gridCarriesFade || !output.leasedWarpCue) &&
                std::ranges::all_of(active(output.left),oldPcm) && std::ranges::all_of(active(output.right),oldPcm);
            if (checkedGridWindow && !keptOldRun)
                std::fprintf(stderr,"Cold grid at %lld emitted %zu transitions with %u native underruns\n",
                    static_cast<long long>(due),output.count,pages.underrunSamples());
            require(keptOldRun,"the cold native press keeps every sample of the outgoing callback");
            state.resume.store(true,std::memory_order_release);
            if (!repeat || immediateDeferred) {
                require(wait([&] { return state.checked.load(std::memory_order_acquire); }) &&
                        state.coldClaims.load(std::memory_order_relaxed) == 0 &&
                        state.before.load(std::memory_order_relaxed) == state.after.load(std::memory_order_relaxed),
                        "the refused press posts no demand for its missing worker page");
                state.armed.store(false,std::memory_order_release);
                const audio::CallbackScope scope;
                target->prefetchWarp(cue,wraps);
            }
            require(wait(ready),"independent traffic can fill the formerly missing cue");
            for (unsigned block = 0; block < 4; ++block) {
                render(framesPerBlock);
                require(std::ranges::all_of(active(output.left),oldPcm),"warming cannot replay the discarded press");
            }
            require(driver.readStatus(rows,status) && rows[0].clip == 101 && rows[0].run == runId &&
                    rows[0].queued.action == LaunchQueuedAction::None && output.count == 1,
                    "the original run remains selected with no queued retry or late edge");
        } else {
            const auto inheritedEdge = overlapInitialFade || midBodyFadeWithoutGap ? 1u : 2u;
            const auto expectedEdges = gridAfterOneShotEnd ? 4u+2u*expectedResets :
                firstGapOnly ? inheritedEdge+2u+expectedResets : expectedResets != 0 ? inheritedEdge+1u+expectedResets :
                repeat && !laterRepeat ? 4u : 3u;
            require(output.count == expectedEdges && output.edges[inheritedEdge].newClip == targetId &&
                    output.edges[inheritedEdge].sample == due && output.edges[inheritedEdge].sourceTick == sourceTick &&
                    output.edges[inheritedEdge].offset == 0,
                    holdUnusedTail ? "a cold unused suffix cannot refuse the exact handoff"
                                   : "the warm native Legato switches at the exact sample and inherited tick");
            if (repeat && !laterRepeat && !gridAfterOneShotEnd && !firstGapOnly) {
                const auto& firstReset = output.edges[inheritedEdge+1];
                require(firstReset.oldClip == targetId && firstReset.newClip == targetId &&
                        firstReset.sample == due+restartOffset && firstReset.sourceTick == start &&
                        firstReset.newRun != output.edges[inheritedEdge].newRun && (nonloopRapid || loopBegin != start),
                        "the held Repeat restarts at its saved Start");
            }
            if (gridAfterOneShotEnd) {
                for (std::size_t index = 0; index <= gridPlacements.size(); ++index) {
                    const auto& began = output.edges[2+2*index];
                    const auto& ended = output.edges[3+2*index];
                    const auto deadline = index == 0 ? due : gridPlacements[index-1].frame;
                    require(began.sample == deadline && began.newClip == targetId && began.sourceTick == start &&
                            (index == 0 || began.oldClip == 0) && ended.sample == deadline+endPeriod &&
                            ended.oldRun == began.newRun && ended.oldClip == targetId && ended.newClip == 0,
                            "each one-shot starts on its grid, stops at its exact cropped End, and stays idle across the gap");
                }
            } else if (firstGapOnly) {
                const auto& ended = output.edges[inheritedEdge+1];
                require(ended.oldClip == targetId && ended.newClip == 0 && ended.sample == due+inheritedFramesAtCut,
                        "only the inherited body reaches its natural End before a held grid restart");
                for (std::size_t index = 0; index < gridPlacements.size(); ++index) {
                    const auto& edge = output.edges[inheritedEdge+2+index];
                    require(edge.sample == gridPlacements[index].frame && edge.newClip == targetId &&
                            edge.sourceTick == start && edge.oldClip == (index == 0 ? 0 : targetId),
                            "the first grid resumes from silence and later grids restart before the saved End");
                }
            } else {
                for (std::size_t index = 1; index < gridPlacements.size(); ++index) {
                    const auto& edge = output.edges[inheritedEdge+1+index];
                    require(edge.oldClip == targetId && edge.newClip == targetId && edge.sample == gridPlacements[index].frame &&
                            edge.sourceTick == start && edge.newRun != output.edges[inheritedEdge+index].newRun,
                            "the same callback takes each saved Start at its exact projected deadline");
                }
            }
            std::array<float,maxFrames> expectedLeft{}, expectedRight{};
            std::array<double,maxFrames> expectedLeft64{}, expectedRight64{};
            float* channels[]{expectedLeft.data(),expectedRight.data()};
            double* channels64[]{expectedLeft64.data(),expectedRight64.data()};
            AudioIo oracle{channels,nullptr,2,0,framesPerBlock,0};
            oracle.out64 = crossTail ? channels64 : nullptr;
            constexpr std::int32_t fadeFrames = 192;
            const auto fadeInGain = [](std::int64_t elapsed) {
                return elapsed < fadeFrames
                    ? clipFadeShape(static_cast<double>(elapsed)/fadeFrames,4) : 1.0;
            };
            const auto mixFadeIn = [&](std::int64_t begin,std::int64_t end,std::int64_t elapsed = 0) {
                for (auto frame = begin; frame < std::min(end,begin+fadeFrames-elapsed); ++frame) {
                    const auto offset = static_cast<std::size_t>(frame);
                    const auto gain = fadeInGain(frame-begin+elapsed);
                    expectedLeft[offset] *= static_cast<float>(gain);
                    expectedRight[offset] *= static_cast<float>(gain);
                    expectedLeft64[offset] *= gain;
                    expectedRight64[offset] *= gain;
                }
            };
            const auto mixEndpoint = [&](LaunchWarpPosition ended,std::int64_t at,std::int64_t offset,std::int64_t fadeStart = 0) {
                std::array<float,2> endpoint{};
                float* endpointChannels[]{endpoint.data(),endpoint.data()+1};
                const AudioIo source{endpointChannels,nullptr,2,0,1,0};
                const auto exitGain = fadeInGain(at-ended.frame);
                ended.frame = at-1;
                renderLaunchAudio(source,0,1,reference,0,1.0f,-1,ended);
                for (std::int64_t elapsed = 0; fadeStart+elapsed < fadeFrames && offset+elapsed < framesPerBlock; ++elapsed) {
                    const auto index = static_cast<std::size_t>(offset+elapsed);
                    const auto gain = exitGain*(1.0-fadeInGain(fadeStart+elapsed));
                    expectedLeft[index] += endpoint[0]*static_cast<float>(gain);
                    expectedRight[index] += endpoint[1]*static_cast<float>(gain);
                    expectedLeft64[index] += static_cast<double>(endpoint[0])*gain;
                    expectedRight64[index] += static_cast<double>(endpoint[1])*gain;
                }
            };
            auto position = cue;
            const auto renderReference = [&](std::int64_t end) {
                if (gridAfterOneShotEnd) end = std::min(end,position.frame+endPeriod);
                if (firstGapOnly && position.frame == due) end = std::min(end,due+inheritedFramesAtCut);
                renderLaunchAudio(oracle,static_cast<std::int32_t>(position.frame-due),
                    static_cast<std::int32_t>(end-position.frame),reference,0,1.0f,-1,position);
            };
            for (const auto wrap : wraps) {
                renderReference(wrap.frame);
                position = wrap;
            }
            renderReference(due+framesPerBlock);
            if (fadedEndRepeat) {
                auto activeStart = due;
                for (const auto edge : wraps) {
                    mixFadeIn(activeStart-due,edge.frame-due);
                    activeStart = edge.frame;
                }
                mixFadeIn(activeStart-due,framesPerBlock);
                if (fadedBodyGaps) {
                    mixEndpoint(cue,due+endPeriod,endPeriod);
                    for (const auto saved : wraps)
                        mixEndpoint(saved,saved.frame+endPeriod,saved.frame+endPeriod-due);
                } else {
                    auto ended = cue;
                    if (fadedInitialGap) {
                        mixEndpoint(cue,due+inheritedFramesAtCut,inheritedFramesAtCut);
                        ended = wraps.front();
                    }
                    for (const auto edge : wraps.subspan(fadedInitialGap ? 1u : 0u)) {
                        if (midBodyFade) {
                            const auto offset = static_cast<std::int32_t>(edge.frame-due);
                            auto tail = ended;
                            tail.frame = edge.frame;
                            mixLaunchAudioTail(oracle,offset,framesPerBlock-offset,*reference,0,1,0,edge.frame-ended.frame,tail);
                        } else mixEndpoint(ended,edge.frame,edge.frame-due);
                        ended = edge;
                    }
                }
            }
            require(matchesPcm(output.left,expectedLeft) && matchesPcm(output.right,expectedRight) &&
                    (!crossTail || (matchesPcm(output.left64,expectedLeft64) && matchesPcm(output.right64,expectedRight64))) &&
                    std::ranges::any_of(active(output.left),[](float sample) { return sample > .05f; }) &&
                    pages.underrunSamples() == 0,"the entire warm buffer matches resident Warp at every placement");
            if (midBodyFadeSpill) {
                require(fadeFrames-(transport.position()-gridPlacements.back().frame) == 1 &&
                        !output.leasedWarpCue && allocations == 0 && audio::callbackFileIo == 0,
                        "the final unrolled Fade sample stays outside carried admission");
                return false;
            }
            if (manyOrdinaryWraps) {
                const auto representative = static_cast<std::size_t>(ordinaryPlacements.front().frame-due);
                const auto partial = static_cast<std::size_t>(ordinaryPlacements.back().frame-due);
                const auto partialSize = static_cast<std::size_t>(starts.back().frame-ordinaryPlacements.back().frame);
                const auto left = active(output.left), right = active(output.right);
                require(std::ranges::equal(left.subspan(representative,partialSize),left.subspan(partial,partialSize)) &&
                        std::ranges::equal(right.subspan(representative,partialSize),right.subspan(partial,partialSize)),
                        "the actual ordinary partial matches the representative stereo prefix");
            }
            if (shortAfterWrap) {
                const auto representative = static_cast<std::size_t>(gridPlacements.front().frame-due);
                const auto partial = static_cast<std::size_t>(gridPlacements.back().frame-due);
                const auto left = active(output.left), right = active(output.right);
                require(std::ranges::equal(left.subspan(representative,left.size()-partial),left.subspan(partial)) &&
                        std::ranges::equal(right.subspan(representative,right.size()-partial),right.subspan(partial)),
                        "the final partial stereo interval exactly reuses the representative saved Start samples");
            }
            if (afterWrap) {
                const auto at = static_cast<std::size_t>(wraps.front().frame-due);
                require(output.left[at] > .2f && output.right[at] < -.1f,
                        "the ordinary head is audibly distinct in both channels before the Repeat");
            }
            if (crossTail) {
                const auto& activeStart = gridPlacements.back();
                const auto& oldStart = gridPlacements.size() == 1 ? cue : gridPlacements[gridPlacements.size()-2];
                const auto sample = transport.position();
                const auto age = sample-activeStart.frame;
                const auto suffix = static_cast<std::int32_t>(fadeFrames-age);
                const auto carriedFrames = gridCarriesFade ? (nativeEndpointMode ? nativeSpillFrames : 1) : 96;
                require(age == fadeFrames-carriedFrames && suffix == carriedFrames,
                        "the final natural Fade crosses the callback by the expected number of frames");
                const auto before = output.count;
                auto continuation = activeStart;
                continuation.frame = sample;
                auto endpoint = oldStart;
                endpoint.frame = activeStart.frame-1;
                if (gridCarriesFade) {
                    std::array<float,2> leasedEndpoint{}, referenceEndpoint{};
                    float* leasedChannels[]{leasedEndpoint.data(),leasedEndpoint.data()+1};
                    float* referenceChannels[]{referenceEndpoint.data(),referenceEndpoint.data()+1};
                    const AudioIo leasedOutput{leasedChannels,nullptr,2,0,1,0};
                    const AudioIo referenceOutput{referenceChannels,nullptr,2,0,1,0};
                    bool readEndpoint = false;
                    {
                        const audio::CallbackScope scope;
                        if (target->reserveWarpCue(endpoint,1,{})) {
                            readEndpoint = target->renderWarp(leasedOutput,0,1,endpoint,1.0,-1);
                            pages.releaseCue();
                        }
                    }
                    renderLaunchAudio(referenceOutput,0,1,reference,0,1.0f,-1,endpoint);
                    require(readEndpoint && leasedEndpoint == referenceEndpoint && pages.underrunSamples() == 0,
                            "an independent lease gives the exact outgoing endpoint before its real reader eviction");
                }
                if (nativeEndpointCarry) {
                    const auto oldReads = readsAt(endpoint), continuationReads = readsAt(continuation);
                    require(due == 2400 && framesPerBlock == 3792-nativeSpillFrames && activeStart.frame == 6000 &&
                            endpoint.frame == 5999 && sample == 6192-nativeSpillFrames &&
                            state.heldPage == (textureCarried ? 22 : 21) &&
                            usesHeldPage(oldReads) && !usesHeldPage(continuationReads),
                            "the old natural endpoint requires a different raw page from the current body");
                    if (nativeLongCarry || textureCarried) {
                        const auto minReads = textureCarried ? 8u : 2u;
                        require(oldReads.count >= minReads && continuationReads.count >= minReads,
                                "trace the actual endpoint and saved body raw taps");
                        for (auto saved : gridPlacements) {
                            saved.frame += restartOffset-1;
                            require(readsAt(saved) == oldReads,
                                    "every exact saved End repeats the ordered raw taps");
                        }
                        for (std::int32_t frame = 0; frame < suffix; ++frame) {
                            auto bodyFrame = continuation;
                            bodyFrame.frame += frame;
                            const auto input = readsAt(bodyFrame);
                            require(input.count >= minReads && !usesHeldPage(input),
                                    "each actual continuation frame reads outside the old endpoint page");
                            if (coldSavedBody || beatsCarried)
                                require(usesRawPage(input,state.savedBodyPage),
                                        "every actual saved body frame requires its separately identified page");
                        }
                    }
                }
                if (nativeLongCarry && nativeEndpointCarry) {
                    state.evicted.store(false,std::memory_order_relaxed);
                    state.evictedSavedBody.store(false,std::memory_order_relaxed);
                }
                const std::int64_t denseFrame = beatsCarried ? 900 : 500;
                const auto denseTick = ticksForFrames(denseFrame);
                {
                    const audio::CallbackScope scope;
                    target->prefetchWarp({denseFrame,denseTick,denseTick},{},500);
                }
                require(wait([&] {
                            return state.evicted.load(std::memory_order_acquire) &&
                                (!coldSavedBody || state.evictedSavedBody.load(std::memory_order_acquire));
                        }) && !windowReady(endpoint,1),
                        "ordinary worker traffic evicts the old endpoint and any required cold body dependency");
                state.armed.store(true,std::memory_order_release);
                {
                    const audio::CallbackScope scope;
                    if (coldSavedBody) target->prefetchWarp(endpoint,{},1);
                    else target->prefetchWarp(continuation,{},suffix);
                }
                require(wait([&] { return state.held.load(std::memory_order_acquire); }) && !windowReady(endpoint,1),
                        "the worker is parked before restoring the real missing endpoint");
                if (textureCarried || (beatsCarried && nativeLongCarry)) {
                    // Read the continuation directly to check its page
                    // availability independently of the outgoing endpoint.
                    std::array<std::array<float,fadeFrames>,2> now{}, expectedBody{};
                    std::array<std::array<double,fadeFrames>,2> nowWide{}, expectedBodyWide{};
                    float* nowChannels[]{now[0].data(),now[1].data()};
                    float* refChannels[]{expectedBody[0].data(),expectedBody[1].data()};
                    double* nowWideChannels[]{nowWide[0].data(),nowWide[1].data()};
                    double* refWideChannels[]{expectedBodyWide[0].data(),expectedBodyWide[1].data()};
                    AudioIo live{nowChannels,nullptr,2,0,suffix,0}, resident{refChannels,nullptr,2,0,suffix,0};
                    live.out64=nowWideChannels;
                    resident.out64=refWideChannels;
                    const auto beforeRead=pages.underrunSamples();
                    bool readBody=false;
                    {
                        const audio::CallbackScope scope;
                        readBody=target->renderWarp(live,0,suffix,continuation,1.0,-1);
                    }
                    renderLaunchAudio(resident,0,suffix,reference,0,1.0f,-1,continuation);
                    if (coldSavedBody) {
                        const auto silent = [](const auto& stereo) {
                            return std::ranges::all_of(stereo[0],[](auto value) {return value == 0;}) &&
                                std::ranges::all_of(stereo[1],[](auto value) {return value == 0;});
                        };
                        require(readBody && silent(now) && silent(nowWide) && !silent(expectedBody) &&
                                pages.underrunSamples()-beforeRead == static_cast<std::uint32_t>(suffix) &&
                                !windowReady(endpoint,1),
                                "the native saved body independently underruns on its displaced actual raw page");
                    } else {
                        require(readBody && now==expectedBody && nowWide==expectedBodyWide &&
                                beforeRead==0 && pages.underrunSamples()==beforeRead && !windowReady(endpoint,1),
                                "the actual saved body is exact in both widths while its old endpoint stays cold");
                    }
                } else {
                    require(windowReady(continuation,suffix),
                            "the new saved-Start body is warm while its old endpoint is genuinely cold");
                }
                std::ranges::fill(expectedLeft,0.0f);
                std::ranges::fill(expectedRight,0.0f);
                std::ranges::fill(expectedLeft64,0.0);
                std::ranges::fill(expectedRight64,0.0);
                renderLaunchAudio(oracle,0,suffix,reference,0,1.0f,-1,continuation);
                mixFadeIn(0,suffix,age);
                const auto count = static_cast<std::size_t>(suffix);
                const auto bytes32=count*sizeof(float);
                const auto bytes64=count*sizeof(double);
                const auto beforeMisses=pages.underrunSamples();
                std::array<double,fadeFrames> dryLeft{},dryRight{};
                std::copy_n(expectedLeft64.begin(),suffix,dryLeft.begin());
                std::copy_n(expectedRight64.begin(),suffix,dryRight.begin());
                auto singleTail = true;
                if (!nativeContinuation.blocks.empty()) {
                    std::array<float,fadeFrames> left{},right{};
                    std::array<double,fadeFrames> left64{},right64{};
                    std::ptrdiff_t consumed = 0;
                    for (const auto slice : nativeContinuation.blocks) {
                        require(slice > 0 && slice <= suffix-consumed,
                                "each physical continuation block fits the remaining tail");
                        render(slice);
                        singleTail = singleTail && output.heldTailFrames==slice;
                        std::copy_n(output.left.begin(),slice,left.begin()+consumed);
                        std::copy_n(output.right.begin(),slice,right.begin()+consumed);
                        std::copy_n(output.left64.begin(),slice,left64.begin()+consumed);
                        std::copy_n(output.right64.begin(),slice,right64.begin()+consumed);
                        consumed += slice;
                    }
                    require(consumed == suffix,"the physical callback lengths cover the whole tail");
                    std::copy_n(left.begin(),suffix,output.left.begin());
                    std::copy_n(right.begin(),suffix,output.right.begin());
                    std::copy_n(left64.begin(),suffix,output.left64.begin());
                    std::copy_n(right64.begin(),suffix,output.right64.begin());
                } else {
                    render(suffix);
                    singleTail = output.heldTailFrames==suffix;
                }
                const auto dryOnly = std::memcmp(output.left.data(),expectedLeft.data(),bytes32)==0 &&
                    std::memcmp(output.right.data(),expectedRight.data(),bytes32)==0 &&
                    std::memcmp(output.left64.data(),expectedLeft64.data(),bytes64)==0 &&
                    std::memcmp(output.right64.data(),expectedRight64.data(),bytes64)==0;
                if (coldSavedBody) {
                    std::ranges::fill(expectedLeft,0.f);
                    std::ranges::fill(expectedRight,0.f);
                    std::ranges::fill(expectedLeft64,0.);
                    std::ranges::fill(expectedRight64,0.);
                }
                mixEndpoint(oldStart,activeStart.frame,0,age);
                const auto misses=pages.underrunSamples()-beforeMisses;
                const auto exact=std::memcmp(output.left.data(),expectedLeft.data(),bytes32)==0 &&
                    std::memcmp(output.right.data(),expectedRight.data(),bytes32)==0 &&
                    std::memcmp(output.left64.data(),expectedLeft64.data(),bytes64)==0 &&
                    std::memcmp(output.right64.data(),expectedRight64.data(),bytes64)==0;
                const auto expectedMisses = coldSavedBody ? static_cast<std::uint32_t>(suffix) : 0u;
                require(!dryOnly && output.count == before && exact && misses == expectedMisses,
                        "the native carrier renders each old Fade frame and reports any missing saved body");
                if (nativeEndpointCarry)
                    require(output.leasedWarpCue && output.left64[0] > 0 && output.right64[0] < 0,
                            "the held endpoint uses an actual bounded cue and opposite-signed stereo");
                if (nativeLongCarry && nativeEndpointCarry) {
                    require(output.leasedWarpCue && singleTail && !windowReady(endpoint,1),
                            "one held stereo endpoint and one tail suffice for every physical partition");
                    for (std::size_t frame=0;frame<count;++frame) {
                        require(output.left64[frame]>0 && output.right64[frame]<0 &&
                                (coldSavedBody || (output.left64[frame]>dryLeft[frame] &&
                                                   output.right64[frame]<dryRight[frame])),
                                "each frame gets the correctly signed End sample and its individual Fade weight");
                    }
                }
                if (coldSavedBody) {
                    state.resume.store(true,std::memory_order_release);
                    require(wait([&] {return windowReady(continuation,suffix);}),
                            "the actual cold saved-body dependency can refill independently");
                    return output.leasedWarpCue;
                }
                if (peerStop) {
                    const auto silent = [suffix](const auto& buffer) {
                        return std::ranges::all_of(std::span{buffer}.first(static_cast<std::size_t>(suffix)),
                                                   [](auto value) { return value == 0; });
                    };
                    require((!gridCarriesFade || output.leasedWarpCue) && output.peerCount == 2 &&
                            silent(output.peerL) && silent(output.peerR) &&
                            silent(output.peerL64) && silent(output.peerR64),
                            "the stopped track stays silent while the other track mixes its cold carried endpoint");
                }
                state.resume.store(true,std::memory_order_release);
                require(wait([&] { return windowReady(endpoint,1); }),"rewarm the old endpoint independently before the Stop control");
                if (endStop != ExplicitEndStop::None) {
                    auto runStart = activeStart;
                    auto realEnd = runStart.frame + repeatPeriod;
                    require(realEnd == 6600 && transport.position() == 6192 && !twoTracks &&
                            (mode == "re-pitch" || nativeEndpointMode),
                            "the saved one-shot reaches the exact End with all previous Fades finished");
                    auto terminal = runStart;
                    terminal.frame = realEnd-1;
                    const auto rawFootprint = [&](LaunchWarpPosition window) {
                        struct RawFootprint {
                            std::int64_t first = std::numeric_limits<std::int64_t>::max(), last = -1;
                            std::int64_t page = -1;
                            bool usesPage = false;
                            bool operator==(const RawFootprint&) const = default;
                        } footprint{.page=state.heldPage};
                        const auto placed = pages.player().launchAt(static_cast<double>(window.anchorTick),
                                                                    static_cast<double>(window.anchorSourceTick));
                        const audio::WarpStreamInput input{&footprint,[](void* data,std::int64_t frame,std::uint16_t) noexcept {
                            auto& seen = *static_cast<RawFootprint*>(data);
                            seen.first=std::min(seen.first,frame);
                            seen.last=std::max(seen.last,frame);
                            seen.usesPage = seen.usesPage || (frame>=0 && frame/8192==seen.page);
                            return .5f;
                        }};
                        std::array<float,2> sampledStereo{};
                        require(pages.player().renderFrame(placed,window.frame,input,sampledStereo),
                                "trace the ordinary native interpolation inputs");
                        return footprint;
                    };
                    require(state.heldPage == (textureCarried ? 22 : 21) && rawFootprint(terminal).usesPage &&
                            (!nativeEndpointMode || usesHeldPage(readsAt(terminal))),
                            "the actual processor reads the held raw page at End-1");
                    const auto release = LaunchRequest{LaunchRequestKind::SlotRelease,1,targetScene,targetId,incarnation};
                    require(driver.post(std::array{release}),"release Repeat independently before the Stop arrives");
                    auto beforeStop = output.count;
                    auto runAtEnd = output.edges[beforeStop-1].newRun;
                    const auto clearOracle = [&] {
                        std::ranges::fill(expectedLeft,0.f);
                        std::ranges::fill(expectedRight,0.f);
                        std::ranges::fill(expectedLeft64,0.);
                        std::ranges::fill(expectedRight64,0.);
                    };
                    const auto exactOutput = [&](std::int32_t length) {
                        const auto need = static_cast<std::size_t>(length);
                        return std::memcmp(output.left.data(),expectedLeft.data(),need*sizeof(float)) == 0 &&
                            std::memcmp(output.right.data(),expectedRight.data(),need*sizeof(float)) == 0 &&
                            std::memcmp(output.left64.data(),expectedLeft64.data(),need*sizeof(double)) == 0 &&
                            std::memcmp(output.right64.data(),expectedRight64.data(),need*sizeof(double)) == 0;
                    };
                    const auto makeEndpointCold = [&] {
                        require(windowReady(terminal,1),"the actual page is ready before independent eviction");
                        state.armed.store(false,std::memory_order_release);
                        state.held.store(false,std::memory_order_relaxed);
                        state.evicted.store(false,std::memory_order_relaxed);
                        {
                            const audio::CallbackScope scope;
                            target->prefetchWarp({denseFrame,denseTick,denseTick},{},500);
                        }
                        require(wait([&] {return state.evicted.load(std::memory_order_acquire);}) &&
                                !windowReady(terminal,1),"real worker traffic displaces the actual old endpoint page");
                        state.resume.store(false,std::memory_order_relaxed);
                        state.armed.store(true,std::memory_order_release);
                        {
                            const audio::CallbackScope scope;
                            target->prefetchWarp(terminal,{},1);
                        }
                        require(wait([&] {return state.held.load(std::memory_order_acquire);}) &&
                                !windowReady(terminal,1),"the worker parks before restoring the old raw page");
                    };

                    auto deadline = endStop == ExplicitEndStop::BeforeEnd ? realEnd-10 : realEnd;
                    const auto changedRun = endStop == ExplicitEndStop::ChangedRun;
                    const auto coldLast = endStop == ExplicitEndStop::ColdLastRead || changedRun;
                    const auto playbackEnd = endStop == ExplicitEndStop::ColdLastRead ? realEnd-1 : deadline;
                    auto livePlacement = runStart;
                    livePlacement.frame = transport.position();
                    const auto liveGain = settledWide ? .625f : settledGain || endStop == ExplicitEndStop::NonUnitGain ? .5f : 1.f;
                    if (liveGain != 1.f)
                        require(runtime.postGainEdit(driver,{1,targetId,incarnation,runAtEnd,liveGain,ClipUpdateRate::None}),
                                "apply a real non-unit live gain to the terminal ordinary range");
                    if (settledGain) {
                        constexpr std::int32_t gainLead = 19;
                        require(windowReady(livePlacement,gainLead),"the earlier gain application is resident");
                        clearOracle();
                        renderLaunchAudio(oracle,0,gainLead,reference,0,liveGain,-1,livePlacement);
                        render(gainLead);
                        require(exactOutput(gainLead) && output.count == beforeStop &&
                                driver.readStatus(rows,status) && rows[0].run == runAtEnd,
                                "the actual live gain is already applied before the terminal callback");
                        livePlacement.frame = transport.position();
                    }
                    const auto played = static_cast<std::int32_t>(playbackEnd-livePlacement.frame);
                    require(windowReady(livePlacement,played),"the ordinary outgoing body is readable before eviction");
                    clearOracle();
                    renderLaunchAudio(oracle,0,played,reference,0,liveGain,-1,livePlacement);
                    wideOnlyBody = endStop == ExplicitEndStop::WideOnlyBody || settledWide;
                    splitOrdinaryBody = splitBody;
                    render(played);
                    splitOrdinaryBody = false;
                    const auto playedBytes64 = static_cast<std::size_t>(played)*sizeof(double);
                    const auto exactBody = wideOnlyBody ?
                        std::memcmp(output.left64.data(),expectedLeft64.data(),playedBytes64) == 0 &&
                        std::memcmp(output.right64.data(),expectedRight64.data(),playedBytes64) == 0
                        : exactOutput(played);
                    wideOnlyBody = false;
                    require(exactBody && output.count == beforeStop && pages.underrunSamples() == 0 &&
                            driver.readStatus(rows,status) && rows[0].run == runAtEnd,
                            "the actual signed ordinary playback reaches its cut without changing the run");
                    if (deadline < realEnd) {
                        auto firstUnrolled = terminal;
                        firstUnrolled.frame = deadline;
                        require(rawFootprint(firstUnrolled) != rawFootprint(terminal),
                                "the earlier Stop's first tail frame would advance to different raw coordinates");
                    }

                    const auto last = static_cast<std::size_t>(played-1);
                    const auto oldL = endStop == ExplicitEndStop::WideOnlyBody ? static_cast<float>(output.left64[last])
                        : output.left[last];
                    const auto oldR = endStop == ExplicitEndStop::WideOnlyBody ? static_cast<float>(output.right64[last])
                        : output.right[last];
                    if (changedRun) {
                        global = LaunchQuantization::None;
                        post(targetScene,targetId);
                        render(fadeFrames+1);
                        require(output.count == beforeStop+1 && output.edges[beforeStop].sample == realEnd &&
                                output.edges[beforeStop].oldRun == runAtEnd &&
                                output.edges[beforeStop].newRun != runAtEnd && output.edges[beforeStop].newClip == targetId,
                                "a fresh real press at the first End replaces the observed run");
                        const auto& restarted = output.edges[beforeStop++];
                        runAtEnd = restarted.newRun;
                        runStart = {restarted.sample,restarted.tick,restarted.sourceTick};
                        realEnd = runStart.frame + repeatPeriod;
                        deadline = realEnd;
                        terminal = runStart;
                        terminal.frame = realEnd-1;
                        require(rawFootprint(terminal).usesPage,"the new run's End still needs the actual raw page");
                        require(driver.post(std::array{release}),"release Repeat on the new live run");
                        auto lastBody = runStart;
                        lastBody.frame = transport.position();
                        const auto bodyFrames = static_cast<std::int32_t>(terminal.frame-lastBody.frame);
                        require(windowReady(lastBody,bodyFrames),"the restarted body stays warm before its own End");
                        clearOracle();
                        renderLaunchAudio(oracle,0,bodyFrames,reference,0,1.f,-1,lastBody);
                        render(bodyFrames);
                        require(exactOutput(bodyFrames) && output.count == beforeStop &&
                                driver.readStatus(rows,status) && rows[0].run == runAtEnd,
                                "the different run plays its independent ordinary body before the Stop");
                    }
                    if (!residentPendingGain) makeEndpointCold();
                    if (coldLast) {
                        const auto lastBodyMisses = pages.underrunSamples();
                        render(1);
                        require(pages.underrunSamples() == lastBodyMisses+1 && output.left[0] == 0 && output.right[0] == 0,
                                "the last ordinary sample was genuinely unavailable");
                    }
                    require(transport.position() == deadline && windowReady(terminal,1) == residentPendingGain,
                            "the actual endpoint residency is known when the independent Stop is posted");
                    if (pendingGain)
                        require(runtime.postGainEdit(driver,{1,targetId,incarnation,runAtEnd,.875f,ClipUpdateRate::None}),
                                "a different gain edit arrives after the last observation and before Stop");
                    inspectStop = settledGain;
                    const auto kind = endStop == ExplicitEndStop::StopAll
                        ? LaunchRequestKind::StopAll : LaunchRequestKind::StopTrack;
                    const auto request = kind == LaunchRequestKind::StopAll
                        ? LaunchRequest{kind,{},{},{},incarnation} : LaunchRequest{kind,1,{},{},incarnation};
                    global = LaunchQuantization::None;
                    if (endStop == ExplicitEndStop::StreamGap) streamBias = 1;
                    require(driver.post(std::array{request}),"post the real Stop after the raw page is cold");

                    auto tailPlacement = runStart;
                    tailPlacement.frame = deadline;
                    constexpr auto stopFrames = fadeFrames+23;
                    const auto missesBefore = pages.underrunSamples();
                    if (endStop == ExplicitEndStop::SplitStop) {
                        std::array<float,stopFrames> left{},right{};
                        std::array<double,stopFrames> left64{},right64{};
                        std::ptrdiff_t written = 0;
                        for (const auto frames : {1,73,stopFrames-74}) {
                            render(frames);
                            std::copy_n(output.left.begin(),frames,left.begin()+written);
                            std::copy_n(output.right.begin(),frames,right.begin()+written);
                            std::copy_n(output.left64.begin(),frames,left64.begin()+written);
                            std::copy_n(output.right64.begin(),frames,right64.begin()+written);
                            written += frames;
                        }
                        std::copy_n(left.begin(),stopFrames,output.left.begin());
                        std::copy_n(right.begin(),stopFrames,output.right.begin());
                        std::copy_n(left64.begin(),stopFrames,output.left64.begin());
                        std::copy_n(right64.begin(),stopFrames,output.right64.begin());
                    } else render(stopFrames);
                    const auto stopTailMisses = pages.underrunSamples()-missesBefore;
                    clearOracle();
                    mixLaunchAudioTail(oracle,0,stopFrames,*reference,0,liveGain,0,deadline-runStart.frame,tailPlacement);
                    if (!coldLast && liveGain == 1.f) {
                        bool heldMatches = true;
                        for (std::int32_t frame=0;frame<fadeFrames;++frame) {
                            const auto index=static_cast<std::size_t>(frame);
                            const auto gain = 1.-fadeInGain(frame);
                            heldMatches = heldMatches && expectedLeft[index] == oldL*static_cast<float>(gain) &&
                                expectedRight[index] == oldR*static_cast<float>(gain) &&
                                expectedLeft64[index] == static_cast<double>(oldL)*gain &&
                                expectedRight64[index] == static_cast<double>(oldR)*gain;
                        }
                        require(heldMatches == (deadline == realEnd) && oldL > 0.f && oldR < 0.f,
                                "the actual settled body frame generates the resident clamped tail in both widths only at End");
                    }
                    const auto exactStopPcm = exactOutput(stopFrames);
                    const auto& stopEdge = output.edges[beforeStop];
                    require(output.count == beforeStop+1 && stopEdge.sample == deadline && stopEdge.offset == 0 &&
                            stopEdge.oldClip == targetId && stopEdge.oldRun == runAtEnd && stopEdge.newClip == 0 &&
                            driver.readStatus(rows,status) && rows[0].queued.action == LaunchQueuedAction::None &&
                            rows[0].clip == 0 && windowReady(terminal,1) == residentPendingGain,
                            "the user Stop owns its exact deadline independently of endpoint availability");
                    const auto silenceAfterFade = [&](const auto& channel) {
                        return std::ranges::all_of(std::span(channel).subspan(fadeFrames,stopFrames-fadeFrames),
                                                   [](auto value){return value==0;});
                    };
                    require(silenceAfterFade(output.left) && silenceAfterFade(output.right) &&
                            silenceAfterFade(output.left64) && silenceAfterFade(output.right64),
                            "both render widths are silent after the configured Fade while the worker is still parked");
                    const auto carriedGainExpected = endStop == ExplicitEndStop::SettledHalf || settledWide;
                    const auto exactExpected = endStop == ExplicitEndStop::AfterWarmBody ||
                        endStop == ExplicitEndStop::WideOnlyBody || endStop == ExplicitEndStop::SplitStop ||
                        residentPendingGain || carriedGainExpected;
                    if (settledGain)
                        require(output.observedStopFrames == (carriedGainExpected ? fadeFrames : 0),
                                "only the settled whole-callback gain may use the observed endpoint");
                    require(exactExpected ? exactStopPcm && stopTailMisses==0 :
                            !exactStopPcm && stopTailMisses==static_cast<std::uint32_t>(fadeFrames),
                            "only the actual already-rendered exact End makes this cold Stop Fade exact");
                    state.resume.store(true,std::memory_order_release);
                    require(wait([&] {return windowReady(terminal,1);}),"restore the real endpoint independently");
                    render(stopFrames);
                    require(output.count == beforeStop+1 &&
                            std::ranges::all_of(std::span(output.left).first(stopFrames),[](auto value){return value==0;}) &&
                            std::ranges::all_of(std::span(output.right).first(stopFrames),[](auto value){return value==0;}) &&
                            std::ranges::all_of(std::span(output.left64).first(stopFrames),[](auto value){return value==0;}) &&
                            std::ranges::all_of(std::span(output.right64).first(stopFrames),[](auto value){return value==0;}) &&
                            allocations==0 && audio::callbackFileIo==0,
                            "refill does not replay the stopped run and the entire callback remains real-time clean");
                    return true;
                }
            }
            if (firstGapOnly) {
                if (fadedInitialGap) {
                    const auto gap = starts.back().frame-due-inheritedFramesAtCut;
                    if (overlapInitialFade) {
                        require(gap == fadeFrames-2 && pages.player().sourceEndsAt(loopEnd) && !output.leasedWarpCue &&
                                allocations == 0 && audio::callbackFileIo == 0,
                                "a first grid arriving during the inherited Fade declines compact admission");
                        return false;
                    }
                    const auto silenceStart = static_cast<std::size_t>(inheritedFramesAtCut+fadeFrames);
                    const auto silenceEnd = static_cast<std::size_t>(starts.back().frame-due);
                    const auto silent = [](float value) { return value == 0.0f; };
                    require(gap > fadeFrames &&
                            std::ranges::all_of(active(output.left).subspan(silenceStart,silenceEnd-silenceStart),silent) &&
                            std::ranges::all_of(active(output.right).subspan(silenceStart,silenceEnd-silenceStart),silent),
                            "real signed stereo silence follows the complete inherited End Fade before arrival");
                    if (fadedGapSpill) {
                        require(fadeFrames-(transport.position()-gridPlacements.back().frame) == 1 &&
                                !output.leasedWarpCue && allocations == 0 && audio::callbackFileIo == 0,
                                "a final one-sample spill leaves this gap outside carried admission");
                        return false;
                    }
                }
                require(driver.readStatus(rows,status) && rows[0].clip == targetId &&
                        !LaunchAudioCarryTestAccess::firstTrackLeasedWarpCue(runtime) &&
                        windowReady(cue,static_cast<std::int32_t>(inheritedFramesAtCut)) &&
                        allocations == 0 && audio::callbackFileIo == 0,
                        "both body windows are released after the exact mixed callback");
                if (!firstGapEndTie && !midBodyFade) return output.leasedWarpCue;
            }
            if (gridAfterOneShotEnd) {
                const auto before = output.count;
                const auto last = gridPlacements.back();
                const auto nextReset = last.frame+repeatPeriod;
                const auto sample = transport.position();
                const auto silent = [](float value) { return value == 0.0f; };
                const auto bothSilent = [&](std::size_t frames) {
                    return std::ranges::all_of(std::span(output.left).first(frames),silent) &&
                        std::ranges::all_of(std::span(output.right).first(frames),silent);
                };
                const auto lastFadeEnd = last.frame+endPeriod+(fadedBodyGaps ? fadeFrames : 0);
                if (fadedBodyGapOverlap || fadedBodyGapSpill) {
                    const auto gap = repeatPeriod-endPeriod;
                    require(!output.leasedWarpCue && pages.player().sourceEndsAt(loopEnd) &&
                            (fadedBodyGapOverlap ? gap == fadeFrames-2 : gap > fadeFrames && lastFadeEnd == sample+1) &&
                            allocations == 0 && audio::callbackFileIo == 0,
                            "overlapping natural Fades and an independent final spill are outside this cue");
                    return false;
                }
                if (fadedBodyGaps) {
                    const auto silenceFrom = static_cast<std::size_t>(endPeriod+fadeFrames);
                    const auto silenceFrames = static_cast<std::size_t>(repeatPeriod)-silenceFrom;
                    for (const auto saved : wraps) {
                        const auto previousGrid = static_cast<std::size_t>(saved.frame-due-repeatPeriod);
                        require(std::ranges::all_of(active(output.left).subspan(previousGrid+silenceFrom,silenceFrames),silent) &&
                                std::ranges::all_of(active(output.right).subspan(previousGrid+silenceFrom,silenceFrames),silent),
                                "each complete natural Fade leaves exact stereo silence before its next grid");
                    }
                }
                require(sample > lastFadeEnd && sample < nextReset &&
                        driver.readStatus(rows,status) && rows[0].clip == 0 &&
                        !LaunchAudioCarryTestAccess::firstTrackLeasedWarpCue(runtime) &&
                        windowReady(cue,static_cast<std::int32_t>(endPeriod)),
                        "the finished callback frees its exact body lease while the one-shot is naturally idle");
                if (attempt == Attempt::ResumeAcrossGap) {
                    const LaunchWarpPosition nextCue{nextReset,tickAt(nextReset),start};
                    constexpr std::int64_t denseFrame = 500;
                    const auto denseTick = ticksForFrames(denseFrame);
                    const auto bodyFrames = static_cast<std::int32_t>(endPeriod);
                    state.evicted.store(false,std::memory_order_relaxed);
                    {
                        const audio::CallbackScope scope;
                        target->prefetchWarp({denseFrame,denseTick,denseTick},{},500);
                    }
                    require(wait([&] { return state.evicted.load(std::memory_order_acquire) && !windowReady(nextCue,bodyFrames); }),
                            "ordinary worker traffic can evict the whole body suffix while the former one-shot is idle");
                    {
                        const audio::CallbackScope scope;
                        target->prefetchWarp(nextCue,{},bodyFrames);
                    }
                    through(nextReset);
                    require(output.count == before && bothSilent(static_cast<std::size_t>(nextReset-sample)),
                            "the held next Start makes no sound before its projected grid");
                    require(wait([&] { return windowReady(nextCue,bodyFrames); }),
                            "the next one-shot can acquire its worker body again");
                    std::ranges::fill(expectedLeft,0.0f);
                    std::ranges::fill(expectedRight,0.0f);
                    const auto body = static_cast<std::int32_t>(endPeriod);
                    renderLaunchAudio(oracle,0,body,reference,0,1.0f,fadedBodyGaps ? 0 : -1,nextCue);
                    if (fadedBodyGaps) {
                        auto tail = nextCue;
                        tail.frame += body;
                        mixLaunchAudioTail(oracle,body,repeatPeriod-body,*reference,0,1,0,body,tail);
                    }
                    render(static_cast<std::int32_t>(repeatPeriod));
                    const auto frames = static_cast<std::size_t>(repeatPeriod);
                    require(output.count == before+2 && output.edges[before].oldClip == 0 &&
                            output.edges[before].newClip == targetId && output.edges[before].sample == nextReset &&
                            output.edges[before+1].oldClip == targetId && output.edges[before+1].newClip == 0 &&
                            output.edges[before+1].sample == nextReset+endPeriod &&
                            std::ranges::equal(std::span(output.left).first(frames),std::span(expectedLeft).first(frames)) &&
                            std::ranges::equal(std::span(output.right).first(frames),std::span(expectedRight).first(frames)),
                            "the next held grid plays the exact new body and its following silent gap");
                } else {
                    global = LaunchQuantization::ThirtySecond;
                    const auto kind = stopAfterBurst ? LaunchRequestKind::StopTrack : LaunchRequestKind::SlotRelease;
                    const auto request = stopAfterBurst ? LaunchRequest{kind,1,{},{},incarnation}
                        : LaunchRequest{kind,1,targetScene,targetId,incarnation};
                    require(driver.post(std::array{request}),"cancel the held Repeat while the track is naturally silent");
                    for (unsigned block = 0; block < 2; ++block) {
                        render(framesPerBlock);
                        require(output.count == before && bothSilent(static_cast<std::size_t>(framesPerBlock)),
                                "Stop or Release in the gap keeps every later grid silent");
                    }
                }
                if (earlyCrop || lateEndTick)
                    require(!output.leasedWarpCue,"an authored crop one tick away cannot certify the silent-gap lease");
                require(allocations == 0 && audio::callbackFileIo == 0 && pages.underrunSamples() == 0,
                        "scheduled silent gaps stay off the callback heap and disk with no missing body samples");
                return output.leasedWarpCue;
            }
            if (exactRepeatWindow) {
                const auto before = output.count;
                const auto last = gridPlacements.back();
                const auto sample = transport.position();
                if (gridCarryPairedBank || otherNativeFadeSpill) {
                    const auto expectedSpill = nativeEndpointMode ? nativeSpillFrames : 1;
                    require(fadeFrames-(sample-last.frame) == expectedSpill && !output.leasedWarpCue &&
                            allocations == 0 && audio::callbackFileIo == 0,
                            otherNativeFadeSpill ? "an unsupported native Fade spill declines a carried reservation"
                                           : "a paired bank declines the scheduled carried Fade reservation");
                    return false;
                }
                const auto nextReset = last.frame+repeatPeriod;
                if (midBodyFadeWithoutGap)
                    require(nextReset == 7200 && last.frame+endPeriod == 7480,
                            "the tied Stop and independent natural End own distinct exact samples");
                if (stopAfterBurst) {
                    if (endDriven) through(nextReset);
                    else global = LaunchQuantization::ThirtySecond;
                    const auto stopOffset = static_cast<std::size_t>(nextReset-transport.position());
                    const std::array stop{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}};
                    require(driver.post(stop),"queue a track Stop at the next Repeat deadline");
                    render(framesPerBlock);
                    const auto silent = [](float value) { return value == 0.0f; };
                    if (fadedEndRepeat || firstGapEndTie) {
                        std::ranges::fill(expectedLeft,0.0f);
                        std::ranges::fill(expectedRight,0.0f);
                        std::ranges::fill(expectedLeft64,0.0);
                        std::ranges::fill(expectedRight64,0.0);
                        if (fadedGridAtOneShotEnd || firstGapEndTie) {
                            const LaunchWarpPosition held{sample,last.anchorTick,last.anchorSourceTick};
                            const auto prefix = static_cast<std::int32_t>(stopOffset);
                            renderLaunchAudio(oracle,0,prefix,reference,0,1.0f,-1,held);
                            if (fadedGridAtOneShotEnd) mixFadeIn(0,prefix,sample-last.frame);
                        }
                        if (midBodyFade) {
                            auto tail = last;
                            tail.frame = nextReset;
                            const auto offset = static_cast<std::int32_t>(stopOffset);
                            mixLaunchAudioTail(oracle,offset,framesPerBlock-offset,*reference,0,1,0,nextReset-last.frame,tail);
                        } else if (fadedEndRepeat) mixEndpoint(last,nextReset,static_cast<std::int64_t>(stopOffset));
                    }
                    const auto outputStopped = fadedEndRepeat || firstGapEndTie
                        ? matchesPcm(output.left,expectedLeft) && matchesPcm(output.right,expectedRight) &&
                          (!crossTail || (matchesPcm(output.left64,expectedLeft64) && matchesPcm(output.right64,expectedRight64))) &&
                          pages.underrunSamples() == 0
                        : std::ranges::all_of(active(output.left).subspan(stopOffset),silent) &&
                          std::ranges::all_of(active(output.right).subspan(stopOffset),silent);
                    require(output.count == before+1 && output.edges[before].newClip == 0 &&
                            output.edges[before].sample == nextReset && outputStopped,
                            "Stop owns the next Repeat deadline and prevents the saved-Start reset");
                    render(framesPerBlock);
                    require(output.count == before+1 && std::ranges::all_of(active(output.left),silent) &&
                            std::ranges::all_of(active(output.right),silent),
                            "both channels stay silent through all later Repeat deadlines");
                } else {
                    const std::array release{LaunchRequest{LaunchRequestKind::SlotRelease,1,targetScene,targetId,incarnation}};
                    require(driver.post(release),"release the held Repeat before its next grid");
                    render(framesPerBlock);
                    std::ranges::fill(expectedLeft,0);
                    std::ranges::fill(expectedRight,0);
                    std::ranges::fill(expectedLeft64,0.0);
                    std::ranges::fill(expectedRight64,0.0);
                    const LaunchWarpPosition held{sample,last.anchorTick,last.anchorSourceTick};
                    const auto releasedEnd = midBodyFade ? last.frame+endPeriod :
                        gridLoopHold ? last.frame+sampleAt(loopEnd)-sampleAt(start) : nextReset;
                    if (gridLoopHold)
                        require((gridAtLoopEnd ? nextReset == releasedEnd : nextReset < releasedEnd) &&
                                releasedEnd < sample+framesPerBlock,
                                "the canceled grid is at or before the real Loop End inside the Release callback");
                    const auto expectedFrames = (endDriven || gridLoopHold || croppedGridOneShot)
                        ? static_cast<std::int32_t>(releasedEnd-sample) : framesPerBlock;
                    renderLaunchAudio(oracle,0,expectedFrames,reference,0,1.0f,-1,held);
                    if (fadedEndRepeat && !loopHold) mixEndpoint(last,releasedEnd,expectedFrames);
                    auto continued = output.count == before;
                    if (loopHold) {
                        const auto loopFrames = sampleAt(loopEnd)-sampleAt(loopBegin);
                        const auto cutoff = sample+framesPerBlock;
                        std::uint64_t ordinaryWraps = 0;
                        for (auto head = releasedEnd; head < cutoff; head += loopFrames) {
                            const LaunchWarpPosition loop{head,tickAt(head),loopBegin};
                            renderLaunchAudio(oracle,static_cast<std::int32_t>(head-sample),
                                static_cast<std::int32_t>(std::min(cutoff-head,loopFrames)),reference,0,1.0f,-1,loop);
                            ++ordinaryWraps;
                        }
                        continued = continued && driver.readStatus(rows,status) && rows[0].clip == targetId &&
                            rows[0].run == output.edges[before-1].newRun && rows[0].completedLoops == ordinaryWraps &&
                            rows[0].loopStartTick == loopBegin && loopBegin != start;
                    } else if (endDriven || croppedGridOneShot) {
                        continued = output.count == before+1 && output.edges[before].newClip == 0 &&
                            output.edges[before].sample == releasedEnd;
                    }
                    require(continued && matchesPcm(output.left,expectedLeft) && matchesPcm(output.right,expectedRight) &&
                            (!crossTail || (matchesPcm(output.left64,expectedLeft64) && matchesPcm(output.right64,expectedRight64))) &&
                            pages.underrunSamples() == 0,
                            loopHold ? "Release keeps the same run and resumes exact ordinary Loop Begin in both channels"
                                     : "Release cancels later resets and the final saved-Start run continues to its natural End");
                    if (firstGapEndTie || midBodyFade) {
                        const auto silent = [](float value) { return value == 0.0f; };
                        render(framesPerBlock);
                        require(output.count == before+1 && std::ranges::all_of(active(output.left),silent) &&
                                std::ranges::all_of(active(output.right),silent) && pages.underrunSamples() == 0,
                                "Release at the saved End tie cancels every subsequent grid");
                    }
                }
            }
            if (laterRepeat) {
                through(starts.back().frame);
                require(output.count == 3 && windowReady(starts.back(),framesPerBlock),
                        "ordinary native read-ahead retains saved Start through the deferred deadline");
                render(framesPerBlock);
                require(output.count == 4 && output.edges[3].oldClip == targetId &&
                        output.edges[3].newClip == targetId && output.edges[3].sample == starts.back().frame &&
                        output.edges[3].sourceTick == start && output.edges[3].offset == 0 &&
                        output.edges[3].newRun != output.edges[2].newRun,
                        "the later callback restarts at exact saved Start on the original deadline");
                renderLaunchAudio(oracle,0,framesPerBlock,reference,0,1.0f,-1,starts.back());
                require(std::ranges::equal(active(output.left),active(expectedLeft)) &&
                        std::ranges::equal(active(output.right),active(expectedRight)) && pages.underrunSamples() == 0,
                        "the deferred restart callback matches the resident saved Start");
            }
        }
        require(allocations == 0 && audio::callbackFileIo == 0,"immediate native cue work stays off the callback");
        if (earlyCrop || lateEndTick)
            require(!output.leasedWarpCue,"a rounded sample alone cannot certify an authored End at a different tick");
        return output.leasedWarpCue;
    };
    if (priorFade) {
        run(Attempt::Warm);
        if (gridCarryPriorTail) std::puts("PASS -- a competing Fade declines the scheduled one-shot carrier");
        return;
    }
    if (crossTail) {
        run(Attempt::Warm);
        if (coldSavedBody || endStop != ExplicitEndStop::None) return;
        if (twoTracks && !peerStop) {
            std::printf("PASS -- two-track carried Fade refuses the %s control\n",
                        peer == CarriedFadePeer::SavedFade ? "saved Fade" :
                        peer == CarriedFadePeer::LiveFade ? "older live Fade" : "surviving prior tail");
            return;
        }
        if (gridCarriesFade) run(Attempt::ColdStart);
        run(Attempt::Stop);
        std::printf("PASS -- exact Float32/Float64 %s carried Fade and tied Stop after %u resets%s\n",
                    gridCarriesFade ? "scheduled one-shot" : "native",
                    expectedResets,peerStop ? " with an independent no-Fade track Stop" : "");
        return;
    }
    if (gridCarryPairedBank || otherNativeFadeSpill) {
        run(Attempt::Warm);
        if (otherNativeFadeSpill)
            std::printf("PASS -- native %.*s Fade spill declines a carried reservation\n",
                        static_cast<int>(mode.size()),mode.data());
        else std::puts("PASS -- a paired bank declines the scheduled one-shot carrier");
        return;
    }
    if (midBodyFadeSpill) {
        run(Attempt::Warm);
        std::puts("PASS -- inherited and saved unrolled Fades refuse a one-sample carry");
        return;
    }
    if (fadedGapSpill || fadedBodyGapOverlap || fadedBodyGapSpill) {
        run(Attempt::Warm);
        std::puts(fadedGapSpill ? "PASS -- an inherited Fade and gap decline the final one-sample carry" :
                  fadedBodyGapOverlap ? "PASS -- repeated one-shot Fades decline a two-sample overlap" :
                                        "PASS -- repeated one-shot Fades decline the final one-sample spill");
        return;
    }
    const auto leasedWarmCue = run(Attempt::Warm);
    if (activeRampStop) return;
    run(Attempt::ColdStart);
    if (checkedGridWindow) require(leasedWarmCue,"the warm exact grid used the bounded native cue reservation");
    if (midBodyFadeWithoutGap) {
        run(Attempt::Stop);
        run(Attempt::EarlyCrop);
        run(Attempt::LateEndTick);
        std::puts("PASS -- exact inherited and saved unrolled native Fades with no initial gap");
        return;
    }
    if (firstGapOnly) {
        if (singleGridGap)
            require(run(Attempt::ColdUnusedTail),"a cold saved suffix beyond the callback does not enter the lease");
        run(Attempt::StopInInitialGap);
        run(Attempt::ReleaseInInitialGap);
        if (firstGapEndTie || midBodyFade) {
            run(Attempt::Stop);
            if (fadedInitialGap && !midBodyFade) run(Attempt::OverlapInitialFade);
            run(Attempt::EarlyCrop);
            run(Attempt::LateEndTick);
            if (midBodyFade)
                std::puts("PASS -- exact inherited Fade and gap before six saved starts with unrolled Fades");
            else std::printf("PASS -- exact %.0f BPM native first gap followed by %u saved subdivision Starts on their End grid%s\n",
                             bpm,expectedResets,fadedInitialGap ? " with complete Fades" : "");
            return;
        }
        if (shortGapBurst) {
            if (gesture == NativeLegatoGesture::HeldThreeGridOneShotInitialGap) run(Attempt::LateEndTick);
            std::printf("PASS -- exact %.0f BPM native initial gap and %u saved subdivision Starts\n",bpm,expectedResets);
        } else {
            std::puts(singleGridGap
                ? "PASS -- 120 BPM native gap and one exact saved prefix with a cold unused suffix"
                : "PASS -- exact native inherited suffix, initial silent gap and six saved subdivision Starts");
        }
        return;
    }
    if (fadedBodyGaps) {
        run(Attempt::StopInInitialGap);
        run(Attempt::ReleaseInInitialGap);
    }
    if (gridLoopAfterWrap && !gridAtLoopEnd) run(Attempt::ColdLoopBegin);
    if (fadedEndRepeat && !fadedGridAtOneShotEnd) run(Attempt::ColdFadedEndpoint);
    if (!cropAtLoopEnd && ((expectedResets == 5 && !endDriven) || (gridLoopAfterWrap && expectedResets == 2)))
        run(Attempt::ForecastOrder);
    if (singleEnd) run(Attempt::ColdUnusedTail);
    if (gridAfterOneShotEnd || expectedResets == 6 || singleEnd ||
        (endDriven && expectedResets == 2) || (gridLoopAfterWrap && expectedResets == 4))
        run(Attempt::Stop);
    if (gridAfterOneShotEnd) run(Attempt::ResumeAcrossGap);
    if (inheritedGridAtLoopEnd || firstGridTiesAfterOneWrap || gridAfterOneShotEnd) run(Attempt::EarlyCrop);
    if (croppedGridOneShot) run(Attempt::LateEndTick);
    if (cropAtLoopEnd) {
        const std::array shorterEnds{std::pair{std::int64_t{1},std::int64_t{0}},
                                     std::pair{ticksForFrames(1),std::int64_t{1}}};
        for (const auto& [ticksBefore,framesBefore] : shorterEnds) {
            SQLite::Statement end(fixture.store->db(),"UPDATE clip_properties SET end_marker_ticks=? WHERE clip_id=106");
            end.bind(1,loopEnd-ticksBefore);
            end.exec();
            const auto earlierBank = prepare(false);
            const auto* earlierClip = earlierBank->clip(targetId);
            const auto entries = earlierBank->view().slots;
            const auto saved = std::ranges::find(entries,targetId,&LaunchSlot::clip);
            require(earlierClip && earlierClip->warpPageReader() && saved != entries.end() &&
                    saved->endTick == loopEnd-ticksBefore && saved->loopEndTick == loopEnd,
                    "an earlier authored End retains the original saved loop geometry");
            const auto& earlier = earlierClip->warpPageReader()->player();
            require(!earlier.sourceEndAtLeast(loopEnd) &&
                    earlier.launchAt(0,0).endFrame == sampleAt(loopEnd)-framesBefore,
                    "the reader distinguishes an earlier source tick even when its sample rounds to Loop End");
        }
        std::printf("Exact cropped Loop End: ");
    }
    if (shortSilentGapBurst) {
        std::printf("PASS -- %u exact %.0f BPM native restarts across cropped one-shot silence\n",expectedResets,bpm);
        return;
    }
    if (shortFadedGapBurst) {
        std::printf("PASS -- %u exact %.0f BPM native restarts across complete one-shot Fades and silence\n",expectedResets,bpm);
        return;
    }
    std::printf("PASS -- %s native %.*s %s reused warm pages and a refused cue never replayed\n",
                singleFadedBodyGap ? "one 120 BPM subdivision restart across complete one-shot Fades and silence" :
                fadedBodyGaps ? "six subdivision restarts across complete one-shot Fades and silence" :
                fadedGridAtOneShotEnd ? "six subdivision resets with complete Fades at the exact one-shot End" :
                gridAfterOneShotEnd ? "six exact subdivision restarts after cropped one-shot silence" :
                croppedGridOneShot ? "six subdivision resets tied to the exact cropped one-shot End" :
                firstGridTiesAfterOneWrap ? "six subdivision resets with the first tied after one ordinary wrap" :
                firstGridTiesAfterFourWraps ? "six subdivision resets with the first tied after four ordinary wraps" :
                gridAtLoopEnd ? "six exact subdivision and Loop End ties after five ordinary wraps" :
                inheritedGridAtLoopEnd ? "six subdivision resets with the first exactly tied to the inherited Loop End" :
                manyOrdinaryWraps ? (expectedResets == 5 ? "five grid resets after four ordinary wraps" : "six grid resets after six ordinary wraps") :
                twoOrdinaryWraps ? (expectedResets == 5 ? "five grid resets after two ordinary wraps" : "six grid resets after two ordinary wraps") :
                gridLoopAfterWrap ? std::array{"two grid resets after one ordinary wrap","three grid resets after one ordinary wrap",
                                               "four grid resets after one ordinary wrap","five grid resets after one ordinary wrap",
                                               "six grid resets after one ordinary wrap"}[expectedResets-2] :
                gridLoopHold ? (expectedResets == 5 ? "five grid resets before Loop End" : "six grid resets before Loop End") :
                fadedLoopRepeat ? "six exact cropped Loop End resets with Fade" :
                loopHold ? (singleEnd ? "one held Loop-End reset" : "six held Loop-End resets") :
                fadedEndRepeat ? "six exact cropped End resets with Fade" :
                endDriven ? std::array{"one End-driven repeat","two End-driven repeats","three End-driven repeats",
                                       "four End-driven repeats","five End-driven repeats","six End-driven repeats"}[expectedResets-1] :
                expectedResets == 6 ? "six-grid quantized" : expectedResets == 5 ? "five-grid quantized" : expectedResets == 4 ? "four-grid quantized" : expectedResets == 3 ? "three-grid quantized" :
                expectedResets == 2 ? "two-grid quantized" : deferred ? "deferred quantized" : immediateDeferred ? "deferred immediate" :
                afterWrap ? "quantized after wrap" : quantized ? "quantized" : "immediate",
                static_cast<int>(mode.size()),mode.data(),
                repeat ? "held Repeat" : "Legato");
}

void pagedLegatoWithoutLead(Fixture& fixture) {
    constexpr std::uint32_t rate = 48'000;
    constexpr std::int64_t targetId = 106, sceneId = 60;
    constexpr std::uint64_t incarnation = 89;
    constexpr std::size_t sourceFrames = 64'000;
    const auto valueAt = [](std::int64_t frame) { return 0.25f + static_cast<float>(frame % 4096) / 8192.0f; };
    {
        std::vector<float> waveform(sourceFrames);
        for (std::size_t frame = 0; frame < waveform.size(); ++frame)
            waveform[frame] = valueAt(static_cast<std::int64_t>(frame));
        audio::WavWriter wave(fixture.directory.path() / "short-legato.wav", rate, 1, audio::WavFormat::Float32);
        wave.write(waveform.data(), static_cast<std::uint32_t>(waveform.size()));
        wave.close();
    }
    fixture.store->db().exec(
        "INSERT INTO scenes(id,ord,name) VALUES(60,9,'Immediate paged Legato');"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(6,'short-legato','short-legato.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,loop_enabled,loop_start_ticks,loop_len_ticks) "
        "VALUES(106,1,'audio',0,15375360,1,7687680,7447440);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(106,6,64000);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,60,106);"
        "INSERT INTO clip_launch(clip_id,legato,launch_quant,ram_mode) VALUES(106,1,1,0);");

    // Detain the sole paged source's worker before posting the launch. An
    // audible result must come from pages retained by graph preparation.
    struct WorkerGate { std::atomic<bool> entered{false}, release{false}; } gate;
    const ClipPlayback::RequestSnapshotProbeForTest probe{&gate, [](void* context, std::int64_t) noexcept {
        auto& worker = *static_cast<WorkerGate*>(context);
        worker.entered.store(true, std::memory_order_release);
        while (!worker.release.load(std::memory_order_acquire)) std::this_thread::yield();
    }};
    const auto model = rows::readModel(*fixture.store);
    const auto source = readClipProject(*fixture.store, model, true);
    TempoMap clock;
    clock.events.push_back({0, 120, 0});
    std::vector<std::string> problems;
    const auto program = prepareStoredLaunchProject(*source, clock, rate, 2, blockSize, incarnation, problems);
    const auto* target = program ? program->clip(targetId) : nullptr;
    require(target && target->pageReader() && problems.empty(), "keep short Legato target on bounded disk pages");
    auto& pages = *target->pageReader();
    PagedRender render(program, clock);

    const auto unblock = [](WorkerGate* worker) noexcept { worker->release.store(true, std::memory_order_release); };
    const std::unique_ptr<WorkerGate, decltype(unblock)> unblockOnExit(&gate, unblock);
    pages.setRequestSnapshotProbeForTest(&probe);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!gate.entered.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    require(gate.entered.load(std::memory_order_acquire), "hold the paged worker before a no-lead request");

    const std::array start{LaunchRequest{LaunchRequestKind::ScenePress, {}, 10, {}, incarnation}};
    require(render.driver.post(start), "start the resident outgoing clip");
    do { render.block(); } while (render.transport.position() < 45'000);
    const auto due = render.transport.position();
    const std::array takeOver{LaunchRequest{LaunchRequestKind::SlotPress, 1, sceneId, targetId, incarnation}};
    require(render.driver.post(takeOver), "post the immediate Legato target just before rendering");
    render.block();
    require(render.count == 2 && render.edges[1].newClip == targetId && render.edges[1].sample == due &&
            target->frameForTick(render.edges[1].sourceTick, clock.bpmAt(0)) == due,
            "immediate paged Legato keeps the exact outgoing phase and due sample");
    for (std::size_t frame = 0; frame < render.left.size(); ++frame)
        require(render.left[frame] == valueAt(due + static_cast<std::int64_t>(frame)) &&
                render.right[frame] == render.left[frame],
            "every first-callback sample reaches the retained far phase with the worker held");
    require(pages.underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
        "no-lead Legato needs no underrun, allocation or file I/O on the callback");
    std::printf("PASS -- immediate paged Legato with its worker held starts at %lld\n", static_cast<long long>(due));

    const auto ticks = [](std::int64_t frame) { return (frame * textproj::kPPQ + 12'000) / 24'000; };
    constexpr std::int64_t editSample = 48'000, loopStart = 63'500, loopLength = 12;
    LaunchStatusHeader header;
    std::array<LaunchTrackStatus, 1> status{};
    require(render.driver.readStatus(status, header) && status[0].run != 0,
        "read the short paged clip's active run");
    const auto run = status[0].run;
    const LaunchClipRegionEdit edit{1, targetId, incarnation, run,
        {ticks(loopStart), ticks(sourceFrames), LaunchClipLoopRegion{ticks(loopStart), ticks(loopStart + loopLength)}},
        ClipUpdateRate::Sixteenth};
    auto outside = edit;
    outside.region.end = ticks(sourceFrames + 1);
    require(!render.runtime.postRegionEdit(render.driver, outside, render.transport.position()),
        "refuse a live region ending outside retained audio");
    require(render.runtime.postRegionEdit(render.driver, edit, render.transport.position()),
        "queue a quantized loop beyond the authored loop in the retained bank");
    while (render.transport.position() < editSample + 2 * blockSize) {
        const auto sample = render.transport.position();
        render.block();
        for (std::size_t frame = 0; frame < render.left.size(); ++frame) {
            const auto at = sample + static_cast<std::int64_t>(frame);
            const auto phase = at < editSample ? at : loopStart + (at - editSample) % loopLength;
            require(render.left[frame] == valueAt(phase) && render.right[frame] == render.left[frame],
                "live paged audio follows the edited source phase from its exact quantized sample");
        }
    }
    require(render.count == 2 && render.driver.readStatus(status, header) && status[0].run == run &&
        status[0].loopStartTick == ticks(loopStart) && status[0].loopLengthTicks == ticks(loopStart + loopLength) - ticks(loopStart),
        "the paged loop update publishes on the original run");
    require(pages.underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
        "editing the retained region needs no underrun, callback allocation or file I/O");
    std::printf("PASS -- paged live loop change with its worker held occurs at %lld\n", static_cast<long long>(editSample));

    auto pending = edit;
    pending.region.start = ticks(loopStart - 1);
    require(render.runtime.postRegionEdit(render.driver, pending, render.transport.position()),
        "queue another edit against the currently retained bank");
    fixture.store->db().exec("UPDATE clip_launch SET legato=0 WHERE clip_id=106");
    const auto changedModel = rows::readModel(*fixture.store);
    const auto changedSource = readClipProject(*fixture.store, changedModel, true);
    const auto coldProgram = prepareStoredLaunchProject(*changedSource, clock, rate, 2, blockSize, incarnation, problems);
    const auto* cold = coldProgram ? coldProgram->clip(targetId) : nullptr;
    require(cold && cold->pageReader() && problems.empty(), "publish the same running clip with ordinary paged media");
    LaunchAudioRuntime replacement(coldProgram, {1}, blockSize);
    const auto replacementSample = render.transport.position();
    constexpr std::int64_t authoredLoopStart = 32'000, authoredLoopEnd = 63'000;
    const auto restoredPhase = authoredLoopStart + loopStart +
        (replacementSample - editSample) % loopLength - authoredLoopEnd;
    while (render.transport.position() < 54'000 + blockSize) {
        const auto sample = render.transport.position();
        render.block(&replacement);
        for (std::size_t frame = 0; frame < render.left.size(); ++frame)
            require(render.left[frame] == valueAt(restoredPhase + sample - replacementSample + static_cast<std::int64_t>(frame)),
                "a bank without retained pages restores the authored source and refuses the pending region");
    }
    require(render.count == 2 && render.driver.readStatus(status, header) && status[0].run == run &&
        status[0].loopStartTick == ticks(authoredLoopStart) &&
        cold->pageReader()->underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
        "published cache replacement preserves the run without playing a cold edited range");
}

void ramModes(Fixture& fixture) {
    constexpr std::uint32_t rate = 44'100, length = rate * 4;
    {
        std::vector<float> waveform(static_cast<std::size_t>(length) * 2);
        for (std::uint32_t at = 0; at < length; ++at) {
            const auto value = at < 33'075 ? 0.125f : 0.375f;
            waveform[2 * at] = waveform[2 * at + 1] = value;
        }
        audio::WavWriter wave(fixture.directory.path() / "loop.wav", rate, 2, audio::WavFormat::Float32);
        wave.write(waveform.data(), length);
        wave.close();
    }
    fixture.store->db().exec(
        "INSERT INTO scenes(id,ord,name) VALUES(30,2,'Page loop'),(40,3,'RAM loop');"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(3,'loop','loop.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,content_offset_ticks,loop_enabled,loop_start_ticks,loop_len_ticks) VALUES"
        "(103,1,'audio',0,23063040,11523832,1,5765760,5765760),"
        "(104,1,'audio',0,23063040,11523832,1,5765760,5765760);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(103,3,176400),(104,3,176400);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,30,103),(1,40,104);"
        "INSERT INTO clip_launch(clip_id,ram_mode) VALUES(103,0),(104,1);");

    const auto model = rows::readModel(*fixture.store);
    const auto source = readClipProject(*fixture.store, model, true);
    std::vector<std::string> problems;
    TempoMap clock;
    clock.events.push_back({0, 120, 0});
    const auto project = prepareStoredLaunchProject(*source, clock, 48000, 2, blockSize, 87, problems);
    const auto* paged = project ? project->clip(103) : nullptr;
    const auto* resident = project ? project->clip(104) : nullptr;
    require(problems.empty() && paged && resident && paged->pageReader() && !resident->pageReader() &&
        paged->bytes() == 0 && resident->bytes() == resident->frames() * 2 * sizeof(float) &&
        paged->pageReader()->pageBytesCeiling() < resident->bytes(), "RAM setting selects full PCM or bounded pages");

    const auto launchLoop = [&](std::int64_t id) {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*fixture.store, {}, SessionSpec{2, 48000, blockSize}))
            throw std::runtime_error(session.error());
        const auto command = scene(id, session.launchIncarnation());
        require(OpJournal(*fixture.store).commit(command).ok, "queue loop scene");
        Render render{session};
        render.block();
        return render.left;
    };
    const auto fromPages = launchLoop(30);
    const auto fromRam = launchLoop(40);
    require(fromPages == fromRam && std::abs(fromPages[31] - 0.375f) < 0.0001f &&
        std::abs(fromPages[32] - 0.125f) < 0.0001f, "both modes resample and wrap on exact frame 32");
    require(allocations == 0 && audio::callbackFileIo == 0, "paged loop renders without callback allocations or file calls");
    std::printf("PASS -- RAM mode %llu resident bytes versus a %llu-byte audio-page cap, loop wraps at frame 32\n",
        static_cast<unsigned long long>(resident->bytes()),
        static_cast<unsigned long long>(paged->pageReader()->pageBytesCeiling()));
}
namespace authoredNativeFollow {

constexpr std::uint32_t sampleRate = 48000, nativeOldFrames = 192000, nativeNewFrames = 480000;
constexpr std::int32_t blockSize = 257;
constexpr std::int64_t q = textproj::kPPQ;
constexpr std::int64_t oldStart = q/4, oldHead = q, oldEnd = 11*q/4, targetStart = 2*q, sourceEnd = 8*q;
constexpr std::int64_t dueTick = 3*q, wrapTick = oldEnd-oldStart;
constexpr std::int64_t exactCut = 60000, exactWrap = 51000, roundedCut = 59978, roundedWrap = 50983;
constexpr std::int64_t oldSourceAtCut = 3*q/2, targetCue = targetStart + oldSourceAtCut-oldStart;
constexpr std::int64_t nativeCueFrame = 195000, nativeCuePage = nativeCueFrame/8192;
constexpr std::uint64_t incarnation = 71;

void require(bool ok, const char* label) { if (!ok) throw std::runtime_error(label); }

struct StoreFixture {
    test::TempDirectory files{"native-linked-step","saved"};
    std::unique_ptr<Store> store;
    StoreFixture(bool manual, bool rounded) {
        StoreError error{};
        store = Store::createEmpty(files.path()/"song.adi",error);
        require(static_cast<bool>(store), "open saved project");
        test::applySessionSchema(store->db());
        write("outgoing.wav",nativeOldFrames,true);
        write("incoming.wav",nativeNewFrames,false);
        auto& db = store->db();
        db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Native Linked clock change',48000);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Source',0),(9,'master','Main',1);"
                "INSERT INTO scenes(id,ord,name) VALUES(10,0,'Outgoing'),(20,1,'Follow'),(30,2,'Manual');"
                "DELETE FROM tempo_map;"
                "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES"
                "(1,'native-linked-step-old','outgoing.wav','wav',48000,2,192000),"
                "(2,'native-linked-step-new','incoming.wav','wav',48000,2,480000);");
        {
            SQLite::Statement change(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(?,?,0)");
            change.bind(1,q);
            change.bind(2,rounded ? 160.1 : 160.0);
            change.exec();
        }
        add(101,10,1,nativeOldFrames,true);
        add(102,20,2,nativeNewFrames,false);
        if (manual) add(103,30,2,nativeNewFrames,false);
        store.reset();
        store = Store::open(files.path()/"song.adi",error);
        require(static_cast<bool>(store), "reopen the persisted source and tempo rows");
    }
    void write(const char* path, std::uint32_t count, bool outgoing) const {
        std::vector<float> pcm(static_cast<std::size_t>(count)*2);
        for (std::uint32_t i=0;i<count;++i) {
            const auto j = static_cast<std::size_t>(i)*2;
            pcm[j] = (outgoing ? .38f : -.38f) + .11f*std::sin(static_cast<float>(i)*.019f);
            pcm[j+1] = (outgoing ? -.31f : .31f) + .09f*std::cos(static_cast<float>(i)*.023f);
        }
        audio::WavWriter wav(files.path()/path,sampleRate,2,audio::WavFormat::Float32);
        wav.write(pcm.data(),count);
        wav.close();
    }
    void add(int clip, int scene, int media, std::uint32_t frames, bool outgoing) {
        auto& db = store->db();
        SQLite::Statement row(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,content_offset_ticks,"
                                  "loop_enabled,loop_start_ticks,loop_len_ticks) VALUES(?,1,'audio',0,?,?,?,?,?)");
        const auto start = outgoing ? oldStart : targetStart;
        row.bind(1,clip); row.bind(2,sourceEnd-start); row.bind(3,start);
        row.bind(4,outgoing ? 1 : 0); row.bind(5,outgoing ? oldHead : 0); row.bind(6,outgoing ? oldEnd-oldHead : 0);
        row.exec();
        const auto marker = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{frames,sourceEnd}}},frames);
        require(static_cast<bool>(marker),"save exact native Re-Pitch markers");
        SQLite::Statement src(db,"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,"
                                 "warp_enabled,warp_mode,warp_markers) VALUES(?,?,0,?,1,'re-pitch',?)");
        src.bind(1,clip); src.bind(2,media); src.bind(3,frames);
        src.bind(4,marker.bytes.data(),static_cast<int>(marker.bytes.size())); src.exec();
        SQLite::Statement slot(db,"INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,?,?)");
        slot.bind(1,scene); slot.bind(2,clip); slot.exec();
        SQLite::Statement launch(db,"INSERT INTO clip_launch(clip_id,launch_quant,legato,ram_mode,clip_fade,"
                                    "follow_enabled,follow_linked,follow_loop_count,follow_a) VALUES(?,?,?,?,0,?,1,1,?)");
        launch.bind(1,clip); launch.bind(2,outgoing ? 1 : 8); launch.bind(3,outgoing ? 0 : 1);
        launch.bind(4,outgoing ? 1 : 0); launch.bind(5,outgoing ? 1 : 0); launch.bind(6,outgoing ? 4 : 0);
        launch.exec();
    }
};

template<class IsReady> bool waitFor(IsReady ready, std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
    const auto until = std::chrono::steady_clock::now()+timeout;
    while (!ready() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return ready();
}

struct RawPageHold {
    std::atomic<bool> blocked{false}, release{false};
    ClipPlayback::RequestSnapshotProbeForTest probe{.context=this,
        .beforePageClaim=[](void* context,std::int64_t,std::int64_t number) noexcept {
            if (number != nativeCuePage) return;
            auto& hold = *static_cast<RawPageHold*>(context);
            hold.blocked.store(true,std::memory_order_release);
            while (!hold.release.load(std::memory_order_acquire)) std::this_thread::yield();
        }};
};

enum class Case { Warm, Cold, Manual, Stop, Rounded };

void exercise(Case kind) {
    const bool manualPress = kind == Case::Manual;
    const bool cold = kind == Case::Cold;
    const bool stop = kind == Case::Stop;
    const bool rounded = kind == Case::Rounded;
    const auto cut = rounded ? roundedCut : exactCut;
    const auto wrapAt = rounded ? roundedWrap : exactWrap;
    StoreFixture fixture(manualPress,rounded);
    const auto rows = rows::readModel(*fixture.store);
    const auto tempo = TempoMap::fromRows(rows.tempo);
    const WarpArrangementClock clock(tempo,sampleRate);
    const auto sampled = clock.secondsToTicks(static_cast<double>(cut)/sampleRate);
    const auto precise = clock.tickAtFrame(static_cast<double>(cut));
    const auto selectedCue = targetCue + sampled - dueTick;
    const LaunchWarpPosition targetPlacement{cut,dueTick,selectedCue};
    const LaunchWarpPosition oldPlacement{cut,wrapTick,oldHead};
    require(clock.constantFramesPerTick() == 0 && clock.bpmAt(0) == 120 &&
            clock.bpmAt(dueTick) == (rounded ? 160.1 : 160.0) &&
            std::llround(clock.ticksToSeconds(wrapTick)*sampleRate) == wrapAt &&
            std::llround(clock.ticksToSeconds(dueTick)*sampleRate) == cut,
            "the saved step projects onto the independently calculated wrap and cut samples");
    if (rounded) {
        // The second quarter at 160.1 BPM ends at 59,977.514... frames.
        // Its integer sample lies later. Keep the legacy path available.
        const long double independent = (1.0L + (static_cast<long double>(roundedCut)-24000.0L)*160.1L/(sampleRate*60.0L))*q;
        require(sampled == static_cast<std::int64_t>(independent) && sampled > dueTick &&
                std::abs(precise-static_cast<double>(independent)) < 1e-7,
                "the rounded Quarter has a genuinely distinct integer and fractional sample inverse");
    } else {
        require(clock.exactSampleAtTick(wrapTick) == wrapAt && clock.exactSampleAtTick(dueTick) == cut &&
                sampled == dueTick && precise == static_cast<double>(dueTick),
                "the exact authored Quarter has the same clock position at its rendered sample");
    }
    const auto prepare = [&](bool resident) {
        fixture.store->db().exec(resident ? "UPDATE clip_launch SET ram_mode=1 WHERE clip_id=102"
                                         : "UPDATE clip_launch SET ram_mode=0 WHERE clip_id=102");
        const auto project = readClipProject(*fixture.store,rows,true);
        std::vector<std::string> errors;
        auto bank = prepareStoredLaunchProject(*project,tempo,sampleRate,2,blockSize,incarnation,errors);
        if (!bank || !errors.empty()) {
            for (const auto& error : errors) std::printf("bank error: %s\n",error.c_str());
            throw std::runtime_error("prepare saved native banks");
        }
        return bank;
    };
    RawPageHold coldTarget, coldManual;
    const auto reference = prepare(true);
    const auto bank = prepare(false);
    struct Release {
        RawPageHold& target;
        RawPageHold& manual;
        ~Release() {
            target.release.store(true,std::memory_order_release);
            manual.release.store(true,std::memory_order_release);
        }
    } release{coldTarget,coldManual};
    const auto* source = bank->clip(101);
    const auto* target = bank->clip(102);
    const auto* manual = bank->clip(103);
    require(source && source->followsTempo() && source->warpPlayer() && source->warpPlayer()->isRePitch() &&
            !source->warpPlayer()->hasConstantClock() && target && target->warpPageReader() &&
            target->warpPlayer() && target->warpPlayer()->isRePitch() && !target->warpPlayer()->hasConstantClock() &&
            !target->warpPageReader()->wholeSourceFitsPageCache(),
            "actual saved runtime keeps an outgoing native Warp and a long paged native target under the step");
    const auto oldRegion = source->warpPlayer()->launchAt(wrapTick,oldHead);
    const auto newRegion = target->warpPlayer()->launchAt(dueTick,static_cast<double>(selectedCue));
    const auto oldPhase = source->warpPlayer()->sourcePhaseAt(oldRegion,cut);
    const auto incomingPhase = target->warpPlayer()->sourcePhaseAt(newRegion,cut);
    require(oldRegion.firstFrame == wrapAt && newRegion.firstFrame == cut && oldPhase && incomingPhase,
            "both actual native players resolve their prepared placements at the heard frame");
    if (rounded) {
        require(std::abs((*oldPhase-static_cast<double>(oldSourceAtCut)) - (precise-dueTick)) < 1e-7 &&
                std::abs((*incomingPhase-static_cast<double>(selectedCue)) - (precise-dueTick)) < 1e-7 &&
                *incomingPhase != static_cast<double>(selectedCue),
                "reusing a rounded musical cue would add the sample-grid residual to the incoming phase");
    } else {
        require(*oldPhase == static_cast<double>(oldSourceAtCut) && *incomingPhase == static_cast<double>(targetCue),
                "actual native DSP phase at the rendered sample matches the independent inherited phase");
    }
    if (cold) ClipPlayback::setWarpRequestSnapshotProbeForTest(*target->warpPageReader(),&coldTarget.probe);
    if (manualPress) require(manual && manual->warpPageReader(),"prepare separate manual native reader");

    LaunchAudioRuntime runtime(bank,{1},blockSize);
    LaunchAudioDriver driver(1);
    Transport transport;
    transport.play();
    std::array<LaunchTransition,8> edges{};
    std::size_t edgeCount = 0;
    struct Edges { std::array<LaunchTransition,8>& values; std::size_t& count; } observes{edges,edgeCount};
    std::array<float,blockSize> left{},right{};
    bool immediateStop = false;
    const auto through = [&](std::int64_t end) {
        while (transport.position() < end) {
            LaunchBlock block;
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockSize,end-transport.position()));
            block.global = immediateStop ? LaunchQuantization::None : LaunchQuantization::Bar;
            block.clock = &clock;
            block.tickAtSample = [](const void* value,std::int64_t sample) noexcept {
                return static_cast<const WarpArrangementClock*>(value)->secondsToTicks(static_cast<double>(sample)/sampleRate);
            };
            block.sampleAtTick = [](const void* value,std::int64_t tick) noexcept {
                const auto& index = *static_cast<const WarpArrangementClock*>(value);
                if (const auto exact = index.exactSampleAtTick(tick)) return *exact;
                return static_cast<std::int64_t>(std::llround(index.ticksToSeconds(tick)*sampleRate));
            };
            std::ranges::fill(left,0.f); std::ranges::fill(right,0.f);
            float* channels[]{left.data(),right.data()};
            NodeIo io;
            io.out=channels; io.channels=2; io.frames=block.frames; io.sampleRate=sampleRate;
            {
                const audio::CallbackScope scope;
                runtime.begin(driver,block,transport,transport.position(),&observes,
                    [](void* value,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& result = *static_cast<Edges*>(value);
                        if (result.count < result.values.size()) result.values[result.count++] = edge;
                    });
                runtime.overlay(1,io);
                runtime.finish(driver);
            }
            transport.advance(block.frames);
        }
    };
    const auto ready = [&](const LaunchAudioClip& clip) {
        const audio::CallbackScope scope;
        if (!clip.reserveWarpCue(targetPlacement,blockSize)) return false;
        clip.warpPageReader()->releaseCue();
        return true;
    };
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,incarnation}}),"post saved source");
    through(cut-blockSize);
    std::array<LaunchTrackStatus,1> status{};
    LaunchStatusHeader header;
    require(driver.readStatus(status,header) && status[0].clip == 101 && status[0].completedLoops == 1 &&
            status[0].queued.action == LaunchQueuedAction::None && edgeCount == 1,
            "actual outgoing run crossed the authored step and one repeat before private Follow");
    const auto oldRun = status[0].run;
    if (!cold) {
        if (rounded) require(!ready(*target), "the rounded legacy boundary does not enter the exact-step forecast");
        if (!ready(*target)) {
            const audio::CallbackScope scope;
            target->prefetchWarp(targetPlacement);
        }
        require(waitFor([&] { return ready(*target); }),"prepare the due target page for warm and precedence controls");
    } else {
        const auto preforecast = waitFor([&] { return coldTarget.blocked.load(std::memory_order_acquire); },
                                        std::chrono::seconds(3));
        require(preforecast,"the exact-step forecast itself requests the required raw page");
        std::printf("  required page %lld forecast before explicit request %d\n",static_cast<long long>(nativeCuePage),preforecast);
        require(waitFor([&] { return coldTarget.blocked.load(std::memory_order_acquire); }) && !ready(*target),
                "actual required raw target page is held cold at the due source phase");
    }
    if (manualPress) {
        // The shared source bank has one worker. Hold the manual page only
        // after the distinct automatic target's cue has been certified warm.
        require(!ready(*manual),"manual source page has not been warmed by the automatic target");
        ClipPlayback::setWarpRequestSnapshotProbeForTest(*manual->warpPageReader(),&coldManual.probe);
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,30,103,incarnation}}),
                "post the coincident cold quantized manual press");
        through(cut-1);
        require(waitFor([&] { return coldManual.blocked.load(std::memory_order_acquire); }) && !ready(*manual),
                "the tied manual candidate's actual native page is cold");
        require(ready(*target),"the coincident automatic cue is still warm");
    }
    through(cut);
    if (stop) {
        immediateStop = true;
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}}),
                "post an unquantized Stop at the same physical cut");
    }
    allocations.store(0);
    audio::callbackFileIo.store(0);
    through(cut+blockSize);
    require(driver.readStatus(status,header) && status[0].queued.action == LaunchQueuedAction::None,
            "the due operation is settled");
    std::array<float,blockSize> expectedLeft{},expectedRight{};
    float* outputs[]{expectedLeft.data(),expectedRight.data()};
    AudioIo io{outputs,nullptr,2,0,blockSize,cut};
    if (!stop)
        renderLaunchAudio(io,0,blockSize,reference->clip(cold || manualPress ? 101 : 102),0,1.f,-1,
                          cold || manualPress ? oldPlacement : targetPlacement);
    const bool exact = left==expectedLeft && right==expectedRight;
    std::printf("  cut %lld cue %lld active clip %lld run %llu transitions %zu sampled edge %lld stereo exact %d alloc %u io %llu\n",
            static_cast<long long>(cut),static_cast<long long>(selectedCue),static_cast<long long>(status[0].clip),
            static_cast<unsigned long long>(status[0].run),edgeCount,
            static_cast<long long>(edgeCount>1 ? edges[1].sourceTick : -1),exact,allocations.load(),
            static_cast<unsigned long long>(audio::callbackFileIo.load()));
    require(allocations.load()==0 && audio::callbackFileIo.load()==0,"no callback allocation or file access");
    if (cold || manualPress) {
        require(status[0].clip==101 && status[0].run==oldRun && edgeCount==1 && exact,
                "a blocked due cue preserves the old run and every stereo frame");
        coldTarget.release.store(true,std::memory_order_release);
        coldManual.release.store(true,std::memory_order_release);
        through(cut+3*blockSize);
        require(driver.readStatus(status,header) && status[0].clip==101 && status[0].run==oldRun && edgeCount==1,
                "warming cannot replay the refused automatic or manual cut");
    } else if (stop) {
        require(status[0].clip==0 && edgeCount==2 && edges[1].newClip==0 && edges[1].sample==cut && exact,
                "a tied explicit Stop clears the run and the private Follow never replaces it");
    } else {
        require(status[0].clip==102 && status[0].run!=oldRun && edgeCount==2 &&
                edges[1].sample==cut && edges[1].tick==dueTick && edges[1].sourceTick==selectedCue && exact,
                rounded ? "the declined rounded crop preserves the prior warm launch and stereo placement"
                        : "warm paged Follow matches independently placed native stereo at the exact adopted phase");
    }
}

void clockBounds() {
    for (const double lateBpm : {1.e25, 1.e308}) {
        TempoMap tempo;
        tempo.events = {{0,120,0},{q,160,0},{7*q,lateBpm,0}};
        const WarpArrangementClock clock(tempo,sampleRate);
        require(clock.exactSampleAtTick(dueTick) == exactCut &&
                clock.tickAtFrame(static_cast<double>(exactCut)) == static_cast<double>(dueTick),
                "a late extreme rate leaves the earlier exact cut projection valid");
        require(clock.maxTicksPerFrame() >= 0x1p63 && !clock.maximumWholeTicksPerFrame() &&
                std::isfinite(clock.maxTicksPerFrame()) == (lateBpm < 1.e100),
                "both finite-overlarge and nonfinite maxima refuse the integral Follow bound");
    }
    TempoMap tempo;
    tempo.events = {{0,120,0},{q,160,0}};
    const WarpArrangementClock clock(tempo,sampleRate);
    require(clock.maximumWholeTicksPerFrame() == 321,
            "the ordinary saved step has a bounded conservative maximum of 321 ticks per sample");
}

enum class Refresh { SameBank, ReplacementBeforeCut, ReplacementAtCut };

void exerciseRefresh(Refresh kind) {
    const bool replace = kind != Refresh::SameBank;
    const bool atCut = kind == Refresh::ReplacementAtCut;
    StoreFixture fixture(false,false);
    const LaunchWarpPosition wanted{exactCut,dueTick,targetCue};
    const LaunchWarpPosition outgoing{exactCut,wrapTick,oldHead};
    fixture.store->db().exec("UPDATE clip_launch SET ram_mode=1 WHERE clip_id=102");
    const auto savedRows = rows::readModel(*fixture.store);
    const auto tempo = TempoMap::fromRows(savedRows.tempo);
    const auto image = readClipProject(*fixture.store,savedRows,true);
    std::vector<std::string> errors;
    const auto resident = prepareStoredLaunchProject(*image,tempo,sampleRate,2,blockSize,incarnation,errors);
    require(resident && errors.empty() && resident->clip(102),"prepare independent resident target before Session loading");
    fixture.store->db().exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=102");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*fixture.store,{}, {2,sampleRate,blockSize}))
        throw std::runtime_error(session.error());
    session.transport().play();
    using Output = std::array<float,blockSize>;
    Output left{},right{};
    struct Receipt {
        std::array<LaunchTransition,4> edges{};
        std::size_t size = 0;
    } receipt;
    const auto through = [&](std::int64_t end) {
        while (session.transport().position() < end) {
            const auto sample = session.transport().position();
            const auto frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockSize,end-sample));
            std::ranges::fill(left,0.f);
            std::ranges::fill(right,0.f);
            float* channels[]{left.data(),right.data()};
            AudioIo io{channels,nullptr,2,0,frames,sample};
            bool rendered = false;
            {
                const audio::CallbackScope callback;
                auto block = session.beginRender();
                block.observeLaunchTransitions(&receipt,[](void* raw,const LaunchTransition& edge,std::int64_t) noexcept {
                    auto& result = *static_cast<Receipt*>(raw);
                    if (result.size < result.edges.size()) result.edges[result.size++] = edge;
                });
                rendered = block.process(io);
            }
            require(rendered,"render the normal Session generation");
        }
    };
    const auto cueReady = [&](const LaunchAudioProject& bank) {
        const auto* target = bank.clip(102);
        if (!target || !target->warpPageReader()) return false;
        const audio::CallbackScope callback;
        if (!target->reserveWarpCue(wanted,blockSize)) return false;
        target->warpPageReader()->releaseCue();
        return true;
    };
    const auto helpTarget = [&](const LaunchAudioProject& bank) {
        const auto* target = bank.clip(102);
        require(target && target->warpPageReader(),"replacement retains a native paged target");
        {
            const audio::CallbackScope callback;
            target->prefetchWarp(wanted);
        }
        require(waitFor([&] { return cueReady(bank); }),"the new bank's cue is explicitly warm before the deadline");
    };
    require(session.postLaunchGesture(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,
                                                                  session.launchIncarnation()}}),
            "queue the saved Re-Pitch source on the normal Session");
    through(exactCut-blockSize);
    std::array<LaunchTrackStatus,1> track{};
    LaunchStatusHeader header;
    require(session.readLaunchStatus(track,header) && track[0].clip == 101 &&
            track[0].completedLoops == 1 && receipt.size == 1,"observe the active original run ahead of the cut");
    const auto oldRun = track[0].run;
    const auto* initial = TimedSceneOverlayTestAccess::audibleBank(session);
    require(initial && waitFor([&] { return cueReady(*initial); }),"the actual Session forecast warms the original bank's cue");
    const auto bankRevision = initial->pcmRevision();
    if (atCut) through(exactCut);
    const auto publications = session.graph().stats().published;
    if (replace) {
        fixture.write("replacement.wav",nativeOldFrames,false);
        fixture.store->db().exec("UPDATE media_files SET rel_path='replacement.wav',"
                                 "hash_blake3='native-linked-new-source' WHERE id=1");
        require(session.refresh(*fixture.store),"ordinary Store refresh replaces the outgoing saved backing");
    } else {
        require(session.rebuild(),"ordinary same-source graph rebuild");
    }
    require(session.graph().stats().published == publications+1,"the owner published a distinct graph");
    through(exactCut);
    const auto* chosen = atCut ? TimedSceneOverlayTestAccess::publishedBank(session)
                               : TimedSceneOverlayTestAccess::audibleBank(session);
    require(chosen && (chosen->pcmRevision() != bankRevision) == replace &&
            session.readLaunchStatus(track,header) && track[0].run == oldRun && track[0].clip == 101 &&
            receipt.size == 1,
            "the owner preserves the running track and only the replacement changes its bank revision");
    const auto chosenRevision = chosen->pcmRevision();
    helpTarget(*chosen);

    allocations.store(0);
    audio::callbackFileIo.store(0);
    through(exactCut+blockSize);
    const auto* adopted = TimedSceneOverlayTestAccess::audibleBank(session);
    require(adopted && adopted->pcmRevision() == chosenRevision,
            "the exact bank under comparison was actually selected by the due callback");
    Output expectedLeft{},expectedRight{};
    float* channels[]{expectedLeft.data(),expectedRight.data()};
    AudioIo io{channels,nullptr,2,0,blockSize,exactCut};
    const auto* comparison = replace ? adopted->clip(101) : resident->clip(102);
    require(comparison,"the exact phase reference exists for the selected publication");
    renderLaunchAudio(io,0,blockSize,comparison,0,1.f,-1,replace ? outgoing : wanted);
    const bool exact = left == expectedLeft && right == expectedRight;
    require(session.readLaunchStatus(track,header),"read due status after ordinary graph adoption");
    const char* label = atCut ? "replacing at cut" : replace ? "replacing before cut" : "same bank";
    std::printf("  %s refresh old/new bank %llu/%llu due clip %lld run %llu edges %zu exact %d alloc %u io %llu\n",
        label,static_cast<unsigned long long>(bankRevision),
        static_cast<unsigned long long>(adopted->pcmRevision()),static_cast<long long>(track[0].clip),
        static_cast<unsigned long long>(track[0].run),receipt.size,exact,allocations.load(),
        static_cast<unsigned long long>(audio::callbackFileIo.load()));
    require(exact && allocations.load() == 0 && audio::callbackFileIo.load() == 0,
            "the refreshed path renders exact stereo and does not do callback IO");
    if (replace) {
        require(track[0].clip == 101 && track[0].run == oldRun && receipt.size == 1,
                "replacement invalidates the original Follow even when the new target window is already ready");
        through(exactCut+3*blockSize);
        require(receipt.size == 1,"the invalidated Follow never replays in the replacement bank");
    } else {
        require(track[0].clip == 102 && track[0].run != oldRun && receipt.size == 2 &&
                receipt.edges[1].sample == exactCut && receipt.edges[1].sourceTick == targetCue,
                "a same-bank graph replacement retains the certified exact Follow");
    }
}


} // namespace authoredNativeFollow

enum class NativeFollowCase {
    Warm, Cold, Manual, Stop, ProjectionChanged, ForecastOrder, StopTailAfterUnrelated, StopTailCold
};
enum class NativeFollowSource { Physical, Native, AlignedR3 };
enum class NativeLegatoTrigger { Linked, Press, ScheduledPress };
enum class NativeLapClock { Existing, RoundedThirds, NonIntegralHead, ShortFirstPlacement, HalfSample };

void nativeLegatoHandoff(bool noGrid, NativeFollowCase testCase, int wrapCount = -1,
                        std::int32_t dueFrames = blockSize, NativeFollowSource outgoing = NativeFollowSource::Physical,
                        NativeLegatoTrigger trigger = NativeLegatoTrigger::Linked,
                        bool targetFade = false, bool outgoingFade = false, NativeLapClock lapClock = NativeLapClock::Existing) {
    const auto half = lapClock == NativeLapClock::HalfSample;
    const auto fractionalThirdLap = lapClock != NativeLapClock::Existing && !half;
    const auto fractionalLap = fractionalThirdLap || half;
    const auto nonIntegralHead = lapClock == NativeLapClock::NonIntegralHead;
    const auto shortFirstPlacement = lapClock == NativeLapClock::ShortFirstPlacement;
    const auto refusesCompactLap = nonIntegralHead || shortFirstPlacement;
    const auto directPress = trigger != NativeLegatoTrigger::Linked;
    const auto scheduledPress = trigger == NativeLegatoTrigger::ScheduledPress;
    const auto prefix = targetFade && scheduledPress ? 17 : 0;
    const auto nativeFrames = dueFrames-prefix;
    constexpr std::uint32_t rate = 48000;
    constexpr std::uint64_t incarnation = 93;
    const auto physical = outgoing == NativeFollowSource::Physical;
    const auto aligned = outgoing == NativeFollowSource::AlignedR3;
    constexpr std::int64_t rawStart = 2400;
    const std::int64_t loopHead = physical ? 124800 : 29280;
    const std::int64_t loopEnd = physical ? 134400 : 39937;
    const auto firstEnd = loopEnd-rawStart, period = loopEnd-loopHead;
    const std::int64_t seam = fractionalLap ? 147175 : 18*8192-280;
    constexpr std::int64_t denseFrame = 60110;
    const auto holdUnrelated = testCase == NativeFollowCase::StopTailAfterUnrelated;
    const auto coldStopTail = testCase == NativeFollowCase::StopTailCold;
    const auto separateStop = holdUnrelated || coldStopTail;
    const auto forecastOrder = testCase == NativeFollowCase::ForecastOrder || separateStop;
    const auto firstMultiHead = 48*8192+(half ? 287 : forecastOrder ? 2600 : 1800);
    const auto denseStride = forecastOrder ? 20 : 32;
    const auto looping = wrapCount >= 0;
    const auto multipleWraps = wrapCount > 1;
    const auto manyWraps = wrapCount > 4;
    require(!targetFade || (manyWraps && physical && directPress), "exercise exact direct compact Fade");
    require(!outgoingFade || (targetFade && scheduledPress), "exercise a distinct outgoing Fade at an interior cut");
    const auto firstWrap = half ? 13 : nonIntegralHead ? 25 : fractionalThirdLap ? 17 : forecastOrder ? 4 :
        manyWraps ? (wrapCount == 5 ? 40 : 20) : wrapCount == 0 ? 400 : 37;
    const auto lapFrames = half ? 38 : fractionalThirdLap ? 42 : forecastOrder ? 44 : !physical && wrapCount == 4 ? 65 :
        multipleWraps ? std::array{135,90,64,44,40}[static_cast<std::size_t>(wrapCount-2)] : seam+firstWrap-90000;
    const auto headFrame = half ? seam-25 : nonIntegralHead ? seam-17 : fractionalThirdLap ? seam-25 : seam+firstWrap-lapFrames;
    const auto sourceShift = half ? firstMultiHead+128-(headFrame+64) : multipleWraps ? firstMultiHead+4+12*denseStride-(headFrame+16) : wrapCount == 1 ? 239000 : 0;
    const auto nativeColdPage = multipleWraps ? firstMultiHead/8192-1 : wrapCount == 1 ? (headFrame+sourceShift)/8192 : 18;
    const std::uint32_t sourceFrames = wrapCount > 0 ? 420000 : 180000;
    const auto timelineFrames = sourceFrames - sourceShift;
    constexpr auto ppq = textproj::kPPQ;
    const auto cold = testCase == NativeFollowCase::Cold;
    const auto manual = testCase == NativeFollowCase::Manual;
    const auto stop = testCase == NativeFollowCase::Stop;
    const auto warm = testCase == NativeFollowCase::Warm || forecastOrder;
    const auto projectionChanged = testCase == NativeFollowCase::ProjectionChanged;
    const auto nsAt = [](std::int64_t frame) { return (frame*1'000'000'000+rate/2)/rate; };
    TempoMap clock;
    const auto bpm = fractionalLap ? 120.0 : manyWraps ? 125.0 : 137.3;
    clock.events.push_back({0,bpm,0});
    const WarpArrangementClock deviceClock(clock,rate);
    const auto tickAt = [&](std::int64_t frame) { return clock.secondsToTicks(static_cast<double>(frame)/rate); };
    const auto sampleAt = [&](std::int64_t tick) -> std::int64_t {
        if (half) return deviceClock.exactSampleAtTick(tick).value_or(-1);
        return std::llround(clock.ticksToSeconds(tick)*rate);
    };
    const auto rawHeadTick = physical ? clock.storedNanosecondsToTicks(nsAt(loopHead)) : tickAt(loopHead);
    const auto rawEndTick = physical ? clock.storedNanosecondsToTicks(nsAt(loopEnd)) : tickAt(loopEnd);
    const auto rawStartTick = physical ? clock.storedNanosecondsToTicks(nsAt(rawStart)) : tickAt(rawStart);
    const auto firstEndTick = rawEndTick-rawStartTick;
    const auto dueTick = noGrid ? (physical ? tickAt(firstEnd) : firstEndTick) : (physical ? 7 : 2)*ppq;
    const auto due = sampleAt(dueTick);
    require(noGrid ? due == firstEnd : due > firstEnd && (scheduledPress ? tickAt(due) == dueTick : tickAt(due) != dueTick),
            "the saved End or Quarter grid projects onto its authored sample");
    const auto elapsed = (due-firstEnd)%period;
    const auto inherited = rawHeadTick-rawStartTick + (physical ? static_cast<std::int64_t>(
        static_cast<long double>(elapsed)*static_cast<long double>(rawEndTick-rawHeadTick)/static_cast<long double>(period))
        : noGrid ? 0 : tickAt(due)-firstEndTick);
    require(physical || noGrid || (due-firstEnd < period && inherited != rawHeadTick-rawStartTick+dueTick-firstEndTick),
            "the old musical lap supplies the rendered phase rather than the authored grid tick");
    const auto nativePhase = tickAt(seam);
    const auto sourceStart = nativePhase-inherited;
    const auto manualCue = loopHead+elapsed-rawStart;
    const LaunchWarpPosition placement{due,dueTick,nativePhase};
    const auto nativeLoopBegin = nonIntegralHead ? tickAt(seam-25)+2002 : tickAt(headFrame);
    const auto nativeLoopLength = half ? 9'009 : fractionalThirdLap ? 10'010 : nativePhase+tickAt(firstWrap)-nativeLoopBegin;
    std::array<LaunchWarpPosition,7> wrapPlacements{};
    const auto ticksUntilWrap = nativeLoopBegin+nativeLoopLength-nativePhase;
    auto headTick = dueTick+ticksUntilWrap;
    for (auto i=0; i<wrapCount; ++i, headTick+=nativeLoopLength) {
        auto& wrap = wrapPlacements[static_cast<std::size_t>(i)];
        wrap = {sampleAt(headTick),headTick,nativeLoopBegin};
        constexpr std::array thirdOffsets{17,58,100,142,183,225}, fractionalHeadOffsets{25,67,108,150,192,233};
        const auto index = static_cast<std::size_t>(i);
        constexpr std::array halfOffsets{13,50,88,125,163,200,238};
        const auto expected = half ? halfOffsets[index] : nonIntegralHead ? fractionalHeadOffsets[index] :
            fractionalThirdLap ? thirdOffsets[index] : firstWrap+i*lapFrames;
        require(wrap.frame-due == expected && wrap.frame < due+blockSize,
                "each independently projected wrap belongs to the saved callback");
    }
    require(!looping || sampleAt(headTick) >= due+blockSize,
            "the next ordinary wrap falls outside the saved callback");
    const std::span<const LaunchWarpPosition> wraps(wrapPlacements.data(),static_cast<std::size_t>(std::max(0,wrapCount)));
    std::optional<TempoMap> changedClock;
    const auto* driverClock = &clock;
    if (projectionChanged) {
        changedClock = clock;
        changedClock->events.push_back({dueTick,3*bpm,0});
        const auto fifth = dueTick + tickAt(firstWrap) + 4*nativeLoopLength;
        require(std::llround(changedClock->ticksToSeconds(fifth)*rate) < due+dueFrames,
                "the replacement driver projection puts a fifth wrap inside the due callback");
    }

    Fixture fixture;
    {
        std::vector<float> pcm(2*sourceFrames);
        for (std::uint32_t frame = 0; frame < sourceFrames; ++frame) {
            pcm[2*frame] = -.3f + .13f * std::sin(static_cast<float>(frame)*.009f);
            pcm[2*frame+1] = .3f + .07f * std::cos(static_cast<float>(frame)*.011f);
        }
        audio::WavWriter file(fixture.directory.path()/"linked-native.wav",rate,2,audio::WavFormat::Float32);
        file.write(pcm.data(),sourceFrames);
        file.close();
    }
    auto& db = fixture.store->db();
    db.exec("UPDATE tempo_map SET bpm=137.3;"
            "INSERT INTO scenes(id,ord,name,tempo_bpm,tempo_enabled) VALUES(40,3,'Unused tempo scene',137.3,1);"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=3900000000,loop_enabled=1 WHERE id=101;"
            "UPDATE clip_launch SET clip_fade=0,launch_quant=1,follow_enabled=1,follow_linked=1,follow_loop_count=1,follow_a=4 WHERE clip_id=101;"
            "UPDATE media_files SET rel_path='linked-native.wav' WHERE id=2;"
            "UPDATE clip_launch SET legato=1,clip_fade=0 WHERE clip_id=102");
    if (fractionalLap) db.exec("UPDATE tempo_map SET bpm=120; UPDATE scenes SET tempo_bpm=120 WHERE id=40");
    if (half) {
        fixture.write("raw.wav",44100,176400,.125f,-.25f);
        db.exec("UPDATE audio_clips SET channel_mode=0 WHERE clip_id=101");
    }
    else if (manyWraps) db.exec("UPDATE tempo_map SET bpm=125; UPDATE scenes SET tempo_bpm=125 WHERE id=40");
    if (directPress) db.exec("UPDATE clip_launch SET follow_enabled=0 WHERE clip_id=101");
    if (targetFade) db.exec("UPDATE clip_launch SET clip_fade=1 WHERE clip_id=102");
    if (outgoingFade) db.exec("UPDATE clip_launch SET clip_fade=1 WHERE clip_id=101");
    {
        SQLite::Statement oldGeometry(db,"UPDATE clips SET loop_start_ticks=?,loop_len_ticks=? WHERE id=101");
        oldGeometry.bind(1,rawHeadTick); oldGeometry.bind(2,rawEndTick-rawHeadTick); oldGeometry.exec();
        if (physical) {
            SQLite::Statement pins(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,"
                                      "loop_begin_ns,loop_end_ns) VALUES(101,?,?,?,?)");
            pins.bind(1,nsAt(rawStart)); pins.bind(2,nsAt(189600));
            pins.bind(3,nsAt(loopHead)); pins.bind(4,nsAt(loopEnd)); pins.exec();
        } else {
            SQLite::Statement musical(db,"UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ticks=?,"
                                         "length_ns=NULL,content_offset_ticks=? WHERE id=101");
            musical.bind(1,tickAt(192000)-rawStartTick); musical.bind(2,rawStartTick); musical.exec();
            const auto markers = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{176400,tickAt(192000)}}},176400);
            require(static_cast<bool>(markers),"save the outgoing musical Warp map");
            SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=? WHERE clip_id=101");
            warp.bind(1,aligned ? "complex" : "re-pitch");
            warp.bind(2,markers.bytes.data(),static_cast<int>(markers.bytes.size())); warp.exec();
            if (aligned) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");
        }
        std::vector<WarpMarker> markersToSave{{0,0}};
        if (wrapCount > 0) {
            // A distant dense segment evicts initially primed pages through
            // normal Warp demand.
            markersToSave.push_back({60000,tickAt(60000)});
            markersToSave.push_back({300000,tickAt(61000)});
        }
        if (half) {
            // At 2x source stride the 288-frame sinc radius reaches the
            // previous raw page only when the reader begins at the source head.
            markersToSave.push_back({firstMultiHead,tickAt(headFrame)});
            markersToSave.push_back({firstMultiHead+128,tickAt(headFrame+64)});
        } else if (multipleWraps) {
            // The faster region inside the lap requires the preceding PCM page
            // for sinc lookbehind, while its slow head and inherited cue
            // fit in the next page.
            markersToSave.push_back({firstMultiHead,tickAt(headFrame)});
            markersToSave.push_back({firstMultiHead+4,tickAt(headFrame+4)});
            markersToSave.push_back({firstMultiHead+4+12*denseStride,tickAt(headFrame+16)});
        }
        if (forecastOrder) {
            // The linear tail crosses into another raw page after the saved
            // Loop End. The rendered repeating windows never reach it.
            const auto end = firstMultiHead+4+12*denseStride+(lapFrames-16)*denseStride;
            markersToSave.push_back({end,tickAt(seam+firstWrap)});
            markersToSave.push_back({end+(blockSize-firstWrap)*denseStride,tickAt(seam+blockSize)});
        }
        markersToSave.push_back({sourceFrames,tickAt(timelineFrames)});
        const auto markers = audio::writeWarpMap(markersToSave,sourceFrames);
        require(static_cast<bool>(markers),"save the long native Warp source map");
        SQLite::Statement nativeAudio(db,"UPDATE audio_clips SET src_len_frames=?,warp_markers=? WHERE clip_id=102");
        nativeAudio.bind(1,sourceFrames);
        nativeAudio.bind(2,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
        nativeAudio.exec();
        SQLite::Statement nativeClip(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=? WHERE id=102");
        nativeClip.bind(1,sourceStart); nativeClip.bind(2,tickAt(timelineFrames)-sourceStart); nativeClip.exec();
        if (looping) {
            SQLite::Statement loop(db,"UPDATE clips SET loop_enabled=1,loop_start_ticks=?,loop_len_ticks=? WHERE id=102");
            loop.bind(1,nativeLoopBegin); loop.bind(2,nativeLoopLength); loop.exec();
        }
        if (shortFirstPlacement) {
            SQLite::Statement crop(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(102,?)");
            crop.bind(1,nativeLoopBegin+nativeLoopLength);
            crop.exec();
        }
        SQLite::Statement grid(db,"UPDATE clip_launch SET launch_quant=? WHERE clip_id=102");
        grid.bind(1,noGrid ? 1 : 8); grid.exec();
    }
    if (manual) {
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(30,2,'Cold manual cue');"
                "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(103,1,'audio',1,0,3900000000);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(103,1,176400);"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(103,0,3900000000);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,30,103);"
                "INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade) VALUES(103,1,0,0);");
        SQLite::Statement grid(db,"UPDATE clip_launch SET launch_quant=? WHERE clip_id=103");
        grid.bind(1,noGrid ? 1 : 8); grid.exec();
    }

    if (half) {
        StoreError error{};
        fixture.store.reset();
        fixture.store = Store::open(fixture.directory.path()/"song.adi",error);
        require(static_cast<bool>(fixture.store),"reopen the saved half-sample Linked fixture");
    }
    const auto prepare = [&](bool ram) {
        SQLite::Statement mode(fixture.store->db(),"UPDATE clip_launch SET ram_mode=? WHERE clip_id=102");
        mode.bind(1,ram ? 1 : 0); mode.exec();
        const auto project = readClipProject(*fixture.store,rows::readModel(*fixture.store),true);
        std::vector<std::string> problems;
        auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockSize,incarnation,problems);
        require(bank && problems.empty(),"prepare the saved outgoing loop and long native linked target");
        return bank;
    };
    struct PageGate {
        std::int64_t page;
        bool holdUnrelated = false;
        std::atomic<bool> armed{true};
        std::atomic<bool> blocked{false}, resume{false}, evicting{false}, evicted{false}, attempted{false};
        ClipPlayback::RequestSnapshotProbeForTest probe() noexcept {
            return {.context=this,
                .afterService=[](void* raw) noexcept {
                    auto& gate = *static_cast<PageGate*>(raw);
                    if (gate.evicting.exchange(false,std::memory_order_acq_rel))
                        gate.evicted.store(true,std::memory_order_release);
                },
                .beforePageClaim=[](void* raw,std::int64_t,std::int64_t number) noexcept {
                    auto& gate = *static_cast<PageGate*>(raw);
                    if (number != gate.page || !gate.armed.load(std::memory_order_acquire)) return;
                    gate.attempted.store(true,std::memory_order_release);
                    if (gate.holdUnrelated) return;
                    gate.blocked.store(true,std::memory_order_release);
                    while (!gate.resume.load(std::memory_order_acquire)) std::this_thread::yield();
                },
                .afterPageClaimAttempt=[](void* raw,std::int64_t previous,std::int64_t requested,bool claimed) noexcept {
                    auto& gate = *static_cast<PageGate*>(raw);
                    if (claimed && previous == gate.page && requested != previous)
                        gate.evicting.store(true,std::memory_order_release);
                    if (claimed && requested == 2 && gate.holdUnrelated && gate.armed.load(std::memory_order_acquire)) {
                        gate.blocked.store(true,std::memory_order_release);
                        while (!gate.resume.load(std::memory_order_acquire)) std::this_thread::yield();
                    }
                }};
        }
    } nativeGate{cold ? nativeColdPage : forecastOrder ? firstMultiHead/8192+1 : manyWraps ? 41 : -1,
                 holdUnrelated,!separateStop}, manualGate{manual && !noGrid ? manualCue/8192 : -1};
    const auto heldPage = holdUnrelated ? std::int64_t{2} : nativeGate.page;
    const auto nativeProbe = nativeGate.probe(), manualProbe = manualGate.probe();
    const auto resident = warm || outgoingFade ? prepare(true) : nullptr;
    const auto bank = prepare(false);
    const auto* target = bank->clip(102);
    const auto* previousClip = bank->clip(101);
    require(target && previousClip && target->warpPageReader() && !target->warpPageReader()->wholeSourceFitsPageCache() &&
            bank->view().slots.front().physicalStartFrame == (physical ? rawStart : -1) &&
            previousClip->followsTempo() == (!physical && !aligned) &&
            previousClip->latencySamples() == (aligned ? 2048 : 0),
            "prepare the selected outgoing source and a native target with a bounded page cache");
    auto& pages = *target->warpPageReader();
    if (half) {
        std::array<double,7> phases{};
        for (std::size_t index = 0; index < wraps.size(); ++index) {
            const auto& wrap = wraps[index];
            const auto& player = pages.player();
            const auto placed = player.launchAt(static_cast<double>(wrap.anchorTick),static_cast<double>(wrap.anchorSourceTick));
            require(placed && placed.firstFrame == wrap.frame,"actual prepared placement starts on the exact physical wrap");
            const auto phase = player.sourcePhaseAt(placed,wrap.frame);
            require(phase.has_value(),"read exact processor starts from one opened native reader");
            phases[index] = *phase;
            std::printf("Half wrap %zu offset %lld, processor phase %.12f\n",index,
                        static_cast<long long>(wrap.frame-due),*phase);
        }
        require(phases[0] == phases[2] && phases[0] == phases[4] && phases[0] == phases[6] &&
                phases[1] == phases[3] && phases[1] == phases[5] && phases[0] != phases[1],
                "two actual processor starts alternate on the seven exact physical wraps");
    }
    if (fractionalThirdLap) {
        const auto& player = pages.player();
        std::array<double,6> phases{};
        for (std::size_t index = 0; index < wraps.size(); ++index) {
            const auto& wrap = wraps[index];
            const auto position = player.launchAt(static_cast<double>(wrap.anchorTick),static_cast<double>(wrap.anchorSourceTick));
            const auto phase = player.sourcePhaseAt(position,wrap.frame);
            require(phase.has_value(),"read the real native processor start for each third-sample wrap");
            phases[index] = *phase;
            if (shortFirstPlacement && index == 0)
                require(position.endFrame-wrap.frame == lapFrames-1,
                        "the exact crop leaves a shorter first placement than the mandatory representative");
        }
        const auto [least,greatest] = std::minmax_element(phases.begin(),phases.end());
        require(nonIntegralHead ? *least < *greatest : *least == *greatest,
                "only the integral source head gives the real reader the same processor start for all three phases");
    }
    auto* previousPages = aligned ? previousClip->pageReader() : nullptr;
    require(!aligned || previousPages,"prepare the outgoing aligned worker reader");
    auto* manualPages = manual && bank->clip(103) ? bank->clip(103)->pageReader() : nullptr;
    require(!manual || manualPages,"prepare the separate manual paged source");
    struct ResumeOnExit {
        PageGate& first;
        PageGate& second;
        ~ResumeOnExit() {
            first.resume.store(true,std::memory_order_release);
            second.resume.store(true,std::memory_order_release);
        }
    } resume{nativeGate,manualGate};
    ClipPlayback::setWarpRequestSnapshotProbeForTest(pages,&nativeProbe);
    if (manualPages) manualPages->setRequestSnapshotProbeForTest(&manualProbe);

    auto runtime = std::make_shared<LaunchAudioRuntime>(bank,std::vector<std::int64_t>{1},blockSize);
    LaunchAudioDriver driver(1);
    Transport transport;
    std::optional<ClipPlayback> trackSource;
    Node* compensatedSource = nullptr;
    if (aligned) {
        const auto project = readClipProject(*fixture.store,rows::readModel(*fixture.store),true);
        trackSource.emplace(project,transport,rate,2,blockSize);
        trackSource->attachLaunchAudio(1,runtime);
        compensatedSource = trackSource->sourcesFor(1).front();
    }
    const auto delay = compensatedSource ? compensatedSource->latencySamples() : 0;
    require(delay == (aligned ? 2048 : 0),"the real overlay declares the outgoing worker latency");
    transport.play();
    struct Output {
        std::array<LaunchTransition,4> edges{};
        std::size_t count = 0;
        bool leasedWarpCue = false;
        std::array<float,blockSize> left{}, right{};
    } output;
    bool immediateStop = false;
    const auto through = [&](std::int64_t end) {
        while (transport.position() < end) {
            LaunchBlock block;
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockSize,end-transport.position()));
            block.global = immediateStop ? LaunchQuantization::None :
                stop ? (noGrid ? LaunchQuantization::None : LaunchQuantization::Quarter) : LaunchQuantization::Bar;
            block.clock = driverClock;
            block.tickAtSample = [](const void* state,std::int64_t sample) noexcept {
                return static_cast<const TempoMap*>(state)->secondsToTicks(static_cast<double>(sample)/rate);
            };
            block.sampleAtTick = [](const void* state,std::int64_t tick) noexcept -> std::int64_t {
                return std::llround(static_cast<const TempoMap*>(state)->ticksToSeconds(tick)*rate);
            };
            if (half) {
                block.clock = &deviceClock;
                block.tickAtSample = [](const void* state,std::int64_t sample) noexcept {
                    return static_cast<const WarpArrangementClock*>(state)->secondsToTicks(static_cast<double>(sample)/rate);
                };
                block.sampleAtTick = [](const void* state,std::int64_t tick) noexcept -> std::int64_t {
                    return static_cast<const WarpArrangementClock*>(state)->exactSampleAtTick(tick).value_or(-1);
                };
            }
            std::ranges::fill(output.left,0);
            std::ranges::fill(output.right,0);
            float* channels[]{output.left.data(),output.right.data()};
            NodeIo io;
            io.out = channels;
            io.channels = 2;
            io.frames = block.frames;
            io.sampleRate = rate;
            {
                const audio::CallbackScope scope;
                runtime->begin(driver,block,transport,transport.position(),&output,
                    [](void* state,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& report = *static_cast<Output*>(state);
                        if (report.count < report.edges.size()) report.edges[report.count++] = edge;
                    },nullptr,nullptr,nullptr,fractionalLap ? 120u : manyWraps ? 125u : 0u);
                if ((refusesCompactLap || separateStop || half) && transport.position() == due-prefix)
                    output.leasedWarpCue = LaunchAudioCarryTestAccess::firstTrackLeasedWarpCue(*runtime);
                if (compensatedSource) compensatedSource->process(io);
                else runtime->overlay(1,io);
                runtime->finish(driver);
            }
            transport.advance(block.frames);
        }
    };
    const auto wait = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    const auto readyAt = [&](LaunchWarpPosition position, int frames,
                             std::span<const LaunchWarpPosition> boundaries = {}) {
        const audio::CallbackScope scope;
        if (!target->reserveWarpCue(position,frames,boundaries)) return false;
        pages.releaseCue();
        return true;
    };
    const auto nativeReady = [&] {
        if (half) return readyAt(placement,static_cast<std::int32_t>(wraps[2].frame-due+1),wraps.first(3));
        return manyWraps ? readyAt(placement,firstWrap) && readyAt(wraps.front(),static_cast<std::int32_t>(lapFrames))
            : readyAt(placement,blockSize,wraps);
    };
    if (previousPages) {
        {
            const audio::CallbackScope scope;
            previousPages->prefetch(101,17000);
        }
        for (const auto frame : {2400,8192,16384,24576,32768})
            require(wait([&] {
                const audio::CallbackScope scope;
                if (!previousPages->reserveWorkerCue(101,frame,blockSize,false)) return false;
                previousPages->releaseCue(101);
                return true;
            }),"warm the outgoing aligned loop independently of the incoming native pages");
    }
    if ((cold || forecastOrder) && wrapCount > 0) {
        const auto dense = tickAt(denseFrame);
        {
            const audio::CallbackScope scope;
            target->prefetchWarp({sampleAt(dense),dense,dense});
        }
        require(wait([&]{ return nativeGate.evicted.load(std::memory_order_acquire); }),
                "the dense Warp window evicts the selected page before the next launch is armed");
        if (forecastOrder)
            require(wait([&] { return !readyAt(wraps.front(),static_cast<std::int32_t>(lapFrames)); }) &&
                    !nativeGate.blocked.load(std::memory_order_acquire),
                    "the representative lap is cold before the Quarter press");
    }
    if (half) {
        const audio::CallbackScope scope;
        target->prefetchWarp(placement,wraps.first(3),static_cast<std::int32_t>(wraps[2].frame-due+1));
    } else if (fractionalThirdLap && cold) {
        // Isolate deadline admission from the separate Linked forecast.
        const auto first = wraps.front();
        const LaunchWarpPosition representativeEnd{first.frame+lapFrames,wraps[1].anchorTick,first.anchorSourceTick};
        const std::array required{first,representativeEnd};
        const audio::CallbackScope scope;
        target->prefetchWarp(placement,required,static_cast<std::int32_t>(firstWrap+lapFrames+1));
    } else if (directPress && !scheduledPress && cold) {
        const audio::CallbackScope scope;
        target->prefetchWarp(placement);
    }
    if (manyWraps && warm && !forecastOrder) {
        require(wait([&] { return nativeReady(); }),"prime the exact inherited prefix and repeat lap");
        const auto unused = tickAt(100000);
        {
            const audio::CallbackScope scope;
            target->prefetchWarp({sampleAt(unused),unused,unused});
        }
        require(wait([&] { return nativeGate.blocked.load(std::memory_order_acquire); }),
                "the worker holds a raw page outside the actual inherited and repeated source ranges");
    }
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,incarnation}}),"start the saved outgoing source");
    through(blockSize);
    std::array<LaunchTrackStatus,1> rows{};
    LaunchStatusHeader status{};
    require(driver.readStatus(rows,status) && rows[0].clip == 101 && rows[0].queued.action == LaunchQueuedAction::None,
            "the private Linked Follow never appears as an armed user operation");
    const auto oldRun = rows[0].run;
    if (scheduledPress) {
        through(due-blockSize);
        if (separateStop) nativeGate.armed.store(true,std::memory_order_release);
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,20,102,incarnation}}),
                "post the ordinary quantized Legato press");
        through(due-17);
        require(driver.readStatus(rows,status) && rows[0].queued.action == LaunchQueuedAction::Start &&
                rows[0].queued.tick == dueTick && rows[0].queued.legatoSourceTick == nativePhase,
                "the queued Quarter press forecasts the exact inherited phase");
    }
    if (cold) {
        require(wait([&] { return nativeGate.blocked.load(std::memory_order_acquire); }) && !nativeReady(),
                (directPress && !scheduledPress) ? "hold a required raw page before the ReadyOnly press"
                            : "the private forecast hits the worker gate on a required cold page");
        if (half) {
            const auto inheritedReady = readyAt(placement,firstWrap);
            const auto firstReady = readyAt(wraps[0],37);
            const auto oppositeReady = readyAt(wraps[1],38);
            std::printf("Held raw page %lld, inherited %d, first real lap %d, opposite lap %d\n",
                        static_cast<long long>(nativeGate.page),inheritedReady,firstReady,oppositeReady);
            require(inheritedReady && firstReady && !oppositeReady,
                    "the real first lap and inherited window stay warm while only the opposite phase is cold");
        } else if (multipleWraps) {
            require(readyAt(placement,firstWrap) && readyAt(wraps.front(),1) && !readyAt(wraps.front(),20),
                    "the inherited cue and loop head are warm while the sinc window inside the lap is cold");
        } else {
            require(readyAt(placement,wrapCount == 1 ? blockSize : 64),
                wrapCount == 1 ? "the full linear cue is warm while the disjoint Loop Begin remains cold"
                               : "the private forecast warms the cue head while its adjacent page stays cold");
        }
    } else {
        if (forecastOrder) {
            const bool blocked = wait([&] { return nativeGate.blocked.load(std::memory_order_acquire); });
            const bool ready = nativeReady();
            if (targetFade)
                std::printf("Faded compact forecast held unused page %lld, blocked %d, exact windows ready %d\n",
                            static_cast<long long>(heldPage),blocked,ready);
            require(blocked && ready,"the Quarter forecast warms the representative lap before the held unused unrolled page");
        } else require(wait([&] { return nativeReady(); }),"the inherited native cue window is warm before launch");
    }
    if (manual || stop) {
        through(noGrid ? due : due-blockSize);
        const auto request = manual ? LaunchRequest{LaunchRequestKind::SlotPress,1,30,103,incarnation}
            : LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation};
        require(driver.post(std::array{request}),"post a same-sample user action against a warmed Follow");
        if (!noGrid) {
            through(due-17);
            if (manual) require(wait([&]{return manualGate.blocked.load(std::memory_order_acquire);}),
                                "the coincident manual source is cold");
        }
    }
    through(due-prefix);
    if (changedClock) driverClock = &*changedClock;
    if (directPress && !scheduledPress)
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,20,102,incarnation}}),
                "post a ReadyOnly Legato press at the saved outgoing loop edge");
    through(due+nativeFrames);
    require(driver.readStatus(rows,status) && rows[0].queued.action == LaunchQueuedAction::None,
            "no gesture remains queued after the due callback");
    const auto heard = due+delay-prefix;
    through(heard);
    through(heard+dueFrames);
    const auto outgoingAt = [&](std::int64_t sample) {
        return sample < firstEnd ? rawStart+sample : loopHead+(sample-firstEnd)%period;
    };
    const auto oraclePrefix = [&](const AudioIo& io) {
        if (prefix > 0) renderLaunchAudio(io,0,prefix,resident->clip(101),outgoingAt(due-prefix),1,-1,{});
    };
    const auto oracleTail = [&](const AudioIo& io) {
        if (outgoingFade) mixLaunchAudioTail(io,prefix,nativeFrames,*resident->clip(101),outgoingAt(due),1,0,due,{});
    };
    if (half)
        std::printf("Half Linked cut %lld, case %d, transitions %zu, selected clip %lld, wraps %llu, lease %d, underruns %u, first PCM %a/%a\n",
                    static_cast<long long>(due),static_cast<int>(testCase),output.count,static_cast<long long>(rows[0].clip),
                    static_cast<unsigned long long>(rows[0].completedLoops),output.leasedWarpCue,pages.underrunSamples(),
                    static_cast<double>(output.left[0]),static_cast<double>(output.right[0]));
    if (fractionalThirdLap)
        std::printf("Third-sample lap at %lld, case %d, transitions %zu, wraps %llu, native underruns %u\n",
            static_cast<long long>(due),static_cast<int>(testCase),output.count,
            static_cast<unsigned long long>(rows[0].completedLoops),pages.underrunSamples());
    if (targetFade)
        std::printf("Faded direct %s case %d wraps %d, target clip %lld, edges %zu, offset %d, "
                    "required/unused gate page %lld, underruns %u\n",scheduledPress ? "Quarter" : "None",
                    static_cast<int>(testCase),wrapCount,static_cast<long long>(rows[0].clip),output.count,
                    output.count > 1 ? output.edges[1].offset : -1,static_cast<long long>(heldPage),pages.underrunSamples());
    if (warm) {
        require(!refusesCompactLap || !output.leasedWarpCue,
                "a different processor start or short first aperture cannot reserve the representative lap");
        std::array<float,blockSize> left{}, right{};
        float* outputs[]{left.data(),right.data()};
        AudioIo io{outputs,nullptr,2,0,dueFrames,due-prefix};
        oraclePrefix(io);
        auto previous = placement;
        std::uint32_t renderedWraps = 0;
        for (const auto wrap : wraps) {
            if (wrap.frame >= due+nativeFrames) break;
            renderLaunchAudio(io,prefix+static_cast<std::int32_t>(previous.frame-due),
                static_cast<std::int32_t>(wrap.frame-previous.frame),resident->clip(102),0,1,
                targetFade ? previous.frame-due : -1,previous);
            previous = wrap;
            ++renderedWraps;
        }
        const auto finalOffset = prefix+static_cast<std::int32_t>(previous.frame-due);
        renderLaunchAudio(io,finalOffset,dueFrames-finalOffset,resident->clip(102),0,1,
                          targetFade ? previous.frame-due : -1,previous);
        oracleTail(io);
        const auto fadeDone = static_cast<std::size_t>(prefix+launchFadeFrames(rate));
        const bool audible = targetFade ? left[fadeDone] < -.1f && right[fadeDone] > .1f
                                        : left.front() < -.1f && right.front() > .1f;
        if (targetFade)
            std::printf("Faded due channels exact %d/%d, prefix %d, first %a/%a, after Fade %a/%a, wraps %u, old tail %d\n",
                        output.left == left,output.right == right,prefix,
                        static_cast<double>(output.left[static_cast<std::size_t>(prefix)]),
                        static_cast<double>(output.right[static_cast<std::size_t>(prefix)]),
                        static_cast<double>(output.left[fadeDone]),static_cast<double>(output.right[fadeDone]),
                        renderedWraps,outgoingFade);
        if (half) {
            const auto a = static_cast<std::size_t>(wraps[0].frame-due);
            const auto b = static_cast<std::size_t>(wraps[1].frame-due);
            std::printf("Half warm stereo at two exact wrap offsets: %a/%a versus %a/%a\n",
                        static_cast<double>(output.left[a]),static_cast<double>(output.right[a]),
                        static_cast<double>(output.left[b]),static_cast<double>(output.right[b]));
            require(output.leasedWarpCue &&
                    output.left[a] < -.1f && output.right[a] > .1f && output.left[b] < -.1f && output.right[b] > .1f &&
                    output.left[a] != output.left[b] && output.right[a] != output.right[b] &&
                    &pages == bank->clip(102)->warpPageReader(),
                    "the same opened reader gives different signed samples for the two actual phases");
        }
        require(rows[0].completedLoops == renderedWraps,"the accepted Link crosses each independently projected wrap");
        require(output.count == 2 && output.edges[1].newClip == 102 && output.edges[1].sample == due &&
                output.edges[1].tick == dueTick && output.edges[1].sourceTick == nativePhase &&
                output.edges[1].offset == prefix && output.left == left && output.right == right && audible,
                "the warmed native Follow exactly matches the two independent resident channels");
    } else if (stop) {
        if (outgoingFade) {
            std::array<float,blockSize> left{}, right{};
            float* outputs[]{left.data(),right.data()};
            AudioIo io{outputs,nullptr,2,0,dueFrames,due-prefix};
            oraclePrefix(io);
            oracleTail(io);
            require(output.count == 2 && output.edges[1].newClip == 0 && output.edges[1].sample == due &&
                    output.edges[1].offset == prefix && output.left == left && output.right == right &&
                    pages.underrunSamples() == 0,"the tied Stop wins and renders only the independent outgoing tail");
        } else require(output.count == 2 && output.edges[1].newClip == 0 && output.edges[1].sample == due &&
                std::ranges::all_of(output.left,[](float x) { return x == 0; }) &&
                std::ranges::all_of(output.right,[](float x) { return x == 0; }),
                "the same-sample stop wins and clears both output channels");
    } else {
        const auto count = static_cast<std::size_t>(dueFrames);
        const auto left = std::span(output.left).first(count);
        const auto right = std::span(output.right).first(count);
        const auto oldSample = [](float x) { return std::abs(x-.5f) < .0005f; };
        auto oldPcm = std::ranges::all_of(left,oldSample) && std::ranges::all_of(right,oldSample);
        if (half)
            oldPcm = std::ranges::all_of(left,[](float value){return std::abs(value-.25f) < .0005f;}) &&
                     std::ranges::all_of(right,[](float value){return std::abs(value+.5f) < .0005f;});
        if (previousPages) {
            const audio::CallbackScope scope;
            oldPcm = previousPages->read(101,loopHead+elapsed,dueFrames,false) && left.front() > .1f &&
                std::ranges::equal(left,previousPages->channel(0)) && std::ranges::equal(right,previousPages->channel(1));
        }
        require(output.count == 1 && rows[0].run == oldRun && oldPcm,
                projectionChanged ? "an unbounded projection keeps every sample of the outgoing run"
                    : scheduledPress ? "a cold Quarter press keeps every sample of the outgoing run"
                    : directPress ? "a cold ReadyOnly press keeps every sample of the outgoing run"
                                  : "a cold Follow or tied cold manual keeps every sample of the outgoing run");
    }
    if (separateStop) {
        require(output.leasedWarpCue && pages.underrunSamples() == 0,
                "the independently arriving Stop leaves the committed exact body lease unchanged");
        const auto begin = transport.position();
        const auto deadline = begin+blockSize;
        through(deadline);
        std::array<float,blockSize> left{}, right{};
        float* channels[]{left.data(),right.data()};
        const AudioIo oracle{channels,nullptr,2,0,blockSize,begin};
        for (auto frame=begin; frame<deadline;) {
            const auto lap = (frame-wraps.front().frame)/lapFrames;
            const auto end = std::min(deadline,wraps.front().frame+(lap+1)*lapFrames);
            const LaunchWarpPosition body{frame,wraps.front().anchorTick+lap*nativeLoopLength,nativeLoopBegin};
            renderLaunchAudio(oracle,static_cast<std::int32_t>(frame-begin),static_cast<std::int32_t>(end-frame),
                              resident->clip(102),0,1,frame-due,body);
            frame = end;
        }
        require(output.count == 2 && output.left == left && output.right == right &&
                pages.underrunSamples() == 0,"an ordinary live callback retains both exact body channels before Stop");
        const auto lap = (deadline-1-wraps.front().frame)/lapFrames;
        const LaunchWarpPosition tail{deadline,wraps.front().anchorTick+lap*nativeLoopLength,nativeLoopBegin};
        const auto fade = static_cast<std::int32_t>(launchFadeFrames(rate));
        constexpr std::int64_t pageFrames = 8192;
        const auto& player = pages.player();
        const auto tailPlacement = player.launchAt(static_cast<double>(tail.anchorTick),static_cast<double>(tail.anchorSourceTick));
        bool needsExtra = false, needsUnrelated = false;
        player.sourceRanges(tailPlacement,tail.frame,tail.frame+fade-1,[&](audio::WarpSourceRange range) {
            const auto first = range.first/pageFrames;
            const auto last = (range.last-1)/pageFrames;
            needsExtra |= first <= nativeGate.page && nativeGate.page <= last;
            needsUnrelated |= first <= 2 && 2 <= last;
        });
        require(needsExtra && !needsUnrelated,"the exact Stop tail needs page 49 independently of unrelated page 2");
        const auto tailReady = readyAt(tail,fade);
        const auto tailWasRequested = nativeGate.attempted.load(std::memory_order_acquire);
        immediateStop = true;
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}}),
                "post the separate immediate Stop on its actual callback");
        through(deadline+blockSize);
        std::ranges::fill(left,0);
        std::ranges::fill(right,0);
        const AudioIo tailOracle{channels,nullptr,2,0,blockSize,deadline};
        mixLaunchAudioTail(tailOracle,0,blockSize,*resident->clip(102),0,1,0,deadline-due,tail);
        std::size_t missing = 0;
        for (std::size_t index=0; index<left.size(); ++index)
            missing += output.left[index] != left[index] || output.right[index] != right[index];
        std::printf("Separate Stop at %lld, held raw page %lld, tail requested %d, ready %d, differing frames %zu\n",
                    static_cast<long long>(deadline),static_cast<long long>(heldPage),
                    tailWasRequested,tailReady,missing);
        require(output.count == 3 && output.edges[2].sample == deadline && output.edges[2].offset == 0 &&
                output.edges[2].oldRun == output.edges[1].newRun && output.edges[2].newClip == 0 &&
                driver.readStatus(rows,status) && rows[0].clip == 0 && rows[0].queued.action == LaunchQueuedAction::None,
                "the separate Stop has the exact deadline and ends its run even with a cold tail");
        require(coldStopTail ? tailWasRequested && !tailReady && missing > 0 && pages.underrunSamples() == missing
                             : tailWasRequested && tailReady && missing == 0 && pages.underrunSamples() == 0,
                "optional lookahead avoids the unrelated worker hold without making the real tail mandatory");
        nativeGate.resume.store(true,std::memory_order_release);
        const LaunchWarpPosition saved{sampleAt(sourceStart),sourceStart,sourceStart};
        require(wait([&] { return readyAt(saved,1); }),
                "the saved Start stays in the ordinary worker request after the optional tail");
        through(deadline+3*blockSize);
        const auto silent = [](float value) { return value == 0.0f; };
        require(output.count == 3 && std::ranges::all_of(output.left,silent) &&
                std::ranges::all_of(output.right,silent) && allocations == 0 && audio::callbackFileIo == 0,
                "the stopped run stays silent after the worker fills the remaining pages");
        return;
    }
    nativeGate.resume.store(true,std::memory_order_release);
    manualGate.resume.store(true,std::memory_order_release);
    if (cold) require(wait([&]{ return nativeReady(); }),"the missed cue warms without replaying");
    through(heard+2*blockSize);
    require(output.count == (cold || manual || projectionChanged ? 1u : 2u) && pages.underrunSamples() == 0 &&
            (!previousPages || previousPages->underrunSamples() == 0) &&
            (!manualPages || manualPages->underrunSamples() == 0) && allocations == 0 && audio::callbackFileIo == 0,
            "the consumed action never replays and native page admission keeps the callback clean");
    std::printf("PASS -- native %s %s source %d case %d, wraps %d, due slice %d, cut %lld, anchor %lld, phase %lld, delay %d\n",
        scheduledPress ? "Scheduled" : directPress ? "ReadyOnly" : "Linked",noGrid ? "None" : "Quarter",static_cast<int>(outgoing),static_cast<int>(testCase),wrapCount,dueFrames,
        static_cast<long long>(due),static_cast<long long>(dueTick),static_cast<long long>(nativePhase),delay);
}

enum class PairedCarryCase {
    Exact, ExistingTail, ColdPeer, ImmediateStops, SplitImmediateStops, DifferentEnds, OneExplicitStop,
    StopAllNone, NaturalEnds, ToggleStop, GateRelease, AllThenTrack, TrackThenAll, StopAllQuarter,
    TwoStopAll, SplitStopAll
};

void pairedCarriedRePitch(PairedCarryCase testCase) {
    const auto older = testCase == PairedCarryCase::ExistingTail;
    const auto refused = testCase == PairedCarryCase::ColdPeer;
    const auto splitImmediate = testCase == PairedCarryCase::SplitImmediateStops;
    const auto differentEnds = testCase == PairedCarryCase::DifferentEnds;
    const auto oneStop = testCase == PairedCarryCase::OneExplicitStop;
    const bool splitAll = testCase == PairedCarryCase::SplitStopAll;
    const bool twoAll = testCase == PairedCarryCase::TwoStopAll;
    const bool all = testCase == PairedCarryCase::StopAllNone || testCase == PairedCarryCase::StopAllQuarter ||
        splitAll || twoAll;
    const bool natural = testCase == PairedCarryCase::NaturalEnds;
    const bool toggle = testCase == PairedCarryCase::ToggleStop;
    const bool gateRelease = testCase == PairedCarryCase::GateRelease;
    const bool allThenTrack = testCase == PairedCarryCase::AllThenTrack;
    const bool trackThenAll = testCase == PairedCarryCase::TrackThenAll;
    const bool quantizedAll = testCase == PairedCarryCase::StopAllQuarter;
    const auto immediate = testCase == PairedCarryCase::ImmediateStops || splitImmediate || differentEnds || oneStop ||
        all || natural || toggle || gateRelease || allThenTrack || trackThenAll;
    constexpr std::int64_t olderStarts = 2100, olderStops = 2336, queueAfterOlder = 2350;
    constexpr std::int64_t olderClip = 108, olderScene = 62;
    constexpr std::int64_t due = 2400, period = 600, nextCut = 6191, tiedStop = 6600;
    constexpr std::int32_t dueFrames = 3791, fadeFrames = 192;
    constexpr std::uint32_t rate = 48'000;
    constexpr std::int64_t bpm = 600, sourceFrames = 431'000, offsetTrackTwo = 2*8192;
    constexpr std::uint64_t incarnation = 91;
    constexpr auto ticks = [](std::int64_t frames) {
        return (frames * textproj::kPPQ + 2400)/4800;
    };
    constexpr auto start = ticks(2000), end = start+ticks(period);
    constexpr std::array<std::int64_t,2> tracks{1,2}, dryClips{101,103}, targetClips{106,107};
    constexpr std::array<std::int64_t,2> pageIds{21,23};
    Fixture fixture;
    fixture.write("peer-dry.wav",rate,24'000,-.125f,.25f);
    auto& db = fixture.store->db();
    db.exec("UPDATE tempo_map SET bpm=600 WHERE pos_ticks=0;"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Other source',2);"
            "INSERT INTO scenes(id,ord,name) VALUES(60,9,'Exact carry'),(61,10,'Tempo cue');"
            "UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=61;"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES"
            "(5,'peer-dry','peer-dry.wav','wav'),(6,'carry-one','carry-one.wav','wav'),"
            "(7,'carry-two','carry-two.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
            "(103,2,'audio',0,46126080),(106,1,'audio',0,40360320),(107,2,'audio',0,40360320);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(103,5,24000);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(2,10,103),(1,60,106),(2,60,107);"
            "INSERT INTO clip_launch(clip_id,ram_mode) VALUES(103,1);"
            "INSERT INTO clip_launch(clip_id,legato,ram_mode,launch_mode,launch_quant,clip_fade) VALUES"
            "(106,1,0,3,14,1),(107,1,0,3,14,1)");
    if (immediate)
        db.exec("UPDATE clip_launch SET legato=0,launch_mode=0,launch_quant=1 WHERE clip_id IN (106,107)");
    if (toggle) db.exec("UPDATE clip_launch SET launch_mode=2 WHERE clip_id IN (106,107)");
    if (gateRelease) db.exec("UPDATE clip_launch SET launch_mode=1 WHERE clip_id IN (106,107)");
    if (immediate) {
        SQLite::Statement saved(db,"INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.launchQuantization',?)");
        saved.bind(1,std::to_string(static_cast<int>(quantizedAll ? LaunchQuantization::Quarter : LaunchQuantization::None)));
        saved.exec();
    }
    if (older) {
        fixture.write("older-fade.wav",rate,24'000,.375f,-.3125f);
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(62,11,'Older fade');"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(8,'older-fade','older-fade.wav','wav');"
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(108,2,'audio',0,46126080);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(108,8,24000);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(2,62,108);"
                "INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade) VALUES(108,1,1,1);"
                "UPDATE clip_launch SET legato=1 WHERE clip_id=103");
    }
    for (std::size_t i=0;i<tracks.size();++i) {
        const auto rawOffset = i == 0 ? 0 : offsetTrackTwo;
        std::vector<float> waveform(static_cast<std::size_t>(sourceFrames)*2);
        for (std::size_t frame=0;frame<static_cast<std::size_t>(sourceFrames);++frame) {
            const auto source = static_cast<float>(static_cast<std::int64_t>(frame)-rawOffset) / 20'000.f;
            waveform[2*frame] = i == 0 ? .1f + .3f*source : .2f - .09f*source;
            waveform[2*frame+1] = i == 0 ? -.2f - .1f*source : .15f + .12f*source;
        }
        audio::WavWriter wav(fixture.directory.path()/(i == 0 ? "carry-one.wav" : "carry-two.wav"),
                             rate,2,audio::WavFormat::Float32);
        wav.write(waveform.data(),static_cast<std::uint32_t>(sourceFrames));
        wav.close();
        const auto map = audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{150'000,ticks(1000)},
            {160'000+rawOffset,ticks(1600)},{164'340+rawOffset,start},{174'300+rawOffset,end-ticks(100)},
            {174'500+rawOffset,end},{178'100+rawOffset,end+ticks(1800)},{sourceFrames,ticks(96'000)}},sourceFrames);
        require(static_cast<bool>(map),"encode independent native crop geometry");
        SQLite::Statement source(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers)"
                                    " VALUES(?,?,431000,1,'re-pitch',?)");
        source.bind(1,targetClips[i]); source.bind(2,static_cast<std::int64_t>(6+i));
        source.bind(3,map.bytes.data(),static_cast<int>(map.bytes.size()));
        source.exec();
        SQLite::Statement range(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=? WHERE id=?");
        range.bind(1,start); range.bind(2,end-start); range.bind(3,targetClips[i]); range.exec();
        SQLite::Statement crop(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(?,?)");
        crop.bind(1,targetClips[i]); crop.bind(2,end); crop.exec();
    }
    TempoMap clock;
    clock.events.push_back({0,static_cast<double>(bpm),0});
    const auto bankFor = [&](bool ram) {
        db.exec(ram ? "UPDATE clip_launch SET ram_mode=1 WHERE clip_id IN (106,107)"
                    : "UPDATE clip_launch SET ram_mode=0 WHERE clip_id IN (106,107)");
        const auto image = readClipProject(*fixture.store,rows::readModel(*fixture.store),true);
        std::vector<std::string> problems;
        auto bank = prepareStoredLaunchProject(*image,clock,rate,2,dueFrames,incarnation,problems);
        require(bank && bank->stored() && problems.empty(),"prepare the stored zero-delay pair");
        return bank;
    };
    struct WorkerProbe {
        std::atomic<unsigned> evicted{0};
        std::atomic<std::int64_t> held{-1}, onlyHold{-1};
        std::atomic<bool> armed{false}, opened{false};
    } gate;
    const ClipPlayback::RequestSnapshotProbeForTest probe{
        .context=&gate,
        .beforePageClaim=[](void* data,std::int64_t,std::int64_t page) noexcept {
            auto& state=*static_cast<WorkerProbe*>(data);
            const auto only=state.onlyHold.load(std::memory_order_relaxed);
            if (!state.armed.load(std::memory_order_acquire) || (page != 21 && page != 23) ||
                (only >= 0 && only != page)) return;
            state.held.store(page,std::memory_order_release);
            while (!state.opened.load(std::memory_order_acquire)) std::this_thread::yield();
        },
        .afterPageClaimAttempt=[](void* data,std::int64_t old,std::int64_t page,bool claimed) noexcept {
            auto& state=*static_cast<WorkerProbe*>(data);
            if (claimed && old != page && (old == 21 || old == 23))
                state.evicted.fetch_or(old == 21 ? 1u : 2u,std::memory_order_relaxed);
        }};
    const auto residentBank = bankFor(true), bank = bankFor(false);
    const std::array resident{residentBank->clip(106),residentBank->clip(107)};
    const std::array target{bank->clip(106),bank->clip(107)};
    require(resident[0] && resident[1] && !resident[0]->usesPages() && !resident[1]->usesPages() &&
            target[0] && target[1] && target[0]->warpPageReader() && target[1]->warpPageReader() &&
            target[0]->warpPageReader()!=target[1]->warpPageReader() &&
            target[0]->latencySamples()==0 && target[1]->latencySamples()==0,
            "real separate native page readers and independent resident stereo at zero delay");
    const std::array pages{target[0]->warpPageReader(),target[1]->warpPageReader()};
    for (const auto* reader : pages)
        require(reader->player().sourceEndsAt(end),"each actual private reader has the exact saved crop");

    struct OpenOnExit {
        WorkerProbe& gate;
        LaunchWarpSource& reader;
        ~OpenOnExit() {
            gate.opened.store(true,std::memory_order_release);
            ClipPlayback::setWarpRequestSnapshotProbeForTest(reader,nullptr);
        }
    } open{gate,*pages.front()};
    ClipPlayback::setWarpRequestSnapshotProbeForTest(*pages[0],&probe);
    const auto wait = [](auto ready) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    const auto reserve = [&](std::size_t i,LaunchWarpPosition position,std::int32_t frames) {
        audio::CallbackScope callback;
        if (!target[i]->reserveWarpCue(position,frames,{})) return false;
        pages[i]->releaseCue();
        return true;
    };
    const auto prefetch = [&](std::size_t i,LaunchWarpPosition position,std::int32_t frames) {
        audio::CallbackScope callback;
        target[i]->prefetchWarp(position,{},frames);
    };
    const auto placement = [&](std::int64_t anchor,std::int64_t at) {
        return LaunchWarpPosition{at,ticks(anchor),start};
    };
    struct Stereo {
        std::array<float,dueFrames> left{},right{};
        std::array<double,dueFrames> wideLeft{},wideRight{};
        AudioIo io(std::int32_t frames, float* (&out)[2],double* (&out64)[2]) {
            out[0]=left.data(); out[1]=right.data();
            out64[0]=wideLeft.data(); out64[1]=wideRight.data();
            AudioIo result{out,nullptr,2,0,frames,0};
            result.out64=out64;
            return result;
        }
    };
    std::array<Stereo,2> output, oracle;
    struct Ledger {
        std::array<std::array<LaunchTransition,16>,2> edges{};
        std::array<std::size_t,2> counts{};
    } ledger;
    std::array<LaunchTransition,32> captureStorage{};
    LaunchCaptureBuffer capture(captureStorage);
    LaunchAudioDriver driver(2);
    LaunchAudioRuntime runtime(bank,{1,2},dueFrames);
    Transport transport;
    if (!immediate) transport.locate(5);
    transport.play();
    const auto savedGlobal = readTransportSettings(*fixture.store).launchQuantization;
    if (immediate)
        require(savedGlobal == (quantizedAll ? LaunchQuantization::Quarter : LaunchQuantization::None),
                "load the actual saved transport launch setting");
    auto global = savedGlobal.value_or(LaunchQuantization::None);
    unsigned admission = 0, captured = 0;
    bool olderTailAtDue = false;
    const auto render = [&](std::int32_t frames) {
        LaunchBlock block;
        block.frames = frames;
        block.global = global;
        block.clock=&clock;
        block.tickAtSample=[](const void* raw,std::int64_t sample) noexcept {
            return static_cast<const TempoMap*>(raw)->secondsToTicks(static_cast<double>(sample)/rate);
        };
        block.sampleAtTick=[](const void* raw,std::int64_t tick) noexcept -> std::int64_t {
            return std::llround(static_cast<const TempoMap*>(raw)->ticksToSeconds(tick)*rate);
        };
        for (auto& track : output) track = {};
        {
            audio::CallbackScope callback;
            runtime.begin(driver,block,transport,transport.position(),&ledger,
                [](void* raw,const LaunchTransition& edge,std::int64_t) noexcept {
                    auto& out=*static_cast<Ledger*>(raw);
                    const auto track=edge.track==1 ? 0u : 1u;
                    if (out.counts[track] < out.edges[track].size()) out.edges[track][out.counts[track]++]=edge;
                },nullptr,nullptr,immediate ? &capture : nullptr,bpm);
            if (transport.position()==due) {
                admission=LaunchAudioCarryTestAccess::pairedCarry(runtime,false);
                olderTailAtDue=LaunchAudioCarryTestAccess::hasOlderPairTail(runtime);
            }
            if (immediate || transport.position()==nextCut)
                captured=LaunchAudioCarryTestAccess::pairedCarry(runtime,true);
            for (std::size_t i=0;i<tracks.size();++i) {
                float* out[2]{};
                double* out64[2]{};
                (void)output[i].io(frames,out,out64);
                NodeIo io;
                io.out=out; io.out64=out64; io.channels=2; io.frames=frames; io.sampleRate=rate;
                runtime.overlay(tracks[i],io);
            }
            runtime.finish(driver);
        }
        transport.advance(frames);
    };
    const auto stop = [&](std::size_t i) {
        return LaunchRequest{LaunchRequestKind::StopTrack,tracks[i],{},{},incarnation};
    };
    const auto postPair = [&](std::int64_t scene,const auto& clips) {
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,tracks[0],scene,clips[0],incarnation},
                                       LaunchRequest{LaunchRequestKind::SlotPress,tracks[1],scene,clips[1],incarnation}}),
                "post the two independently saved slot presses");
    };
    const auto compare = [&](std::int32_t frames) {
        const auto size=static_cast<std::size_t>(frames);
        unsigned mask=0;
        for (std::size_t i=0;i<tracks.size();++i) {
            const auto matches = [size,immediate](const auto& a,const auto& b) {
                if (immediate) return std::memcmp(a.data(),b.data(),size*sizeof(a.front()))==0;
                return std::equal(a.begin(),a.begin()+static_cast<std::ptrdiff_t>(size),b.begin());
            };
            if (matches(output[i].left,oracle[i].left) && matches(output[i].right,oracle[i].right) &&
                matches(output[i].wideLeft,oracle[i].wideLeft) && matches(output[i].wideRight,oracle[i].wideRight))
                mask |= 1u << i;
        }
        return mask;
    };
    const auto oracleWith = [&](std::int32_t frames,auto prepare) {
        for (std::size_t i=0;i<tracks.size();++i) {
            oracle[i]={};
            float* out[2]{};
            double* out64[2]{};
            const auto io=oracle[i].io(frames,out,out64);
            prepare(io,*resident[i]);
        }
    };
    const auto segment = [](const AudioIo& io,const LaunchAudioClip& clip,std::int32_t offset,
                            std::int32_t frames,LaunchWarpPosition at,std::int64_t age) {
        renderLaunchAudio(io,offset,frames,&clip,0,1.f,age,at);
    };
    const auto fade = [](const AudioIo& io,const LaunchAudioClip& clip,std::int32_t offset,
                         std::int32_t frames,LaunchWarpPosition at,std::int64_t age) {
        mixLaunchAudioTail(io,offset,frames,clip,0,1,age,period,at);
    };

    if (immediate) {
        constexpr auto stopAt = period;
        const auto peerStarts = differentEnds ? 10 : 0;
        const std::array<LaunchWarpPosition,2> launch{placement(0,0),placement(peerStarts,peerStarts)};
        for (std::size_t i=0;i<tracks.size();++i) prefetch(i,launch[i],static_cast<std::int32_t>(period));
        require(wait([&] {return reserve(0,launch[0],static_cast<std::int32_t>(period)) &&
                                        reserve(1,launch[1],static_cast<std::int32_t>(period));}),
                "ordinary launch worker warms both actual independent source windows");
        if (peerStarts) {
            require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,60,targetClips[0],incarnation}}),
                    "start one real native run slightly earlier");
            render(peerStarts);
            require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,2,60,targetClips[1],incarnation}}),
                    "start the same saved crop on the peer at its different physical clock");
            render(536-peerStarts);
        } else {
            postPair(60,targetClips);
            render(536);
        }
        std::array<LaunchTrackStatus,2> rows{};
        LaunchStatusHeader status{};
        require(driver.readStatus(rows,status) && ledger.counts==std::array<std::size_t,2>{1,1} &&
                rows[0].clip==106 && rows[1].clip==107 && rows[0].run!=rows[1].run,
                "both distinct live faded runs own their independent readers before Stop");
        const std::array run{rows[0].run,rows[1].run};
        std::array<LaunchWarpPosition,2> endWindow{};
        for (std::size_t i=0;i<tracks.size();++i) {
            const auto& edge=ledger.edges[i][0];
            const auto endSample=stopAt+edge.sample;
            require(edge.sample==(i==0 ? 0 : peerStarts) && edge.fade && edge.sourceTick==start,
                    "every actual ordinary slot start has its own exact saved body");
            endWindow[i]=placement(edge.sample,endSample-1);
            const auto placed=pages[i]->player().launchAt(static_cast<double>(endWindow[i].anchorTick),
                                                         static_cast<double>(endWindow[i].anchorSourceTick));
            bool needsPage=false;
            pages[i]->player().sourceRanges(placed,endWindow[i].frame,endWindow[i].frame,[&](audio::WarpSourceRange range) {
                needsPage |= range.first < (pageIds[i]+1)*8192 && range.last>pageIds[i]*8192;
            });
            require(placed.endFrame==endSample && needsPage && reserve(i,endWindow[i],1),
                    "both live placements prove their true End and separate endpoint dependencies");
            float* narrow[2]{};
            double* wide[2]{};
            const auto io=oracle[i].io(64,narrow,wide);
            auto body=launch[i];
            body.frame=536;
            renderLaunchAudio(io,0,64,resident[i],0,1.f,536-edge.sample,body);
        }
        render(64);
        require(transport.position()==stopAt && compare(64)==3 && pages[0]->underrunSamples()==0 &&
                pages[1]->underrunSamples()==0 && ledger.counts==std::array<std::size_t,2>{1,1},
                "the actual preceding physical body produces both independent signed resident outputs");
        require(output[0].left[63]>0 && output[0].right[63]<0 && output[1].left[63]<0 && output[1].right[63]>0,
                "the two actual ordinary samples have opposite signed stereo, so one witness cannot stand for both");
        gate.evicted.store(0,std::memory_order_relaxed);
        for (std::size_t i=0;i<tracks.size();++i) prefetch(i,{500,ticks(500),ticks(500)},500);
        require(wait([&] {return gate.evicted.load()==3 && !reserve(0,endWindow[0],1) &&
                                         !reserve(1,endWindow[1],1);}),
                "real worker traffic evicts both independent raw End pages");
        gate.armed.store(true,std::memory_order_release);
        for (std::size_t i=0;i<tracks.size();++i) prefetch(i,endWindow[i],1);
        require(wait([&] {return gate.held.load()>=0;}) && !reserve(0,endWindow[0],1) &&
                !reserve(1,endWindow[1],1),"park the worker while both real End pages are still cold");
        const LaunchRequest stopAll{LaunchRequestKind::StopAll,{},{},{},incarnation};
        if (twoAll)
            require(driver.post(std::array{stopAll,stopAll}),"one later Stop All must win on both tracks in a shared drain");
        else if (all)
            require(driver.post(std::array{stopAll}),"post the actual Stop All using the saved transport setting");
        else if (toggle)
            postPair(60,targetClips);
        else if (gateRelease)
            require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotRelease,1,60,targetClips[0],incarnation},
                                           LaunchRequest{LaunchRequestKind::SlotRelease,2,60,targetClips[1],incarnation}}),
                    "release both actual held Gate slots while the old runs are still live");
        else if (allThenTrack)
            require(driver.post(std::array{stopAll,stop(0)}),"explicit track Stop overwrites one broadcast recipient");
        else if (trackThenAll)
            require(driver.post(std::array{stop(0),stopAll}),"later Stop All overwrites the earlier track request");
        else if (oneStop)
            require(driver.post(std::array{stop(0)}),"post only the first immediate Stop");
        else if (!natural)
            require(driver.post(std::array{stop(0),stop(1)}),"post both immediate Stops as one actual driver batch");

        const auto expected = testCase == PairedCarryCase::ImmediateStops || splitImmediate ||
            (all && !quantizedAll) || trackThenAll ? 3u : 0u;
        const std::array expectedTrackStop{
            !(all || natural || toggle || gateRelease || trackThenAll),
            !(all || natural || toggle || gateRelease || allThenTrack || trackThenAll || oneStop)};
        std::array<std::uint64_t,2> expectedBroadcast{};
        if (twoAll || trackThenAll) expectedBroadcast = {4,4};
        else if (all && !quantizedAll) expectedBroadcast = {3,3};
        else if (allThenTrack) expectedBroadcast = {0,3};
        constexpr std::int32_t stopFrames = fadeFrames+23;
        const auto check = [&](std::int32_t count,std::int32_t elapsed) {
            for (std::size_t i=0;i<tracks.size();++i) {
                oracle[i]={};
                float* narrow[2]{};
                double* wide[2]{};
                const auto io=oracle[i].io(count,narrow,wide);
                auto position=launch[i];
                position.frame=stopAt+elapsed;
                mixLaunchAudioTail(io,0,count,*resident[i],0,1,elapsed,stopAt-launch[i].frame,position);
            }
            if (peerStarts && elapsed==0) {
                Stereo held;
                float* narrow[2]{};
                double* wide[2]{};
                const auto io=held.io(count,narrow,wide);
                auto endpoint=endWindow[1];
                endpoint.frame++;
                mixLaunchAudioTail(io,0,count,*resident[1],0,1,0,stopAt-launch[1].frame,endpoint);
                require(oracle[1].left[0]!=held.left[0] || oracle[1].right[0]!=held.right[0],
                        "the earlier actual peer Stop needs advancing PCM distinct from a held End");
            }
            render(count);
            const auto same=compare(count);
            require(same==expected && captured==expected,
                    "both exact witnesses commit together or both ordinary reads run");
            bool sameSum=true;
            for (std::int32_t frame=0;frame<count;++frame) {
                const auto k=static_cast<std::size_t>(frame);
                sameSum=sameSum &&
                    output[0].left[k]+output[1].left[k]==oracle[0].left[k]+oracle[1].left[k] &&
                    output[0].right[k]+output[1].right[k]==oracle[0].right[k]+oracle[1].right[k] &&
                    output[0].wideLeft[k]+output[1].wideLeft[k]==oracle[0].wideLeft[k]+oracle[1].wideLeft[k] &&
                    output[0].wideRight[k]+output[1].wideRight[k]==oracle[0].wideRight[k]+oracle[1].wideRight[k];
                if (elapsed+frame>=fadeFrames)
                    require(output[0].left[k]==0 && output[0].right[k]==0 && output[1].left[k]==0 && output[1].right[k]==0 &&
                            output[0].wideLeft[k]==0 && output[0].wideRight[k]==0 &&
                            output[1].wideLeft[k]==0 && output[1].wideRight[k]==0,
                            "both tracks remain silent after their configured outgoing Fade");
            }
            require(sameSum==(expected==3),"the two actual carriers produce their independent signed sum");
        };
        if (splitImmediate || splitAll) {
            check(1,0);
            check(73,1);
            check(stopFrames-74,74);
        } else check(stopFrames,0);
        for (std::size_t i=0;i<tracks.size();++i) {
            const auto& edge=ledger.edges[i][1];
            require(ledger.counts[i]==2 && edge.newClip==0 && edge.oldRun==run[i] &&
                    edge.sample==stopAt && edge.offset==0 && edge.oldFade &&
                    edge.explicitImmediateStopTrack==expectedTrackStop[i] &&
                    edge.immediateStopAllRequest==expectedBroadcast[i] &&
                    pages[i]->underrunSamples()==((expected&(1u<<i)) ? 0u : static_cast<unsigned>(fadeFrames)),
                    "ordinary Stop or natural End settles on the same physical deadline and original run");
            const auto stored = capture.transitions();
            const auto recorded = std::ranges::find_if(stored,[&](const auto& item) {
                return item.track==edge.track && item.oldRun==edge.oldRun;
            });
            require(!capture.overflowed() && stored.size()==4 && recorded!=stored.end() &&
                    recorded->sample==edge.sample && recorded->offset==edge.offset &&
                    recorded->explicitImmediateStopTrack==edge.explicitImmediateStopTrack &&
                    recorded->immediateStopAllRequest==expectedBroadcast[i],
                    "the source-layout Capture buffer preserves the actual stop receipt");
        }
        require(driver.readStatus(rows,status) && rows[0].clip==0 && rows[1].clip==0,
                "neither old run survives the two Stop settlements");
        const auto queued = quantizedAll ? LaunchQueuedAction::Stop : LaunchQueuedAction::None;
        require(rows[0].queued.action==queued && rows[1].queued.action==queued,
                "only the independently later saved Quarter Stop All remains queued");
        if (quantizedAll)
            require(rows[0].queued.tick==textproj::kPPQ && rows[1].queued.tick==textproj::kPPQ,
                    "the saved Quarter Stop All is scheduled beyond the musical Ends");
        oracle={};
        render(23);
        require(compare(23)==3 && captured==0 && ledger.counts==std::array<std::size_t,2>{2,2} &&
                !reserve(0,endWindow[0],1) && !reserve(1,endWindow[1],1) &&
                allocations==0 && audio::callbackFileIo==0,
                "later callbacks stay silent while both true endpoints are still cold");
        gate.opened.store(true,std::memory_order_release);
        require(wait([&] {return reserve(0,endWindow[0],1) && reserve(1,endWindow[1],1);}),
                "both independent raw dependencies can refill after stopping");
        render(stopFrames);
        require(compare(stopFrames)==3 && ledger.counts==std::array<std::size_t,2>{2,2} &&
                allocations==0 && audio::callbackFileIo==0,
                "neither stopped run returns after refill and no callback allocation or file read occurs");
        if (quantizedAll) {
            constexpr std::int64_t quarter = 4800;
            while (transport.position() < quarter+1) {
                const auto count = static_cast<std::int32_t>(std::min<std::int64_t>(dueFrames,quarter+1-transport.position()));
                render(count);
                require(compare(count)==3 && allocations==0 && audio::callbackFileIo==0,
                        "the stopped tracks stay silent as the transport crosses the later grid");
            }
            require(driver.readStatus(rows,status) && rows[0].queued.action==LaunchQueuedAction::None &&
                    rows[1].queued.action==LaunchQueuedAction::None && ledger.counts==std::array<std::size_t,2>{2,2},
                    "the later global request clears at Quarter without replaying or adding a false Stop edge");
        }
        return;
    }

    postPair(10,dryClips);
    render(1883);
    require(transport.position()==1888 && ledger.counts==std::array<std::size_t,2>{1,1},
            "both outgoing dry runs start before the scheduled request");
    if (older) {
        render(static_cast<std::int32_t>(olderStarts-transport.position()));
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,tracks[1],olderScene,olderClip,incarnation}}),
                "start an unrelated authored Fade with an actual slot press");
        render(static_cast<std::int32_t>(olderStops-olderStarts));
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,tracks[1],10,dryClips[1],incarnation}}),
                "replace the matured faded run before posting the scheduled pair");
        render(static_cast<std::int32_t>(queueAfterOlder-olderStops));
        require(ledger.counts==std::array<std::size_t,2>{1,3} &&
                ledger.edges[1][1].sample==olderStarts && ledger.edges[1][1].newClip==olderClip &&
                ledger.edges[1][2].sample==olderStops && ledger.edges[1][2].oldClip==olderClip &&
                ledger.edges[1][2].newClip==dryClips[1] && ledger.edges[1][2].oldFade && !ledger.edges[1][2].fade &&
                ledger.edges[1][1].sourceTick>0 && ledger.edges[1][2].sourceTick>ledger.edges[1][1].sourceTick,
                "both preparatory starts preserve phase and the earlier unrelated run spills its true Fade");
    }
    const std::array<std::size_t,2> firstDue{1,older ? 3u : 1u};
    postPair(60,targetClips);
    render(static_cast<std::int32_t>(due-transport.position()));
    require(transport.position()==due && ledger.counts==firstDue,
            "both requests stay queued to their saved grid");
    const auto requestEviction=[&](std::size_t i,LaunchWarpPosition bodyWindow) {
        const auto& player=pages[i]->player();
        const auto wanted = [&](LaunchWarpPosition position,std::int64_t last) {
            const auto placed=player.launchAt(static_cast<double>(position.anchorTick),static_cast<double>(position.anchorSourceTick));
            std::array<bool,64> result{};
            player.sourceRanges(placed,position.frame,last,[&](audio::WarpSourceRange range) {
                if (range.first >= range.last) return;
                for (auto page=range.first/8192;page<=(range.last-1)/8192;++page)
                    if (page>=0 && page<static_cast<std::int64_t>(result.size()))
                        result[static_cast<std::size_t>(page)]=true;
            });
            return result;
        };
        const auto body=wanted(bodyWindow,bodyWindow.frame);
        const auto bodyCount=std::ranges::count(body,true);
        require(bodyCount>0 && bodyCount<8 && !body[static_cast<std::size_t>(pageIds[i])],
                "the saved body has a nonempty raw page set disjoint from the old End");
        std::int32_t demand=0;
        LaunchWarpPosition dense{};
        for (std::int64_t phase : {0,125,250,375,500,625})
            for (std::int32_t frames=10;frames<650 && demand==0;++frames) {
                const auto at=bodyWindow.frame+1-frames;
                dense={at,ticks(at),ticks(phase)};
                const auto requested=wanted(dense,bodyWindow.frame);
                bool disjoint=!requested[static_cast<std::size_t>(pageIds[i])];
                for (std::size_t page=0;page<body.size();++page)
                    disjoint=disjoint && !(body[page] && requested[page]);
                if (disjoint && std::ranges::count(requested,true)==8-bodyCount) demand=frames;
            }
        require(demand>0,"find a dense raw span whose demand excludes the old End and complements the body");
        const std::array savedBody{bodyWindow};
        {
            audio::CallbackScope callback;
            target[i]->prefetchWarp(dense,savedBody,demand);
        }
    };
    if (refused) {
        const auto dueBody=placement(due,due);
        const auto dueEnd=placement(due,due+period-1);
        require(wait([&] {return reserve(0,dueBody,static_cast<std::int32_t>(period)) &&
                                        reserve(1,dueEnd,1);}),
                "the first candidate and the peer endpoint are initially warm");
        requestEviction(1,dueBody);
        require(wait([&] {return (gate.evicted.load()&2u) && !reserve(1,dueEnd,1) &&
                                        reserve(1,dueBody,1) && reserve(0,dueBody,static_cast<std::int32_t>(period));}),
                "ordinary traffic leaves only the peer cue end cold");
        gate.onlyHold.store(pageIds[1],std::memory_order_relaxed);
        gate.armed.store(true,std::memory_order_release);
        prefetch(1,dueBody,1);
        require(wait([&] {return gate.held.load()==pageIds[1];}) && !reserve(1,dueEnd,1) &&
                    reserve(1,dueBody,1) && reserve(0,dueBody,static_cast<std::int32_t>(period)),
                "park the peer's actual missing page before attempting the paired lease");
        render(dueFrames);
        require(admission==0 && ledger.counts==std::array<std::size_t,2>{8,8} &&
                    ledger.edges[0][1].sample==due && ledger.edges[1][1].sample==due &&
                    pages[0]->underrunSamples()==0 && pages[1]->underrunSamples()>0,
                "refusal of the second full cue keeps normal starts and admits neither carry");
        require(reserve(0,placement(6000,nextCut),1) && allocations==0 && audio::callbackFileIo==0,
                "rollback releases the first reader's real admission without allocation or disk");
        gate.opened.store(true,std::memory_order_release);
        std::puts("PASS -- cold peer refuses paired carry and rolls back the warm first cue");
        return;
    }
    if (older)
        require(wait([&] {return reserve(0,placement(due,due),static_cast<std::int32_t>(period)) &&
                                        reserve(1,placement(due,due),static_cast<std::int32_t>(period));}),
                "both scheduled readers can reserve the whole saved body");
    render(dueFrames);
    require(transport.position()==nextCut && ledger.counts==std::array{firstDue[0]+7,firstDue[1]+7},
            "both complete schedules reach the real callback cut");
    if (older)
        require(olderTailAtDue && admission==0,
                "an older unrelated live Fade in the callback prefix bars the paired carry");
    for (std::size_t i=0;i<tracks.size();++i) {
        const auto& first=ledger.edges[i][firstDue[i]];
        require(first.sample==due && first.oldClip==dryClips[i] && first.newClip==targetClips[i] &&
                first.sourceTick==start && !first.oldFade,
                "both actual scheduled requests start at their saved phase and the shared due sample");
        for (std::size_t k=1;k<7;++k) {
            const auto& edge=ledger.edges[i][firstDue[i]+k];
            require(edge.sample==due+static_cast<std::int64_t>(k)*period &&
                    edge.oldClip==targetClips[i] && edge.newClip==targetClips[i],
                    "check every actual saved-Start deadline and old run");
        }
    }
    oracleWith(dueFrames,[&](const auto& io,const auto& clip) {
        for (std::int32_t at=0;at<dueFrames;at+=static_cast<std::int32_t>(period)) {
            const auto size=std::min(dueFrames-at,static_cast<std::int32_t>(period));
            segment(io,clip,at,size,placement(due+at,due+at),0);
        }
        for (std::int32_t at=static_cast<std::int32_t>(period);at<dueFrames;at+=static_cast<std::int32_t>(period))
            fade(io,clip,at,dueFrames-at,placement(due+at-period,due+at),0);
    });
    if (older) {
        const auto* reference=residentBank->clip(olderClip);
        require(reference && reference->frames()>0 && !reference->followsTempo() && !reference->usesPages(),
                "use a separately prepared resident copy for the older raw Fade");
        const auto age=due-olderStops;
        const auto elapsed=olderStops-olderStarts;
        float* out[2]{};
        double* out64[2]{};
        const auto io=oracle[1].io(dueFrames,out,out64);
        mixLaunchAudioTail(io,0,fadeFrames-static_cast<std::int32_t>(age),*reference,0,1.f,age,elapsed);
    }
    require(compare(dueFrames)==3 && pages[0]->underrunSamples()==0 && pages[1]->underrunSamples()==0,
            "both warm body and Fade buffers match independent resident stereo in both widths");

    const auto endpoint=placement(5400,5999), next=placement(6000,nextCut);
    for (std::size_t i=0;i<tracks.size();++i) {
        std::array<float,2> got{}, want{};
        float* out[]{&got[0],&got[1]};
        float* ref[]{&want[0],&want[1]};
        const AudioIo one{out,nullptr,2,0,1,0}, independent{ref,nullptr,2,0,1,0};
        bool hit=false;
        {
            audio::CallbackScope callback;
            if (target[i]->reserveWarpCue(endpoint,1,{})) {
                hit=target[i]->renderWarp(one,0,1,endpoint,1.0,-1);
                pages[i]->releaseCue();
            }
        }
        segment(independent,*resident[i],0,1,endpoint,-1);
        require(hit && got==want,"each paged End−1 first matches independently rendered raw stereo");
        const auto placed=pages[i]->player().launchAt(static_cast<double>(endpoint.anchorTick),static_cast<double>(endpoint.anchorSourceTick));
        struct Tap { std::int64_t page; bool hit; } tap{pageIds[i],false};
        const audio::WarpStreamInput input{&tap,[](void* raw,std::int64_t frame,std::uint16_t) noexcept {
            auto& targetTap=*static_cast<Tap*>(raw); targetTap.hit |= frame>=0 && frame/8192==targetTap.page;
            return .25f;
        }};
        require(pages[i]->player().renderFrame(placed,endpoint.frame,input,got) && tap.hit,
                "both actual DSP endpoints read their respective disjoint raw pages");
    }
    gate.evicted.store(0);
    for (std::size_t i=0;i<tracks.size();++i) requestEviction(i,next);
    const auto coldPair = wait([&] {return gate.evicted.load()==3 && !reserve(0,endpoint,1) && !reserve(1,endpoint,1) &&
                                    reserve(0,next,1) && reserve(1,next,1);});
    require(coldPair,"real worker traffic evicts both endpoint pages while preserving both current bodies");
    gate.armed.store(true,std::memory_order_release);
    prefetch(0,next,1);
    prefetch(1,next,1);
    require(wait([&] {return gate.held.load()>=0;}) && !reserve(0,endpoint,1) && !reserve(1,endpoint,1) &&
            reserve(0,next,1) && reserve(1,next,1),
            "the paused worker has two genuinely absent endpoints but both saved bodies are warm");
    render(1);
    oracleWith(1,[&](const auto& io,const auto& clip) {
        segment(io,clip,0,1,next,fadeFrames-1);
        fade(io,clip,0,1,placement(5400,nextCut),fadeFrames-1);
    });
    const auto exact=compare(1);
    require(oracle[0].left[0]>0 && oracle[0].right[0]<0 && oracle[1].left[0]<0 && oracle[1].right[0]>0,
            "the independent references contribute opposite signed stereo");

    const auto sum32=std::array{output[0].left[0]+output[1].left[0],output[0].right[0]+output[1].right[0]};
    const auto sum64=std::array{output[0].wideLeft[0]+output[1].wideLeft[0],output[0].wideRight[0]+output[1].wideRight[0]};
    const auto sumExact = sum32==std::array{oracle[0].left[0]+oracle[1].left[0],oracle[0].right[0]+oracle[1].right[0]} &&
        sum64==std::array{oracle[0].wideLeft[0]+oracle[1].wideLeft[0],oracle[0].wideRight[0]+oracle[1].wideRight[0]};
    const auto lost=std::array{pages[0]->underrunSamples(),pages[1]->underrunSamples()};
    const auto expectedMask = older ? 0u : 3u;
    require(admission==expectedMask && captured==expectedMask && exact==expectedMask && sumExact==(expectedMask==3),
            "the admitted pair contributes both exact signed endpoint samples");
    require(lost[0]==((expectedMask&1u) ? 0u : 1u) && lost[1]==((expectedMask&2u) ? 0u : 1u),
            "each missing endpoint is heard exactly when its carry was held");
    gate.opened.store(true,std::memory_order_release);
    const auto stopSample=transport.position();
    const auto stopBody=placement(6000,stopSample);
    const auto stopTail=placement(6000,tiedStop);
    for (std::size_t i=0;i<tracks.size();++i) prefetch(i,stopBody,static_cast<std::int32_t>(tiedStop-stopSample));
    require(wait([&] {return reserve(0,stopBody,static_cast<std::int32_t>(tiedStop-stopSample)) &&
                                    reserve(1,stopBody,static_cast<std::int32_t>(tiedStop-stopSample));}),
            "rewarm both exact Stop bodies and End−1 independently");
    global=LaunchQuantization::ThirtySecond;
    require(driver.post(std::array{stop(0),stop(1)}),"post both tied Stops while holding Repeat");
    render(dueFrames);
    oracleWith(dueFrames,[&](const auto& io,const auto& clip) {
        const auto count=static_cast<std::int32_t>(tiedStop-stopSample);
        segment(io,clip,0,count,stopBody,stopSample-6000);
        fade(io,clip,count,dueFrames-count,stopTail,0);
    });
    const std::array stopIndices{firstDue[0]+7,firstDue[1]+7};
    const std::array finalCounts{stopIndices[0]+1,stopIndices[1]+1};
    require(compare(dueFrames)==3 && ledger.counts==finalCounts &&
            ledger.edges[0][stopIndices[0]].newClip==0 && ledger.edges[1][stopIndices[1]].newClip==0 &&
            ledger.edges[0][stopIndices[0]].sample==tiedStop && ledger.edges[1][stopIndices[1]].sample==tiedStop &&
            lost==std::array{pages[0]->underrunSamples(),pages[1]->underrunSamples()},
            "both tied Stops own the deadline and their real endpoint Fades before silence");
    render(dueFrames);
    oracleWith(dueFrames,[](const auto&,const auto&){});
    require(compare(dueFrames)==3 && ledger.counts==finalCounts &&
            allocations==0 && audio::callbackFileIo==0,
            "stopped tracks never restart or touch callback allocation and disk");
    std::puts(older ? "PASS -- older Fade blocks a scheduled native pair" :
                     "PASS -- paired scheduled native End Fades survive both cold pages and stop exactly");
}


void exactImmediatePairStops() {
    for (const auto test : {PairedCarryCase::ImmediateStops,PairedCarryCase::SplitImmediateStops,
                           PairedCarryCase::DifferentEnds,PairedCarryCase::OneExplicitStop})
        pairedCarriedRePitch(test);
    std::puts("PASS -- immediate exact-End Stop pairs carry both independent Fades together");
}

void exactImmediatePairStopAll() {
    for (const auto test : {PairedCarryCase::NaturalEnds,PairedCarryCase::StopAllNone,PairedCarryCase::StopAllQuarter,
                           PairedCarryCase::ToggleStop,PairedCarryCase::GateRelease,PairedCarryCase::AllThenTrack,
                           PairedCarryCase::TrackThenAll,PairedCarryCase::TwoStopAll,PairedCarryCase::SplitStopAll})
        pairedCarriedRePitch(test);
    std::puts("PASS -- one winning immediate Stop All carries both independent native End Fades");
}

void scheduledBeatsCarryRange() {
    constexpr auto endTie = NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut;
    constexpr auto priorTail = NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsWithPriorTail;
    constexpr std::array<std::int32_t,3> fullPartition{1,64,126};
    constexpr std::array<std::int32_t,3> partialPartition{13,17,67};
    nativeManualLegato("beats",endTie,false,CarriedFadePeer::None,2);
    nativeManualLegato("beats",endTie,false,CarriedFadePeer::None,191);
    nativeManualLegato("beats",endTie,false,CarriedFadePeer::None,191,{fullPartition});
    nativeManualLegato("beats",endTie,false,CarriedFadePeer::None,97,{partialPartition});
    nativeManualLegato("beats",endTie,false,CarriedFadePeer::None,191,{.coldSavedBody=true});
    nativeManualLegato("beats",priorTail,false,CarriedFadePeer::None,191);
    nativeManualLegato("beats",endTie,false,CarriedFadePeer::Stop,191);
}

void scheduledTextureCarryRange() {
    constexpr auto endTie = NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut;
    constexpr auto priorTail = NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsWithPriorTail;
    constexpr std::array<std::int32_t,3> fullPartition{1,64,126};
    constexpr std::array<std::int32_t,3> partialPartition{31,1,65};
    nativeManualLegato("texture",endTie,false,CarriedFadePeer::None,2);
    nativeManualLegato("texture",endTie,false,CarriedFadePeer::None,3);
    nativeManualLegato("texture",endTie,false,CarriedFadePeer::None,191);
    nativeManualLegato("texture",endTie,false,CarriedFadePeer::None,191,{fullPartition});
    nativeManualLegato("texture",endTie,false,CarriedFadePeer::None,97,{partialPartition});
    nativeManualLegato("texture",endTie,false,CarriedFadePeer::None,191,{.coldSavedBody=true});
    nativeManualLegato("texture",priorTail,false,CarriedFadePeer::None,191);
    nativeManualLegato("texture",endTie,false,CarriedFadePeer::Stop,191);
}

enum class ImmediateStopPeer { Dry, LiveFade, OlderLiveFade, PriorTail };

void exactEndStopWithPeer(std::int64_t track, ImmediateStopPeer peer, bool splitStop) {
    constexpr std::int32_t maxFrames = 1024, fadeFrames = 192, stopFrames = fadeFrames+23;
    constexpr std::uint32_t rate = 48'000, bpm = 600;
    constexpr std::uint64_t incarnation = 109;
    constexpr std::int64_t clip = 106, peerClip = 107, due = 600, peerStopFrame = due-64;
    constexpr std::int64_t page = 21, rawPageFrames = 8192;
    constexpr float peerL = .34375f, peerR = -.21875f;
    constexpr auto ticks = [](std::int64_t frames) {
        return (frames * textproj::kPPQ + 2400)/4800;
    };
    constexpr auto start = ticks(2000);
    constexpr auto sourceEnd = ticks(2600);
    const auto peerTrack = 3-track;
    Fixture fixture;
    fixture.write("peer.wav",rate,24000,peerL,peerR);
    constexpr std::uint32_t sourceFrames = 431000;
    {
        std::vector<float> samples(2*sourceFrames);
        for (std::size_t i=0;i<sourceFrames;++i) {
            samples[2*i] = .23f + static_cast<float>(i)*.0000024f;
            samples[2*i+1] = -.31f - static_cast<float>(i)*.0000017f;
        }
        audio::WavWriter wave(fixture.directory.path()/"endpoint.wav",rate,2,audio::WavFormat::Float32);
        wave.write(samples.data(),sourceFrames);
        wave.close();
    }
    auto& db = fixture.store->db();
    db.exec("DELETE FROM clip_slots;"
            "UPDATE tempo_map SET bpm=600;"
            "INSERT INTO scenes(id,ord,name,tempo_bpm,tempo_enabled) VALUES(60,9,'Unused tempo recall',600,1);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Independent raw peer',2);"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES"
            "(6,'native-endpoint','endpoint.wav','wav',48000,2,431000),"
            "(7,'raw-peer','peer.wav','wav',48000,2,24000);");
    SQLite::Statement nativeClip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks,content_offset_ticks) "
                                    "VALUES(106,?,'audio',0,0,?,?)");
    nativeClip.bind(1,track); nativeClip.bind(2,sourceEnd-start); nativeClip.bind(3,start); nativeClip.exec();
    SQLite::Statement rawClip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(107,?,'audio',0,46126080)");
    rawClip.bind(1,peerTrack); rawClip.exec();
    SQLite::Statement slots(db,"INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(?,10,106),(?,20,107)");
    slots.bind(1,track); slots.bind(2,peerTrack); slots.exec();
    db.exec("INSERT INTO clip_launch(clip_id,launch_quant,clip_fade,ram_mode) VALUES(106,1,1,0),(107,1,0,0);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(107,7,24000);");
    SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(106,?)");
    end.bind(1,sourceEnd); end.exec();
    const auto markers = audio::writeWarpMap(std::array{WarpMarker{0,0},WarpMarker{150000,ticks(1000)},
        WarpMarker{160000,ticks(1600)},WarpMarker{164340,start},WarpMarker{174300,sourceEnd-ticks(100)},
        WarpMarker{174500,sourceEnd},WarpMarker{178100,ticks(4400)},WarpMarker{sourceFrames,ticks(96000)}},sourceFrames);
    require(static_cast<bool>(markers),"save the unrolled crop and disjoint dense worker region");
    SQLite::Statement warp(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                              "VALUES(106,6,431000,1,'re-pitch',?)");
    warp.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size())); warp.exec();
    TempoMap clock;
    clock.events.push_back({0,bpm,0});
    const auto prepare = [&](bool resident, bool peerFade) {
        SQLite::Statement nativeMode(db,"UPDATE clip_launch SET ram_mode=? WHERE clip_id=106");
        nativeMode.bind(1,resident ? 1 : 0); nativeMode.exec();
        SQLite::Statement peerMode(db,"UPDATE clip_launch SET clip_fade=? WHERE clip_id=107");
        peerMode.bind(1,peerFade ? 1 : 0); peerMode.exec();
        const auto project = readClipProject(*fixture.store,rows::readModel(*fixture.store),true);
        std::vector<std::string> problems;
        auto bank = prepareStoredLaunchProject(*project,clock,rate,2,maxFrames,incarnation,problems);
        require(bank && bank->stored() && problems.empty(),"prepare the actual stored two-track bank");
        return bank;
    };
    struct Gate {
        std::atomic<bool> armed{false}, evicted{false}, held{false}, resume{false};
    } gate;
    const ClipPlayback::RequestSnapshotProbeForTest hook{
        .context=&gate,
        .beforePageClaim=[](void* state,std::int64_t,std::int64_t requested) noexcept {
            auto& current = *static_cast<Gate*>(state);
            if (requested != page || !current.armed.load(std::memory_order_acquire)) return;
            current.held.store(true,std::memory_order_release);
            while (!current.resume.load(std::memory_order_acquire)) std::this_thread::yield();
        },
        .afterPageClaimAttempt=[](void* state,std::int64_t oldPage,std::int64_t requested,bool took) noexcept {
            if (took && oldPage == page && requested != page)
                static_cast<Gate*>(state)->evicted.store(true,std::memory_order_release);
        }};
    const auto residentBank = prepare(true,false);
    const auto after = prepare(false,peer == ImmediateStopPeer::LiveFade);
    const auto oldBank = peer == ImmediateStopPeer::PriorTail || peer == ImmediateStopPeer::OlderLiveFade;
    const auto older = oldBank ? prepare(false,true) : after;
    const auto retainedBank = peer == ImmediateStopPeer::PriorTail ? prepare(false,true) : nullptr;
    const auto* target = after->clip(clip);
    const auto* reference = residentBank->clip(clip);
    const auto* independent = after->clip(peerClip)->pageReader();
    const auto* originalPeer = older->clip(peerClip)->pageReader();
    require(target && reference && independent && originalPeer && target->warpPageReader() &&
            !reference->usesPages() && target->latencySamples() == 0 && after->clip(peerClip)->latencySamples() == 0,
            "use independent native and real paged zero-delay sources");
    auto& pages = *target->warpPageReader();
    const LaunchWarpPosition cue{0,0,start};
    auto endpoint = cue;
    endpoint.frame = due-1;
    const auto placement = pages.player().launchAt(0,static_cast<double>(start));
    bool usesPage = false;
    pages.player().sourceRanges(placement,endpoint.frame,endpoint.frame,[&](audio::WarpSourceRange range) {
        usesPage |= range.first < (page+1)*rawPageFrames && range.last > page*rawPageFrames;
    });
    require(placement.endFrame == due && usesPage && pages.player().sourceEndsAt(sourceEnd),
            "prove the real placed End and its exact raw page");
    struct Resume {
        Gate& gate;
        LaunchWarpSource& pages;
        ~Resume() {
            gate.resume.store(true,std::memory_order_release);
            ClipPlayback::setWarpRequestSnapshotProbeForTest(pages,nullptr);
        }
    } cleanup{gate,pages};
    ClipPlayback::setWarpRequestSnapshotProbeForTest(pages,&hook);
    const auto wait = [](auto ready) {
        const auto limit = std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!ready() && std::chrono::steady_clock::now()<limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return ready();
    };
    const auto ready = [&](const LaunchAudioClip& source,LaunchWarpPosition where,std::int32_t count) {
        const audio::CallbackScope scope;
        if (!source.reserveWarpCue(where,count)) return false;
        source.warpPageReader()->releaseCue();
        return true;
    };
    const auto prefetch = [&](const LaunchAudioClip& source,LaunchWarpPosition where,std::int32_t count) {
        const audio::CallbackScope scope;
        source.prefetchWarp(where,{},count);
    };
    constexpr std::array<std::int64_t,2> order{1,2};
    const auto targetIndex=static_cast<std::size_t>(track-1), peerIndex=static_cast<std::size_t>(peerTrack-1);
    LaunchAudioDriver driver(2);
    LaunchAudioRuntime current(after,{1,2},maxFrames,nullptr,0,0,&driver);
    std::unique_ptr<LaunchAudioRuntime> previous, retaining;
    if (oldBank)
        previous = std::make_unique<LaunchAudioRuntime>(older,std::vector<std::int64_t>{1,2},maxFrames,nullptr,0,0,&driver);
    if (retainedBank) {
        retaining = std::make_unique<LaunchAudioRuntime>(retainedBank,std::vector<std::int64_t>{1,2},maxFrames,nullptr,0,0,&driver);
        require(retainedBank->clip(peerClip)->pageReader() != originalPeer,
                "the replacement bank offers a physically distinct peer reader");
    }
    auto* selected = previous ? previous.get() : &current;
    Transport transport;
    transport.play();
    struct Buffers {
        std::array<float,maxFrames> l{},r{};
        std::array<double,maxFrames> l64{},r64{};
    };
    struct CallbackReport {
        std::array<LaunchTransition,8> edges{};
        std::size_t count = 0;
        std::array<Buffers,2> tracks;
        const LaunchPagedAudio* peerBody = nullptr;
        const LaunchPagedAudio* peerTail = nullptr;
        std::int32_t peerTailFrames = 0, peerTailAge = -1;
        bool observed = false, carried = false;
        std::uint64_t observedRun = 0;
    } output;
    const auto render = [&](std::int32_t count) {
        LaunchBlock block;
        block.frames=count;
        block.global=LaunchQuantization::None;
        block.clock=&clock;
        block.tickAtSample=[](const void* raw,std::int64_t sample) noexcept {
            return static_cast<const TempoMap*>(raw)->secondsToTicks(static_cast<double>(sample)/rate);
        };
        block.sampleAtTick=[](const void* raw,std::int64_t tick) noexcept -> std::int64_t {
            return std::llround(static_cast<const TempoMap*>(raw)->ticksToSeconds(tick)*rate);
        };
        {
            const audio::CallbackScope scope;
            selected->begin(driver,block,transport,transport.position(),&output,
                [](void* raw,const LaunchTransition& edge,std::int64_t) noexcept {
                    auto& record = *static_cast<CallbackReport*>(raw);
                    if (record.count < record.edges.size()) record.edges[record.count++]=edge;
                },nullptr,nullptr,nullptr,bpm);
            output.peerBody=LaunchAudioCarryTestAccess::bodyReader(*selected,peerIndex);
            output.peerTail=LaunchAudioCarryTestAccess::tailReader(*selected,peerIndex,output.peerTailFrames,output.peerTailAge);
            output.carried=LaunchAudioCarryTestAccess::hasCarriedStop(*selected,targetIndex);
            for (const auto id : order) {
                auto& blockOutput=output.tracks[static_cast<std::size_t>(id-1)];
                std::fill_n(blockOutput.l.begin(),count,0.f);
                std::fill_n(blockOutput.r.begin(),count,0.f);
                std::fill_n(blockOutput.l64.begin(),count,0.);
                std::fill_n(blockOutput.r64.begin(),count,0.);
                float* channels[]{blockOutput.l.data(),blockOutput.r.data()};
                double* wider[]{blockOutput.l64.data(),blockOutput.r64.data()};
                NodeIo io;
                io.frames=count;
                io.channels=2;
                io.sampleRate=rate;
                io.out=channels;
                io.out64=wider;
                selected->overlay(id,io);
            }
            output.observed=LaunchAudioCarryTestAccess::observedStop(*selected,target,pages,output.observedRun);
            selected->finish(driver);
        }
        transport.advance(count);
    };
    const auto alreadyPlaying = [&](const LaunchAudioClip& source) {
        prefetch(source,cue,static_cast<std::int32_t>(due));
        return wait([&] {return ready(source,cue,static_cast<std::int32_t>(due));});
    };
    require(alreadyPlaying(*older->clip(clip)) && alreadyPlaying(*target) &&
            (!retainedBank || alreadyPlaying(*retainedBank->clip(clip))),
            "owner and ordinary worker warm the actual body in each used bank");
    require(driver.post(std::array{
        LaunchRequest{LaunchRequestKind::SlotPress,track,10,clip,incarnation},
        LaunchRequest{LaunchRequestKind::SlotPress,peerTrack,20,peerClip,incarnation}}),
        "start the real independent runs on both tracks");
    render(static_cast<std::int32_t>(peerStopFrame));
    std::array<LaunchTrackStatus,2> rows{};
    LaunchStatusHeader status{};
    require(output.count==2 && driver.readStatus(rows,status) && rows[targetIndex].clip==clip && rows[peerIndex].clip==peerClip &&
            output.peerBody==originalPeer,"both tracks own their ordinary source and original run");
    const auto targetRun=rows[targetIndex].run, peerRun=rows[peerIndex].run;
    const auto originalPeerEdge = std::ranges::find_if(std::span(output.edges).first(output.count),
        [peerTrack](const LaunchTransition& edge) {return edge.track == peerTrack;});
    require(originalPeerEdge != std::span(output.edges).first(output.count).end() &&
            originalPeerEdge->fade == (peer != ImmediateStopPeer::Dry),
            "identify whether the actual live peer started with Fade");
    const auto keepPeerExact = [&](std::int32_t count,std::int32_t age = -1) {
        const auto& actual = output.tracks[peerIndex];
        for (std::int32_t frame=0;frame<count;++frame) {
            const auto at=static_cast<std::size_t>(frame);
            const auto gain=age<0 ? 1. : age+frame<fadeFrames ?
                1.-clipFadeShape(static_cast<double>(age+frame)/fadeFrames,4) : 0.;
            const auto left=static_cast<double>(peerL)*gain, right=static_cast<double>(peerR)*gain;
            require(actual.l[at] == static_cast<float>(left) && actual.r[at] == static_cast<float>(right) &&
                    actual.l64[at] == left && actual.r64[at] == right,
                    "the signed independent peer is sample-exact in both widths");
        }
    };
    if (retaining) {
        require(previous->dropsPinnedPages(retaining.get(),transport.position(),peerTrack,peerClip),
                "the ordinary bank change would replace the peer's genuine raw reader");
        driver.retainPinnedRuns(*previous,*retaining,transport,true);
        selected=retaining.get();
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,peerTrack,{},{},incarnation}}),
                "post the older peer Stop before the target's terminal callback");
        render(40);
        require(output.count==3 && output.edges[2].sample==peerStopFrame && output.edges[2].oldRun == peerRun &&
                output.edges[2].oldFade && output.peerTail==originalPeer && output.peerTailFrames==40,
                "the old source supplies a genuine surviving peer Fade");
        keepPeerExact(40,0);
        selected=&current;
    } else if (oldBank) {
        require(independent != originalPeer,"the new dry bank has a distinct peer reader");
        selected=&current;
    }
    const auto finalBegin=transport.position();
    const auto finalFrames=static_cast<std::int32_t>(due-finalBegin);
    render(finalFrames);
    require(transport.position()==due && pages.underrunSamples()==0 &&
            driver.readStatus(rows,status) && rows[targetIndex].run==targetRun,
            "the original native run reaches its actual End without an earlier transition");
    Buffers expected;
    float* channels[]{expected.l.data(),expected.r.data()};
    double* wider[]{expected.l64.data(),expected.r64.data()};
    AudioIo oracle{channels,nullptr,2,0,maxFrames,0};
    oracle.out64=wider;
    auto ordinary=cue;
    ordinary.frame=finalBegin;
    renderLaunchAudio(oracle,0,finalFrames,reference,0,1.f,finalBegin,ordinary);
    const auto matches = [&](std::int32_t count,std::int32_t referenceOffset = 0) {
        const auto& actual=output.tracks[targetIndex];
        const auto width=static_cast<std::size_t>(count);
        return std::memcmp(actual.l.data(),expected.l.data()+referenceOffset,width*sizeof(float))==0 &&
            std::memcmp(actual.r.data(),expected.r.data()+referenceOffset,width*sizeof(float))==0 &&
            std::memcmp(actual.l64.data(),expected.l64.data()+referenceOffset,width*sizeof(double))==0 &&
            std::memcmp(actual.r64.data(),expected.r64.data()+referenceOffset,width*sizeof(double))==0;
    };
    require(matches(finalFrames),"the current reader plays the signed ordinary target endpoint in both widths");
    const auto expectedCapture=peer==ImmediateStopPeer::Dry;
    require(output.observed==expectedCapture && (!output.observed || output.observedRun==targetRun),
            "a sole eligible target run owns the actual callback observation");
    if (retaining) {
        require(output.peerTail==originalPeer && output.peerTailAge==40 && output.peerTailFrames==finalFrames &&
                !output.peerBody && rows[peerIndex].clip==0,
                "the saved dry peer has no live run while its old reader still owns a tail");
        keepPeerExact(finalFrames,40);
    } else {
        require(output.peerBody==independent && !output.peerTail && rows[peerIndex].run==peerRun,
                "the ordinary peer still uses its original raw reader");
        keepPeerExact(finalFrames);
    }
    require(ready(*target,endpoint,1),"the terminal raw page was genuinely resident");
    gate.evicted.store(false,std::memory_order_relaxed);
    prefetch(*target,{500,ticks(500),ticks(500)},500);
    require(wait([&] {return gate.evicted.load(std::memory_order_acquire);}) && !ready(*target,endpoint,1),
            "real dense worker traffic displaces the target endpoint page");
    gate.armed.store(true,std::memory_order_release);
    prefetch(*target,endpoint,1);
    require(wait([&] {return gate.held.load(std::memory_order_acquire);}) && !ready(*target,endpoint,1),
            "park the worker before restoring the actual missing target page");
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,track,{},{},incarnation}}),
            "explicit user StopTrack arrives only after the target page becomes cold");
    expected={};
    auto stopping=cue;
    stopping.frame=due;
    mixLaunchAudioTail(oracle,0,stopFrames,*reference,0,1,0,due,stopping);
    require(expected.l[0]>0 && expected.r[0]<0 && expected.l64[0]>0 && expected.r64[0]<0,
            "the independent resident Stop is genuinely signed");
    const auto before=output.count;
    const auto renderStop = [&](std::int32_t count,std::int32_t elapsed) {
        render(count);
        if (retaining) {
            require(output.peerTail==originalPeer && output.peerTailAge==64 && output.peerTailFrames==128 &&
                    !output.peerBody,"the due plan still includes the genuine old reader tail");
            keepPeerExact(count,64);
        } else {
            require(output.peerBody==independent && !output.peerTail,"target Stop leaves the peer reader intact");
            keepPeerExact(count);
        }
        if (expectedCapture) require(matches(count,elapsed),"the cold Stop matches every reference sample");
        else {
            const auto silent = [count](const auto& channel) {
                return std::ranges::all_of(std::span(channel).first(static_cast<std::size_t>(count)),[](auto value) {return value==0;});
            };
            const auto& pcm=output.tracks[targetIndex];
            require(silent(pcm.l) && silent(pcm.r) && silent(pcm.l64) && silent(pcm.r64),
                    "the cold ordinary fallback produces no target sample");
        }
        require(output.carried==(expectedCapture && elapsed<fadeFrames),"actual range records the expected carrier");
    };
    if (splitStop) {
        renderStop(1,0);
        renderStop(73,1);
        renderStop(stopFrames-74,74);
    } else renderStop(stopFrames,0);
    require(output.count==before+1 && output.edges[before].track==track && output.edges[before].sample==due &&
            output.edges[before].offset==0 && output.edges[before].oldRun==targetRun && output.edges[before].newClip==0 &&
            driver.readStatus(rows,status) && rows[targetIndex].clip==0 &&
            rows[targetIndex].queued.action==LaunchQueuedAction::None && (retaining || rows[peerIndex].run==peerRun) &&
            !ready(*target,endpoint,1) && pages.underrunSamples()==(expectedCapture ? 0u : static_cast<unsigned>(fadeFrames)),
            "the Stop stays at the deadline and leaves no later target run");
    gate.resume.store(true,std::memory_order_release);
    require(wait([&] {return ready(*target,endpoint,1);}),"allow true endpoint refill after the Stop");
    render(stopFrames);
    const auto& pcm=output.tracks[targetIndex];
    require(output.count==before+1 && pcm.l[0]==0 && pcm.r[0]==0 && pcm.l64[0]==0 && pcm.r64[0]==0 &&
            allocations==0 && audio::callbackFileIo==0,"refill never replays the stopped target");
    if (!retaining) {
        require(output.peerBody==independent && driver.readStatus(rows,status) && rows[peerIndex].run==peerRun,
                "the peer still owns the same reader and run");
        keepPeerExact(stopFrames);
    }
}

void explicitStoppedNativeEnd() {
    constexpr auto endTie = NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut;
    for (const auto control : {ExplicitEndStop::AfterWarmBody,ExplicitEndStop::WideOnlyBody,
                               ExplicitEndStop::SplitStop,ExplicitEndStop::BeforeEnd,ExplicitEndStop::ColdLastRead,
                               ExplicitEndStop::NonUnitGain,ExplicitEndStop::StopAll,ExplicitEndStop::StreamGap})
        nativeManualLegato("re-pitch",endTie,false,CarriedFadePeer::None,1,{.explicitEndStop=control});
    for (const auto mode : {"beats","texture"})
        for (const auto control : {ExplicitEndStop::AfterWarmBody,ExplicitEndStop::WideOnlyBody,
                                   ExplicitEndStop::SplitStop,ExplicitEndStop::BeforeEnd,
                                   ExplicitEndStop::ColdLastRead,ExplicitEndStop::ChangedRun})
            nativeManualLegato(mode,endTie,false,CarriedFadePeer::None,1,{.explicitEndStop=control});
    std::puts("PASS -- explicit native End Stop uses only the observed Re-Pitch, Beats and Texture endpoint");
}

void settledGainStoppedNativeEnd() {
    constexpr auto endTie = NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut;
    for (const auto mode : {"re-pitch","beats","texture"})
        for (const auto control : {ExplicitEndStop::SettledHalf,ExplicitEndStop::SettledFiveEighthsWide,
                                   ExplicitEndStop::PendingGain,ExplicitEndStop::PendingGainResident,ExplicitEndStop::SplitBody})
            nativeManualLegato(mode,endTie,false,CarriedFadePeer::None,1,{.explicitEndStop=control});
    nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotInitialGapThenEndTies,
                       false,CarriedFadePeer::None,1,{.explicitEndStop=ExplicitEndStop::ActiveLaunchFade});
    std::puts("PASS -- exact native End Stop preserves settled live clip gain");
}

void exactEndStopTwoTrack() {
    for (const auto track : {1,2})
        for (const auto peer : {ImmediateStopPeer::Dry,ImmediateStopPeer::LiveFade,
                                ImmediateStopPeer::OlderLiveFade,ImmediateStopPeer::PriorTail})
            exactEndStopWithPeer(track,peer,track == 2 && peer == ImmediateStopPeer::Dry);
    std::puts("PASS -- exact immediate End Stop stays on its eligible track in a stored two-track bank");
}

} // namespace

int main() {
    try {
        explicitStoppedNativeEnd();
        settledGainStoppedNativeEnd();
        exactEndStopTwoTrack();
        exactImmediatePairStops();
        exactImmediatePairStopAll();
        pairedCarriedRePitch(PairedCarryCase::Exact);
        pairedCarriedRePitch(PairedCarryCase::ExistingTail);
        pairedCarriedRePitch(PairedCarryCase::ColdPeer);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveFadedGridOneShotBeforeSavedEnd);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveFadedGridOneShotBeforeSavedEndWithSpill);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotInitialGapBeforeSavedEnd);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotBeforeSavedEndWithSpill);
        for (const auto gesture : {NativeLegatoGesture::HeldTwoFadedGridOneShotRestartsAfterEnd,
                                   NativeLegatoGesture::HeldThreeFadedGridOneShotRestartsAfterEnd,
                                   NativeLegatoGesture::HeldFourFadedGridOneShotRestartsAfterEnd})
            nativeManualLegato("re-pitch",gesture);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldOneFadedGridOneShotRestartsAfterEnd);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldOneFadedGridOneShotGapsWithSpill);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotRestartsAfterEnd);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotGapsWithOverlap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotGapsWithSpill);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotInitialGapThenEndTies);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotInitialGapWithSpill);
        for (const auto testCase : {NativeFollowCase::StopTailAfterUnrelated,NativeFollowCase::StopTailCold})
            nativeLegatoHandoff(false,testCase,6,blockSize,NativeFollowSource::Physical,
                                NativeLegatoTrigger::ScheduledPress,true);
        for (const auto mode : {"beats","texture"}) {
            nativeManualLegato(mode,NativeLegatoGesture::HeldSixFadedGridOneShotEndResets);
            nativeManualLegato(mode,NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut);
        }
        scheduledTextureCarryRange();
        scheduledBeatsCarryRange();
        for (const auto gesture : {NativeLegatoGesture::HeldOneGridOneShotInitialGapThenEndTies,
                                   NativeLegatoGesture::HeldTwoGridOneShotInitialGapThenEndTies,
                                   NativeLegatoGesture::HeldThreeGridOneShotInitialGapThenEndTies,
                                   NativeLegatoGesture::HeldFourGridOneShotInitialGapThenEndTies})
            nativeManualLegato("re-pitch",gesture);
        for (const auto gesture : {NativeLegatoGesture::HeldOneGridOneShotRestartsAfterEnd,
                                   NativeLegatoGesture::HeldTwoGridOneShotRestartsAfterEnd,
                                   NativeLegatoGesture::HeldThreeGridOneShotRestartsAfterEnd,
                                   NativeLegatoGesture::HeldFourGridOneShotRestartsAfterEnd})
            nativeManualLegato("re-pitch",gesture);
        for (const auto gesture : {NativeLegatoGesture::HeldTwoGridOneShotInitialGap,
                                   NativeLegatoGesture::HeldThreeGridOneShotInitialGap,
                                   NativeLegatoGesture::HeldFourGridOneShotInitialGap})
            nativeManualLegato("re-pitch",gesture);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridOneShotInitialGapThenEndTies);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldOneGridOneShotInitialGap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridOneShotInitialGap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridOneShotRestartsAfterEnd);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsWithPriorTail);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsWithPairedBank);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotEndResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridOneShotEndResets);
        injectedBankCarryCapacity();
        for (const auto peer : {CarriedFadePeer::Stop,CarriedFadePeer::SavedFade,
                                CarriedFadePeer::LiveFade,CarriedFadePeer::PriorTail}) {
            nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedLoopResetsAcrossCut,false,peer);
            nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedGridOneShotEndResetsAcrossCut,false,peer);
        }
        for (const auto testCase : {NativeFollowCase::Warm,NativeFollowCase::Cold,NativeFollowCase::Stop})
            nativeLegatoHandoff(true,testCase,6,blockSize,NativeFollowSource::Physical,NativeLegatoTrigger::Linked,
                                false,false,NativeLapClock::RoundedThirds);
        for (const auto testCase : {NativeFollowCase::Warm,NativeFollowCase::Cold,NativeFollowCase::Stop})
            nativeLegatoHandoff(true,testCase,7,blockSize,NativeFollowSource::Physical,NativeLegatoTrigger::Linked,
                                false,false,NativeLapClock::HalfSample);
        for (const auto lapClock : {NativeLapClock::NonIntegralHead,NativeLapClock::ShortFirstPlacement})
            nativeLegatoHandoff(true,NativeFollowCase::Warm,6,blockSize,NativeFollowSource::Physical,NativeLegatoTrigger::Linked,
                                false,false,lapClock);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridResetsTiedAfterFourWraps,true);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridResetsTiedAfterOneWrap,true);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridResetsAtLoopEnd,true);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridResetsFromLoopEnd,true);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldOneFadedLoopResetAcrossCut);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedLoopResetsAcrossCut);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedLoopResetsWithPriorFade);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedLoopEndResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixFadedEndResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveGridLoopResetsAfterFourWraps,true);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridLoopResetsAfterSixWraps,true);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveGridLoopResetsAfterFourWraps);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridLoopResetsAfterSixWraps);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveGridLoopResetsAfterTwoWraps);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridLoopResetsAfterTwoWraps);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldTwoGridLoopResetsAfterWrap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldThreeGridLoopResetsAfterWrap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFourGridLoopResetsAfterWrap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveGridLoopResetsAfterWrap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridLoopResetsAfterWrap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveGridLoopResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridLoopResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldOneLoopEndReset);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixLoopEndResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldOneEndReset);
        for (const auto gesture : {NativeLegatoGesture::HeldTwoEndResets,NativeLegatoGesture::HeldThreeEndResets,
                                   NativeLegatoGesture::HeldFourEndResets}) nativeManualLegato("re-pitch",gesture);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveEndResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixEndResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFiveGridResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldSixGridResets);
        for (const auto wraps : {5,6}) {
            nativeLegatoHandoff(false,NativeFollowCase::Warm,wraps,blockSize,NativeFollowSource::Physical,
                                NativeLegatoTrigger::ScheduledPress,true,wraps == 5);
            nativeLegatoHandoff(true,NativeFollowCase::Warm,wraps,blockSize,NativeFollowSource::Physical,
                                NativeLegatoTrigger::Press,true);
        }
        for (const auto testCase : {NativeFollowCase::Cold,NativeFollowCase::ForecastOrder,NativeFollowCase::Stop})
            nativeLegatoHandoff(false,testCase,6,blockSize,NativeFollowSource::Physical,
                                NativeLegatoTrigger::ScheduledPress,true,testCase == NativeFollowCase::Stop);
        nativeLegatoHandoff(true,NativeFollowCase::Cold,6,blockSize,NativeFollowSource::Physical,
                            NativeLegatoTrigger::Press,true);

        for (const auto wraps : {5,6})
            nativeLegatoHandoff(false,NativeFollowCase::Warm,wraps,blockSize,NativeFollowSource::Physical,NativeLegatoTrigger::ScheduledPress);
        for (const auto testCase : {NativeFollowCase::Cold,NativeFollowCase::Stop,NativeFollowCase::ForecastOrder})
            nativeLegatoHandoff(false,testCase,6,blockSize,NativeFollowSource::Physical,NativeLegatoTrigger::ScheduledPress);
        for (const auto wraps : {5,6})
            nativeLegatoHandoff(true,NativeFollowCase::Warm,wraps,blockSize,NativeFollowSource::Physical,NativeLegatoTrigger::Press);
        nativeLegatoHandoff(true,NativeFollowCase::Cold,6,blockSize,NativeFollowSource::Physical,NativeLegatoTrigger::Press);
        for (const auto outgoing : {NativeFollowSource::Native,NativeFollowSource::AlignedR3})
            for (const auto noGrid : {false,true})
                for (const auto testCase : {NativeFollowCase::Warm,NativeFollowCase::Cold})
                    nativeLegatoHandoff(noGrid,testCase,noGrid ? 4 : 2,blockSize,outgoing);
        nativeLegatoHandoff(false,NativeFollowCase::ProjectionChanged,2,blockSize,NativeFollowSource::Native);
        for (const auto mode : {authoredNativeFollow::Case::Warm, authoredNativeFollow::Case::Cold,
                                authoredNativeFollow::Case::Manual, authoredNativeFollow::Case::Stop,
                                authoredNativeFollow::Case::Rounded})
            authoredNativeFollow::exercise(mode);
        authoredNativeFollow::clockBounds();
        authoredNativeFollow::exerciseRefresh(authoredNativeFollow::Refresh::SameBank);
        authoredNativeFollow::exerciseRefresh(authoredNativeFollow::Refresh::ReplacementBeforeCut);
        authoredNativeFollow::exerciseRefresh(authoredNativeFollow::Refresh::ReplacementAtCut);
        nativeLegatoHandoff(true,NativeFollowCase::Warm,5);
        nativeLegatoHandoff(true,NativeFollowCase::Warm,6);
        nativeLegatoHandoff(true,NativeFollowCase::Cold,6);
        for (const auto noGrid : {false,true})
            for (const auto testCase : {NativeFollowCase::Warm,NativeFollowCase::Cold,NativeFollowCase::Manual,NativeFollowCase::Stop})
                nativeLegatoHandoff(noGrid,testCase);
        for (const auto noGrid : {false,true})
            for (const auto wrapCount : {0,1,2,3,4})
                for (const auto testCase : {NativeFollowCase::Warm,NativeFollowCase::Cold})
                    nativeLegatoHandoff(noGrid,testCase,wrapCount);
        nativeLegatoHandoff(false,NativeFollowCase::Cold,4,38);
        for (const auto outgoing : {NativeFollowSource::Native,NativeFollowSource::AlignedR3})
            for (const auto noGrid : {false,true})
                for (const auto testCase : {NativeFollowCase::Warm,NativeFollowCase::Cold})
                    nativeLegatoHandoff(noGrid,testCase,-1,blockSize,outgoing);
        Fixture fixture;
        persisted(fixture);
        launchQuantizeOnSavedRamp();
        launchQuantizeOnPerformedRamp();
        ramModes(fixture);
        tempoSceneFromArrangementLoop(false);
        tempoSceneFromArrangementLoop(true);
        tempoScenesWithArrangementLoop();
        Fixture legato;
        pagedLegato(legato);
        for (const auto mode : {"beats","texture","re-pitch"}) nativePagedLegato(mode);
        nativePagedLegato("re-pitch",true);
        nativePagedLegato("texture",true);
        repeatedBeatsLegato();
        for (const auto mode : {"beats","texture","re-pitch"}) nativeManualLegato(mode);
        for (const auto mode : {"re-pitch","texture","beats"}) nativeManualLegato(mode,NativeLegatoGesture::HeldImmediate);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldQuantized);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldQuantizedAfterWrap);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldDeferred);
        for (const auto mode : {"beats","texture","re-pitch"}) nativeManualLegato(mode,NativeLegatoGesture::HeldImmediateDeferred);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldTwoGridResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldThreeGridResets);
        nativeManualLegato("re-pitch",NativeLegatoGesture::HeldFourGridResets);
        Fixture immediateLegato;
        pagedLegatoWithoutLead(immediateLegato);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL -- %s\n", error.what());
        return 1;
    }
}
