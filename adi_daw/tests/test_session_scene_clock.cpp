// SPDX-License-Identifier: AGPL-3.0-or-later
#include "replace_operator_new.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "adi/history.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <thread>

namespace { std::atomic<unsigned> allocations{0}; }
void adi::test::countReplacedNew() noexcept { if (adi::audio::onAudioThread) ++allocations; }

namespace {
using namespace adi;
using namespace adi::engine;
constexpr auto quarter = textproj::kPPQ;
constexpr std::int32_t blockSize = 257;

void require(bool success, const std::string& message) {
    if (!success) throw std::runtime_error(message);
}

struct ClockProbe final : Node {
    std::array<DeviceTransport, 8> changes{};
    std::size_t count = 0;

    [[nodiscard]] bool wantsDeviceTransport() const noexcept override { return true; }
    void process(const NodeIo& io) noexcept override {
        if (const auto* clock = io.deviceTransport; clock && clock->playing && count < changes.size()) {
            const auto& previous = changes[count == 0 ? 0 : count - 1];
            if (count == 0 || clock->bpm != previous.bpm || clock->numerator != previous.numerator ||
                clock->denominator != previous.denominator)
                changes[count++] = *clock;
        }
        for (std::int32_t channel = 0; channel < io.channels; ++channel)
            std::fill_n(io.out[channel] + io.blockOffset, io.frames, 0.0f);
    }
};

struct Render {
    Session& session;
    std::array<LaunchSceneTransition, 6> scenes{};
    std::size_t count = 0;
    std::array<LaunchTransition, 8> clips{};
    std::size_t clipCount = 0;
    std::int64_t stream = 0;
    std::array<float, blockSize> left{}, right{};

    void runThrough(std::int64_t sample) {
        float* outputs[]{left.data(), right.data()};
        while (session.transport().position() <= sample) {
            AudioIo io{outputs, nullptr, 2, 0, blockSize, stream};
            bool rendered;
            {
                auto block = session.beginRender();
                block.observeSceneLaunches(this, [](void* user, const LaunchSceneTransition& scene, std::int64_t) noexcept {
                    auto& self = *static_cast<Render*>(user);
                    if (self.count < self.scenes.size()) self.scenes[self.count++] = scene;
                });
                block.observeLaunchTransitions(this, [](void* user, const LaunchTransition& edge, std::int64_t) noexcept {
                    auto& self = *static_cast<Render*>(user);
                    if (self.clipCount < self.clips.size()) self.clips[self.clipCount++] = edge;
                });
                rendered = block.process(io);
            }
            require(rendered, "render exact scene clock through a pinned graph");
            stream += blockSize;
        }
    }
};

enum class ClockExit { Arrangement, Tempo, Meter, Stop, Freeze, External, Seek, Handover, Loop, Click, Ramp };
void exercise(ClockExit action) {
    test::TempDirectory folder{"scene_clock", "project"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path() / "clock.adi", error);
    require(static_cast<bool>(store), "create scene clock project");
    store->db().exec(
        "INSERT INTO project(id,name,sample_rate) VALUES(1,'Scene clock',48000);"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Clock probe',0),(9,'master','Main',1);"
        "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
        "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,4,4);"
        "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled,signature_numerator,signature_denominator,signature_enabled) "
        "VALUES(10,0,140,1,4,4,0),(20,1,125,0,7,8,1),(30,2,120,0,4,4,0);");
    const bool ramp = action == ClockExit::Ramp;
    if (ramp)
        store->db().exec("INSERT INTO tempo_map(id,pos_ticks,bpm,curve,tension) VALUES(2," +
            std::to_string(10 * quarter) + ",120,2,0.5),(3," + std::to_string(14 * quarter) + ",160,0,0)");
    if (action == ClockExit::Click) {
        OpRequest metronome;
        metronome.opType = "transport.setMetronome";
        metronome.payload = {{"on", true}};
        require(OpJournal(*store).commit(metronome).ok, "enable the click during hand-back");
    }
    ClockProbe device;
    Session session;
    session.setSourcesFor([&](std::int64_t track) {
        return track == 1 ? std::vector<Node*>{&device} : std::vector<Node*>{};
    });
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2, 48000, blockSize})) throw std::runtime_error(session.error());
    const auto incarnation = session.launchIncarnation();
    require(incarnation != 0, "publish persisted scene clock metadata");
    const auto authoredBpm = session.beginRender().bpmAtTick(12 * quarter);
    LaunchRequest unprepared;
    unprepared.kind = LaunchRequestKind::ScenePress;
    unprepared.scene = 10;
    unprepared.incarnation = incarnation;
    require(!session.postLaunchGesture(std::array{unprepared}), "ordinary clock-bearing scene waits for owner preparation");

    session.transport().play();
    Render render{session};
    render.runThrough(0);
    require(!session.prepareSceneLaunch(*store, 10, 0), "already elapsed boundary refuses the whole command");
    const auto audit = [&](std::int64_t scene, std::uint64_t stamp,
                           const char* operation = "session.launchScene") {
        OpRequest next;
        next.opType = operation;
        next.payload = {{"scene", scene}, {"incarnation", stamp}};
        require(OpJournal(*store).commit(next).ok, "audit a scene launch through the live owner");
    };
    audit(10, incarnation + 1);
    audit(10, incarnation);
    require(!session.prepareSceneLaunch(*store, 20, 8 * quarter), "an unperformed committed scene cannot be replaced");
    require(!session.setExternalTempo(*store, 150) && !session.setExternalTempoAt(*store, 160, 6 * quarter),
        "both external clock owners wait for the committed scene");
    render.runThrough(400);
    audit(10, incarnation, "session.cancelSceneLaunch");
    render.runThrough(700);
    require(render.count == 0 && device.count == 1 && device.changes[0].bpm == 120,
        "cancel replaces the unperformed clock and driver action together");
    audit(10, incarnation);
    render.runThrough(96'000);
    require(render.count == 1 && render.scenes[0].scene == 10 && render.scenes[0].sample == 96'000 &&
        render.scenes[0].preparedToken != 0 && render.scenes[0].offset != 0,
        "tempo scene performed at the exact interior sample");
    require(device.count == 2 && device.changes[0].bpm == 120 && device.changes[1].bpm == 140 &&
        device.changes[1].sample == 96'000 && device.changes[1].numerator == 4,
        "device uses the shared 120-to-140 BPM clock at the exact scene boundary");

    audit(20, incarnation);
    render.runThrough(178'286);
    require(render.count == 2 && render.scenes[1].scene == 20 && render.scenes[1].sample == 178'286 &&
        device.count == 3 && device.changes[2].sample == 178'286 && device.changes[2].bpm == 140 &&
        device.changes[2].numerator == 7 && device.changes[2].denominator == 8,
        "meter changes independently while disabled scene tempo stays dormant");

    audit(30, incarnation);
    render.runThrough(250'286);
    require(render.count == 3 && render.scenes[2].scene == 30 && render.scenes[2].sample == 250'286 &&
        render.scenes[2].tick == 8 * quarter + 7 * quarter / 2,
        "next ordinary scene launches on the actual 7/8 Global grid");
    require(store->db().execAndGet("SELECT bpm FROM tempo_map WHERE pos_ticks=0").getDouble() == 120 &&
        store->db().execAndGet("SELECT count(*) FROM tempo_map").getInt() == (ramp ? 3 : 1) &&
        store->db().execAndGet("SELECT numerator FROM time_signature_map WHERE pos_ticks=0").getInt() == 4 &&
        store->db().execAndGet("SELECT count(*) FROM time_signature_map").getInt() == 1,
        "the effective clock leaves authored tempo and signature rows intact");
    const auto currentBeat = [&] { return session.beginRender().tick(); };
    const auto sameBeat = [&](std::int64_t previous, const char* message) {
        const auto now = currentBeat();
        require(std::abs(now - previous) <= (quarter + 18999) / 19000, message);
    };
    const auto checkClock = [&](double bpm, int numerator, const char* message) {
        render.runThrough(session.transport().position() + 2 * blockSize);
        const auto& heard = device.changes[device.count - 1];
        const auto effective = session.beginRender().bpmAtTick(12 * quarter);
        require(heard.bpm == bpm && heard.numerator == numerator && heard.denominator == 4 &&
                    effective == bpm, message);
    };
    if (action == ClockExit::External) {
        require(session.setExternalTempo(*store, 111.), "switch to an external clock after the scene");
        LaunchRequest global;
        global.kind = LaunchRequestKind::BackToArrangement;
        global.incarnation = incarnation;
        require(session.submitLaunchGesture(std::array{global}), "return during external sync");
        checkClock(111., 4, "SC-727: dropping the scene meter preserves an independent external tempo");
    } else if (action == ClockExit::Arrangement || action == ClockExit::Seek ||
               action == ClockExit::Handover || action == ClockExit::Loop || action == ClockExit::Click || ramp) {
        LaunchRequest stale;
        stale.kind = LaunchRequestKind::BackToArrangement;
        stale.incarnation = incarnation + 1;
        require(!session.submitLaunchGesture(std::array{stale}), "SC-727: refuse a stale global return");
        OpRequest back;
        back.opType = "session.backToArrangement";
        back.payload = {{"track", 1}, {"incarnation", incarnation}};
        require(OpJournal(*store).commit(back).ok, "return an individual track");
        render.runThrough(session.transport().position() + blockSize);
        require(device.count == 3, "SC-727: returning one track leaves the global scene clock intact");
        back.payload.erase("track");
        if (action == ClockExit::Click) render.runThrough(256000);
        const auto beat = currentBeat();
        const auto sample = session.transport().position();
        const auto rev = session.transport().revision();
        constexpr auto pulse = quarter / 24;
        const auto priorPulse = beat - beat % pulse;
        const auto last = session.beginRender().sampleAtTick(priorPulse);
        require(OpJournal(*store).commit(back).ok, "return all tracks");
        sameBeat(beat, "SC-2046: global hand-back keeps the playhead beat within one sample");
        if (ramp) {
            const auto resumed = session.beginRender().bpmAtTick(12 * quarter);
            require(authoredBpm > 120 && authoredBpm < 160 && std::abs(resumed - authoredBpm) < 1e-8,
                    "SC-2046: returning inside a curve resumes its authored shape");
            render.runThrough(sample + 4 * blockSize);
            const auto later = currentBeat();
            require(OpJournal(*store).commit(back).ok, "repeat a global return while the curve is running");
            sameBeat(later, "SC-2046: a repeated return keeps the original hand-back point");
            return;
        }
        const auto before = session.beginRender().sampleAtTick(priorPulse);
        const auto after = session.beginRender().sampleAtTick(priorPulse + pulse);
        const auto following = session.beginRender().sampleAtTick(priorPulse + 2 * pulse);
        require(std::abs(before - last) <= 1 && before <= sample && after > sample &&
                after - sample <= 1001 && std::abs(following - after - 1000) <= 1 &&
                session.transport().revision() == rev,
                "SC-2046: the 24 PPQN phase crosses the return without a missed or doubled pulse");
        if (action == ClockExit::Click) {
            // The 7/8 grid most recently clicked on the half-quarter. Switching
            // grids between beats must not replay the previous 4/4 click.
            const auto next = session.beginRender().sampleAtTick(12 * quarter);
            const auto first = session.transport().position();
            require(next > first + blockSize, "SC-2046: a partial beat remains before the next click");
            unsigned onsets = 0;
            while (session.transport().position() < next + blockSize) {
                const auto start = session.transport().position();
                render.runThrough(start);
                for (std::size_t i = 0; i < render.left.size(); ++i) {
                    const auto at = start + static_cast<std::int64_t>(i);
                    if (std::abs(render.left[i]) <= 0.04f) continue;
                    require(at >= next, "SC-2046: no doubled click when the scene meter retires");
                    if (at < next + 40) ++onsets;
                }
            }
            require(onsets > 0, "SC-2046: next authored beat has a click");
        }
        checkClock(120., 4, "SC-727: global Back to Arrangement restores authored tempo and meter");
        if (action == ClockExit::Seek || action == ClockExit::Handover || action == ClockExit::Loop) {
            const auto target = session.beginRender().sampleAtTick(6 * quarter);
            if (action != ClockExit::Loop) session.transport().locate(target);
            else session.transport().editLoop(target, session.transport().position() + 100, true);
            float* out[]{render.left.data(), render.right.data()};
            session.process(AudioIo{out, nullptr, 2, 0, blockSize, render.stream});
            const auto located = currentBeat();
            const auto nextTarget = session.beginRender().sampleAtTick(7 * quarter);
            (void)session.tick(6000);
            if (action == ClockExit::Handover) {
                // The owner primed the replacement at the first seek. The driver
                // still hears the performed map when a second Locate arrives.
                const auto* published = session.graph().currentTransportState();
                require(published && published != session.graph().adoptedTransportState() &&
                        nextTarget != 7 * 24000, "SC-2046: authored graph awaits adoption on a different clock");
                session.transport().locate(nextTarget);
                sameBeat(7 * quarter, "SC-2046: handover uses the latest seek on the last heard clock");
                require(session.graph().adoptedTransportState() == published &&
                        std::abs(session.transport().position() - 7 * 24000) <= 1,
                        "SC-2046: the driver adopts the authored graph and projects the new position once");
            } else {
                sameBeat(located, "SC-2046: retiring a hand-back after a seek or loop keeps the located beat");
            }
            const auto earlier = session.beginRender().bpmAtTick(6 * quarter);
            require(earlier == 120., "SC-2046: seek or loop retires the elapsed performed map");
        }
    } else if (action == ClockExit::Stop || action == ClockExit::Freeze) {
        session.transport().play(false);
        float* out[]{render.left.data(), render.right.data()};
        session.process(AudioIo{out, nullptr, 2, 0, blockSize, render.stream});
        render.stream += blockSize;
        if (action == ClockExit::Freeze) {
            render::FreezeCaptureSpec spec;
            spec.tracks = {1};
            spec.endSample = 48000;
            spec.session = {2, 48000, blockSize};
            auto capture = render::captureFreezeAudio(*store, spec);
            require(capture.ready(), "capture a cache with the authored map");
            auto prepared = freeze::prepareFreeze(*store, capture, 0, 100);
            require(prepared.ready() && freeze::commitFreeze(*store, prepared, 0).ok, "install the track cache");
            require(session.refresh(*store), "SC-727: refresh the frozen track after Stop");
            const auto effective = session.beginRender().bpmAtTick(12 * quarter);
            require(effective == 120., "SC-727: a cached track after Stop uses the authored clock");
            return;
        }
        const auto beat = currentBeat();
        (void)session.tick(6000);
        sameBeat(beat, "SC-2046: Stop retires history without moving the playhead beat");
        session.transport().play();
        checkClock(120., 4, "SC-727: restarting after Stop uses the Arrangement clock");
    } else {
        const bool tempo = action == ClockExit::Tempo;
        OpRequest edit;
        edit.opType = tempo ? "project.insertTempoEvent" : "project.insertTimeSignature";
        edit.payload = tempo ? Payload{{"pos", quarter}, {"bpm", 95.}}
                             : Payload{{"pos", quarter}, {"num", 5}, {"den", 4}};
        const auto beat = currentBeat();
        require(OpJournal(*store).commit(edit).ok && session.refresh(*store), "SC-727: edit the Arrangement clock");
        sameBeat(beat, "SC-2046: a map edit retires history without moving the playhead beat");
        checkClock(tempo ? 95. : 120., tempo ? 4 : 5, "SC-727: the edited clock replaces both scene overrides");
        require(History(*store).undo().ok && session.refresh(*store), "SC-727: undo the clock edit");
        checkClock(120., 4, "SC-727: Undo cannot revive a previously performed scene clock");
    }
    require(allocations == 0 && audio::callbackFileIo == 0, "scene clock handling performs no allocation or file I/O on the driver");
    std::printf("PASS -- 120→140 at 96000, 7/8 at 178286, next scene at 250286, 0 callback allocations/file calls\n");
}

void backToArrangementCancelsPendingClock() {
    test::TempDirectory folder{"scene_clock", "pending_back"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path() / "pending_back.adi", error);
    require(static_cast<bool>(store), "create pending Back to Arrangement project");
    store->db().exec(
        "INSERT INTO project(id,name,sample_rate) VALUES(1,'Pending back',48000);"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Clock probe',0),(9,'master','Main',1);"
        "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
        "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,4,4);"
        "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled,signature_numerator,signature_denominator,signature_enabled) "
        "VALUES(10,0,140,1,4,4,0),(20,1,125,0,7,8,1);");
    ClockProbe device;
    Session session;
    session.setSourcesFor([&](std::int64_t track) {
        return track == 1 ? std::vector<Node*>{&device} : std::vector<Node*>{};
    });
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2, 48000, blockSize})) throw std::runtime_error(session.error());
    const auto incarnation = session.launchIncarnation();
    const auto commit = [&](const char* op, Payload payload) {
        payload["incarnation"] = incarnation;
        OpRequest request;
        request.opType = op;
        request.payload = std::move(payload);
        require(OpJournal(*store).commit(request).ok, "commit pending Back to Arrangement audit");
    };
    session.transport().play();
    Render render{session};
    render.runThrough(0);
    const auto tempoAt = [&](std::int64_t tick) { return session.beginRender().bpmAtTick(tick); };

    commit("session.launchScene", {{"scene", 10}});
    render.runThrough(400);
    commit("session.backToArrangement", Payload::object());
    render.runThrough(96'500);
    require(render.count == 0 && device.count == 1 && device.changes[0].bpm == 120 &&
                tempoAt(12 * quarter) == 120.,
            "global Back to Arrangement cancels a queued tempo scene");

    commit("session.launchScene", {{"scene", 10}});
    render.runThrough(192'500);
    require(render.count == 1 && render.scenes[0].scene == 10 && device.changes[device.count - 1].bpm == 140.,
            "perform scene 10 before queuing a second clock scene");
    commit("session.launchScene", {{"scene", 20}});
    render.runThrough(193'000);
    commit("session.backToArrangement", Payload::object());
    render.runThrough(300'000);
    require(render.count == 1 && device.changes[device.count - 1].bpm == 120. &&
                device.changes[device.count - 1].numerator == 4 &&
                device.changes[device.count - 1].denominator == 4 &&
                tempoAt(24 * quarter) == 120.,
            "global Back to Arrangement cancels a queued scene and retires the prior scene clock");

    require(session.setExternalTempo(*store, 111.), "set an independent external tempo before queuing a tempo scene");
    render.runThrough(session.transport().position() + blockSize);
    commit("session.launchScene", {{"scene", 10}});
    render.runThrough(session.transport().position() + blockSize);
    commit("session.backToArrangement", Payload::object());
    render.runThrough(session.transport().position() + 120'000);
    require(render.count == 1 && device.changes[device.count - 1].bpm == 111. &&
                tempoAt(40 * quarter) == 111.,
            "canceling a queued tempo scene via Back to Arrangement keeps an independent external clock");
    require(allocations == 0 && audio::callbackFileIo == 0,
            "pending Back to Arrangement performs no callback allocation or file I/O");
    std::printf("PASS -- global Back to Arrangement cancels queued scene clocks and restores the prior clock\n");
}

void lateBackToArrangementPendingAudio(Store& store) {
    constexpr std::int64_t cut = 96'000;
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(store, {}, {2, 48000, blockSize})) throw std::runtime_error(session.error());
    const auto stamp = session.launchIncarnation();
    const auto audit = [&](const char* operation, Payload payload) {
        payload["incarnation"] = stamp;
        OpRequest request;
        request.opType = operation;
        request.payload = std::move(payload);
        require(OpJournal(store).commit(request).ok, "commit late Back to Arrangement audit");
    };
    audit("session.launchScene", {{"scene", 10}});
    Render render{session};
    render.runThrough(0);
    audit("session.launchScene", {{"scene", 20}});
    render.runThrough(cut - blockSize);
    audit("session.backToArrangement", Payload::object());
    render.runThrough(cut + 2 * blockSize);
    const auto edges = std::span(render.clips).first(render.clipCount);
    require(std::ranges::any_of(edges, [&](const LaunchTransition& edge) {
                return edge.track == 1 && edge.arrangement && edge.sample <= cut;
            }), "late global Back to Arrangement hands tracks back to Arrangement immediately");
    require(std::ranges::none_of(edges, [](const LaunchTransition& edge) { return edge.newClip == 102; }),
            "late global Back to Arrangement prevents queued scene audio followers from launching");
    require(render.count == 2 && render.scenes[1].sample == cut,
            "late global Back to Arrangement keeps the pinned clock transition paired when inside the final buffer");
    (void)session.tick(6000);
    render.runThrough(session.transport().position() + 2 * blockSize);
    const auto effective = session.beginRender().bpmAtTick(8 * quarter);
    require(effective == 120.,
            "late global Back to Arrangement retires the settled scene clock on the next owner tick");
    require(allocations == 0 && audio::callbackFileIo == 0,
            "late Back to Arrangement performs no callback allocation or file I/O");
    std::printf("PASS -- late global Back to Arrangement cancels followers, keeps paired edge, and retires clock\n");
}

void stopAndClockEditsCancelPendingClock() {
    enum class PendingExit { Stop, Freeze, TempoEdit, MeterEdit };
    const auto modeName = [](PendingExit m) {
        switch (m) {
        case PendingExit::Stop: return "Stop";
        case PendingExit::Freeze: return "Freeze";
        case PendingExit::TempoEdit: return "TempoEdit";
        case PendingExit::MeterEdit: return "MeterEdit";
        }
        return "";
    };
    std::string firstError;
    for (const auto mode : {PendingExit::Stop, PendingExit::Freeze, PendingExit::TempoEdit, PendingExit::MeterEdit}) {
        try {
            test::TempDirectory folder{"scene_clock", "pending_exit"};
            StoreError error{};
            auto store = Store::createEmpty(folder.path() / "pending_exit.adi", error);
            require(static_cast<bool>(store), "create pending exit project");
            store->db().exec(
                "INSERT INTO project(id,name,sample_rate) VALUES(1,'Pending exit',48000);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Clock probe',0),(9,'master','Main',1);"
                "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,4,4);"
                "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled,signature_numerator,signature_denominator,signature_enabled) "
                "VALUES(10,0,140,1,4,4,0),(20,1,125,0,7,8,1);");
            ClockProbe device;
            Session session;
            session.setSourcesFor([&](std::int64_t track) {
                return track == 1 ? std::vector<Node*>{&device} : std::vector<Node*>{};
            });
            session.graph().setFadeFrames(0);
            if (!session.load(*store, {}, {2, 48000, blockSize})) throw std::runtime_error(session.error());
            const auto incarnation = session.launchIncarnation();
            const auto commit = [&](const char* op, Payload payload) {
                payload["incarnation"] = incarnation;
                OpRequest request;
                request.opType = op;
                request.payload = std::move(payload);
                require(OpJournal(*store).commit(request).ok, "commit pending exit audit");
            };
            Render render{session};
            const auto tempoAt = [&](std::int64_t tick) { return session.beginRender().bpmAtTick(tick); };
            if (mode == PendingExit::Stop) {
                // Launching a clock scene from stopped transport must still start playback.
                commit("session.launchScene", {{"scene", 10}});
                render.runThrough(0);
                require(session.transport().playing() && render.count == 1 &&
                            device.changes[device.count - 1].bpm == 140.,
                        "launching a clock scene from stopped transport still starts playback and performs its tempo");
                // Queue a second clock scene while playing, then press Stop before its boundary.
                commit("session.launchScene", {{"scene", 20}});
                render.runThrough(600);
                session.transport().play(false);
                float* out[]{render.left.data(), render.right.data()};
                for (int block = 0; block < 2; ++block) {
                    session.process(AudioIo{out, nullptr, 2, 0, blockSize, render.stream});
                    render.stream += blockSize;
                    require(!session.transport().playing(),
                            "Stop while a clock scene is queued must not immediately restart transport");
                }
                (void)session.tick(6000);
                session.transport().play();
                render.runThrough(100'000);
                const auto& heard = device.changes[device.count - 1];
                require(render.count == 1 && heard.bpm == 120. && heard.numerator == 4 && heard.denominator == 4 &&
                            tempoAt(24 * quarter) == 120.,
                        "restarting after Stop cancels the queued scene and restores the Arrangement clock");
            } else if (mode == PendingExit::Freeze) {
                session.transport().play();
                render.runThrough(0);
                commit("session.launchScene", {{"scene", 10}});
                render.runThrough(400);
                session.transport().play(false);
                float* out[]{render.left.data(), render.right.data()};
                session.process(AudioIo{out, nullptr, 2, 0, blockSize, render.stream});
                render.stream += blockSize;
                require(!session.transport().playing(), "Stop before Freeze keeps transport stopped while scene is queued");
                render::FreezeCaptureSpec spec;
                spec.tracks = {1};
                spec.endSample = 48000;
                spec.session = {2, 48000, blockSize};
                auto capture = render::captureFreezeAudio(*store, spec);
                require(capture.ready(), "capture freeze cache after stopping a queued clock scene");
                auto prepared = freeze::prepareFreeze(*store, capture, 0, 100);
                require(prepared.ready() && freeze::commitFreeze(*store, prepared, 0).ok, "commit freeze cache");
                require(session.refresh(*store), "refresh frozen track after stopping a queued clock scene");
                require(tempoAt(12 * quarter) == 120.,
                        "frozen track after stopping a queued clock scene uses the authored clock");
            } else {
                session.transport().play();
                render.runThrough(0);
                commit("session.launchScene", {{"scene", 10}});
                render.runThrough(96'500);
                commit("session.launchScene", {{"scene", 20}});
                render.runThrough(97'000);
                const bool tempo = mode == PendingExit::TempoEdit;
                OpRequest edit;
                edit.opType = tempo ? "project.insertTempoEvent" : "project.insertTimeSignature";
                edit.payload = tempo ? Payload{{"pos", quarter}, {"bpm", 95.}}
                                     : Payload{{"pos", quarter}, {"num", 5}, {"den", 4}};
                require(OpJournal(*store).commit(edit).ok && session.refresh(*store),
                        "edit Arrangement clock while a clock scene is queued");
                render.runThrough(200'000);
                const auto& heard = device.changes[device.count - 1];
                require(render.count == 1 && heard.bpm == (tempo ? 95. : 120.) &&
                            heard.numerator == (tempo ? 4 : 5) && heard.denominator == 4 &&
                            tempoAt(24 * quarter) == (tempo ? 95. : 120.),
                        "editing Arrangement tempo or meter while a clock scene is queued retires the queued and prior scene clocks");
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "FAIL (PendingExit::%s) -- %s\n", modeName(mode), error.what());
            if (firstError.empty()) firstError = error.what();
        }
    }
    if (!firstError.empty()) throw std::runtime_error(firstError);
    require(allocations == 0 && audio::callbackFileIo == 0,
            "Stop and Arrangement clock edits on queued scenes perform no callback allocation or file I/O");
    std::printf("PASS -- Stop, Freeze after Stop, and Arrangement clock edits cancel queued scene clocks\n");
}

void stopPreparedScenes(Store& store) {
    store.db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Other Session track',2);"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(103,2,'audio',0,11531520);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
        "SELECT 103,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers FROM audio_clips WHERE clip_id=102;"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(2,10,NULL,0),(2,20,103,1);"
        "INSERT INTO clip_launch(clip_id,clip_fade,ram_mode) VALUES(103,0,1);");

    enum class StopCase { Track, AllEarly, AllLate };
    constexpr std::int64_t cut = 96'000;
    constexpr auto boundary = 4 * quarter;
    for (const auto mode : {StopCase::Track, StopCase::AllEarly, StopCase::AllLate}) {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(store, {}, {2,48000,blockSize})) throw std::runtime_error(session.error());
        const auto stamp = session.launchIncarnation();
        const auto audit = [&](const char* operation, Payload payload) {
            payload["incarnation"] = stamp;
            OpRequest request;
            request.opType = operation;
            request.payload = std::move(payload);
            require(OpJournal(store).commit(request).ok,
                "audit a stop or scene on the live Session owner");
        };
        audit("session.launchScene", {{"scene", 10}});
        Render render{session};
        render.runThrough(0);
        audit("session.launchScene", {{"scene", 20}});
        require(!session.prepareSceneLaunch(store, 20, 8 * quarter), "prepare the audited clock scene before requesting stop");
        // The late case is inside a single buffer of the cut. The new clock
        // can no longer be withdrawn, but its tracks can still be stopped.
        render.runThrough(mode == StopCase::AllLate ? cut - blockSize : 400);
        if (mode == StopCase::Track) audit("session.stopTrack", {{"track", 1}});
        else audit("session.stopAll", {});

        float before = 0, afterFade = 0;
        while (session.transport().position() <= cut + 192) {
            const auto first = session.transport().position();
            render.runThrough(first);
            if (first <= cut - 1 && cut - 1 < first + blockSize)
                before = render.left[static_cast<std::size_t>(cut - 1 - first)];
            if (first <= cut + 192 && cut + 192 < first + blockSize)
                afterFade = render.left[static_cast<std::size_t>(cut + 192 - first)];
        }
        const auto edges = std::span(render.clips).first(render.clipCount);
        require(std::ranges::any_of(edges, [&](const LaunchTransition& edge) {
            return edge.track == 1 && edge.oldClip == 101 && edge.newClip == 0 && edge.sample == cut;
        }), "stop the already-running track at the bar");
        require(std::ranges::none_of(edges, [](const LaunchTransition& edge) { return edge.newClip == 102; }) &&
            std::abs(before - 0.25f) < 0.0005f, "old audio reaches the stop boundary and its canceled follower stays silent");

        double bpm;
        {
            const auto pin = session.beginRender();
            bpm = pin.bpmAtTick(boundary);
        }
        if (mode == StopCase::AllEarly) {
            require(render.count == 1 && bpm == 120 && afterFade == 0,
                "early StopAll withdraws the queued tempo action and all replacement clips");
        } else if (mode == StopCase::AllLate) {
            require(render.count == 2 && render.scenes[1].sample == cut && bpm == 140 && afterFade == 0,
                "late StopAll keeps the pinned clock edge and no scene follower keeps playing");
        } else {
            require(render.count == 2 && render.scenes[1].sample == cut && bpm == 140 &&
                std::ranges::any_of(edges, [&](const LaunchTransition& edge) {
                    return edge.track == 2 && edge.newClip == 103 && edge.sample == cut;
                }) && std::abs(afterFade + 0.25f) < 0.0005f,
                "StopTrack leaves the prepared tempo and other track's literal follower intact");
        }
    }
    require(allocations == 0 && audio::callbackFileIo == 0, "prepared scene stops run with no callback allocation or file I/O");
    std::printf("PASS -- audited Track and All stops mask prepared audio at 96000, including early and late clock withdrawal\n");
}

void backToArrangementPreparedScenes(Store& store) {
    enum class BackCase { Track, AllEarly, AllLate };
    // static: GCC 13 asks for a capture in the nested lambda otherwise.
    static constexpr std::int64_t cut = 96'000;
    constexpr auto boundary = 4 * quarter;
    const auto checkMode = [&](BackCase mode) {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(store, {}, {2, 48000, blockSize})) throw std::runtime_error(session.error());
        const auto stamp = session.launchIncarnation();
        const auto audit = [&](const char* operation, Payload payload) {
            payload["incarnation"] = stamp;
            OpRequest request;
            request.opType = operation;
            request.payload = std::move(payload);
            require(OpJournal(store).commit(request).ok,
                "audit Back to Arrangement or scene on the live Session owner");
        };
        audit("session.launchScene", {{"scene", 10}});
        Render render{session};
        render.runThrough(0);
        audit("session.launchScene", {{"scene", 20}});
        require(!session.prepareSceneLaunch(store, 20, 8 * quarter), "prepare the audited clock scene before Back to Arrangement");
        render.runThrough(mode == BackCase::AllLate ? cut - blockSize : 400);
        if (mode == BackCase::Track) audit("session.backToArrangement", {{"track", 1}});
        else audit("session.backToArrangement", {});

        float afterFade = 0;
        while (session.transport().position() <= cut + 192) {
            const auto first = session.transport().position();
            render.runThrough(first);
            if (first <= cut + 192 && cut + 192 < first + blockSize)
                afterFade = render.left[static_cast<std::size_t>(cut + 192 - first)];
        }
        const auto edges = std::span(render.clips).first(render.clipCount);
        require(std::ranges::any_of(edges, [](const LaunchTransition& edge) {
            return edge.track == 1 && edge.newClip == 0 && edge.arrangement;
        }), "Back to Arrangement hands Track 1 back to Arrangement immediately");
        require(std::ranges::none_of(edges, [](const LaunchTransition& edge) { return edge.newClip == 102; }),
            "Back to Arrangement prevents the queued clock scene from overriding Track 1");
        double bpm;
        {
            const auto pin = session.beginRender();
            bpm = pin.bpmAtTick(boundary);
        }
        if (mode == BackCase::AllEarly) {
            require(render.count == 1 && bpm == 120 && afterFade == 0.0f,
                "early global Back to Arrangement cancels the queued tempo scene and its followers");
        } else if (mode == BackCase::AllLate) {
            require(render.count == 2 && render.scenes[1].sample == cut && bpm == 140 && afterFade == 0.0f,
                "late global Back to Arrangement keeps the pinned clock edge while suppressing scene followers");
        } else {
            require(render.count == 2 && render.scenes[1].sample == cut && bpm == 140 &&
                std::ranges::any_of(edges, [](const LaunchTransition& edge) {
                    return edge.track == 2 && edge.newClip == 103 && edge.sample == cut;
                }) && std::abs(afterFade + 0.25f) < 0.0005f,
                "per-track Back to Arrangement leaves the prepared tempo and other track's follower intact");
        }
    };
    bool passed = true;
    for (const auto mode : {BackCase::Track, BackCase::AllEarly, BackCase::AllLate}) {
        try {
            checkMode(mode);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "Back to Arrangement case %d: %s\n", static_cast<int>(mode), e.what());
            passed = false;
        }
    }
    require(allocations == 0 && audio::callbackFileIo == 0,
        "prepared scene Back to Arrangement runs with no callback allocation or file I/O");
    Launcher raw(2);
    const std::array<std::int64_t, 2> rawTracks{1, 2};
    const std::array<std::int64_t, 1> rawScenes{20};
    const auto makeRawSlot = [](std::int64_t track, std::int64_t clip) {
        LaunchSlot slot;
        slot.track = track;
        slot.scene = 20;
        slot.clip = clip;
        slot.endTick = quarter;
        return slot;
    };
    const std::array rawSlots{makeRawSlot(1, 102), makeRawSlot(2, 103)};
    const LaunchView rawView{rawTracks, rawSlots, rawScenes};
    const auto makeRawBlock = [](std::int64_t sample, std::int32_t frames) {
        LaunchBlock b;
        b.sample = sample;
        b.frames = frames;
        b.incarnation = 1;
        b.global = LaunchQuantization::Bar;
        b.tickAtSample = [](const void*, std::int64_t s) noexcept {
            return (s * quarter) / 24'000;
        };
        b.sampleAtTick = [](const void*, std::int64_t t) noexcept {
            return static_cast<std::int64_t>(std::llround(
                static_cast<double>(t) * 24000.0 / static_cast<double>(quarter)));
        };
        return b;
    };
    struct RawCapture {
        std::size_t sceneCount = 0;
        bool track1Clip = false, track2Clip = false;
    } rawCapture;
    LaunchSink rawSink;
    rawSink.context = &rawCapture;
    rawSink.scenePerformed = [](void* user, const LaunchSceneTransition& edge) noexcept {
        if (edge.scene == 20 && edge.preparedToken == 12) ++static_cast<RawCapture*>(user)->sceneCount;
    };
    rawSink.transition = [](void* user, const LaunchTransition& edge) noexcept {
        auto& out = *static_cast<RawCapture*>(user);
        if (edge.track == 1 && edge.newClip == 102) out.track1Clip = true;
        if (edge.track == 2 && edge.newClip == 103) out.track2Clip = true;
    };
    auto armed = makeRawBlock(0, 1);
    PreparedSceneLaunch prepared;
    prepared.scene = 20;
    prepared.tick = quarter;
    prepared.token = 12;
    armed.preparedScene = prepared;
    LaunchRequest rawBack;
    rawBack.kind = LaunchRequestKind::BackToArrangement;
    rawBack.track = 1;
    rawBack.incarnation = 1;
    const std::array rawBackRequest{rawBack};
    require(raw.process(armed, rawView, rawSink) && raw.post(rawBackRequest) &&
        raw.process(makeRawBlock(1, 24'000), rawView, rawSink) &&
        rawCapture.sceneCount == 1 && !rawCapture.track1Clip && rawCapture.track2Clip,
        "direct unstamped per-track Back to Arrangement cancels only that track's prepared scene follower");

    enum class MidCancelCase { CancelScene, StopAll };
    for (const auto mode : {MidCancelCase::CancelScene, MidCancelCase::StopAll}) {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(store, {}, {2, 48000, blockSize})) throw std::runtime_error(session.error());
        const auto stamp = session.launchIncarnation();
        const auto audit = [&](const char* operation, Payload payload) {
            payload["incarnation"] = stamp;
            OpRequest request;
            request.opType = operation;
            request.payload = std::move(payload);
            require(OpJournal(store).commit(request).ok,
                "audit mid-callback scene cancel and Back to Arrangement");
        };
        audit("session.launchScene", {{"scene", 10}});
        Render render{session};
        render.runThrough(0);
        audit("session.launchScene", {{"scene", 20}});
        render.runThrough(400);

        // Hold the pre-cancel timing on the audio thread while the owner thread
        // cancels the prepared scene and immediately requests global Back to Arrangement.
        float* outputs[]{render.left.data(), render.right.data()};
        AudioIo io{outputs, nullptr, 2, 0, blockSize, render.stream};
        std::atomic<bool> pinned{false};
        std::atomic<bool> posted{false};
        bool renderedPinned = false;
        std::thread audioThread([&] {
            auto block = session.beginRender();
            block.observeSceneLaunches(&render, [](void* user, const LaunchSceneTransition& scene, std::int64_t) noexcept {
                auto& self = *static_cast<Render*>(user);
                if (self.count < self.scenes.size()) self.scenes[self.count++] = scene;
            });
            block.observeLaunchTransitions(&render, [](void* user, const LaunchTransition& edge, std::int64_t) noexcept {
                auto& self = *static_cast<Render*>(user);
                if (self.clipCount < self.clips.size()) self.clips[self.clipCount++] = edge;
            });
            pinned.store(true, std::memory_order_release);
            while (!posted.load(std::memory_order_acquire)) std::this_thread::yield();
            renderedPinned = block.process(io);
        });
        while (!pinned.load(std::memory_order_acquire)) std::this_thread::yield();
        try {
            if (mode == MidCancelCase::CancelScene)
                audit("session.cancelSceneLaunch", {{"scene", 20}});
            else
                audit("session.stopAll", {});
            audit("session.backToArrangement", {});
        } catch (...) {
            posted.store(true, std::memory_order_release);
            audioThread.join();
            throw;
        }
        posted.store(true, std::memory_order_release);
        audioThread.join();
        require(renderedPinned, "render pinned pre-cancel block after Back to Arrangement");
        render.stream += blockSize;

        float afterFade = 0;
        while (session.transport().position() <= cut + 192) {
            const auto first = session.transport().position();
            render.runThrough(first);
            if (first <= cut + 192 && cut + 192 < first + blockSize)
                afterFade = render.left[static_cast<std::size_t>(cut + 192 - first)];
        }
        const auto edges = std::span(render.clips).first(render.clipCount);
        require(std::ranges::any_of(edges, [&](const LaunchTransition& edge) {
            return edge.track == 1 && edge.newClip == 0 && edge.arrangement && edge.sample < cut;
        }), mode == MidCancelCase::CancelScene
                ? "global Back to Arrangement after CancelScene hands Track 1 back immediately"
                : "global Back to Arrangement after StopAll hands Track 1 back immediately");
        require(std::ranges::none_of(edges, [](const LaunchTransition& edge) { return edge.newClip == 102; }),
            "canceled prepared scene never launches after mid-callback Back to Arrangement");
        double bpm;
        {
            const auto pin = session.beginRender();
            bpm = pin.bpmAtTick(boundary);
        }
        require(render.count == 1 && bpm == 120 && afterFade == 0.0f,
            "mid-callback cancel and Back to Arrangement leave tempo at 120 BPM and Session silent");
    }

    require(passed, "all audited Back to Arrangement cases pass");
    std::printf("PASS -- audited Track and Global Back to Arrangement handle prepared clock scenes\n");
}

void verifyHandover(Store& store) {
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(store, {}, {2,48000,blockSize})) throw std::runtime_error(session.error());
    LaunchRequest start;
    start.kind = LaunchRequestKind::ScenePress;
    start.scene = 10;
    start.incarnation = session.launchIncarnation();
    require(session.postLaunchGesture(std::array{start}), "queue initial resident sound");
    Render render{session};
    render.runThrough(0);
    require(!session.prepareSceneLaunch(store, 30, 4 * quarter), "retaining an old audio run needs a phase handover");
    if (!session.prepareSceneLaunch(store, 20, 4 * quarter)) throw std::runtime_error(session.error());

    constexpr auto cut = 96'000;
    constexpr std::array samples{cut - 1,cut,cut + 192,cut + 9000,cut + 11'000,cut + 22'000};
    std::array<float, samples.size()> heard{};
    bool rebuilt = false;
    while (session.transport().position() <= samples.back()) {
        const auto first = session.transport().position();
        render.runThrough(first);
        for (std::size_t index = 0; index < samples.size(); ++index) {
            if (samples[index] >= first && samples[index] < first + blockSize)
                heard[index] = render.left[static_cast<std::size_t>(samples[index] - first)];
        }
        if (!rebuilt && first <= cut && first + blockSize > cut) {
            require(session.setDelayCompensation(false), "rebuild graph during outgoing old-tempo fade");
            rebuilt = true;
        }
    }
    const auto close = [](float actual, float expected) { return std::abs(actual - expected) < 0.0005f; };
    require(render.count == 2 && render.scenes[1].sample == cut && render.scenes[1].tempoBpm == 140 &&
        close(heard[0], 0.25f) && close(heard[1], 0.25f) && close(heard[2], -0.25f) &&
        close(heard[3], -0.25f) && close(heard[4], 0.375f) && close(heard[5], 0.0f),
        "old source/fade and new 140 BPM Warp bank agree with the performed scene boundary");
    require(allocations == 0 && audio::callbackFileIo == 0, "paired media preparation keeps callback allocation and I/O at zero");
    std::printf("PASS -- paired banks preserve the 192-frame fade at 96000, including graph rebuild, then play Warp at 140 BPM\n");
}

void verifyResidentTempoHistory(Store& store) {
    constexpr auto firstStep = 4 * quarter;
    constexpr auto secondStep = 8 * quarter;
    constexpr auto nextStep = 12 * quarter;
    constexpr std::int64_t firstCut = 96'000, secondCut = 178'286;
    store.db().exec(
        "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(40,3,160,1),(50,4,120,1),(60,5,120,0);"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(3,'unavailable','missing.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(104,1,'audio',0,5765760);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(104,3,24000);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,60,104);"
        "INSERT INTO clip_launch(clip_id,ram_mode) VALUES(104,1);"
        "UPDATE clip_launch SET launch_quant=1 WHERE clip_id=102;");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(store, {}, {2,48000,blockSize})) throw std::runtime_error(session.error());
    const auto stamp = session.launchIncarnation();
    const auto audit = [&](const char* operation, std::int64_t scene) {
        OpRequest message;
        message.opType = operation;
        message.payload = {{"scene",scene},{"incarnation",stamp}};
        require(OpJournal(store).commit(message).ok, "commit the scene audit");
    };
    const auto tempoAt = [&](std::int64_t tick) { return session.beginRender().bpmAtTick(tick); };
    session.transport().play();
    Render render{session};
    render.runThrough(0);
    audit("session.launchScene",20);
    render.runThrough(firstCut);
    require(render.count == 1 && render.scenes[0].sample == firstCut && render.scenes[0].tick == firstStep,
        "the first resident bank changes on the audited 140 BPM boundary");

    audit("session.launchScene",40);
    render.runThrough(secondCut);
    require(render.count == 2 && render.scenes[1].sample == secondCut && render.scenes[1].tick == secondStep &&
        tempoAt(0) == 120 && tempoAt(firstStep) == 140 && tempoAt(secondStep) == 160,
        "two audited tempo changes retain their exact whole-tick performed history");
    audit("session.launchScene",50);
    require(tempoAt(nextStep) == 120, "a later scene can prepare a previous resident tempo");
    audit("session.cancelSceneLaunch",50);
    require(tempoAt(nextStep) == 160, "withdrawing the later scene restores the complete clock and bank history");

    const auto hear = [&](std::int64_t start) {
        constexpr std::array<std::int64_t,2> offsets{9500,11'000};
        std::array<float,offsets.size()> result{};
        session.transport().locate(start);
        const std::array requests{LaunchRequest{LaunchRequestKind::SlotPress,1,20,102,stamp}};
        require(session.postLaunchGesture(requests), "launch the same Warp clip after seeking to a retained tempo");
        while (session.transport().position() <= start + offsets.back()) {
            const auto first = session.transport().position();
            render.runThrough(first);
            for (std::size_t index = 0; index < offsets.size(); ++index) {
                const auto sample = start + offsets[index];
                if (sample >= first && sample < first + blockSize)
                    result[index] = render.left[static_cast<std::size_t>(sample - first)];
            }
        }
        return result;
    };
    const auto matches = [](auto actual, float first, float second) {
        return std::abs(actual[0] - first) < 0.0005f && std::abs(actual[1] - second) < 0.0005f;
    };
    require(matches(hear(1000),-0.25f,-0.25f) && matches(hear(firstCut+1000),-0.25f,0.375f) &&
        matches(hear(secondCut+1000),0.375f,0.375f), "seek selects the physical Warp projection for each of three resident tempos");
    OpRequest arrangementEdit;
    arrangementEdit.opType = "clip.create";
    arrangementEdit.payload = {{"id",120},{"track",1},{"kind","midi"},{"pos",16*quarter},{"length",quarter}};
    const auto arrangement = OpJournal(store).commit(arrangementEdit);
    require(arrangement.ok && session.refresh(store),
        "an unrelated Arrangement clip can rebuild history with a preexisting unavailable slot");
    require(store.db().execAndGet("SELECT clip_id FROM clip_slots WHERE track_id=1 AND scene_id=60").getInt64() == 104 &&
        tempoAt(0) == 120 && tempoAt(firstStep) == 140 && tempoAt(secondStep) == 160 &&
        matches(hear(1000),-0.25f,-0.25f) && matches(hear(secondCut+1000),0.375f,0.375f),
        "the unrelated edit keeps all admitted clocks and the audible source projections");

    const auto source = store.path().parent_path()/"before.wav";
    const auto offline = source.parent_path()/"temporarily-offline.wav";
    std::filesystem::rename(source,offline);
    const auto refused = !session.refresh(store);
    std::filesystem::rename(offline,source);
    require(refused && tempoAt(secondStep) == 160,
        "a previously admitted source going offline refuses the new history publication");
    require(session.refresh(store), "restore the proven resident audio and rebuild");

    store.db().exec("UPDATE clips SET gain_db=6.020599913279624 WHERE id=102");
    require(!session.prepareSceneLaunch(store,50,nextStep) && tempoAt(nextStep) == 160,
        "a stale launch source refuses the new clock and keeps the prior publication");
    require(session.refresh(store), "publish one newly authored source image for all three tempos");
    require(matches(hear(1000),-0.50f,-0.50f) && matches(hear(firstCut+1000),-0.50f,0.75f) &&
        matches(hear(secondCut+1000),0.75f,0.75f), "each retained tempo adopts the same new source image");

    const auto writeSource = [&](float first, float second) {
        std::vector<float> pcm(12000,first);
        std::fill(pcm.begin()+6000,pcm.end(),second);
        audio::WavWriter wave(store.path().parent_path()/"warped.wav",48000,1,audio::WavFormat::Float32);
        wave.write(pcm.data(),static_cast<std::uint32_t>(pcm.size()));
        wave.close();
    };
    writeSource(0.125f,-0.0625f); // The Store rows and media hash still describe the original path.
    require(!session.prepareSceneLaunch(store,50,nextStep) && tempoAt(nextStep) == 160,
        "a changed file revision refuses reuse even when all Store rows are identical");
    require(session.refresh(store), "reprepare all audio projections from the new file revision");
    require(matches(hear(1000),0.25f,0.25f) && matches(hear(firstCut+1000),0.25f,-0.125f) &&
        matches(hear(secondCut+1000),-0.125f,-0.125f), "all three tempos adopt the same externally edited audio file");
    require(!session.setExternalTempoAt(store,135,nextStep,[] { return false; }) && tempoAt(nextStep) == 160 &&
        matches(hear(1000),0.25f,0.25f), "a failed external tempo publication preserves retained audio and clock history");

    const auto setRam = [&](bool ram) {
        OpRequest edit;
        edit.opType = "session.setLaunchSettings";
        edit.payload = {{"clip",102},{"ram",ram}};
        require(OpJournal(store).commit(edit).ok,"commit the RAM mode edit");
        if (!session.refresh(store)) throw std::runtime_error(session.error());
        require((store.db().execAndGet("SELECT ram_mode FROM clip_launch WHERE clip_id=102").getInt() != 0) == ram,
            "successful bank publication preserves the authored RAM mode");
    };
    setRam(false);
    require(tempoAt(0) == 120 && tempoAt(firstStep) == 140 && tempoAt(secondStep) == 160 &&
        matches(hear(1000),0.25f,-0.125f) && matches(hear(firstCut+1000),0.25f,-0.125f) &&
        matches(hear(secondCut+1000),-0.125f,-0.125f),
        "RAM Off keeps the two newest banks audible across seeks and preserves the performed tempo map");
    setRam(true);
    require(matches(hear(1000),0.25f,-0.125f),"RAM On rebuilds only the retained pair after the paged history was published");

    require(session.setExternalTempoAt(store,135,nextStep) && tempoAt(nextStep) == 135,
        "ordinary external tempo changes can replace a retained scene clock after rollback");
    require(render.count == 2 && allocations == 0 && audio::callbackFileIo == 0,
        "retained bank seeks neither perform new scenes nor add driver allocation or file access");
    writeSource(-0.25f,0.375f);
    store.db().exec("UPDATE clips SET gain_db=0 WHERE id=102;"
        "DELETE FROM clips WHERE id=120; DELETE FROM scenes WHERE id=60; DELETE FROM media_files WHERE id=3;");
    std::printf("PASS -- audited 120/140/160 BPM banks survive rollback, seeks and a source refresh at exact frames\n");
}

void audioHandover() {
    test::TempDirectory folder{"scene_audio_clock", "project"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path() / "clock.adi", error);
    require(static_cast<bool>(store), "create actual scene audio project");
    const auto media = [&](const char* name, std::uint32_t frames, float first, float late) {
        std::vector<float> pcm(frames, first);
        std::fill(pcm.begin() + frames / 2, pcm.end(), late);
        audio::WavWriter wave(folder.path() / name, 48000, 1, audio::WavFormat::Float32);
        wave.write(pcm.data(), frames);
        wave.close();
    };
    media("before.wav", 144000, 0.25f, 0.25f);
    media("warped.wav", 12000, -0.25f, 0.375f);
    store->db().exec(
        "INSERT INTO project(id,name,sample_rate) VALUES(1,'Scene audio',48000);"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Audio slots',0),(9,'master','Main',1);"
        "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
        "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(10,0,120,0),(20,1,140,1),(30,2,145,1);"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'before','before.wav','wav'),(2,'warped','warped.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(101,1,'audio',0,69189120),(102,1,'audio',0,11531520);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(101,1,144000);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(1,10,101,1),(1,20,102,1),(1,30,NULL,0);"
        "INSERT INTO clip_launch(clip_id,clip_fade,ram_mode) VALUES(101,1,1),(102,1,1);");
    const auto anchors = audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{12000,quarter}}, 12000);
    require(static_cast<bool>(anchors), "encode scene Warp map");
    SQLite::Statement warp(store->db(), "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                                       "VALUES(102,2,12000,1,'re-pitch',?)");
    warp.bind(1, anchors.bytes.data(), static_cast<int>(anchors.bytes.size()));
    warp.exec();

    verifyHandover(*store);
    verifyResidentTempoHistory(*store);
    stopPreparedScenes(*store);
    backToArrangementPreparedScenes(*store);
    lateBackToArrangementPendingAudio(*store);
}

enum class RawClockCase { Seek, Retain, Stop };

void rawAudioClockBank(RawClockCase variant) {
    constexpr std::int64_t cut = 96'000;
    constexpr std::int64_t offsetFrames = 240;
    constexpr auto sampleValue = [](std::int64_t frame) { return static_cast<float>(frame) / 16384.0f; };
    test::TempDirectory folder{"scene_clock_raw", "project"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path() / "raw.adi", error);
    require(static_cast<bool>(store), "create fixed-source tempo scene project");
    const auto pcm = [&] {
        std::vector<float> result(48000);
        for (std::size_t index = 0; index < result.size(); ++index)
            result[index] = sampleValue(static_cast<std::int64_t>(index));
        return result;
    }();
    {
        audio::WavWriter wave(folder.path() / "ramp.wav", 48000, 1, audio::WavFormat::Float32);
        wave.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
        wave.close();
    }
    store->db().exec(
        "INSERT INTO project(id,name,sample_rate) VALUES(1,'Raw tempo scenes',48000);"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Source',0),(9,'master','Main',1);"
        "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
        "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(10,0,120,0),(20,1,140,1);"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'ramp','ramp.wav','wav');"
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(101,1,'audio',0,11531520);"
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled) VALUES(101,1,48000,0);"
        "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(101,5000000,1000000000);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(1,10,101,1);"
        "INSERT INTO clip_launch(clip_id,launch_quant,clip_fade,ram_mode) VALUES(101,1,0,1);");
    const bool retain = variant != RawClockCase::Seek;
    if (retain) store->db().exec("INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(1,20,NULL,0)");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,48000,blockSize})) throw std::runtime_error(session.error());
    session.transport().play();
    Render render{session};
    if (retain) session.transport().locate(cut - 4096);
    render.runThrough(session.transport().position());
    const auto stamp = session.launchIncarnation();
    const std::array launch{LaunchRequest{LaunchRequestKind::SlotPress, 1, 10, 101, stamp}};
    OpRequest change;
    change.opType = "session.launchScene";
    change.payload = {{"scene", 20}, {"incarnation", stamp}};
    if (retain) {
        auto first = session.transport().position();
        require(session.postLaunchGesture(launch), "launch the native resident source before the tempo change");
        render.runThrough(first);
        std::array<LaunchTrackStatus,1> status;
        LaunchStatusHeader header;
        require(session.readLaunchStatus(status,header) && status[0].clip == 101, "read the retained run identity");
        if (variant == RawClockCase::Retain) {
            const LaunchClipRegionEdit edit{1,101,stamp,status[0].run,{quarter/4,quarter},ClipUpdateRate::Bar};
            require(session.postLaunchClipRegionEdit(edit), "queue an edit to the retained source region");
            require(!session.prepareSceneLaunch(*store,20,4*quarter) &&
                session.error().find("unedited playback bounds") != std::string::npos,
                "a tempo scene waits for unconsumed region edits");
            render.runThrough(session.transport().position());
            require(!session.prepareSceneLaunch(*store,20,4*quarter) &&
                session.error().find("unedited playback bounds") != std::string::npos,
                "a tempo scene refuses a pending region edit on its retained run");
            first = session.transport().position();
            require(session.postLaunchGesture(launch), "restart the clip with its original source window");
            render.runThrough(first);
            require(session.readLaunchStatus(status,header) && status[0].clip == 101, "read the replacement run identity");
        }
        const auto run = status[0].run;
        const auto beforeEdges = render.clipCount;
        require(OpJournal(*store).commit(change).ok, "admit the tempo scene with an explicit No Stop cell");
        const LaunchClipRegionEdit edit{1,101,stamp,run,{quarter/4,quarter},ClipUpdateRate::None};
        require(!session.postLaunchClipRegionEdit(edit), "protect the retained source window until the tempo handover");
        render.runThrough(cut - blockSize);
        const auto blockStart = session.transport().position();
        require(blockStart < cut && blockStart + blockSize > cut, "inspect one callback that spans the tempo boundary");
        if (variant == RawClockCase::Stop) {
            OpRequest stop;
            stop.opType = "session.stopTrack";
            stop.payload = {{"track",1},{"incarnation",stamp}};
            require(OpJournal(*store).commit(stop).ok, "audit a Stop Track while the retained tempo scene waits");
        }
        render.runThrough(cut);
        require(render.count == 1 && render.scenes[0].sample == cut && render.scenes[0].tick == 4 * quarter &&
            render.scenes[0].tempoBpm == 140, "the prepared scene applies tempo at the performed cut");
        for (std::int32_t frame = 0; frame < blockSize; ++frame) {
            const auto sample = blockStart + frame;
            const auto expected = variant == RawClockCase::Stop && sample >= cut
                ? 0.0f : sampleValue(offsetFrames + sample - first);
            const auto index = static_cast<std::size_t>(frame);
            require(render.left[index] == expected && render.right[index] == expected,
                "each output frame uses continuous native PCM through the cut or is silent after an explicit Stop");
        }
        require(session.readLaunchStatus(status,header), "read active Session state after the tempo change");
        if (variant == RawClockCase::Stop) {
            require(status[0].source == LaunchTrackSource::Silence && render.clipCount == beforeEdges + 1 &&
                render.clips[beforeEdges].oldRun == run && render.clips[beforeEdges].newClip == 0 &&
                render.clips[beforeEdges].sample == cut, "explicit Stop owns the same-sample track edge");
        } else {
            require(status[0].run == run && render.clipCount == beforeEdges, "No Stop retains the same run without a launch edge");
            require(session.postLaunchClipRegionEdit(edit), "retained clips accept region edits after the clock performs");
        }
        require(allocations == 0 && audio::callbackFileIo == 0, "native tempo scene crossing has no driver allocation or file reads");
        std::puts(variant == RawClockCase::Stop
            ? "PASS -- audited Stop Track takes precedence at the native tempo boundary"
            : "PASS -- No Stop retains bit-exact native PCM and run identity at the tempo boundary");
        return;
    }
    require(OpJournal(*store).commit(change).ok, "audit the prepared tempo scene on the live owner");
    render.runThrough(cut);
    require(render.count == 1 && render.scenes[0].sample == cut && render.scenes[0].tempoBpm == 140,
        "clock scene already performed before the transport seeks");

    session.transport().locate(1000);
    require(session.postLaunchGesture(launch), "launch the persisted Warp-off source in the old bank");
    render.runThrough(1000);
    const auto verify = [&](std::int64_t frame, const char* message) {
        require(std::abs(render.left.front() - sampleValue(frame)) < 1e-6f &&
            std::abs(render.left.back() - sampleValue(frame + blockSize - 1)) < 1e-6f, message);
    };
    verify(offsetFrames, "native audio begins at its authored nonzero physical start");
    std::array<LaunchTrackStatus, 1> status;
    LaunchStatusHeader header;
    require(session.readLaunchStatus(status, header) && status[0].clip == 101, "raw source is the current Session run");
    const auto activeRun = status[0].run;
    const auto launchEdges = render.clipCount;
    session.transport().locate(cut + 1000);
    render.runThrough(cut + 1000);
    verify(offsetFrames + blockSize, "forward seek into the new bank preserves the next native source frame");
    session.transport().locate(2000);
    render.runThrough(2000);
    verify(offsetFrames + 2 * blockSize, "backward seek into the old bank preserves the next native source frame");
    require(session.readLaunchStatus(status, header) && status[0].run == activeRun && render.clipCount == launchEdges,
        "raw phase is continuous across the two clock banks within one stable launch run");
    require(allocations == 0 && audio::callbackFileIo == 0, "raw clock-bank seeks allocate or read no files in the driver");
    std::printf("PASS -- Warp-off source preserves its physical phase in both directions across prepared tempo banks\n");
}

struct FollowRender {
    test::TempDirectory folder{"scene_clock", "follow"};
    std::unique_ptr<Store> store;
    ClockProbe probe;
    Session session;
    std::int32_t width;
    std::array<LaunchSceneTransition, 64> edges{};
    std::size_t count = 0;
    std::array<float, 2048> output{};
    double bpm = 0;
    double position = 0;
    std::int64_t tick = 0;

    explicit FollowRender(int rate, std::int32_t frames, const std::string& changes = {}, bool external = false)
        : width(frames) {
        StoreError error{};
        store = Store::createEmpty(folder.path() / "follow.adi", error);
        require(store != nullptr, "create Follow project");
        store->db().exec(
            "INSERT INTO project(id,name,sample_rate) VALUES(1,'Follow',48000);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Probe',0),(9,'master','Main',1);"
            "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
            "INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(1,0,4,4);"
            "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled,signature_numerator,signature_denominator,signature_enabled) "
            "VALUES(30,0,120,0,4,4,0),(10,1,180,1,7,8,1),(20,2,90,1,3,4,1);"
            "UPDATE scenes SET follow_enabled=1,follow_duration_ticks=48048,follow_a=4 WHERE id IN (30,10);");
        if (!changes.empty()) store->db().exec(changes);
        session.setSourcesFor([&](std::int64_t track) {
            return track == 1 ? std::vector<Node*>{&probe} : std::vector<Node*>{};
        });
        session.graph().setFadeFrames(0);
        SessionSpec spec{1, static_cast<double>(rate), width};
        if (external) spec.externalTempoBpm = 150.;
        if (!session.load(*store, {}, spec)) throw std::runtime_error(session.error());
        session.transport().play();
        LaunchRequest first;
        first.kind = LaunchRequestKind::ScenePress;
        first.scene = 30;
        first.incarnation = session.launchIncarnation();
        require(session.postLaunchGesture(std::array{first}), "start an ordinary scene on beat zero");
    }

    bool process(Session::RenderBlock& block) {
        float* destination = output.data();
        AudioIo io{&destination, nullptr, 1, 0, width, session.transport().streamedFrames()};
        block.observeSceneLaunches(this, [](void* raw, const LaunchSceneTransition& edge, std::int64_t) noexcept {
            auto& self = *static_cast<FollowRender*>(raw);
            if (self.count < self.edges.size()) self.edges[self.count++] = edge;
        });
        if (!block.process(io)) return false;
        tick = block.tick();
        bpm = block.bpmAtTick(tick);
        position = block.beatAtSample(session.transport().position());
        return true;
    }

    void render() {
        bool ok;
        {
            auto block = session.beginRender();
            ok = process(block);
        }
        require(ok && allocations == 0 && audio::callbackFileIo == 0, "render Follow without allocation or file I/O");
    }

    void refresh() {
        if (!session.refresh(*store)) throw std::runtime_error(session.error());
    }
};

void followBoundaries(int rate, std::int32_t frames, bool external) {
    FollowRender live(rate, frames, {}, external);
    const auto first = std::llround(rate / (external ? 300. : 240.));
    const auto second = std::llround(rate * (external ? 2. / 300. : 1. / 240. + 1. / 360.));
    while (live.session.transport().position() <= second) live.render();
    require(live.count == 3 && live.edges[0].scene == 30 && live.edges[1].scene == 10 &&
            live.edges[1].fromFollow && live.edges[1].sample == first && live.edges[1].tick == 48048 &&
            live.edges[2].scene == 20 && live.edges[2].sample == second && live.edges[2].tick == 96096,
            external ? "SC-2054: outer clock governs both Follow deadlines" :
                       "SC-2051: each Follow deadline uses the previous scene's tempo");
    const auto& changes = live.probe.changes;
    require(live.probe.count == 3 && changes[1].sample == first && changes[2].sample == second &&
            changes[1].bpm == (external ? 150 : 180) && changes[1].numerator == 7 && changes[1].denominator == 8 &&
            changes[2].bpm == (external ? 150 : 90) && changes[2].numerator == 3 && changes[2].denominator == 4 &&
            live.bpm == changes[2].bpm, "the device clock and rendered transport switch with the scene");
    require(live.edges[1].tempoBpm == (external ? 0 : 180) && live.edges[2].tempoBpm == (external ? 0 : 90) &&
            live.edges[1].signatureNumerator == 7 && live.edges[2].signatureNumerator == 3,
            "receipt includes only clock fields actually performed");
    require(live.session.tickAtSample(live.session.transport().position()) == live.tick,
            "SC-2051: the owner observes the same performed playhead as the driver");
}

void followShort() {
    FollowRender live(48000, 512,
        "UPDATE scenes SET follow_duration_ticks=24024 WHERE id=30;"
        "UPDATE scenes SET follow_duration_ticks=36036,follow_a=2 WHERE id=10;");
    live.render();
    require(live.count == 6 && live.edges[1].sample == 100 && live.edges[5].sample == 500 &&
            live.edges[5].scene == 10 && live.edges[5].tick == 24024 + 4 * 36036 && live.bpm == 180,
            "SC-2052: a self-follow chains repeatedly inside a single callback");
}

void followLong() {
    // At 180 BPM each repeat lasts 25/9 samples. Cross both the driver's
    // compaction point and the owner's wrap, checking the absolute grid.
    FollowRender live(48000, 64, "UPDATE scenes SET follow_duration_ticks=1001,follow_a=2 WHERE id=10;");
    std::int64_t n = 0;
    for (int pass = 0; pass < 256; ++pass) {
        live.count = 0;
        const auto start = live.session.transport().position();
        // A rounded cut at start can replace the prediction for that sample.
        // The last sample actually played must still read exactly as before.
        const auto previousTick = start ? live.session.tickAtSample(start - 1) : 0;
        live.render();
        const auto end = live.session.transport().position();
        require(!start || live.session.tickAtSample(start - 1) == previousTick,
                "SC-2052: owner reads keep the previous anchor through clock history wrap");
        require(live.session.tickAtSample(end) == live.tick,
                "SC-2052: the owner and driver agree at the playhead after history wrap");
        std::size_t index = pass == 0 ? 1 : 0;
        for (; 200 + (25 * n + 4) / 9 < end; ++n) {
            require(index < live.count, "SC-2052: missing a short scene at repeat " + std::to_string(n));
            const auto& edge = live.edges[index++];
            // At the rounded sample use the continuous 9009/25 ticks per
            // frame, bounded below by the new anchor if the cut fell early.
            const auto atSample = 48048 + (edge.sample - 200) * 9009 / 25;
            require(edge.scene == 10 && edge.tick == 48048 + n * 1001 &&
                    edge.sample == 200 + (25 * n + 4) / 9 && edge.offset == edge.sample - start &&
                    live.session.tickAtSample(edge.sample) == std::max(edge.tick, atSample) &&
                    edge.tempoBpm == 180 && edge.signatureNumerator == 7,
                    "SC-2052: repeated scene drifted at repeat " + std::to_string(n));
        }
        require(index == live.count, "SC-2052: no duplicate scene at the block edge");
    }
    require(n > 5800, "SC-2052: enough changes to wrap the clock history");
}

void followSelection() {
    FollowRender live(48000, 512,
        "UPDATE scenes SET follow_b=9,follow_b_scene_id=20,follow_b_chance=100 WHERE id=30;"
        "UPDATE scenes SET follow_enabled=1,follow_duration_ticks=24024,follow_a=3 WHERE id=20;"
        "UPDATE scenes SET follow_enabled=0 WHERE id=10;");
    live.render();
    require(live.count == 3 && live.edges[1].scene == 20 && live.edges[1].tempoBpm == 90 &&
            live.edges[2].scene == 10 && live.edges[2].tempoBpm == 180 && live.edges[2].sample == 333,
            "SC-2053: the second Jump choice and Previous use ordered scene clocks");
}

void followEdit(bool undo) {
    FollowRender live(48000, 64, "UPDATE scenes SET follow_enabled=0 WHERE id=10;");
    live.render();
    OpRequest order;
    order.opType = "scene.reorder";
    order.payload = {{"scenes", Payload::array({30, 20, 10})}};
    const auto edited = OpJournal(*live.store).commit(order);
    require(edited.ok, edited.error);
    live.refresh();
    if (undo) {
        live.render();
        require(History(*live.store).undo().ok, "undo scene order during playback");
        live.refresh();
    }
    while (live.session.transport().position() <= 200) live.render();
    require(live.count == 2 && live.edges[1].sample == 200 && live.edges[1].scene == (undo ? 10 : 20) &&
            live.bpm == (undo ? 180 : 90), "SC-2055: use the final order at the originally scheduled deadline");
}


void followTargets(int action) {
    // Put the source in the middle, so both ends have a distinct clock.
    FollowRender live(48000, 64, "UPDATE scenes SET ord=3 WHERE id=10;"
        "UPDATE scenes SET ord=1 WHERE id=30;UPDATE scenes SET ord=0,follow_enabled=0 WHERE id=10;"
        "UPDATE scenes SET follow_a=" + std::to_string(action) + " WHERE id=30;");
    for (int i = 0; i < 12 && live.count < 2; ++i) live.render();
    require(live.count >= 2, "SC-2053: valid clock-bearing destination performed");
    const auto& target = live.edges[1];
    require(target.sample == 200 && target.fromFollow &&
            (action != 5 || target.scene == 10) && (action != 6 || target.scene == 20) &&
            (action == 7 || target.scene != 30) &&
            target.tempoBpm == (target.scene == 10 ? 180 : target.scene == 20 ? 90 : 0),
            "SC-2053: First, Last, Any and Other resolve the selected target's clock");
}

void followChanged() {
    FollowRender live(48000, 64);
    live.render();
    live.store->db().exec(
        "UPDATE scenes SET follow_a=6,follow_duration_ticks=36036 WHERE id=30;"
        "UPDATE scenes SET tempo_bpm=160,signature_numerator=5,signature_denominator=8 WHERE id=20;");
    live.refresh();
    live.render();
    live.render();
    require(live.count == 2 && live.edges[1].scene == 20 && live.edges[1].sample == 150 &&
            live.edges[1].tempoBpm == 160 && live.edges[1].signatureNumerator == 5 &&
            live.edges[1].signatureDenominator == 8 && live.bpm == 160,
            "SC-2055: changed duration, target, tempo and meter replace a pending choice");
}

void followStopped(bool stopTransport) {
    FollowRender live(48000, 64);
    for (int i = 0; i < 4; ++i) live.render();
    require(live.count == 2 && live.bpm == 180., "SC-2057: the first clock sounds before Stop");
    if (stopTransport) {
        live.session.transport().play(false);
        live.render();
        live.session.transport().play();
    } else {
        LaunchRequest stop;
        stop.kind = LaunchRequestKind::StopAll;
        stop.incarnation = live.session.launchIncarnation();
        require(live.session.postLaunchGesture(std::array{stop}), "post Stop All");
    }
    for (int i = 0; i < 4; ++i) live.render();
    require(live.count == 2 && live.bpm == (stopTransport ? 120 : 180),
            "SC-2057: a stopped Follow never fires, only transport Stop retires the performed clock");
}

void followHandBack() {
    FollowRender live(48000, 64);
    for (int i = 0; i < 4; ++i) live.render();
    require(live.count == 2 && live.bpm == 180., "SC-2057: automatic tempo active before Back");
    LaunchRequest back;
    back.kind = LaunchRequestKind::BackToArrangement;
    back.incarnation = live.session.launchIncarnation();
    require(live.session.postLaunchGesture(std::array{back}), "post global Back");
    live.render();
    live.render();
    require(live.count == 2 && live.bpm == 120. && live.probe.changes[2].numerator == 4,
            "Back restores the authored clock and cancels the next automatic launch");
    require(live.session.tickAtSample(live.session.transport().position()) == live.tick &&
            std::abs(live.position - (200. / 24000. + 56. / 16000. + 128. / 24000.)) < 1.e-6,
            "SC-2057: both clocks keep the played beat on return");
}

void followLate() {
    FollowRender live(48000, 64,
        "UPDATE scenes SET follow_enabled=0,tempo_enabled=0,signature_enabled=0 WHERE id=10;");
    for (int i = 0; i < 3; ++i) live.render();
    std::atomic<int> phase{0};
    bool ok = false;
    std::jthread driver([&] {
        auto block = live.session.beginRender();
        phase.store(1);
        while (phase.load() == 1) std::this_thread::yield();
        ok = live.process(block);
    });
    while (phase.load() != 1) std::this_thread::yield();
    try {
        live.store->db().exec("UPDATE scenes SET tempo_enabled=1,signature_enabled=1 WHERE id=10;");
        live.refresh();
    } catch (...) {
        phase.store(2);
        throw;
    }
    phase.store(2);
    driver.join();
    require(ok && live.count == 2 && live.edges[1].sample == 200 && live.bpm == 120,
            "SC-2058: a pinned block still launches on time without the late clock");
    live.render();
    require(live.bpm == 180 && live.probe.count == 2 && live.probe.changes[1].sample == 256 &&
            live.probe.changes[1].numerator == 7 &&
            std::abs(live.position - (256. / 24000. + 64. / 16000.)) < 1.e-6,
            "SC-2058: exactly one late clock applied on the next block, preserving the beat");
    live.render();
    require(live.count == 3 && live.edges[2].scene == 10 && live.edges[2].ordinal == live.edges[1].ordinal &&
            live.edges[2].fromFollow && live.edges[2].clockOnly && !live.edges[1].clockOnly &&
            live.edges[2].sample == 256 && live.edges[2].offset == 0 &&
            live.edges[2].tick == 256 * quarter / 24000 && live.edges[2].tempoBpm == 180. &&
            live.edges[2].signatureNumerator == 7 && live.edges[2].signatureDenominator == 8,
            "SC-2058: capture one late clock receipt at the applied boundary with the same launch ordinal");
}
} // namespace

int main() {
    bool failed = false;
    const auto run = [&](const char* name, auto&& fn) {
        try {
            fn();
        } catch (const std::exception& error) {
            std::fprintf(stderr, "FAIL (%s) -- %s\n", name, error.what());
            failed = true;
        }
    };
    for (const int rate : {44100, 48000, 96000})
        for (const std::int32_t frames : {64, 512, 2048})
            run("followBoundaries", [&] { followBoundaries(rate, frames, false); });
    run("followExternal", [] { followBoundaries(48000, 512, true); });
    run("followShort", followShort);
    run("followLong", followLong);
    run("followSelection", followSelection);
    run("followEdit", [] { followEdit(false); });
    run("followUndo", [] { followEdit(true); });
    for (int choice : {5, 6, 7, 8})
        run("followTargets", [&] { followTargets(choice); });
    run("followChanged", followChanged);
    run("followStopTransport", [] { followStopped(true); });
    run("followStopAll", [] { followStopped(false); });
    run("followHandBack", followHandBack);
    run("followLate", followLate);
    run("exercise", [] {
        for (const auto action : {ClockExit::Arrangement, ClockExit::Tempo, ClockExit::Meter, ClockExit::Stop, ClockExit::Freeze, ClockExit::External,
                                  ClockExit::Seek, ClockExit::Handover, ClockExit::Loop, ClockExit::Click, ClockExit::Ramp})
            exercise(action);
    });
    run("backToArrangementCancelsPendingClock", backToArrangementCancelsPendingClock);
    run("stopAndClockEditsCancelPendingClock", stopAndClockEditsCancelPendingClock);
    run("audioHandover", audioHandover);
    run("rawAudioClockBank", [] {
        rawAudioClockBank(RawClockCase::Seek);
        rawAudioClockBank(RawClockCase::Stop);
        rawAudioClockBank(RawClockCase::Retain);
    });
    return failed ? 1 : 0;
}
