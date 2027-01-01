// SPDX-License-Identifier: AGPL-3.0-or-later
#include "replace_operator_new.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <thread>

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
    std::array<LaunchTransition, 8> edges{};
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

void relaunchReenablesClipAutomation() {
    Fixture fixture;
    auto& db = fixture.store->db();
    db.exec(
        "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(1,0.0,0.25);"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value) VALUES"
        "(1,'track',1,'volume',1,'real',0.0),(2,'track',1,'pan',1,'real',0.0);"
        "UPDATE clip_launch SET launch_quant=1 WHERE clip_id=102;");
    const auto writeConstant = [&](std::int64_t laneId, std::optional<std::int64_t> clipId, double value) {
        AutomationPoint pt{};
        pt.point_id = 1;
        pt.time = 0;
        pt.value = value;
        pt.curve = 1;
        const auto blob = writeStream<AutomationPoint>(
            FourCC::Automation, std::span<const AutomationPoint>(&pt, 1), 1,
            StreamFlags::SortedByTime | StreamFlags::TimeIsNanos);
        require(fixture.store->putAutomationData(laneId, clipId, blob), "store automation data");
    };
    constexpr double kMinus6Db = -6.020599913279624;
    constexpr double kMinus12Db = -12.041199826559248;
    // Track 1 has Arrangement automation on Volume (-6 dB) and Pan (+0.5).
    // Session clip 101 contains automation for Volume only; clip 102 has none.
    writeConstant(1, std::nullopt, kMinus6Db);
    writeConstant(2, std::nullopt, 0.5);
    writeConstant(1, 101, kMinus6Db);

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*fixture.store, {}, SessionSpec{2, 48000, blockSize}))
        throw std::runtime_error(session.error());
    const auto incarnation = session.launchIncarnation();
    require(incarnation != 0 && session.problems().empty(), "SC-549: load persisted Session fixture");
    Render render{session};

    const auto slotPress = [&](std::int64_t sceneId, std::int64_t clipId) {
        LaunchRequest req;
        req.kind = LaunchRequestKind::SlotPress;
        req.track = 1;
        req.scene = sceneId;
        req.clip = clipId;
        req.incarnation = incarnation;
        require(session.postLaunchGesture(std::array{req}), "SC-549: post SlotPress");
    };

    // Initial launch of clip 101 from stopped starts playback immediately at sample 0.
    slotPress(10, 101);
    render.block();
    require(session.transport().playing() && render.size == 1 && render.edges[0].newClip == 101,
            "SC-549: initial launch starts clip 101");

    // Override Volume (-12 dB) and Pan (0.0) AFTER launch, BEFORE any tick().
    OpRequest volOp, panOp;
    volOp.opType = "mixer.setVolume";
    volOp.payload = {{"id", 1}, {"db", kMinus12Db}};
    panOp.opType = "mixer.setPan";
    panOp.payload = {{"id", 1}, {"pan", 0.0}};
    require(OpJournal(*fixture.store).commit(std::array{volOp, panOp}).ok && session.refresh(*fixture.store),
            "SC-549: manual edits override Volume and Pan");
    require(session.overriddenLanes().contains(1) && session.overriddenLanes().contains(2),
            "SC-549: both Volume and Pan lanes are overridden");
    session.tick(0);
    require(session.overriddenLanes().contains(1) && session.overriddenLanes().contains(2),
            "SC-549: tick after an earlier launch does not clear a newer manual override");
    render.block();
    render.block();
    require(std::abs(render.left.back() - 0.125f) < 0.002f,
            "SC-549: overridden Volume plays at manual -12 dB");

    // Launching clip 102 (no automation) leaves both overrides intact.
    slotPress(20, 102);
    render.block();
    session.tick(1);
    require(render.size == 2 && render.edges[1].newClip == 102 &&
                session.overriddenLanes().contains(1) && session.overriddenLanes().contains(2),
            "SC-549: launching a Session clip with no automation leaves overrides standing");

    // Queue quantized relaunch of clip 101 (global bar grid = frame 96000).
    // Before the bar boundary, the clip has not launched yet so Volume stays overridden.
    slotPress(10, 101);
    render.block();
    session.tick(2);
    require(render.size == 2 && session.overriddenLanes().contains(1) && session.overriddenLanes().contains(2),
            "SC-549: quantized launch does not clear override before the grid boundary");

    // Advance past bar boundary so clip 101 relaunches; tick() hands Volume back to automation,
    // while Pan (not automated by clip 101) stays overridden.
    const auto beforeRelaunch = render.size;
    while (session.transport().position() < barFrames + blockSize) render.block();
    require(render.size > beforeRelaunch && render.edges[render.size - 1].newClip == 101,
            "SC-549: clip 101 relaunches on bar boundary");
    session.tick(3);
    require(!session.overriddenLanes().contains(1) && session.overriddenLanes().contains(2),
            "SC-549: relaunching clip 101 re-enables Volume automation and keeps unrelated Pan overridden");
    render.block();
    render.block();
    require(std::abs(render.left.back() - 0.25f) < 0.002f,
            "SC-549: Volume plays automated -6 dB again after clip 101 relaunch");

    // Override Volume again while clip 101 is ALREADY running, then relaunch clip 101 via ScenePress.
    volOp.payload = {{"id", 1}, {"db", -18.0}};
    require(OpJournal(*fixture.store).commit(std::array{volOp}).ok && session.refresh(*fixture.store),
            "SC-549: override Volume while clip 101 is running");
    require(session.overriddenLanes().contains(1), "SC-549: Volume is overridden again");
    require(OpJournal(*fixture.store).commit(std::array{scene(10, incarnation)}).ok,
            "SC-549: queue scene 10 relaunch of running clip 101");
    const auto beforeSceneRelaunch = render.size;
    while (session.transport().position() < 2 * barFrames + blockSize) render.block();
    require(render.size > beforeSceneRelaunch &&
                render.edges[render.size - 1].oldClip == 101 &&
                render.edges[render.size - 1].newClip == 101 &&
                render.edges[render.size - 1].newRun != render.edges[render.size - 1].oldRun,
            "SC-549: scene relaunch starts a fresh run of already-running clip 101");
    session.tick(4);
    require(!session.overriddenLanes().contains(1) && session.overriddenLanes().contains(2),
            "SC-549: relaunching already-running clip 101 hands Volume back to automation again");
    require(allocations == 0 && audio::callbackFileIo == 0,
            "SC-549: launch callback allocates nothing and touches no files");
    std::printf("PASS -- SC-549 Session clip relaunch re-enables only that clip's automated lanes, 0 callback allocs\n");
}

void largeSceneLaunchAndOverflowKeepUnlaunchedOverrides() {
    constexpr double kMinus6Db = -6.020599913279624;
    constexpr double kMinus12Db = -12.041199826559248;
    const auto makeConstantBlob = [](double value) {
        AutomationPoint pt{};
        pt.point_id = 1;
        pt.time = 0;
        pt.value = value;
        pt.curve = 1;
        return writeStream<AutomationPoint>(
            FourCC::Automation, std::span<const AutomationPoint>(&pt, 1), 1,
            StreamFlags::SortedByTime | StreamFlags::TimeIsNanos);
    };
    const auto blobMinus6 = makeConstantBlob(kMinus6Db);

    // Part A: 261-track persisted project (exceeds the old 256-entry ring in a single Scene launch).
    {
        constexpr int kTracks = 261;
        test::TempDirectory dir{"session_launch_persisted", "sc549-261tracks"};
        StoreError error{};
        auto store = Store::createEmpty(dir.path() / "large.adi", error);
        require(static_cast<bool>(store), "SC-549 large: create store");
        {
            std::vector<float> samples(4800 * 2, 0.25f);
            audio::WavWriter wav(dir.path() / "tone.wav", 48000, 2, audio::WavFormat::Float32);
            wav.write(samples.data(), 4800);
            wav.close();
        }
        {
            SQLite::Transaction txn(store->db());
            store->db().exec(
                "INSERT INTO project(id,name,sample_rate) VALUES(1,'Large scene',48000);"
                "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(999,'master','Main',999);"
                "INSERT INTO scenes(id,ord,name) VALUES(10,0,'Track1'),(20,1,'Bulk260'),(30,2,'Switch261');"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'tone','tone.wav','wav');");
            SQLite::Statement insTrack(store->db(),
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(?,'audio',?,?)");
            SQLite::Statement insStrip(store->db(),
                "INSERT INTO mixer_strip(track_id) VALUES(?)");
            SQLite::Statement insClip(store->db(),
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,gain_db,loop_enabled,loop_start_ticks,loop_len_ticks) "
                "VALUES(?,?,'audio',0,23063040,0.0,1,0,23063040)");
            SQLite::Statement insAudio(store->db(),
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(?,1,4800)");
            SQLite::Statement insSlot(store->db(),
                "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(?,?,?,?)");
            SQLite::Statement insLaunch(store->db(),
                "INSERT INTO clip_launch(clip_id,launch_quant,ram_mode) VALUES(?,1,1)");
            SQLite::Statement insLane(store->db(),
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value) "
                "VALUES(?,'track',?,'volume',1,'real',0.0)");
            for (int t = 1; t <= kTracks; ++t) {
                const std::int64_t clipId = 1000 + t;
                insTrack.reset(); insTrack.bind(1, t); insTrack.bind(2, "T" + std::to_string(t)); insTrack.bind(3, t); insTrack.exec();
                insStrip.reset(); insStrip.bind(1, t); insStrip.exec();
                insClip.reset(); insClip.bind(1, clipId); insClip.bind(2, t); insClip.exec();
                insAudio.reset(); insAudio.bind(1, clipId); insAudio.exec();
                insLaunch.reset(); insLaunch.bind(1, clipId); insLaunch.exec();
                insLane.reset(); insLane.bind(1, t); insLane.bind(2, t); insLane.exec();
                if (t == 1) {
                    insSlot.reset(); insSlot.bind(1, 1); insSlot.bind(2, 10); insSlot.bind(3, clipId); insSlot.bind(4, 1); insSlot.exec();
                    insSlot.reset(); insSlot.bind(1, 1); insSlot.bind(2, 20); insSlot.bind(3); insSlot.bind(4, 0); insSlot.exec();
                } else {
                    insSlot.reset(); insSlot.bind(1, t); insSlot.bind(2, 20); insSlot.bind(3, clipId); insSlot.bind(4, 1); insSlot.exec();
                }
            }
            // Unquantized non-automated clip 2261 on track 261 in scene 30.
            insClip.reset(); insClip.bind(1, 2261); insClip.bind(2, 261); insClip.exec();
            insAudio.reset(); insAudio.bind(1, 2261); insAudio.exec();
            insLaunch.reset(); insLaunch.bind(1, 2261); insLaunch.exec();
            insSlot.reset(); insSlot.bind(1, 261); insSlot.bind(2, 30); insSlot.bind(3, 2261); insSlot.bind(4, 1); insSlot.exec();
            txn.commit();
        }
        require(store->putAutomationData(1, std::nullopt, blobMinus6) &&
                store->putAutomationData(1, 1001, blobMinus6) &&
                store->putAutomationData(261, std::nullopt, blobMinus6) &&
                store->putAutomationData(261, 1261, blobMinus6),
                "SC-549 large: store automation for tracks 1 and 261");

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store, {}, SessionSpec{2, 48000, blockSize}))
            throw std::runtime_error(session.error());
        const auto incarnation = session.launchIncarnation();
        require(incarnation != 0 && session.problems().empty(), "SC-549 large: load 261-track session");

        std::array<float, blockSize> left{}, right{};
        float* output[]{left.data(), right.data()};
        std::int64_t stream = 0;
        const auto renderOne = [&] {
            AudioIo io{output, nullptr, 2, 0, blockSize, stream};
            bool rendered = false;
            {
                auto driver = session.beginRender();
                rendered = driver.process(io);
            }
            require(rendered, "SC-549 large: render block");
            stream += blockSize;
        };

        // Launch track 1 clip 1001 and drain via tick(1).
        require(OpJournal(*store).commit(std::array{scene(10, incarnation)}).ok, "SC-549 large: launch scene 10");
        renderOne();
        std::vector<LaunchTrackStatus> statusRows(1024);
        LaunchStatusHeader statusHeader{};
        const auto track1Status = [&]() -> std::pair<std::int64_t, std::uint64_t> {
            if (!session.readLaunchStatus(statusRows, statusHeader)) return {0, 0};
            for (std::size_t i = 0; i < statusHeader.trackCount; ++i)
                if (statusRows[i].track == 1) return {statusRows[i].clip, statusRows[i].run};
            return {0, 0};
        };
        const auto t1Before = track1Status();
        require(t1Before.first == 1001 && t1Before.second != 0,
                "SC-549 large: track 1 is running clip 1001 after scene 10");
        session.tick(1);

        // Manually override track 1 Volume (lane 1) and track 261 Volume (lane 261).
        OpRequest ov1, ov261;
        ov1.opType = "mixer.setVolume"; ov1.payload = {{"id", 1}, {"db", kMinus12Db}};
        ov261.opType = "mixer.setVolume"; ov261.payload = {{"id", 261}, {"db", kMinus12Db}};
        const auto ovRes = OpJournal(*store).commit(std::array{ov1, ov261});
        require(ovRes.ok, "SC-549 large: commit override tracks 1 and 261: " + ovRes.error);
        require(session.refresh(*store), "SC-549 large: refresh after override: " + session.error());
        require(session.overriddenLanes().contains(1) && session.overriddenLanes().contains(261),
                "SC-549 large: both overrides active");

        // Scene 20 launches 260 clips on tracks 2..261 at the bar boundary (leaving track 1 running untouched);
        // then track 261 switches to non-automated clip 2261 before tick(2).
        const auto allocBefore = allocations.load();
        const auto ioBefore = audio::callbackFileIo.load();
        require(OpJournal(*store).commit(std::array{scene(20, incarnation)}).ok, "SC-549 large: launch scene 20");
        while (session.transport().position() < barFrames + blockSize) renderOne();
        int activeScene20 = 0;
        if (session.readLaunchStatus(statusRows, statusHeader)) {
            for (std::size_t i = 0; i < statusHeader.trackCount; ++i)
                if (statusRows[i].track >= 2 && statusRows[i].track <= kTracks &&
                    statusRows[i].clip == 1000 + statusRows[i].track)
                    ++activeScene20;
        }
        require(activeScene20 == kTracks - 1,
                "SC-549 large: scene 20 launched all 260 clips on tracks 2..261");
        LaunchRequest sw;
        sw.kind = LaunchRequestKind::SlotPress;
        sw.track = 261;
        sw.scene = 30;
        sw.clip = 2261;
        sw.incarnation = incarnation;
        require(session.postLaunchGesture(std::array{sw}), "SC-549 large: switch track 261 to clip 2261");
        renderOne();
        require(allocations.load() == allocBefore && audio::callbackFileIo.load() == ioBefore,
                "SC-549 large: 260-track scene launch allocates nothing and does no file I/O on audio thread");
        const auto t1After = track1Status();
        require(t1After == t1Before, "SC-549 large: scene 20 leaves track 1 running clip 1001 on the same run");

        session.tick(2);
        require(session.overriddenLanes().contains(1),
                "SC-549 large: unlaunched track 1 keeps its manual override across 260-track scene launch");
        require(!session.overriddenLanes().contains(261),
                "SC-549 large: track 261 clip 1261 launch is not dropped even after switching to clip 2261");
    }

    // Part B: true ring overflow (>4096 launches between two ticks) must still preserve unlaunched track 1
    // and re-enable track 3 whose run serial actually advanced.
    {
        test::TempDirectory dir{"session_launch_persisted", "sc549-overflow"};
        StoreError error{};
        auto store = Store::createEmpty(dir.path() / "overflow.adi", error);
        require(static_cast<bool>(store), "SC-549 overflow: create store");
        {
            std::vector<float> samples(4800 * 2, 0.25f);
            audio::WavWriter wav(dir.path() / "tone.wav", 48000, 2, audio::WavFormat::Float32);
            wav.write(samples.data(), 4800);
            wav.close();
        }
        store->db().exec(
            "INSERT INTO project(id,name,sample_rate) VALUES(1,'Overflow',48000);"
            "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
            "(1,'audio','T1',0),(2,'audio','T2',1),(3,'audio','T3',2),(9,'master','Main',3);"
            "INSERT INTO mixer_strip(track_id) VALUES(1),(2),(3);"
            "INSERT INTO scenes(id,ord,name) VALUES(10,0,'S1'),(20,1,'S2');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'tone','tone.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,gain_db,loop_enabled,loop_start_ticks,loop_len_ticks) VALUES"
            "(101,1,'audio',0,23063040,0.0,1,0,23063040),(201,2,'audio',0,23063040,0.0,1,0,23063040),"
            "(202,2,'audio',0,23063040,0.0,1,0,23063040),(301,3,'audio',0,23063040,0.0,1,0,23063040);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES"
            "(101,1,4800),(201,1,4800),(202,1,4800),(301,1,4800);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,10,101),(2,10,201),(2,20,202),(3,20,301);"
            "INSERT INTO clip_launch(clip_id,launch_quant,ram_mode) VALUES(101,1,1),(201,1,1),(202,1,1),(301,1,1);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value) VALUES"
            "(1,'track',1,'volume',1,'real',0.0),(3,'track',3,'volume',1,'real',0.0);");
        require(store->putAutomationData(1, std::nullopt, blobMinus6) &&
                store->putAutomationData(1, 101, blobMinus6) &&
                store->putAutomationData(3, std::nullopt, blobMinus6) &&
                store->putAutomationData(3, 301, blobMinus6),
                "SC-549 overflow: store automation");

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store, {}, SessionSpec{2, 48000, blockSize}))
            throw std::runtime_error(session.error());
        const auto incarnation = session.launchIncarnation();
        require(incarnation != 0 && session.problems().empty(), "SC-549 overflow: load session");

        std::array<float, blockSize> left{}, right{};
        float* output[]{left.data(), right.data()};
        std::int64_t stream = 0;
        const auto renderOne = [&] {
            AudioIo io{output, nullptr, 2, 0, blockSize, stream};
            bool rendered = false;
            {
                auto driver = session.beginRender();
                rendered = driver.process(io);
            }
            require(rendered, "SC-549 overflow: render block");
            stream += blockSize;
        };
        const auto press = [&](std::int64_t trackId, std::int64_t sceneId, std::int64_t clipId) {
            LaunchRequest req;
            req.kind = LaunchRequestKind::SlotPress;
            req.track = trackId;
            req.scene = sceneId;
            req.clip = clipId;
            req.incarnation = incarnation;
            require(session.postLaunchGesture(std::array{req}), "SC-549 overflow: post SlotPress");
        };

        // Start track 1 clip 101, drain via tick(1), then override tracks 1 and 3.
        press(1, 10, 101);
        renderOne();
        std::vector<LaunchTrackStatus> statusRows(1024);
        LaunchStatusHeader statusHeader{};
        const auto track1Status = [&]() -> std::pair<std::int64_t, std::uint64_t> {
            if (!session.readLaunchStatus(statusRows, statusHeader)) return {0, 0};
            for (std::size_t i = 0; i < statusHeader.trackCount; ++i)
                if (statusRows[i].track == 1) return {statusRows[i].clip, statusRows[i].run};
            return {0, 0};
        };
        const auto t1Before = track1Status();
        require(t1Before.first == 101 && t1Before.second != 0,
                "SC-549 overflow: track 1 is running clip 101");
        session.tick(1);
        OpRequest ov1, ov3;
        ov1.opType = "mixer.setVolume"; ov1.payload = {{"id", 1}, {"db", kMinus12Db}};
        ov3.opType = "mixer.setVolume"; ov3.payload = {{"id", 3}, {"db", kMinus12Db}};
        require(OpJournal(*store).commit(std::array{ov1, ov3}).ok && session.refresh(*store),
                "SC-549 overflow: override tracks 1 and 3");
        require(session.overriddenLanes().contains(1) && session.overriddenLanes().contains(3),
                "SC-549 overflow: both overrides active");

        // Overflow even a 4096-entry ring on track 2 without calling tick(), then launch track 3 clip 301.
        const auto allocBefore = allocations.load();
        const auto ioBefore = audio::callbackFileIo.load();
        for (int burst = 0; burst < 4200; ++burst) {
            press(2, (burst & 1) ? 20 : 10, (burst & 1) ? 202 : 201);
            renderOne();
        }
        press(3, 20, 301);
        renderOne();
        require(allocations.load() == allocBefore && audio::callbackFileIo.load() == ioBefore,
                "SC-549 overflow: burst allocates nothing and does no file I/O on audio thread");
        require(track1Status() == t1Before,
                "SC-549 overflow: track 1 stayed on clip 101 with the same run throughout the burst");

        session.tick(2);
        require(session.overriddenLanes().contains(1),
                "SC-549 overflow: overflow fallback preserves override on unlaunched track 1");
        require(!session.overriddenLanes().contains(3),
                "SC-549 overflow: overflow fallback re-enables track 3 whose run advanced");
    }
    std::printf("PASS -- SC-549 261-track scene launch and overflow fallback keep unlaunched overrides, 0 callback allocs\n");
}

void saveAsDuringPendingSceneClockKeepsLaunchAudits() {
    test::TempDirectory base{"session_launch_persisted", "save_as_pending"};
    const auto origDir = base.path() / "orig";
    std::filesystem::create_directories(origDir);
    const auto writeTone = [&](const char* name, float value) {
        std::vector<float> samples(static_cast<std::size_t>(2 * barFrames) * 2, value);
        audio::WavWriter wav(origDir / name, 48'000, 2, audio::WavFormat::Float32);
        wav.write(samples.data(), static_cast<std::uint32_t>(2 * barFrames));
        wav.close();
    };
    writeTone("tone1.wav", 0.25f);
    writeTone("tone2.wav", -0.25f);
    StoreError error{};
    auto store = Store::createEmpty(origDir / "song.adi", error);
    require(static_cast<bool>(store), "create Save As pending-clock fixture");
    store->db().exec(
        "INSERT INTO project(id,name,sample_rate) VALUES(1,'SaveAsPending',48000);"
        "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
        "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,4,4);"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Slot',0),(9,'master','Main',1);"
        "INSERT INTO scenes(id,ord,name,tempo_bpm,tempo_enabled) VALUES(10,0,'S1',120,0),(20,1,'S2',140,1);"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'t1','tone1.wav','wav'),(2,'t2','tone2.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(101,1,'audio',0,46126080),(102,1,'audio',0,46126080);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(101,1,192000),(102,2,192000);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,10,101),(1,20,102);"
        "INSERT INTO clip_launch(clip_id,ram_mode) VALUES(101,1),(102,1);");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2, 48'000, blockSize})) throw std::runtime_error(session.error());
    const auto stamp = session.launchIncarnation();
    require(stamp != 0, "load Save As pending-clock fixture with active Session incarnation");
    const auto allocBefore = allocations.load();
    const auto ioBefore = audio::callbackFileIo.load();
    session.transport().play();
    Render render{session};
    render.block();
    require(OpJournal(*store).commit(scene(20, stamp)).ok, "audit tempo scene 20 before Save As");
    render.block();
    bool tempoPending = false;
    {
        const auto clock = session.beginRender();
        tempoPending = clock.bpmAtTick(4 * textproj::kPPQ - 1) == 120 &&
                       clock.bpmAtTick(4 * textproj::kPPQ) == 140;
    }
    require(render.size == 0 && tempoPending, "scene 20 tempo change awaits the first bar boundary");
    const auto saved = store->saveAs(base.path() / "copy.adi");
    require(saved.ok, "Save As to parent folder succeeds: " + saved.error);
    require(!session.refresh(*store),
            "refresh during a pending scene clock refuses moved launch sources");
    while (render.stream < barFrames + 1024) render.block();
    require(render.size == 1 && render.edges[0].newClip == 102 && render.edges[0].sample == barFrames &&
            std::abs(render.left.back() + 0.25f) < 0.0005f,
            "pending scene 20 still performs on its prepared boundary after Save As");
    require(session.refresh(*store), "refresh succeeds once the pending scene clock performs");
    require(OpJournal(*store).commit(scene(10, session.launchIncarnation())).ok,
            "audit scene 10 on the Save As connection");
    while (render.stream < 2 * barFrames + 1024) render.block();
    require(render.size == 2 && render.edges[1].newClip == 101 &&
            std::abs(render.left.back() - 0.25f) < 0.0005f,
            "audited scene launches stay subscribed after Save As during a pending scene clock");
    require(allocations.load() == allocBefore && audio::callbackFileIo.load() == ioBefore,
            "Save As pending-clock recovery allocates and reads nothing on the audio thread");
    std::printf("PASS -- Save As during pending scene clock keeps audited Session launches subscribed\n");
}
} // namespace

int main() {
    try {
        Fixture fixture;
        persisted(fixture);
        ramModes(fixture);
        tempoSceneFromArrangementLoop(false);
        tempoSceneFromArrangementLoop(true);
        tempoScenesWithArrangementLoop();
        Fixture legato;
        pagedLegato(legato);
        Fixture immediateLegato;
        pagedLegatoWithoutLead(immediateLegato);
        relaunchReenablesClipAutomation();
        largeSceneLaunchAndOverflowKeepUnlaunchedOverrides();
        saveAsDuringPendingSceneClockKeepsLaunchAudits();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL -- %s\n", error.what());
        return 1;
    }
}
