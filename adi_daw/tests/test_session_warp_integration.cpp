// SPDX-License-Identifier: AGPL-3.0-or-later
#include "replace_operator_new.hpp"
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/edit_rows.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/capture_scene.hpp"
#include "adi/engine/clip_fade.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_gain_edits.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/session.hpp"
#include "adi/media/blake3.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/warp_commands.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace adi::engine {
struct TimedSceneOverlayTestAccess {
    static const LaunchAudioProject* loopEditBank(const Session& session, std::int64_t sample,
                                                  bool published = false) noexcept {
        const auto* graphClock = published ? session.graph_.currentTransportState() : session.graph_.adoptedTransportState();
        const auto* timing = dynamic_cast<const Session::TimingView*>(graphClock);
        return timing && timing->launchAudio ? timing->launchAudio->mediaAt(sample).get() : nullptr;
    }
};
} // namespace adi::engine

namespace { unsigned callbackAllocations = 0; }
void adi::test::countReplacedNew() noexcept {
    if (adi::audio::onAudioThread) ++callbackAllocations;
}

namespace {
using namespace adi;
using namespace adi::engine;
constexpr std::int32_t rate = 48'000, blockFrames = 257, lastBeat = 12;
constexpr auto quarter = textproj::kPPQ;
constexpr auto ticksPerFrame = quarter * 140 / (60 * rate) + 1;
constexpr std::int64_t tempoSceneFrame = 2 * rate;

void require(bool pass, const char* message) {
    if (!pass) throw std::runtime_error(message);
}

std::int64_t frameAtBeat(double beat) {
    constexpr double slope = 20.0 / lastBeat;
    return std::llround(rate * 60.0 / slope * std::log1p(slope * beat / 120.0));
}

std::int64_t frameAfterTempoScene(int beats) {
    return tempoSceneFrame + std::llround(beats * (60.0 * rate / 140));
}

std::unique_ptr<Store> sceneProject(const std::filesystem::path& folder) {
    StoreError error{};
    auto store = Store::createEmpty(folder/"song.adi", error);
    require(static_cast<bool>(store), "create project");
    test::applySessionSchema(store->db());
    store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Session Warp',48000);"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Slots',0),(9,'master','Main',1);"
        "INSERT INTO scenes(id,ord) VALUES(10,0),(20,1);");
    return store;
}

void addClip(Store& store, const std::filesystem::path& folder, int clip, int scene,
             int beats, bool legato, int pulseOffsetFrames = 0, int track = 1, int sourceFramesPerBeat = rate / 2) {
    constexpr int halfWidth = 48;
    const auto frames = static_cast<std::uint32_t>(beats * sourceFramesPerBeat);
    const auto name = std::to_string(clip) + ".wav";
    const auto file = folder / name;
    std::vector<float> pcm(frames);
    for (int beat = 0; beat < beats; ++beat) for (int offset = -halfWidth; offset <= halfWidth; ++offset) {
        const auto frame = beat * sourceFramesPerBeat + pulseOffsetFrames + offset;
        if (frame < 0) continue;
        const auto level = legato ? -0.5 - 0.1 * beat : 0.55;
        pcm[static_cast<std::size_t>(frame)] = static_cast<float>(level * (0.5 + 0.5 * std::cos(offset * std::numbers::pi / halfWidth)));
    }
    {
        audio::WavWriter writer(file, rate, 1, audio::WavFormat::Float32);
        writer.write(pcm.data(), frames);
        writer.close();
    }
    const auto digest = media::blake3File(file);
    require(static_cast<bool>(digest), "hash native slot audio");
    auto& db = store.db();
    SQLite::Statement mediaRow(db, "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(?,?,?,'wav',48000,1,?)");
    mediaRow.bind(1, clip); mediaRow.bind(2, digest.hex); mediaRow.bind(3, name); mediaRow.bind(4, frames); mediaRow.exec();
    SQLite::Statement clipRow(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,loop_enabled,loop_len_ticks) VALUES(?,?,'audio',0,?,1,?)");
    clipRow.bind(1, clip); clipRow.bind(2, track); clipRow.bind(3, beats * quarter); clipRow.bind(4, beats * quarter);
    clipRow.exec();
    const auto markers = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{frames, beats*quarter}}}, frames);
    require(static_cast<bool>(markers), "encode native slot Warp source map");
    SQLite::Statement audioRow(db, "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) VALUES(?,?,?,1,'re-pitch',?)");
    audioRow.bind(1, clip); audioRow.bind(2, clip); audioRow.bind(3, frames);
    audioRow.bind(4, markers.bytes.data(), static_cast<int>(markers.bytes.size())); audioRow.exec();
    SQLite::Statement slot(db, "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(?,?,?)");
    slot.bind(1, track); slot.bind(2, scene); slot.bind(3, clip); slot.exec();
    SQLite::Statement settings(db, "INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade) VALUES(?,?,1,0)");
    settings.bind(1, clip); settings.bind(2, legato ? 1 : 0); settings.exec();
}

struct Playback {
    struct Edge { std::int64_t newClip = 0, sample = 0, sourceTick = 0, track = 0, tick = 0; };
    struct Scene { std::int64_t scene = 0, sample = 0; double bpm = 0; };
    Session& session;
    std::span<float> pcm;
    std::array<Edge,8> edges{};
    std::array<Scene,4> scenes{};
    std::size_t count = 0;
    std::size_t sceneCount = 0;
    std::int64_t first = 0;
    bool paged = false;
    std::span<double> pcm64{};
    Precision precision = Precision::Float32;

    void through(std::int64_t target) {
        std::array<float,blockFrames> left{}, right{};
        std::array<double,blockFrames> left64{}, right64{};
        float* out[]{left.data(), right.data()};
        double* out64[]{left64.data(), right64.data()};
        while (first < target) {
            const auto frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames, target - first));
            AudioIo io{out, nullptr, 2, 0, frames, first};
            const auto started = std::chrono::steady_clock::now();
            bool rendered;
            {
                const audio::CallbackScope scope;
                auto block = session.beginRender();
                precision = block.precision();
                if (precision == Precision::Float64 && !pcm64.empty()) {
                    io.out = nullptr;
                    io.out64 = out64;
                }
                block.observeLaunchTransitions(this, [](void* opaque, const LaunchTransition& edge, std::int64_t) noexcept {
                    auto& self = *static_cast<Playback*>(opaque);
                    if (self.count < self.edges.size()) {
                        self.edges[self.count++] = {edge.newClip, edge.sample, edge.sourceTick, edge.track, edge.tick};
                    }
                });
                block.observeSceneLaunches(this, [](void* opaque, const LaunchSceneTransition& edge, std::int64_t) noexcept {
                    auto& self = *static_cast<Playback*>(opaque);
                    if (self.sceneCount < self.scenes.size()) {
                        self.scenes[self.sceneCount++] = {edge.scene, edge.sample, edge.tempoBpm};
                    }
                });
                rendered = block.process(io);
            }
            require(rendered, "render actual persisted launch graph");
            if (io.out64)
                std::copy_n(left64.begin(), frames, pcm64.begin() + first);
            else
                std::copy_n(left.begin(), frames, pcm.begin() + first);
            first += frames;
            if (paged) pace(started, frames);
        }
    }

    // Paged fixtures must not outrun the page worker, as a real device never
    // does. This used to sleep 1 ms per block: about 5x real time on Linux and
    // macOS, but Windows rounds that sleep up to its 15.6 ms timer tick, about
    // a third of real time, so the paged cases together passed 600 s there.
    // Hold the render to a fixed multiple of real time on the steady clock
    // instead, yielding so the worker gets the core on a two-core runner.
    // Each block is held from its own start, so owner work between calls
    // never banks time for a later burst.
    static constexpr std::int64_t kRealTimeMultiple = 4;
    static void pace(std::chrono::steady_clock::time_point started, std::int32_t frames) {
        const auto due = started + std::chrono::microseconds(
            static_cast<std::int64_t>(frames) * 1'000'000 / (static_cast<std::int64_t>(rate) * kRealTimeMultiple));
        while (std::chrono::steady_clock::now() < due) std::this_thread::yield();
    }
};

void scene(Store& store, const Session& session, int sceneId) {
    OpRequest gesture;
    gesture.opType = "session.launchScene";
    gesture.payload = {{"scene", sceneId}, {"incarnation", session.launchIncarnation()}};
    require(OpJournal(store).commit(gesture).ok, "submit actual scene launch operation");
}

void sceneWithGain(Store& store, const Session& session, int sceneId, int clipId, double gainDb) {
    std::array<OpRequest,2> operations;
    operations[0].opType = "clip.setGain";
    operations[0].payload = {{"id", clipId}, {"gain", gainDb}};
    operations[1].opType = "session.launchScene";
    operations[1].payload = {{"scene", sceneId}, {"incarnation", session.launchIncarnation()}};
    require(OpJournal(store).commit(operations).ok, "commit the authored gain change with the tempo scene");
}

std::vector<float> exercise(bool paged = false, double storedTranspose = 0) {
    test::TempDirectory temporary{"session_warp_integration", "project"};
    auto store = sceneProject(temporary.path());
    auto& db = store->db();
    SQLite::Statement tempo(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(?,140,0)");
    tempo.bind(1, lastBeat * quarter); tempo.exec();
    addClip(*store, temporary.path(), 101, 10, 3, false);
    addClip(*store, temporary.path(), 102, 20, 4, true);
    if (paged) db.exec("UPDATE clip_launch SET ram_mode=0");
    SQLite::Statement transpose(db, "UPDATE audio_clips SET transpose_semis=? WHERE clip_id IN (101,102)");
    transpose.bind(1, storedTranspose);
    transpose.exec();

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.launchIncarnation() != 0, "load persisted launch slots");
    for (const auto& problem : session.problems()) std::printf("slot preparation: %s\n", problem.c_str());
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(frameAtBeat(lastBeat)));
    Playback playback{session, pcm};
    playback.paged = paged;
    playback.through(blockFrames);
    scene(*store, session, 10);
    playback.through(frameAtBeat(4) + blockFrames);
    scene(*store, session, 20);
    playback.through(frameAtBeat(lastBeat));
    std::printf("%zu launch transitions, expected bars %lld and %lld, second source phase %lld ticks\n", playback.count,
                static_cast<long long>(frameAtBeat(4)), static_cast<long long>(frameAtBeat(8)),
                static_cast<long long>(playback.edges[1].sourceTick));
    require(playback.count == 2 && playback.edges[0].newClip == 101 && playback.edges[1].newClip == 102,
            "both persisted scenes fired on the slot track");
    require(playback.edges[0].sample == frameAtBeat(4) && playback.edges[1].sample == frameAtBeat(8),
            "the launch lane used both analytically integrated bar boundaries");
    require(std::abs(playback.edges[1].sourceTick - quarter) <= ticksPerFrame,
            "second scene receives one beat of Legato phase from the shorter first loop");
    require(std::all_of(pcm.begin(), pcm.begin()+frameAtBeat(4), [](float value) { return value == 0; }),
            "the track is silent before the first launch");

    std::int64_t worst = 0;
    unsigned missing = 0;
    for (int beat = 4; beat < lastBeat; ++beat) {
        const auto expected = frameAtBeat(beat);
        const auto from = beat == 4 || beat == 8 ? expected : expected-4096;
        const auto begin = pcm.begin() + from;
        const auto end = pcm.begin() + expected + 4096;
        const auto peak = beat < 8 ? std::max_element(begin,end) : std::min_element(begin,end);
        const auto offsetError = std::abs((peak-pcm.begin())-expected);
        if (std::abs(*peak) < 0.4f) ++missing;
        else worst = std::max(worst, offsetError);
        std::printf("beat %d: peak %.6f, error %lld samples\n", beat, *peak, static_cast<long long>(offsetError));
    }
    std::printf("scene launches at %lld and %lld, Legato %lld ticks, %u/8 missing, worst %lld samples, allocations %u\n",
                static_cast<long long>(playback.edges[0].sample), static_cast<long long>(playback.edges[1].sample),
                static_cast<long long>(playback.edges[1].sourceTick), missing, static_cast<long long>(worst), callbackAllocations);
    require(missing == 0 && worst <= 2 && pcm[static_cast<std::size_t>(frameAtBeat(8))] < -0.58f,
            "slot pulses follow the ramp and the switched source enters on the Legato phase");
    require(session.problems().empty(), "prepare the persisted media under a ramp without slot problems");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the native slot callback performs no allocation or file I/O");
    SQLite::Statement stored(db, "SELECT count(*) FROM audio_clips WHERE transpose_semis=? AND clip_id IN (101,102)");
    stored.bind(1, storedTranspose);
    require(stored.executeStep() && stored.getColumn(0).getInt()==2,
        "Re-Pitch leaves the saved transpose values intact");
    return pcm;
}

void enableTempoScene(Store& store) {
    store.db().exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
        "UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20");
}

void checkTempoScene(Store& store, Session& session, const Playback& playback) {
    require(playback.sceneCount == 2 && playback.scenes[1].scene == 20 &&
        playback.scenes[1].sample == tempoSceneFrame && playback.scenes[1].bpm == 140,
        "the 140 BPM scene performs once at frame 96000 on the actual launch lane");
    require(session.beginRender().bpmAtTick(4 * quarter) == 140,
        "the rendered clock applies the scene tempo at the bar");
    require(store.db().execAndGet("SELECT bpm FROM tempo_map WHERE pos_ticks=0").getDouble() == 120,
        "scene tempo leaves the saved 120 BPM project tempo intact");
    require(session.problems().empty(), "the new scene bank reports no playback problem");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
        "the tempo scene callback performs no allocation or file I/O");
}

std::int64_t checkTempoPulses(std::span<const float> pcm, std::span<const float> expectedLevels,
                             float levelTolerance, const char* name) {
    std::int64_t worst = 0;
    for (std::size_t beat = 0; beat < expectedLevels.size(); ++beat) {
        const auto expected = frameAfterTempoScene(static_cast<int>(beat));
        const auto from = beat == 0 ? expected : expected - 256;
        const auto peak = std::min_element(pcm.begin() + from, pcm.begin() + expected + 257);
        const auto error = std::abs((peak - pcm.begin()) - expected);
        worst = std::max(worst, error);
        std::printf("%s pulse %zu: level %.6f, error %lld samples\n", name, beat, *peak, static_cast<long long>(error));
        require(std::abs(*peak - expectedLevels[beat]) <= levelTolerance,
            "each scene pulse is audible at the expected clip phase and level");
    }
    return worst;
}

void preparedTempoScene(bool paged) {
    test::TempDirectory folder{"session_scene_warp", "prepared"};
    auto store = sceneProject(folder.path());
    enableTempoScene(*store);
    addClip(*store, folder.path(), 101, 10, 3, false);
    addClip(*store, folder.path(), 102, 20, 4, true);
    // This unwarped slot keeps the scene on the prepared-bank path even when
    // the replacement's Re-Pitch media would be eligible for native Warp.
    store->db().exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=101;"
        "UPDATE clip_launch SET legato=0 WHERE clip_id=102");
    // The transposed Complex variant exceeds the streaming pitch range and
    // exercises the prepared paging fallback through the same tempo scene.
    if (paged) store->db().exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=102;"
        "UPDATE audio_clips SET warp_mode='complex',transpose_semis=12.25 WHERE clip_id=102");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(), "initial tempo bank is prepared");
    if (paged) require(session.graph().currentGraph()->latencySamples() == 0,
        "out-of-domain R3 slot keeps the prepared paging path");
    const auto last = frameAfterTempoScene(paged ? 1 : 3) + 1024;
    std::vector<float> pcm(static_cast<std::size_t>(last));
    Playback playback{session, pcm};
    // Pace the paged variant like every other paged fixture here: unpaced,
    // the loop renders far faster than real time and outruns the page
    // worker, which a slow (Windows Debug) build hears as a missing pulse.
    playback.paged = paged;
    scene(*store, session, 10);
    playback.through(blockFrames);
    scene(*store, session, 20);
    playback.through(last);
    checkTempoScene(*store, session, playback);
    require(playback.count == 2 && playback.edges[0].sample == 0 &&
        playback.edges[1].sample == tempoSceneFrame && playback.edges[1].newClip == 102 &&
        playback.edges[1].sourceTick == 0, "the addressed slot starts from source zero at the exact tempo bar");
    constexpr std::array<float,2> complexPeaks{-.09f, -.543f};
    constexpr std::array<float,4> resampledPeaks{-.5f, -.6f, -.7f, -.8f};
    const auto error = paged ? checkTempoPulses(pcm, complexPeaks, 0.08f, "Paged Complex")
        : checkTempoPulses(pcm, resampledPeaks, 0.03f, "RAM Re-Pitch");
    require(error <= (paged ? 192 : 2), "prepared slot audio follows the performed 140 BPM playback grid");
}

LaunchTrackStatus trackState(const Session& session) {
    std::array<LaunchTrackStatus,4> tracks{};
    LaunchStatusHeader header;
    require(session.readLaunchStatus(tracks, header) && header.trackCount == 1 && tracks[0].track == 1,
        "read the actual slot track's published launch state");
    return tracks[0];
}

void continuingTempoScene(bool legato, bool paged = false, bool changeAuthoredGain = false) {
    test::TempDirectory folder{"session_scene_warp", legato ? "legato" : "retained"};
    auto store = sceneProject(folder.path());
    enableTempoScene(*store);
    addClip(*store, folder.path(), 101, 10, 3, true);
    if (legato) addClip(*store, folder.path(), 102, 20, 4, true);
    else store->db().exec("INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(1,20,0)");
    if (paged) store->db().exec("UPDATE clip_launch SET ram_mode=0");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(), "prepare the native Warp slot");
    const auto last = frameAfterTempoScene(3) + 1024;
    std::vector<float> pcm(static_cast<std::size_t>(last));
    Playback playback{session, pcm};
    playback.paged = paged;
    scene(*store, session, 10);
    playback.through(blockFrames);
    const auto before = trackState(session);
    require(before.clip == 101 && before.run != 0, "the first scene starts the initial native Warp run");
    const LaunchClipGainEdit liveGain{1, 101, session.launchIncarnation(), before.run,
                                      0.5f, ClipUpdateRate::None};
    require(session.postLaunchClipGainEdit(liveGain), "post half gain to the initial run");
    playback.through(rate / 2 + 1);
    require(std::abs(pcm[rate / 2] + 0.30f) < 0.01f, "half gain is audible before the tempo scene is queued");
    if (changeAuthoredGain) {
        sceneWithGain(*store,session,20,101,20.0 * std::log10(0.5));
    } else {
        scene(*store, session, 20);
    }
    playback.through(last);
    require(std::abs(pcm[rate] + 0.35f) < 0.01f,
        changeAuthoredGain ? "the changed authored baseline replaces the old live multiplier" :
        "the continuing run keeps live gain between graph adoption and the scene bar");
    checkTempoScene(*store, session, playback);
    const auto after = trackState(session);
    if (legato) {
        require(playback.count == 2 && playback.edges[1].sample == tempoSceneFrame &&
            std::abs(playback.edges[1].sourceTick - quarter) <= ticksPerFrame &&
            after.clip == 102 && after.run != before.run,
            "the tempo scene starts the replacement run at the inherited one-beat phase");
    } else {
        require(playback.count == 1 && after.clip == 101 && after.run == before.run,
            "a tempo scene with an empty No Stop cell preserves the same running clip and run identity");
    }
    constexpr std::array<float,4> retainedPeaks{-.30f, -.35f, -.25f, -.30f};
    constexpr std::array<float,4> legatoPeaks{-.6f, -.7f, -.8f, -.5f};
    const auto error = checkTempoPulses(pcm, legato ? legatoPeaks : retainedPeaks, legato ? 0.08f : 0.04f,
        legato ? "Legato tempo scene" : "Retained tempo scene");
    require(error <= 2 && pcm[static_cast<std::size_t>(tempoSceneFrame)] < (legato ? -0.58f : -0.28f),
        "the new tempo follows the inherited phase and the current run's gain at the bar and loop wrap");
}

enum class MixedScene { Retain, Legato, KeepFixed, ColdWarp, ChangeNativeGain };

void mixedTempoScene(MixedScene mode) {
    const bool legato = mode == MixedScene::Legato;
    const bool paged = legato || mode == MixedScene::ColdWarp;
    test::TempDirectory folder{"session_scene_warp", legato ? "mixed-legato" : "mixed-retained"};
    auto store = sceneProject(folder.path());
    enableTempoScene(*store);
    store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Fixed',1)");
    addClip(*store, folder.path(), 101, 10, 3, true, 0, 1, legato ? 16000 : rate / 2);
    addClip(*store, folder.path(), 201, 10, 3, false, rate / 8, 2);
    if (legato) {
        addClip(*store, folder.path(), 102, 20, 4, true, 0, 1, 16000);
        addClip(*store, folder.path(), 202, 20, 4, false, rate / 8, 2);
    } else {
        store->db().exec("INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(1,20,0),(2,20,1)");
    }
    store->db().exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id>=200");
    if (paged) store->db().exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id<200");
    if (mode == MixedScene::KeepFixed)
        store->db().exec("UPDATE clip_slots SET has_stop=0 WHERE track_id=2 AND scene_id=20");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(), "prepare a mixed native and fixed Session bank");
    const auto last = frameAfterTempoScene(3) + 1024;
    std::vector<float> pcm(static_cast<std::size_t>(last));
    Playback playback{session, pcm};
    playback.paged = paged;
    scene(*store, session, 10);
    playback.through(blockFrames);
    std::array<LaunchTrackStatus,4> before{};
    LaunchStatusHeader status;
    require(session.readLaunchStatus(before,status) && status.trackCount == 2 &&
        before[0].clip == 101 && before[1].clip == 201, "start both tracks of the mixed Session bank");
    if (mode == MixedScene::Retain || mode == MixedScene::ChangeNativeGain) {
        const LaunchClipGainEdit gain{1,101,session.launchIncarnation(),before[0].run,0.5f,ClipUpdateRate::None};
        require(session.postLaunchClipGainEdit(gain), "apply live gain to the retained native slot");
        playback.through(rate / 2 + 1);
        require(std::abs(pcm[rate / 2] + 0.30f) < 0.01f, "hear the initial live gain before queuing the mixed scene");
    }
    if (mode == MixedScene::KeepFixed || mode == MixedScene::ColdWarp || mode == MixedScene::ChangeNativeGain) {
        if (mode == MixedScene::ChangeNativeGain) sceneWithGain(*store,session,20,101,20.0 * std::log10(0.5));
        else require(!session.prepareSceneLaunch(*store,20,4 * quarter), "refuse an incompatible continuation");
        const auto expected = mode == MixedScene::KeepFixed ? "Stop or non-legato" :
            mode == MixedScene::ColdWarp ? "Session clips#101" : "unchanged Warp source audio and clip gain";
        require(session.error().find(expected) != std::string::npos, "name the unsupported continuation");
        playback.through(tempoSceneFrame + blockFrames);
        require(playback.sceneCount == 1 && session.beginRender().bpmAtTick(4 * quarter) == 120,
            "leave the previous bank and clock running after a refused scene");
        if (mode == MixedScene::ChangeNativeGain)
            require(std::abs(pcm[tempoSceneFrame] + 0.30f) < 0.01f, "keep the old source gain after rejecting No Stop");
        return;
    }
    if (mode == MixedScene::Retain) sceneWithGain(*store,session,20,201,-6.0);
    else scene(*store, session, 20);
    playback.through(last);
    checkTempoScene(*store, session, playback);
    require(pcm[rate / 8] > 0.54f, "the fixed source plays before the tempo scene");
    const auto fixedAfter = pcm[static_cast<std::size_t>(tempoSceneFrame + rate / 8)];
    require(legato ? fixedAfter > 0.54f : fixedAfter == 0, "the fixed track restarts or stops on the scene bar");
    std::array<LaunchTrackStatus,4> after{};
    require(session.readLaunchStatus(after,status) && status.trackCount == 2, "read both tracks after the scene");
    if (legato) {
        require(after[0].clip == 102 && after[0].run != before[0].run && after[1].clip == 202,
            "the native Legato cue and fixed restart launch new runs");
        const auto edges = std::span(playback.edges).first(playback.count);
        require(std::ranges::any_of(edges, [](const auto& edge) {
            return edge.track == 1 && edge.newClip == 102 && edge.sample == tempoSceneFrame &&
                std::abs(edge.sourceTick - quarter) <= ticksPerFrame;
        }), "native Legato inherits the old source phase at the bar");
    } else {
        require(after[0].clip == 101 && after[0].run == before[0].run && after[1].clip == 0,
            "the fixed track stops while No Stop retains the native run");
    }
    constexpr std::array<float,4> retainedPeaks{-.30f, -.35f, -.25f, -.30f};
    constexpr std::array<float,4> legatoPeaks{-.6f, -.7f, -.8f, -.5f};
    const auto error = checkTempoPulses(pcm, legato ? legatoPeaks : retainedPeaks, 0.08f,
        legato ? "Mixed Legato" : "Mixed retained");
    require(error <= 2, "the native track keeps its phase after the mixed scene");
}

void absoluteWarpFallback() {
    test::TempDirectory folder{"session_scene_warp", "absolute-fallback"};
    auto store = sceneProject(folder.path());
    enableTempoScene(*store);
    addClip(*store, folder.path(), 101, 20, 3, true);
    store->db().exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,"
        "length_ns=250000000,loop_enabled=0,loop_len_ticks=NULL WHERE id=101");
    const auto model = rows::readModel(*store);
    const auto source = readClipProject(*store,model,true);
    TempoMap clock;
    clock.events = {{0,120,0},{4 * quarter,140,0}};
    std::vector<std::string> problems;
    // Enough PCM for 250 ms of prepared stereo, below the full native source.
    const auto bank = prepareStoredLaunchProject(*source,clock,rate,2,blockFrames,1,problems,128000,140.0);
    require(bank && problems.empty(), "prepare an absolute-time Warp slot on the fallback bank");
    const auto* clip = bank->clip(101);
    const auto slots = bank->view().slots;
    require(clip && !clip->followsTempo() && slots.size() == 1 && clip->frames() == rate / 4 &&
        clip->frameForTick(slots[0].endTick,bank->bpm()) == rate / 4,
        "the fixed bank preserves all 250 ms of the absolute-time slot");
}

void pinUnwarpedOneShot(Store& store, std::int64_t startNs, std::int64_t durationNs) {
    auto& db = store.db();
    db.exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=101");
    SQLite::Statement clip(db,"UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,"
                              "length_ns=?,loop_enabled=0,loop_len_ticks=NULL WHERE id=101");
    clip.bind(1,durationNs);
    clip.exec();
    SQLite::Statement pins(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(101,?,?)");
    pins.bind(1,startNs);
    pins.bind(2,startNs + durationNs);
    pins.exec();
}

enum class PhysicalTempoChange { None, Early, Late, ChangedGain };

std::vector<float> renderPhysicalOneShot(Store& store, bool ram, std::int64_t span, PhysicalTempoChange change) {
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(), "the pinned one-shot opens without source errors");

    std::vector<float> pcm(static_cast<std::size_t>(span + blockFrames));
    Playback playback{session, pcm};
    playback.paged = !ram;
    scene(store,session,10);
    const auto cut = change == PhysicalTempoChange::Early ? 12000 : span - 9000;
    const auto cutTick = cut * quarter / (rate / 2);
    playback.through(cut - 100);
    const auto status = [&] {
        std::array<LaunchTrackStatus,1> tracks{};
        LaunchStatusHeader header;
        require(session.readLaunchStatus(tracks,header) && header.trackCount == 1 &&
                tracks.front().clip == 101 && tracks.front().run > 0,
                "the persisted unwarped slot owns an active driver run");
        return tracks.front();
    };
    const auto before = status();
    const LaunchClipRegionEdit region{1,101,session.launchIncarnation(),before.run,
        {quarter / 8,2 * quarter,{}},ClipUpdateRate::None};
    if (!ram) {
        require(!session.postLaunchClipRegionEdit(region), "paged regions still reject direct live edits");
        const LaunchClipGainEdit gain{1,101,session.launchIncarnation(),before.run,0.5f,ClipUpdateRate::None};
        require(session.postLaunchClipGainEdit(gain), "post a live gain to the paged one-shot");
    }

    const auto changedGain = change == PhysicalTempoChange::ChangedGain;
    if (changedGain) store.db().exec("UPDATE clips SET gain_db=-6 WHERE id=101");
    if (change != PhysicalTempoChange::None) {
        const bool accepted = session.setExternalTempoAt(store,140,cutTick);
        if (changedGain) {
            require(!accepted && session.error().find("needs the active unwarped page bank") != std::string::npos,
                    "a changed stored gain cannot reuse or replace the active long page bank");
        } else {
            require(accepted, "ordinary performed tempo admits the pinned one-shot");
        }
    }
    playback.through(cut + 1);
    const auto after = status();
    require(after.run == before.run && after.remainingSamples == span - cut - 1,
            "the running slot and its physical remaining duration survive the tempo candidate");
    if (!ram) require(!session.postLaunchClipRegionEdit(region), "retiming preserves the paged region edit rule");
    const bool retimed = change != PhysicalTempoChange::None && !changedGain;
    require(session.beginRender().bpmAtTick(cutTick) == (retimed ? 140 : 120),
            "the driver selects the admitted clock with its source bank");
    if (!ram && retimed)
        require(session.refresh(store), "refresh the identical project after audible tempo adoption");

    playback.through(span + blockFrames);
    require(playback.count == 2 && playback.edges[0].newClip == 101 && playback.edges[0].sample == 0 &&
            playback.edges[1].newClip == 0 && playback.edges[1].sample == span,
            "the one-shot stops at its physical end sample");
    for (auto first = std::int64_t{3000}; first < span; first += 12000) {
        const auto expected = !ram && first >= cut ? .275f : .55f;
        require(std::abs(pcm[static_cast<std::size_t>(first)] - expected) < 1e-6f,
                "the absolute source pin keeps attack phase and the live gain");
    }
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "unwarped one-shot playback performs no callback allocation or file I/O");
    return pcm;
}

void supersededUnwarpedBank(Store& store, std::int64_t span) {
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    session.transport().play();
    constexpr auto onset = 3000;
    const auto target = span - 9000;
    const auto publish = target - 100;
    const auto tick = target * quarter / (rate / 2);
    std::vector<float> pcm(static_cast<std::size_t>(span));
    Playback playback{session,pcm};
    playback.paged = true;
    playback.through(publish);
    require(playback.count == 0, "the owner observes the long paged bank idle");
    store.db().exec("UPDATE clips SET gain_db=-6 WHERE id=101");
    const bool published = session.setExternalTempoAt(store,140,tick,[&] {
        scene(store,session,10);
        playback.through(publish + 1);
        require(playback.count == 1 && playback.edges[0].sample == publish,
                "the old driver starts the slot after the owner checked it");
        return true;
    });
    require(published && session.refresh(store), "a compatible refresh supersedes the new clock publication");
    playback.through(publish + onset + 1);
    require(session.beginRender().bpmAtTick(tick) == 120 &&
            std::abs(pcm[static_cast<std::size_t>(publish + onset)] - .55f) < 1e-6f,
            "the superseding publication still holds the audible bank and its clock");
    session.transport().play(false);
    require(session.beginRender().bpmAtTick(tick) == 140, "the driver admits the held clock after stop");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "holding the actual page bank adds no callback allocation or file reads");
}

void physicalOneShotsFollowExternalTempo() {
    for (const bool ram : {true,false}) {
        test::TempDirectory folder{"session_unwarped_one_shot", ram ? "ram" : "paged"};
        auto store = sceneProject(folder.path());
        // The long paged case cannot fit the bounded whole-window admission.
        // Loop and Legato still need their own admission.
        const auto seconds = ram ? 1 : 4;
        const auto pinNs = ram ? std::int64_t{50000000} : std::int64_t{50031250}; // paged: 2401.5 samples
        const int trimFrame = ram ? 2400 : 2402;
        addClip(*store,folder.path(),101,10,4 * seconds + 1,false,trimFrame + 3000,1,12000);
        auto& db = store->db();
        db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
                "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
        pinUnwarpedOneShot(*store,pinNs,static_cast<std::int64_t>(seconds) * 1000000000);
        db.exec(ram ? "UPDATE clip_launch SET ram_mode=1 WHERE clip_id=101"
                    : "UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");
        const auto span = static_cast<std::int64_t>(seconds) * rate;
        const auto reference = renderPhysicalOneShot(*store,ram,span,PhysicalTempoChange::None);
        if (ram)
            require(renderPhysicalOneShot(*store,ram,span,PhysicalTempoChange::Early) == reference,
                    "early external tempo preserves all resident one-shot PCM");
        require(renderPhysicalOneShot(*store,ram,span,PhysicalTempoChange::Late) == reference,
                "late external tempo preserves all PCM and the natural stop");
        if (!ram) {
            supersededUnwarpedBank(*store,span);
            store->db().exec("UPDATE clips SET gain_db=0 WHERE id=101");
            require(renderPhysicalOneShot(*store,ram,span,PhysicalTempoChange::ChangedGain) == reference,
                    "a source mismatch keeps the already audible long page bank");
        }
        std::printf("Physical unwarped %s: %lld exact frames through ordinary tempo updates\n",
                    ram ? "RAM" : "paged",static_cast<long long>(span));
    }
}

void unpinnedAbsoluteOneShotFollowsItsSource() {
    enum class Clock { Steady, AuthoredRamp, External };
    constexpr auto span = 2 * rate;
    std::vector<float> source(span);
    for (std::size_t frame = 0; frame < source.size(); ++frame)
        source[frame] = (static_cast<float>(frame % 97) - 48.f) * .005f;
    source[3000] = .55f;
    source[87000] = -.65f;
    bool matched = true;

    for (const bool ram : {true,false}) {
        for (const auto clock : {Clock::Steady,Clock::AuthoredRamp,Clock::External}) {
            test::TempDirectory folder{"unpinned_flatten_slot",ram ? "ram" : "paged"};
            auto store = sceneProject(folder.path());
            const auto file = folder.path() / "flatten.wav";
            {
                audio::WavWriter writer(file,rate,1,audio::WavFormat::Float32);
                writer.write(source.data(),span);
                writer.close();
            }
            const auto hash = media::blake3File(file);
            require(static_cast<bool>(hash),"hash the flattened source");
            {
                auto& db = store->db();
                if (clock == Clock::AuthoredRamp) {
                    SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(?,140,0)");
                    tempo.bind(1,2*quarter);
                    tempo.exec();
                } else {
                    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
                }
                SQLite::Statement mediaRow(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                    " VALUES(101,?,'flatten.wav','wav',48000,1,?)");
                mediaRow.bind(1,hash.hex);
                mediaRow.bind(2,span);
                mediaRow.exec();

                // Same absolute clip and full source attachment as Flatten.
                edit::RowEdits placement(db);
                placement.set("clips",101,edit::defaultRow(db,"clips",{{"id",101},{"track_id",1},{"kind","audio"},
                    {"time_base",1},{"pos_ns",0},{"length_ns",2000000000}}));
                placement.set("audio_clips",101,edit::defaultRow(db,"audio_clips",{{"clip_id",101},{"media_id",101},
                    {"src_start_frames",0},{"src_len_frames",span},{"warp_enabled",0}}));
                std::array<OpRequest,3> operations;
                operations[0].opType = "clip.duplicate";
                operations[0].payload = {{"id",101},{"changes",placement.changes()}};
                operations[1].opType = "session.setSlotClip";
                operations[1].payload = {{"track",1},{"scene",10},{"clip",101}};
                operations[2].opType = "session.setLaunchSettings";
                operations[2].payload = {{"clip",101},{"ram",ram},{"fade",false}};
                require(OpJournal(*store).commit(operations).ok,"move the flattened clip into a stored Session slot");
            }
            store.reset();
            StoreError openError{};
            store = Store::open(folder.path() / "song.adi",openError);
            require(static_cast<bool>(store),"reopen the saved absolute unpinned clip");
            const auto hasPins = [&] {
                return store->db().execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=101").getInt() != 0;
            };
            require(!hasPins(),"the producer and slot assignment leave both source pins absent");

            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
            std::vector<float> pcm(span+blockFrames);
            Playback playback{session,pcm};
            playback.paged = !ram;
            scene(*store,session,10);
            constexpr auto cut = span - 9000;
            constexpr auto cutTick = cut * quarter / (rate / 2);
            playback.through(cut-100);
            if (clock == Clock::External)
                require(session.setExternalTempoAt(*store,140,cutTick),"perform a late 120 to 140 boundary");
            playback.through(cut+1);
            const auto observed = session.beginRender().bpmAtTick(cutTick);
            playback.through(span+blockFrames);

            const auto stop = playback.count == 2 && playback.edges[1].newClip == 0 ? playback.edges[1].sample : -1;
            const bool exact = std::equal(source.begin(),source.end(),pcm.begin()) &&
                std::all_of(pcm.begin()+span,pcm.end(),[](float sample) { return sample == 0; });
            const auto label = clock == Clock::Steady ? "straight" : clock == Clock::AuthoredRamp ? "authored ramp" : "external";
            std::printf("Unpinned absolute %s %s: BPM %.0f, early/late %.3f/%.3f, Stop %lld, exact PCM %d\n",
                ram ? "RAM" : "paged",label,observed,static_cast<double>(pcm[3000]),static_cast<double>(pcm[87000]),
                static_cast<long long>(stop),exact);
            for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
            matched &= exact && observed == (clock == Clock::Steady ? 120 : 140) && stop == span &&
                playback.edges[0].newClip == 101 && playback.edges[0].sample == 0 && session.problems().empty() && !hasPins();
        }
    }
    require(matched,"a saved unpinned absolute slot reads the original PCM to its physical End on all clocks");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "an inferred absolute source window adds no callback allocation or file I/O");
}

void musicalPlacementPhysicalPins(bool ram) {
    constexpr auto start = 1200, end = 4 * rate, span = end - start;
    test::TempDirectory folder{"musical_placement_physical_pins", ram ? "ram" : "paged"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    addClip(*store,folder.path(),101,10,8,false,2400);
    db.exec("DELETE FROM clip_slots WHERE clip_id=101;"
            "UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL WHERE id=101");
    {
        SQLite::Statement trim(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=length_ticks-? WHERE id=101");
        trim.bind(1,quarter / 20);
        trim.bind(2,quarter / 20);
        trim.exec();
    }
    clip_edit::WarpOptions off;
    off.enabled = false;
    const auto edit = clip_edit::prepareSetWarp(*store,101,off,rate);
    if (!edit.ok) throw std::runtime_error(edit.error);
    require(clip_edit::commitPrepared(*store,edit).ok,"turn Warp off through the normal captured edit");
    OpRequest assign;
    assign.opType = "session.setSlotClip";
    assign.payload = {{"track",1},{"scene",10},{"clip",101}};
    require(OpJournal(*store).commit(assign).ok,"assign the musical clip with physical pins to its slot");
    if (!ram) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");
    require(db.execAndGet("SELECT count(*) FROM clips JOIN clip_playback_details ON clips.id=clip_id "
                         "WHERE id=101 AND time_base=0 AND content_offset_ns=25000000 "
                         "AND source_end_ns=4000000000").getInt() == 1,
            "Warp Off leaves musical placement and saves both physical pins");
    store.reset();
    StoreError error{};
    store = Store::open(folder.path() / "song.adi",error);
    require(static_cast<bool>(store),"reopen the saved musical slot with physical pins");

    const auto render = [&](bool performed) {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        require(session.problems().empty(),"physical pins on a musical slot keep the source admitted");
        std::vector<float> pcm(span + blockFrames);
        Playback playback{session,pcm};
        playback.paged = !ram;
        scene(*store,session,10);
        playback.through(6000);
        if (performed)
            require(session.setExternalTempoAt(*store,140,quarter / 2),"perform 140 BPM on the active musical slot");
        playback.through(static_cast<std::int64_t>(pcm.size()));
        require(playback.count == 2 && playback.edges[0].newClip == 101 && playback.edges[0].sample == 0 &&
                playback.edges[1].newClip == 0 && playback.edges[1].sample == span,
                "musically placed Warp Off slot stops at the physical End");
        if (performed)
            require(session.beginRender().bpmAtTick(quarter / 2) == 140,"the external clock adopts during the pinned run");
        return pcm;
    };
    const auto steady = render(false);
    audio::WavReader file(folder.path() / "101.wav");
    std::vector<float> raw(end);
    require(file.read(raw.data(),end) == raw.size(),"read the original PCM for physical Start comparison");
    require(std::equal(raw.begin() + start,raw.end(),steady.begin()) &&
            std::all_of(steady.begin() + span,steady.end(),[](float value) { return value == 0; }),
            "play every raw sample between the saved physical pins exactly once");
    require(render(true) == steady,"performed tempo leaves the musically placed pinned PCM exact");
    store->db().exec("UPDATE tempo_map SET curve=1 WHERE pos_ticks=0");
    SQLite::Statement ramp(store->db(),"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,140)");
    ramp.bind(1,4 * quarter);
    ramp.exec();
    require(render(false) == steady,"authored tempo ramp leaves the musically placed pinned PCM exact");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "musical placement with physical pins does not allocate or read files in the callback");
    std::printf("Musical placement pins %s: exact %d samples from %d to %d through saved and performed tempo\n",
                ram ? "RAM" : "paged",span,start,end);
}

void steadyLegacyOneShotAperture(bool explicitEnd = false) {
    const auto render = [explicitEnd](bool halfQuarter, bool ram, bool fade, bool earlyStop) {
        test::TempDirectory folder{"legacy_fade_aperture",halfQuarter ? "half-quarter" : "quarter"};
        auto store = sceneProject(folder.path());
        const std::int64_t launch = halfQuarter ? 10286 : 20571;
        const std::int64_t natural = halfQuarter ? 20571 : 41143;
        const auto played = natural - launch;
        const auto aperture = halfQuarter ? 10286 : 20571;
        const auto stop = earlyStop ? natural - 32 : natural;
        constexpr auto sourceFrames = 2 * rate;
        addClip(*store,folder.path(),101,10,1,false,static_cast<int>(played-1),1,sourceFrames);
        const auto marker = halfQuarter ? quarter / 2 : quarter;
        {
            auto& db = store->db();
            db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,140);"
                    "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0');"
                    "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=101");
            SQLite::Statement clip(db,"UPDATE clips SET length_ticks=?,loop_enabled=0,loop_len_ticks=NULL WHERE id=101");
            clip.bind(1,explicitEnd ? marker + 2*quarter : marker);
            clip.exec();
            if (explicitEnd) {
                SQLite::Statement save(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(101,?)");
                save.bind(1,marker);
                save.exec();
            }
            SQLite::Statement launchSettings(db,"UPDATE clip_launch SET launch_quant=?,ram_mode=?,clip_fade=? WHERE clip_id=101");
            launchSettings.bind(1,1 + static_cast<int>(halfQuarter ? LaunchQuantization::Eighth : LaunchQuantization::Quarter));
            launchSettings.bind(2,ram ? 1 : 0);
            launchSettings.bind(3,fade ? 1 : 0);
            launchSettings.exec();
        }
        if (explicitEnd) {
            store.reset();
            StoreError error{};
            store = Store::open(folder.path()/"song.adi",error);
            require(static_cast<bool>(store),"reopen the saved steady legacy End marker");
            require(store->db().execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64() == marker &&
                    store->db().execAndGet("SELECT length_ticks FROM clips WHERE id=101").getInt64() == marker+2*quarter,
                    "the saved End is distinct from the longer placement length");
        }
        require(store->db().execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=101").getInt() == 0,
                "the legacy slot retains tick markers without physical pins");

        audio::WavReader reader(folder.path()/"101.wav");
        std::vector<float> source(sourceFrames);
        require(reader.read(source.data(),sourceFrames) == source.size(),"read the original unwarped PCM");
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        std::vector<float> pcm(static_cast<std::size_t>(natural+blockFrames));
        Playback playback{session,pcm};
        playback.paged = !ram;
        session.transport().play();
        playback.through(4096);
        OpRequest press;
        press.opType = "session.launchClip";
        press.payload = {{"track",1},{"scene",10},{"clip",101},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(press).ok,"queue the persisted clip on its explicit grid");
        if (earlyStop) {
            playback.through(stop);
            OpRequest halt;
            halt.opType = "session.stopTrack";
            halt.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
            require(OpJournal(*store).commit(halt).ok,"stop the outgoing clip before the projected aperture");
        }
        playback.through(static_cast<std::int64_t>(pcm.size()));
        const auto fadeFrames = launchFadeFrames(rate);
        auto exact = true;
        for (std::int64_t frame = 0; frame < static_cast<std::int64_t>(pcm.size()); ++frame) {
            auto expected = 0.f;
            if (frame >= launch && frame < stop) {
                const auto phase = frame-launch;
                if (phase < aperture) expected = source[static_cast<std::size_t>(phase)];
                if (fade && phase < fadeFrames)
                    expected *= static_cast<float>(clipFadeShape(static_cast<double>(phase)/static_cast<double>(fadeFrames),4));
            } else if (fade && frame >= stop && frame-stop < fadeFrames) {
                const auto phase = std::min<std::int64_t>(frame-launch,aperture-1);
                const auto shape = clipFadeShape(static_cast<double>(frame-stop)/static_cast<double>(fadeFrames),4);
                expected = static_cast<float>(source[static_cast<std::size_t>(phase)] * (1.0-shape));
            }
            exact &= pcm[static_cast<std::size_t>(frame)] == expected;
        }
        const auto observed = playback.count == 2 ? playback.edges[1].sample : -1;
        std::printf("Steady 140 legacy aperture %s %s saved End %d Fade %d early Stop %d: %lld frames, Stop %lld/%lld, exact PCM %d\n",
            halfQuarter ? "eighth" : "quarter",ram ? "RAM" : "paged",explicitEnd,fade,earlyStop,static_cast<long long>(played),
            static_cast<long long>(observed),static_cast<long long>(stop),exact);
        require(playback.count == 2 && playback.edges[0].newClip == 101 && playback.edges[0].sample == launch &&
                playback.edges[1].newClip == 0 && observed == stop && exact && session.problems().empty(),
                "the projected sample aperture determines raw playback and the outgoing Fade's final sample");
    };
    for (const auto halfQuarter : {false,true}) {
        render(halfQuarter,false,false,false);
        for (const auto ram : {false,true}) {
            render(halfQuarter,ram,true,false);
            render(halfQuarter,ram,true,true);
        }
    }
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "steady musical apertures and their fades perform no callback allocation or file I/O");
}

void fadedLegacyRawSceneAtFirstAdoption(bool trimmed = false) {
    test::TempDirectory folder{"legacy_fade_aperture","first-adoption"};
    auto store = sceneProject(folder.path());
    enableTempoScene(*store);
    constexpr auto cut = tempoSceneFrame;
    const auto oldStart = trimmed ? 36000 : 0;
    const auto newStart = trimmed ? 30857 : 0;
    const auto outgoingEnd = oldStart + cut + 32;
    constexpr auto incomingStop = cut + 20571;
    constexpr auto sourceFrames = 3 * rate;
    addClip(*store,folder.path(),101,10,1,false,static_cast<int>(outgoingEnd-1),1,sourceFrames);
    addClip(*store,folder.path(),102,20,1,false,newStart+3000,1,sourceFrames);
    auto& db = store->db();
    db.exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL;"
            "UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL;"
            "UPDATE clip_launch SET clip_fade=1,ram_mode=0 WHERE clip_id=101;");
    if (trimmed) {
        SQLite::Statement start(db,"UPDATE clips SET content_offset_ticks=?");
        start.bind(1,3*quarter/2);
        start.exec();
        db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=102");
    }
    SQLite::Statement length(db,"UPDATE clips SET length_ticks=? WHERE id=?");
    length.bind(1,4 * quarter + 32 * quarter / (rate / 2));
    length.bind(2,101);
    length.exec();
    length.reset();
    length.bind(1,quarter);
    length.bind(2,102);
    length.exec();
    require(db.execAndGet("SELECT count(*) FROM clip_playback_details").getInt() == 0,
            "both raw clips use legacy musical markers");
    std::vector<float> outgoing(sourceFrames), incoming(sourceFrames);
    audio::WavReader outgoingFile(folder.path()/"101.wav"), incomingFile(folder.path()/"102.wav");
    require(outgoingFile.read(outgoing.data(),sourceFrames) == outgoing.size() &&
            incomingFile.read(incoming.data(),sourceFrames) == incoming.size(),"read both original raw sources");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error("load paired scene fixture: " + session.error());
    require(session.problems().empty(),"prepare the original steady paged raw scene");
    std::vector<float> pcm(static_cast<std::size_t>(incomingStop+blockFrames));
    Playback playback{session,pcm};
    playback.paged = true;
    scene(*store,session,10);
    playback.through(cut-blockFrames);
    const auto swaps = session.graph().stats().swaps;
    // Give the owner one driver's buffer of lead, while the driver already
    // holds the old graph. The first new acquisition is at the scene edge.
    std::array<float,blockFrames> left{},right{};
    std::atomic<bool> captured{false}, published{false};
    bool oldClock = false, rendered = false;
    std::jthread driver([&](std::stop_token stop) {
        auto before = session.beginRender();
        oldClock = before.bpmAtTick(4*quarter) == 120;
        captured.store(true,std::memory_order_release);
        while (!published.load(std::memory_order_acquire) && !stop.stop_requested()) std::this_thread::yield();
        if (stop.stop_requested()) return;
        float* channels[]{left.data(),right.data()};
        AudioIo io{channels,nullptr,2,0,blockFrames,cut-blockFrames};
        rendered = before.process(io);
    });
    while (!captured.load(std::memory_order_acquire)) std::this_thread::yield();
    const auto accepted = session.prepareSceneLaunch(*store,20,4*quarter);
    published.store(true,std::memory_order_release);
    driver.join();
    if (!accepted) throw std::runtime_error("prepare paired scene with a full buffer of lead: " + session.error());
    require(oldClock && rendered,"complete the previous callback using its captured steady clock");
    std::copy(left.begin(),left.end(),pcm.begin() + cut-blockFrames);
    playback.first = cut;
    require(session.graph().stats().swaps == swaps && trackState(session).clip == 101,
            "the old run is active at the exact sample where the new graph can first adopt");
    playback.through(cut+blockFrames);
    const auto adopted = session.graph().stats().swaps;
    playback.through(static_cast<std::int64_t>(pcm.size()));
    const auto duration = launchFadeFrames(rate);
    auto exact = true;
    for (std::int64_t at = 0; at < static_cast<std::int64_t>(pcm.size()); ++at) {
        auto expected = 0.f;
        if (at < cut) {
            expected = outgoing[static_cast<std::size_t>(oldStart+at)];
            if (at < duration) expected *= static_cast<float>(clipFadeShape(static_cast<double>(at)/static_cast<double>(duration),4));
        } else {
            if (at < incomingStop) expected = incoming[static_cast<std::size_t>(newStart+at-cut)];
            if (at-cut < duration) {
                const auto frame = std::min(oldStart+at,outgoingEnd-1);
                const auto shape = clipFadeShape(static_cast<double>(at-cut)/static_cast<double>(duration),4);
                expected += static_cast<float>(outgoing[static_cast<std::size_t>(frame)]*(1.0-shape));
            }
        }
        exact &= pcm[static_cast<std::size_t>(at)] == expected;
    }
    std::printf("Paired legacy Fade first adoption, trimmed %d: swaps %llu -> %llu, old aperture %lld, tail %.6f/%.6f, target %.6f, exact %d\n",
        trimmed,static_cast<unsigned long long>(swaps),static_cast<unsigned long long>(adopted),static_cast<long long>(outgoingEnd),
        static_cast<double>(pcm[cut]),static_cast<double>(pcm[cut+32]),static_cast<double>(pcm[cut+3000]),exact);
    checkTempoScene(*store,session,playback);
    require(adopted > swaps && playback.count == 3 && playback.edges[0].newClip == 101 &&
            playback.edges[1].newClip == 102 && playback.edges[1].sample == cut && playback.edges[2].newClip == 0 &&
            playback.edges[2].sample == incomingStop && exact,
            "the late-adopted tempo scene preserves the before-bank Fade aperture and starts the new raw slot on time");
}

void legacyMusicalOneShotPlaysRawPcm(bool explicitEnd = false) {
    enum class Clock { Steady, AuthoredRamp, External, ChangedBacking, DriverRace, LegacyTrim, FlatRamRegion,
                       SteadyFade, AuthoredRampFade, ExternalFade, EarlyExternalFade };
    constexpr auto mediaFrames = 2 * rate;
    constexpr auto straightStop = rate;
    constexpr auto tempoCut = 36000;
    constexpr auto cutTick = 3 * quarter / 2;
    constexpr auto externalStop = tempoCut + 72000;
    const auto rampStop = std::llround(rate * (std::log(2.0) + 1.0));
    std::vector<float> source(mediaFrames);
    for (std::size_t frame = 0; frame < source.size(); ++frame)
        source[frame] = (static_cast<float>(frame % 97) - 48.f) * .004f;
    source[51000] = -.65f;
    bool matched = true;

    for (const bool ram : {true,false}) {
        for (const auto clock : {Clock::Steady,Clock::AuthoredRamp,Clock::External,Clock::ChangedBacking,
                                 Clock::DriverRace,Clock::LegacyTrim,Clock::FlatRamRegion,Clock::SteadyFade,
                                 Clock::AuthoredRampFade,Clock::ExternalFade,Clock::EarlyExternalFade}) {
            if (ram && (clock == Clock::ChangedBacking || clock == Clock::DriverRace || clock == Clock::LegacyTrim))
                continue;
            const bool authoredRamp = clock == Clock::AuthoredRamp || clock == Clock::LegacyTrim ||
                clock == Clock::AuthoredRampFade;
            const bool earlyEof = clock == Clock::EarlyExternalFade;
            const bool external = clock == Clock::External || clock == Clock::ExternalFade || earlyEof;
            const bool changed = clock == Clock::ChangedBacking || clock == Clock::DriverRace;
            const bool race = clock == Clock::DriverRace;
            const bool trim = clock == Clock::LegacyTrim;
            const bool flatRegion = clock == Clock::FlatRamRegion;
            const bool fade = clock == Clock::SteadyFade || clock == Clock::AuthoredRampFade ||
                clock == Clock::ExternalFade || earlyEof;
            if ((flatRegion && !ram) || (explicitEnd && (flatRegion || trim))) continue;
            const auto placement = explicitEnd ? (clock == Clock::External ? quarter : 4*quarter) : 2*quarter;
            test::TempDirectory folder{"tick_only_raw_slot",ram ? "ram" : "paged"};
            auto store = sceneProject(folder.path());
            const auto file = folder.path() / "plain.wav";
            {
                audio::WavWriter writer(file,rate,1,audio::WavFormat::Float32);
                writer.write(source.data(),mediaFrames);
                writer.close();
            }
            const auto hash = media::blake3File(file);
            require(static_cast<bool>(hash),"hash the unwarped drop source");
            {
                auto& db = store->db();
                if (authoredRamp) {
                    SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(?,60,0)");
                    tempo.bind(1,quarter);
                    tempo.exec();
                } else {
                    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
                }
                db.exec("INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
                SQLite::Statement mediaRow(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                    " VALUES(101,?,'plain.wav','wav',48000,1,?)");
                mediaRow.bind(1,hash.hex);
                mediaRow.bind(2,mediaFrames);
                mediaRow.exec();
                // The tick span is what a whole-file drop made at 60 BPM stored.
                std::array<OpRequest,4> operations;
                operations[0].opType = "clip.create";
                operations[0].payload = {{"id",101},{"track",1},{"kind","audio"},{"pos",4*quarter},
                    {"length",placement}};
                operations[1].opType = "clip.attachAudio";
                operations[1].payload = {{"id",101},{"media",101},{"frames",mediaFrames}};
                operations[2].opType = "session.setSlotClip";
                operations[2].payload = {{"track",1},{"scene",10},{"clip",101}};
                operations[3].opType = "session.setLaunchSettings";
                operations[3].payload = {{"clip",101},{"ram",ram},{"fade",fade}};
                require(OpJournal(*store).commit(operations).ok,"persist a plain drop and move it to Session");
                if (explicitEnd) {
                    SQLite::Statement save(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(101,?)");
                    save.bind(1,2*quarter);
                    save.exec();
                }
                if (trim) {
                    SQLite::Statement start(db,"UPDATE clips SET content_offset_ticks=? WHERE id=101");
                    start.bind(1,quarter/4);
                    start.exec();
                }
            }
            store.reset();
            StoreError openError{};
            store = Store::open(folder.path() / "song.adi",openError);
            require(static_cast<bool>(store),"reopen the tick-only raw slot");
            const auto hasPins = [&] {
                return store->db().execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=101").getInt() != 0;
            };
            require(!hasPins(),"the stored clip has no source pins");
            if (explicitEnd)
                require(store->db().execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64() == 2*quarter &&
                        store->db().execAndGet("SELECT length_ticks FROM clips WHERE id=101").getInt64() == placement,
                        "the reopened marked slot keeps its distinct saved placement length");

            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
            const auto launch = race ? tempoCut - 100 : 0;
            const auto projectedEnd = external ? externalStop
                : authoredRamp ? rampStop : flatRegion ? 42000 : static_cast<std::int64_t>(launch+straightStop);
            const auto expectedStop = earlyEof ? mediaFrames - 32 : projectedEnd;
            std::vector<float> pcm(static_cast<std::size_t>(expectedStop+blockFrames));
            Playback playback{session,pcm};
            playback.paged = !ram;
            if (race) session.transport().play();
            else scene(*store,session,10);
            if (flatRegion) {
                playback.through(6000);
                const auto status = trackState(session);
                const LaunchClipRegionEdit region{1,101,session.launchIncarnation(),status.run,
                    {quarter/2,2*quarter,{}},ClipUpdateRate::None};
                require(session.postLaunchClipRegionEdit(region),"flat RAM still accepts a live nonzero Start");
            }
            playback.through(tempoCut-100);
            const auto oldSwaps = session.graph().stats().swaps;
            if (changed) {
                if (explicitEnd) {
                    SQLite::Statement moveEnd(store->db(),"UPDATE clip_properties SET end_marker_ticks=? WHERE clip_id=101");
                    moveEnd.bind(1,3*quarter);
                    moveEnd.exec();
                } else {
                    store->db().exec("UPDATE clips SET gain_db=-6 WHERE id=101");
                }
            }
            bool accepted = false;
            if (race) {
                accepted = session.setExternalTempoAt(*store,20,cutTick,[&] {
                    scene(*store,session,10);
                    playback.through(launch+1);
                    require(playback.count == 1 && playback.edges[0].sample == launch,
                            "start the old source after owner preparation but before adoption");
                    return true;
                });
            } else if (external || changed) {
                accepted = session.setExternalTempoAt(*store,20,cutTick);
                if (changed && !accepted)
                    require(session.error().find("needs the active unwarped page bank") != std::string::npos,
                            "the owner identifies the prepared candidate's different page reader");
            }
            playback.through(tempoCut+1);
            const auto observed = session.beginRender().bpmAtTick(2*quarter);
            if (earlyEof) {
                playback.through(expectedStop);
                OpRequest halt;
                halt.opType = "session.stopTrack";
                halt.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
                require(OpJournal(*store).commit(halt).ok,"stop the slowed raw slot 32 frames before native EOF");
            }
            if (explicitEnd && race) {
                playback.through(expectedStop);
                require(session.graph().stats().swaps == oldSwaps && trackState(session).clip == 101,
                        "the suspect first adoption leaves the original run and End in place through its last PCM frame");
                playback.through(expectedStop+1);
                require(session.graph().stats().swaps == oldSwaps && playback.count == 2 &&
                        playback.edges[1].newClip == 0 && playback.edges[1].sample == expectedStop &&
                        trackState(session).clip == 0,"the old run reaches its original natural Stop before graph adoption");
                playback.through(expectedStop+2);
                require(session.graph().stats().swaps > oldSwaps && session.beginRender().bpmAtTick(2*quarter) == 20,
                        "the already-prepared new End and clock adopt once the old run has stopped");
            }
            playback.through(expectedStop+blockFrames);

            const auto stop = playback.count == 2 && playback.edges[1].newClip == 0 ? playback.edges[1].sample : -1;
            const auto sourceStartFrame = trim ? 6000 : 0;
            const auto playable = std::min<std::int64_t>(mediaFrames-sourceStartFrame,expectedStop-launch);
            const bool exactSource = flatRegion
                ? std::equal(source.begin(),source.begin()+6000,pcm.begin()) &&
                    std::equal(source.begin()+12000,source.begin()+straightStop,pcm.begin()+6000)
                : std::equal(source.begin()+sourceStartFrame,source.begin()+sourceStartFrame+playable,pcm.begin()+launch);
            bool exact = exactSource &&
                std::all_of(pcm.begin()+launch+playable,pcm.end(),[](float sample) { return sample == 0; });
            if (fade) {
                const auto fadeFrames = launchFadeFrames(rate);
                exact = std::equal(source.begin()+fadeFrames,source.begin()+playable,pcm.begin()+fadeFrames) &&
                    std::all_of(pcm.begin()+playable,pcm.begin()+expectedStop,[](float sample) { return sample == 0; }) &&
                    std::all_of(pcm.begin()+expectedStop+fadeFrames,pcm.end(),[](float sample) { return sample == 0; });
                for (std::int64_t frame = 0; frame < fadeFrames; ++frame) {
                    const auto shape = clipFadeShape(static_cast<double>(frame)/static_cast<double>(fadeFrames),4);
                    const auto index = static_cast<std::size_t>(frame);
                    const auto tailFrame = std::min(expectedStop+frame,projectedEnd-1);
                    const auto tail = tailFrame < mediaFrames ? source[static_cast<std::size_t>(tailFrame)] : 0.f;
                    exact &= pcm[index] == source[index]*static_cast<float>(shape) &&
                        pcm[static_cast<std::size_t>(expectedStop+frame)] == static_cast<float>(tail*(1.0-shape));
                }
            }
            std::printf("Tick-only raw %s case %d saved End %d: BPM %.0f, Stop %lld/%lld, exact PCM %d, owner accepted %d\n",
                ram ? "RAM" : "paged",static_cast<int>(clock),explicitEnd,observed,static_cast<long long>(stop),
                static_cast<long long>(expectedStop),exact,accepted);
            matched &= exact && stop == expectedStop && playback.edges[0].sample == launch &&
                observed == (external ? 20 : authoredRamp ? 60 : 120) &&
                accepted == (external || race) && session.problems().empty() && !hasPins();
            if (race) matched &= session.beginRender().bpmAtTick(2*quarter) == 20;
        }
    }
    require(matched,"a tick-only raw slot keeps original PCM, musical Stop and safe generation adoption");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the raw slot performs no callback allocation or file I/O");
}

std::vector<float> residentLegacySignal() {
    constexpr auto mediaFrames = 2 * rate;
    std::vector<float> source(mediaFrames);
    for (std::size_t frame = 0; frame < source.size(); ++frame)
        source[frame] = (static_cast<float>(frame % 257) - 128.f) * .001f;
    return source;
}

std::unique_ptr<Store> residentLegacyRawSlot(const test::TempDirectory& folder, std::span<const float> source, bool fade,
                                            bool ram = true, std::int64_t startTick = quarter/2,
                                            std::int64_t endTick = 2*quarter) {
    const auto mediaFrames = static_cast<std::uint32_t>(source.size());
    auto store = sceneProject(folder.path());
    const auto file = folder.path()/"dense.wav";
    {
        audio::WavWriter writer(file,rate,1,audio::WavFormat::Float32);
        writer.write(source.data(),mediaFrames);
        writer.close();
    }
    const auto hash = media::blake3File(file);
    require(static_cast<bool>(hash),"hash the raw legacy file");
    {
        auto& db = store->db();
        db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
                "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
        SQLite::Statement mediaRow(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                                     " VALUES(101,?,'dense.wav','wav',48000,1,?)");
        mediaRow.bind(1,hash.hex);
        mediaRow.bind(2,mediaFrames);
        mediaRow.exec();
        std::array<OpRequest,4> ops;
        ops[0].opType = "clip.create";
        ops[0].payload = {{"id",101},{"track",1},{"kind","audio"},{"pos",4*quarter},{"length",4*quarter}};
        ops[1].opType = "clip.attachAudio";
        ops[1].payload = {{"id",101},{"media",101},{"frames",mediaFrames}};
        ops[2].opType = "session.setSlotClip";
        ops[2].payload = {{"track",1},{"scene",10},{"clip",101}};
        ops[3].opType = "session.setLaunchSettings";
        ops[3].payload = {{"clip",101},{"ram",ram},{"fade",fade}};
        require(OpJournal(*store).commit(ops).ok,"save the dense source in a Session slot");
        SQLite::Statement start(db,"UPDATE clips SET content_offset_ticks=?,loop_enabled=0 WHERE id=101");
        start.bind(1,startTick);
        start.exec();
        SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(101,?)");
        end.bind(1,endTick);
        end.exec();
    }
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the saved legacy Start and End");
    auto& saved = store->db();
    require(saved.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=101").getInt64() == startTick &&
            saved.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64() == endTick &&
            saved.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=101").getInt64() == 0 &&
            saved.execAndGet("SELECT loop_enabled FROM clips WHERE id=101").getInt() == 0 &&
            saved.execAndGet("SELECT ram_mode FROM clip_launch WHERE clip_id=101").getInt() == static_cast<int>(ram) &&
            saved.execAndGet("SELECT legato FROM clip_launch WHERE clip_id=101").getInt() == 0 &&
            saved.execAndGet("SELECT warp_enabled FROM audio_clips WHERE clip_id=101").getInt() == 0,
            "the persisted slot has musical Start and End without pins, Warp, loop, or Legato");
    return store;
}

void pagedLegacyStartReaders() {
    test::TempDirectory folder{"paged_legacy_start","banks"};
    const auto signal = residentLegacySignal();
    auto store = residentLegacyRawSlot(folder,signal,false,false,3*quarter/2,4*quarter);
    const auto model = rows::readModel(*store);
    const auto source = readClipProject(*store,model,true);
    auto clock = TempoMap::fromRows(model.tempo);
    std::vector<std::string> problems;
    const auto build = [&](const ClipProject& from, const TempoMap& timing, StoredLaunchPageReuse prior = {}) {
        auto result = prepareStoredLaunchProject(from,timing,rate,2,blockFrames,1,problems,kSessionResidentPcmBudget,{}, {},prior,false,prior);
        require(result && problems.empty() && result->clip(101) && result->clip(101)->pageReader(),
                "prepare the complete persisted raw page bank");
        return result;
    };
    const auto prior = build(*source,clock);
    const auto* old = prior->clip(101);
    const StoredLaunchPageReuse reuse{source.get(),prior.get()};
    clock.events.push_back({quarter/2,240,0});
    const auto same = build(*source,clock,reuse);
    require(same->clip(101)->pageReader() == old->pageReader(),"equal resolved Start reuses the existing warm raw pager");
    clock.events = {{0,240,0}};
    const auto later = build(*source,clock,reuse);
    const auto* next = later->clip(101);
    require(old->pageReader() != next->pageReader() && old->pageReader()->firstFrame(101) == 36000 &&
            next->pageReader()->firstFrame(101) == 18000,
            "the new Start gets its own reader without mutating the published old warm Start");
    {
        const audio::CallbackScope scope;
        require(next->pageReader()->reserveCue(101,18000,blockFrames,false),"the whole first block at the new Start is already warm");
        next->pageReader()->releaseCue(101);
    }
    store->db().exec("UPDATE clips SET gain_db=-6 WHERE id=101");
    const auto edited = readClipProject(*store,rows::readModel(*store),true);
    const auto changed = build(*edited,clock,reuse);
    LaunchAudioDriver owner(1);
    LaunchAudioRuntime before(prior,{1},blockFrames,{},0,0,&owner);
    LaunchAudioRuntime after(later,{1},blockFrames,{},0,0,&owner);
    LaunchAudioRuntime incompatible(changed,{1},blockFrames,{},0,0,&owner);
    require(before.dropsPinnedPages(&after,0,1,101) && before.canRetainLegacyPages(&after,0,1,101) &&
            before.dropsPinnedPages(&incompatible,0,1,101) && !before.canRetainLegacyPages(&incompatible,0,1,101),
            "only an unchanged raw source can keep its old pager across the new bank");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,"page readiness stays callback-safe");
    std::printf("Paged legacy Start readers: reused 36000, independently warmed 18000, changed gain refused\n");
}

void pagedLegacyNonzeroStart(const std::string_view mode) {
    constexpr std::int64_t oldStart = 36000, newStart = 18000, cut = 12000;
    constexpr std::int64_t oldDuration = 60000, activeStop = 36000, freshDuration = 30000;
    const bool step = mode == "step", whole = mode == "whole", repeated = mode == "repeated";
    const bool gain = mode == "gain", sourceChange = mode == "source";
    const bool rebase = whole || repeated || gain || sourceChange;
    require(step || rebase || mode == "steady", "paged test mode is valid");
    std::vector<float> source(3 * rate);
    for (std::size_t frame = 0; frame < source.size(); ++frame)
        source[frame] = (static_cast<float>(frame % 257) - 128.f) * .001f;

    test::TempDirectory folder{"paged_legacy_start",mode.data()};
    auto store = residentLegacyRawSlot(folder,source,false,false,3*quarter/2,4*quarter);
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    const auto stop = repeated ? 90000 : step || rebase ? activeStop : oldDuration;
    const auto fresh = stop + blockFrames;
    const auto freshStop = fresh + freshDuration;
    std::vector<float> pcm(static_cast<std::size_t>((whole ? freshStop : stop) + blockFrames));
    Playback playback{session,pcm};
    playback.paged = true;
    scene(*store,session,10);
    playback.through(step ? cut/2 : cut);
    const auto run = trackState(session).run;
    require(trackState(session).clip == 101 && run != 0, "the persisted paged run is active");
    bool accepted = true;
    if (step) accepted = session.setExternalTempoAt(*store,240,quarter/2);
    if (rebase) accepted = session.setExternalTempo(*store,240);
    playback.through(cut+1);
    const auto observed = session.beginRender().bpmAtTick(2*quarter);
    auto continuous = trackState(session).run == run;
    if (repeated || gain || sourceChange) {
        playback.through(18000);
        if (gain) store->db().exec("UPDATE clips SET gain_db=-6 WHERE id=101");
        if (sourceChange) store->db().exec("UPDATE audio_clips SET reverse=1 WHERE clip_id=101");
        const bool movedAgain = session.setExternalTempo(*store,60);
        if (!repeated)
            require(!movedAgain && session.error().find("needs the active unwarped page bank") != std::string::npos,
                    "a later changed source cannot replace the reader leased by the old run");
        playback.through(18001);
        require(movedAgain == repeated && session.beginRender().bpmAtTick(2*quarter) == (repeated ? 60 : 240),
                "a second compatible clock can adopt while edited backing retains the old clock");
        continuous &= trackState(session).run == run;
    }
    if (whole && accepted) {
        playback.through(fresh);
        scene(*store,session,10);
    }
    playback.through(static_cast<std::int64_t>(pcm.size()));

    std::int64_t mismatch = -1;
    for (std::int64_t frame = 0; frame < static_cast<std::int64_t>(pcm.size()); ++frame) {
        const float expected = frame < stop ? source[static_cast<std::size_t>(oldStart + frame)] :
            whole && frame >= fresh && frame < freshStop ? source[static_cast<std::size_t>(newStart + frame - fresh)] : 0.f;
        if (pcm[static_cast<std::size_t>(frame)] != expected) { mismatch = frame; break; }
    }
    const auto actualStop = playback.count > 1 ? playback.edges[1].sample : -1;
    std::printf("Paged saved Start %.*s: accepted %d, BPM %g, Stop %lld/%lld, first mismatch %lld, allocations %u, file I/O %u\n",
                static_cast<int>(mode.size()),mode.data(),accepted,observed,static_cast<long long>(actualStop),
                static_cast<long long>(stop),static_cast<long long>(mismatch),
                callbackAllocations,audio::callbackFileIo.load());
    if (!accepted) std::fprintf(stderr,"Tempo admission: %s\n",session.error().c_str());
    require(accepted && observed == (step || rebase ? 240 : 120) && continuous,
            "the prepared paged reader survives the performed tempo clock");
    require(playback.count == (whole ? 4u : 2u) && playback.edges[0].sample == 0 &&
            actualStop == stop && playback.edges[1].newClip == 0 && mismatch == -1 && session.problems().empty(),
            "the paged slot plays every original raw frame through its exact musical Stop");
    if (whole)
        require(playback.edges[2].newClip == 101 && playback.edges[2].sample == fresh &&
                playback.edges[3].newClip == 0 && playback.edges[3].sample == freshStop,
                "the next launch uses the new bank's different source page and duration");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "paged legacy playback allocates nothing and does no callback file I/O");
}

void legacyTickLoopIgnoresOneShotEnd() {
    constexpr std::int64_t start = 12000, loopHead = 24000, wrap = 48000;
    const auto source = residentLegacySignal();
    for (const bool ram : {true,false}) {
        test::TempDirectory folder{"legacy_raw_loop_end",ram ? "ram" : "paged"};
        auto store = residentLegacyRawSlot(folder,source,false,ram);
        OpRequest loop;
        loop.opType = "clip.setLoop";
        loop.payload = {{"id",101},{"on",true},{"start",quarter},{"length",3*quarter/2}};
        require(OpJournal(*store).commit(loop).ok,"save the unwarped tick-only loop");
        store.reset();
        StoreError error{};
        store = Store::open(folder.path()/"song.adi",error);
        require(store && store->db().execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64()
                    == 2*quarter &&
                store->db().execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=101").getInt64() == 0,
                "reopen the unpinned slot with one-shot End before Loop End");

        Session session;
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        std::vector<float> pcm(static_cast<std::size_t>(wrap+blockFrames));
        Playback playback{session,pcm};
        playback.paged = !ram;
        scene(*store,session,10);
        playback.through(static_cast<std::int64_t>(pcm.size()));
        auto mismatch = std::int64_t{-1};
        for (std::int64_t at = 0; at < static_cast<std::int64_t>(pcm.size()); ++at) {
            const auto frame = at < wrap ? start + at : loopHead + at - wrap;
            if (pcm[static_cast<std::size_t>(at)] != source[static_cast<std::size_t>(frame)]) {
                mismatch = at;
                break;
            }
        }
        std::printf("Legacy flat Loop %s: first PCM mismatch %lld, laps %llu\n",ram ? "RAM" : "paged",
                    static_cast<long long>(mismatch),static_cast<unsigned long long>(trackState(session).completedLoops));
        require(mismatch == -1 && trackState(session).completedLoops == 1 &&
                playback.count == 1 && playback.edges[0].sample == 0 && session.problems().empty() &&
                callbackAllocations == 0 && audio::callbackFileIo == 0,
                "an unpinned loop reaches its Loop End before wrapping, despite the earlier one-shot End");
    }
}

void persistedLegacyRawLoopRetime(int bpm, bool ram = true) {
    constexpr auto startTick = quarter/2;
    constexpr std::int64_t start = 12000;
    const std::int64_t loopHead = ram ? 24000 : 8184;
    const auto loopBeginTick = ram ? quarter : 341*quarter/1000;
    const auto loopEndTick = ram ? 5*quarter/2 : 7*quarter/8;
    const auto cutTick = ram ? quarter/2 : quarter/8;
    const std::int64_t cut = ram ? 12000 : 3000;
    const std::int64_t stop = ram ? 60000 : 18000;
    std::vector<float> source(2*rate);
    for (std::size_t frame = 0; frame < source.size(); ++frame)
        source[frame] = (static_cast<float>(frame)-48000.f)/262144.f;
    test::TempDirectory folder{"legacy_raw_loop","ordinary-retime"};
    auto store = residentLegacyRawSlot(folder,source,false,ram,startTick,3*quarter);
    OpRequest loop;
    loop.opType = "clip.setLoop";
    loop.payload = {{"id",101},{"on",true},{"start",loopBeginTick},{"length",loopEndTick-loopBeginTick}};
    require(OpJournal(*store).commit(loop).ok,"save the unwarped tick-only loop");
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(store && store->db().execAndGet("SELECT loop_enabled FROM clips WHERE id=101").getInt() == 1 &&
            store->db().execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=101").getInt() == 0,
            "reopen the saved Start, End and Loop without source pins");

    bool reused = true;
    if (!ram && bpm != 120) {
        const auto rows = rows::readModel(*store);
        const auto project = readClipProject(*store,rows,true);
        auto clock = TempoMap::fromRows(rows.tempo);
        std::vector<std::string> problems;
        const auto flat = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,1,problems);
        const auto* old = flat ? flat->clip(101) : nullptr;
        auto* reader = old ? old->pageReader() : nullptr;
        require(reader && problems.empty(),"seed the normal paged loop Start and head");
        bool headReady = false;
        {
            const audio::CallbackScope callback;
            if (reader->reserveCue(101,loopHead,32,false)) {
                const auto returned = reader->read(101,loopHead,32);
                const auto head = reader->channel(0);
                headReady = returned && head.size() == 32 && std::equal(head.begin(),head.end(),source.begin()+loopHead);
                reader->releaseCue(101);
            }
        }
        clock.events.push_back({cutTick,static_cast<double>(bpm),0,0});
        const auto retimed = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,1,problems,
            kSessionResidentPcmBudget,{}, {},{},false,{project.get(),flat.get()});
        const auto* next = retimed ? retimed->clip(101) : nullptr;
        reused = headReady && next && next->pageReader() == reader && problems.empty();
        std::printf("Legacy paged Loop: existing head ready %d, adopted reader reused %d\n",headReady,reused);
    }

    Session session;
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    const auto remaining = static_cast<double>(loopEndTick - startTick - cutTick) / static_cast<double>(quarter);
    const auto wrap = cut + static_cast<std::int64_t>(std::llround(remaining * rate * 60 / bpm));
    std::vector<float> pcm(static_cast<std::size_t>(stop+blockFrames));
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(cut/2);
    const auto initial = trackState(session);
    const auto accepted = bpm == 120 || session.setExternalTempoAt(*store,bpm,cutTick);
    playback.through(wrap-139);
    const auto before = trackState(session);
    playback.through(wrap-139+blockFrames);
    const auto after = trackState(session);
    playback.through(stop);
    const auto beforeStop = trackState(session);
    OpRequest stopTrack;
    stopTrack.opType = "session.stopTrack";
    stopTrack.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(stopTrack).ok,"submit a manual Stop on the same run");
    playback.through(static_cast<std::int64_t>(pcm.size()));
    const auto actualBpm = session.beginRender().bpmAtTick(quarter);
    auto mismatch = std::int64_t{-1};
    for (std::int64_t at = 0; at < static_cast<std::int64_t>(pcm.size()); ++at) {
        const auto frame = at < wrap ? start+at : loopHead+at-wrap;
        const auto expected = at < stop ? source[static_cast<std::size_t>(frame)] : 0.f;
        if (pcm[static_cast<std::size_t>(at)] != expected) {
            mismatch = at;
            break;
        }
    }
    const auto actualStop = playback.count == 2 ? playback.edges[1].sample : -1;
    std::printf("Legacy %s Loop %d BPM: accepted %d, clock %.0f, wrap %lld laps %llu/%llu, wrap PCM %.6f, "
                "Stop %lld, first mismatch %lld, allocations %u, callback file I/O %u\n",
                ram ? "RAM" : "paged",bpm,accepted,actualBpm,static_cast<long long>(wrap),
                static_cast<unsigned long long>(before.completedLoops),static_cast<unsigned long long>(after.completedLoops),
                static_cast<double>(pcm[static_cast<std::size_t>(wrap)]),
                static_cast<long long>(actualStop),static_cast<long long>(mismatch),
                callbackAllocations,audio::callbackFileIo.load());
    for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
    require(accepted && actualBpm == bpm && mismatch == -1 && reused &&
            initial.clip == 101 && initial.run != 0 && before.run == initial.run && after.run == initial.run &&
            before.completedLoops == 0 && after.completedLoops == 1 &&
            beforeStop.run == initial.run && beforeStop.completedLoops == 1 &&
            playback.count == 2 && playback.edges[0].sample == 0 &&
            playback.edges[1].newClip == 0 && actualStop == stop &&
            session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the saved raw loop keeps exact PCM, its run and manual Stop through the ordinary tempo change");
}

void residentLegacyNonzeroStart() {
    enum class Mode { Steady, Rebase, Fade, LiveStart, LiveLoop };
    constexpr auto savedStart = 12000;
    constexpr auto editAt = 6000;
    constexpr auto loopBegin = 18000;
    constexpr auto loopEnd = 30000;
    constexpr auto wrap = loopEnd - savedStart;
    const auto source = residentLegacySignal();
    for (const auto mode : {Mode::Steady,Mode::Rebase,Mode::Fade,Mode::LiveStart,Mode::LiveLoop}) {
        const bool rebase = mode == Mode::Rebase || mode == Mode::Fade;
        const bool fade = mode == Mode::Fade;
        const bool liveStart = mode == Mode::LiveStart;
        const bool liveLoop = mode == Mode::LiveLoop;
        test::TempDirectory folder{"resident_legacy_start","tick-only"};
        auto store = residentLegacyRawSlot(folder,source,fade);

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        const std::int64_t stop = rebase ? 24000 : liveStart ? 30000 : 36000;
        const auto relaunch = stop + blockFrames;
        const auto freshStop = relaunch + 18000;
        const auto renderEnd = liveLoop ? wrap + loopEnd-loopBegin + blockFrames
            : (rebase ? freshStop : stop) + blockFrames;
        std::vector<float> pcm(static_cast<std::size_t>(renderEnd));
        Playback playback{session,pcm};
        scene(*store,session,10);
        playback.through(rebase ? 12000 : editAt);
        const auto initial = trackState(session);
        require(initial.clip == 101 && initial.run != 0,"the resident legacy run is active");
        if (rebase) {
            require(session.setExternalTempo(*store,240),"replace the entire clock during the current raw run");
            playback.through(12001);
            require(trackState(session).run == initial.run && session.beginRender().bpmAtTick(2*quarter) == 240,
                    "the driver adopts 240 BPM while keeping the source's current run");
            playback.through(relaunch);
            scene(*store,session,10);
        } else if (liveStart || liveLoop) {
            LaunchClipRegion region{liveStart ? quarter : quarter/2,2*quarter,{}};
            if (liveLoop) region.loop = LaunchClipLoopRegion{3*quarter/4,5*quarter/4};
            require(session.postLaunchClipRegionEdit({1,101,session.launchIncarnation(),initial.run,region,
                        ClipUpdateRate::None}),"the resident legacy range still accepts a legal live edit");
            playback.through(editAt+1);
            require(trackState(session).run == initial.run,"the edit keeps the original run");
        }
        playback.through(static_cast<std::int64_t>(pcm.size()));
        const auto duration = launchFadeFrames(rate);
        const auto at = [&](std::int64_t frame) { return source[static_cast<std::size_t>(frame)]; };
        const auto fadeIn = [&](float sample, std::int64_t elapsed) {
            return fade && elapsed < duration
                ? sample*static_cast<float>(clipFadeShape(static_cast<double>(elapsed)/static_cast<double>(duration),4))
                : sample;
        };
        const auto fadeOut = [&](float sample, std::int64_t elapsed) {
            return fade && elapsed < duration
                ? static_cast<float>(sample*(1.0-clipFadeShape(static_cast<double>(elapsed)/static_cast<double>(duration),4))) : 0.f;
        };
        auto exact = true;
        for (std::int64_t frame = 0; frame < renderEnd; ++frame) {
            float expected = 0;
            if (liveLoop) {
                const auto physical = frame < wrap ? savedStart+frame : loopBegin + (frame-wrap) % (loopEnd-loopBegin);
                expected = at(physical);
            } else if (frame < stop) {
                const auto physical = liveStart && frame >= editAt ? 24000+frame-editAt : savedStart+frame;
                expected = fadeIn(at(physical),frame);
            } else if (frame < relaunch) {
                expected = fadeOut(at(35999),frame-stop);
            } else if (rebase && frame < freshStop) {
                expected = fadeIn(at(6000+frame-relaunch),frame-relaunch);
            } else if (rebase) {
                expected = fadeOut(at(23999),frame-freshStop);
            }
            exact &= pcm[static_cast<std::size_t>(frame)] == expected;
        }
        const auto actualStop = playback.count > 1 ? playback.edges[1].sample : -1;
        std::printf("Resident saved Start case %d: old Stop %lld/%lld, sample at cut %.6f, relaunch source %.6f, exact %d\n",
            static_cast<int>(mode),static_cast<long long>(actualStop),static_cast<long long>(stop),
            static_cast<double>(pcm[12000]),static_cast<double>(rebase ? pcm[static_cast<std::size_t>(relaunch)] : 0.f),exact);
        const bool performed = liveLoop
            ? playback.count == 1 && trackState(session).completedLoops == 2
            : playback.count == (rebase ? 4u : 2u) && playback.edges[1].newClip == 0 && actualStop == stop;
        require(performed && exact && session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
                "the resident legacy slot keeps its exact raw source phase, musical boundaries, and live edits");
        if (rebase)
            require(playback.edges[2].newClip == 101 && playback.edges[2].sample == relaunch &&
                    playback.edges[3].newClip == 0 && playback.edges[3].sample == freshStop,
                    "the next launch uses the current clock's Start and 18000-frame musical duration");
    }
}

void protectResidentLegacyNonzeroStartAdoption() {
    constexpr std::int64_t at = 12000, oldDuration = 36000, freshDuration = 18000;
    const auto source = residentLegacySignal();
    const auto editedGain = static_cast<float>(std::pow(10.0,-6.0/20.0));
    for (const auto race : {false,true}) for (const auto missing : {false,true}) {
        test::TempDirectory folder{"resident_legacy_guard",race ? "driver-race" : "owner"};
        auto store = residentLegacyRawSlot(folder,source,false);
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        const auto launch = race ? at : 0;
        const auto stop = launch + oldDuration;
        const auto fresh = stop + blockFrames;
        const auto freshStop = fresh + freshDuration;
        const auto end = race ? freshStop + blockFrames : fresh;
        std::vector<float> pcm(static_cast<std::size_t>(end));
        Playback playback{session,pcm};
        if (race) session.transport().play();
        else scene(*store,session,10);
        playback.through(at);
        const auto swaps = session.graph().stats().swaps;
        auto original = trackState(session);
        require(race ? original.clip == 0 && playback.count == 0 : original.clip == 101,
                "the owner first sees either the established raw run or the idle rolling track");
        store->db().exec(missing ? "UPDATE clips SET muted=1 WHERE id=101" : "UPDATE clips SET gain_db=-6 WHERE id=101");
        bool accepted = false;
        bool wentThroughGuard = false;
        if (race) {
            accepted = session.setExternalTempo(*store,240,[&] {
                wentThroughGuard = true;
                scene(*store,session,10);
                playback.through(launch+1);
                original = trackState(session);
                require(original.clip == 101 && original.run != 0 && playback.count == 1 &&
                        playback.edges[0].sample == launch,
                        "the old graph starts its original raw slot inside the post-check publication guard");
                return true;
            });
            require(accepted && wentThroughGuard,"the owner publishes the replacement after the racing raw launch");
        } else {
            accepted = session.setExternalTempo(*store,240);
            require(!accepted && !session.error().empty(),"the owner refuses a changed or missing resident backing during its active run");
        }
        playback.through(at+2);
        require(session.beginRender().bpmAtTick(2*quarter) == 120 && session.graph().stats().swaps == swaps &&
                trackState(session).run == original.run,
                "the first adoption attempt keeps the old clock and the same raw run");
        playback.through(stop);
        require(session.graph().stats().swaps == swaps && trackState(session).run == original.run,
                "the old generation finishes every PCM frame in the original musical aperture");
        playback.through(stop+1);
        require(session.graph().stats().swaps == swaps && playback.count == 2 && trackState(session).clip == 0 &&
                playback.edges[1].newClip == 0 && playback.edges[1].sample == stop,
                "the original run reaches its unmodified natural Stop before the candidate adopts");
        playback.through(stop+2);
        const auto after = session.graph().stats().swaps;
        const auto bpm = session.beginRender().bpmAtTick(2*quarter);
        require(race ? after > swaps && bpm == 240 : after == swaps && bpm == 120,
                "only the already-published racing candidate becomes active after the old run has stopped");
        playback.through(fresh);
        if (race) {
            scene(*store,session,10);
            playback.through(end);
        }
        auto exact = true;
        for (std::int64_t frame = 0; frame < end; ++frame) {
            auto expected = 0.f;
            if (frame >= launch && frame < stop) expected = source[static_cast<std::size_t>(12000+frame-launch)];
            if (race && !missing && frame >= fresh && frame < freshStop)
                expected = source[static_cast<std::size_t>(6000+frame-fresh)]*editedGain;
            exact &= pcm[static_cast<std::size_t>(frame)] == expected;
        }
        std::printf("Resident Start guard %s %s: accepted %d, swaps %llu/%llu, old Stop %lld, new BPM %.0f, exact PCM %d\n",
            race ? "race" : "owner",missing ? "muted" : "gain",accepted,
            static_cast<unsigned long long>(swaps),static_cast<unsigned long long>(after),
            static_cast<long long>(stop),bpm,exact);
        require(exact && session.problems().empty(),"the old samples remain exact and a later run uses the installed backing");
        if (race && !missing)
            require(playback.count == 4 && playback.edges[2].newClip == 101 && playback.edges[2].sample == fresh &&
                    playback.edges[3].newClip == 0 && playback.edges[3].sample == freshStop,
                    "the fresh run uses its new gain, source Start and 18000-frame End at 240 BPM");
    }
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "guarding resident legacy adoption does no callback allocation or file I/O");
}

void residentLegacyBudgetKeepsBothSlots() {
    constexpr std::uint64_t croppedFrames = 48000;
    constexpr std::uint64_t nativeFrames = 96000;
    constexpr std::uint16_t channels = 2;
    constexpr auto croppedBytes = croppedFrames * channels * sizeof(float);
    test::TempDirectory folder{"resident_legacy_budget","two-stored-clips"};
    const auto source = residentLegacySignal();
    auto store = residentLegacyRawSlot(folder,source,false);
    addClip(*store,folder.path(),102,20,1,false,1500,1,static_cast<int>(nativeFrames));
    {
        auto& db = store->db();
        db.exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
                "UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL WHERE id=102");
        SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(102,?)");
        end.bind(1,2*quarter);
        end.exec();
    }
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen both resident slots from the saved project");
    const auto model = rows::readModel(*store);
    const auto marked = std::ranges::find(model.slotClips,101,&rows::Clip::id);
    const auto plain = std::ranges::find(model.slotClips,102,&rows::Clip::id);
    require(model.slotClips.size() == 2 && marked != model.slotClips.end() && plain != model.slotClips.end() &&
            marked->contentOffsetTicks == quarter/2 && plain->contentOffsetTicks == 0 &&
            marked->endMarkerTicks == 2*quarter && plain->endMarkerTicks == 2*quarter,
            "both stored clips have the same cropped End and different Starts");
    const auto project = readClipProject(*store,model,true);
    const auto tempo = TempoMap::fromRows(model.tempo);
    std::shared_ptr<const LaunchAudioProject> cropped;
    for (const auto canPromote : {false,true}) {
        const auto bytes = (canPromote ? 3u : 2u) * croppedBytes;
        std::vector<std::string> problems;
        const auto bank = prepareStoredLaunchProject(*project,tempo,rate,channels,blockFrames,1,problems,bytes);
        const auto* first = bank ? bank->clip(101) : nullptr;
        const auto* second = bank ? bank->clip(102) : nullptr;
        const auto firstFrames = first ? first->frames() : 0;
        const auto secondFrames = second ? second->frames() : 0;
        std::printf("Resident legacy budget %llu: first %llu frames, second %llu frames, problems %zu\n",
            static_cast<unsigned long long>(bytes),static_cast<unsigned long long>(firstFrames),
            static_cast<unsigned long long>(secondFrames),problems.size());
        require(first && second && problems.empty() && bank->residentBytes() == bytes &&
                !first->usesPages() && !second->usesPages() &&
                firstFrames == (canPromote ? nativeFrames : croppedFrames) && secondFrames == croppedFrames,
                "the budget preserves both cropped slots and only uses surplus for the nonzero Start source");
        require(first->sample(12000,0) == source[12000] && first->sample(12000,1) == source[12000] &&
                first->sample(48000,0) == (canPromote ? source[48000] : 0.f) &&
                second->sample(1500,0) == .55f && second->sample(1500,1) == .55f,
                "the fallback and promotion carry the expected stereo PCM at their boundaries");
        if (canPromote) {
            LaunchAudioRuntime whole(bank,{1},blockFrames);
            LaunchAudioRuntime fallback(cropped,{1},blockFrames);
            require(whole.dropsResidentRaw(&fallback,0,1,101),"a cropped candidate cannot replace the complete running source");
        } else {
            cropped = bank;
        }
    }
}

void retainPagedOneShotOnSlotRefresh() {
    test::TempDirectory folder{"session_unwarped_one_shot", "unrelated-slot"};
    auto store = sceneProject(folder.path());
    store->db().exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    addClip(*store,folder.path(),101,10,17,false,5402,1,12000);
    pinUnwarpedOneShot(*store,50031250,4000000000);
    store->db().exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");
    addClip(*store,folder.path(),102,20,3,false);
    constexpr auto span = 4 * rate;
    constexpr auto refreshFrame = 2 * rate;
    constexpr auto tempoTick = quarter / 2;
    const auto gain = [&](int clip) {
        OpRequest edit;
        edit.opType = "clip.setGain";
        edit.payload = {{"id", clip}, {"gain", -6.0}};
        require(OpJournal(*store).commit(edit).ok, "persist a slot gain change");
    };
    const auto render = [&](bool editSlots) {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        std::vector<float> pcm(span + blockFrames);
        Playback playback{session,pcm};
        playback.paged = true;
        scene(*store,session,10);
        playback.through(6000);
        require(session.setExternalTempoAt(*store,140,tempoTick),"start the performed variable tempo");
        playback.through(refreshFrame);
        if (editSlots) {
            const auto before = trackState(session);
            const auto swaps = session.graph().stats().swaps;
            gain(102);
            require(session.refresh(*store),"refresh the gain of a different stored slot");
            playback.through(refreshFrame + 1);
            const auto after = trackState(session);
            require(before.run != 0 && before.run == after.run && after.clip == 101 &&
                    after.remainingSamples == span - refreshFrame - 1 &&
                    session.graph().stats().swaps > swaps && session.problems().empty(),
                    "the edited graph adopts while the unchanged long source retains its warm page bank");

            const auto adopted = session.graph().stats().swaps;
            gain(101);
            require(session.refresh(*store),"prepare a refresh for the running stored slot");
            playback.through(refreshFrame + rate / 2);
            require(session.graph().stats().swaps == adopted && trackState(session).run == before.run,
                    "an incompatible replacement cannot drop the actual active reader");
        }
        playback.through(span + blockFrames);
        require(playback.count == 2 && playback.edges[0].sample == 0 && playback.edges[1].newClip == 0 &&
                playback.edges[1].sample == span && callbackAllocations == 0 && audio::callbackFileIo == 0,
                "the long slot reaches its physical end with no callback allocation or file I/O");
        return pcm;
    };
    const auto reference = render(false);
    require(render(true) == reference, "persisted independent and guarded source edits preserve the full one-shot PCM");
    std::printf("Paged source reused after a different slot edit: %d identical frames\n",span);
}

void relaunchEditedPinnedOneShot() {
    test::TempDirectory folder{"session_unwarped_one_shot", "pause-relaunch"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
    addClip(*store,folder.path(),101,10,17,false,5402,1,12000);
    pinUnwarpedOneShot(*store,50031250,4000000000);
    db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    constexpr auto park = 120000;
    constexpr auto nextPulse = 123000;
    std::vector<float> pcm(nextPulse + 3000 + 16);
    Playback playback{session,pcm};
    playback.paged = true;
    scene(*store,session,10);
    playback.through(6000);
    require(session.setExternalTempoAt(*store,140,quarter/2),"perform a tempo change before the same-clock edit");
    playback.through(park);
    const auto old = trackState(session);
    const auto swaps = session.graph().stats().swaps;
    require(old.run != 0 && old.clip == 101,"start the original long pinned run");

    const auto editGain = [&](double gain) {
        OpRequest edit;
        edit.opType = "clip.setGain";
        edit.payload = {{"id", 101}, {"gain", gain}};
        require(OpJournal(*store).commit(edit).ok && session.refresh(*store),
                "prepare the overwritten slot at the already adopted clock");
    };
    editGain(-3.0);
    editGain(-6.020599913279624);
    require(session.problems().empty(),"the replacement has its ordinary source start prepared");
    playback.through(park + 1);
    session.transport().play(false);
    playback.through(park + 2);
    require(session.graph().stats().swaps == swaps && trackState(session).run == old.run,
            "global pause cannot replace the warm reader of a retained run");
    session.transport().play();
    playback.through(nextPulse + 2);
    require(trackState(session).run == old.run && std::abs(pcm[nextPulse + 1] - .55f) < 1e-6f,
            "global resume still hears the original late source phase");

    session.transport().play(false);
    OpRequest stop;
    stop.opType = "session.stopTrack";
    stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(stop).ok,"queue explicit Slot Stop on the old graph");
    playback.through(nextPulse + 3);
    require(trackState(session).clip == 0,"explicit Slot Stop clears the retained run");
    playback.through(nextPulse + 4);
    require(session.graph().stats().swaps > swaps,"the stopped slot admits its prepared replacement");
    const auto launchStream = playback.first;
    OpRequest launch;
    launch.opType = "session.launchClip";
    launch.payload = {{"track",1},{"scene",10},{"clip",101},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(launch).ok,"relaunch the edited slot");
    playback.through(launchStream + 3001);
    const auto next = trackState(session);
    require(next.clip == 101 && next.run != 0 && next.run != old.run &&
            std::abs(pcm[static_cast<std::size_t>(launchStream + 3000)] - .275f) < 1e-6f &&
            callbackAllocations == 0 && audio::callbackFileIo == 0,
            "relaunch hears the latest saved gain from the prepared start without callback allocation or I/O");
    std::printf("Paused pinned run resumed at .55 FS and restarted at .275 FS on the same clock\n");
}

void pausedSupersessionReturnsToSameClock(bool nonconstant) {
    test::TempDirectory folder{"session_unwarped_one_shot","pause-clock-alias"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0');");
    constexpr auto boundary = quarter;
    if (nonconstant) {
        SQLite::Statement step(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,140)");
        step.bind(1,boundary);
        step.exec();
    }
    addClip(*store,folder.path(),101,10,17,false,5402,1,12000);
    pinUnwarpedOneShot(*store,50031250,4000000000);
    db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    std::vector<float> pcm(130000);
    Playback playback{session,pcm};
    playback.paged = true;
    scene(*store,session,10);
    playback.through(122999);
    const auto before = trackState(session);
    const auto swaps = session.graph().stats().swaps;
    const auto bpmA = nonconstant ? 140.0 : 120.0;
    require(before.clip == 101 && before.run > 0 && session.beginRender().bpmAtTick(boundary) == bpmA,
            "driver adopts the original clock A with a warm late physical run");

    db.exec("UPDATE clips SET gain_db=-6.020599913279624 WHERE id=101");
    SQLite::Statement edit(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,150) ON CONFLICT(pos_ticks) DO UPDATE SET bpm=excluded.bpm");
    edit.bind(1,boundary);
    edit.exec();
    require(session.refresh(*store),"publish a different authored clock B and a changed source");
    playback.through(123000);
    require(trackState(session).run == before.run && session.graph().stats().swaps == swaps &&
            session.beginRender().bpmAtTick(boundary) == bpmA,"driver holds the original A while B is pending");

    const char* restore = nonconstant ? "UPDATE tempo_map SET bpm=140 WHERE pos_ticks=?" : "DELETE FROM tempo_map WHERE pos_ticks=?";
    SQLite::Statement restoreClock(db,restore);
    restoreClock.bind(1,boundary);
    restoreClock.exec();
    require(session.refresh(*store),"publish C with the exact original A clock but changed source");
    require(session.problems().empty(),"restoring the adopted clock primes the edited slot");
    session.transport().play(false);
    playback.through(123001);
    const auto swapsPaused = session.graph().stats().swaps;
    require(trackState(session).run == before.run,"global pause keeps the old physical run identity");
    session.transport().play();
    playback.through(123002);
    const auto resumed = pcm[123001];

    session.transport().play(false);
    OpRequest stop;
    stop.opType = "session.stopTrack";
    stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(stop).ok,"queue explicit Slot Stop");
    playback.through(123004);
    require(trackState(session).clip == 0,"stop the retained run");
    const auto relaunch = playback.first;
    OpRequest launch;
    launch.opType = "session.launchClip";
    launch.payload = {{"track",1},{"scene",10},{"clip",101},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(launch).ok,"relaunch after explicit Stop");
    playback.through(relaunch + 3001);
    const auto restarted = pcm[static_cast<std::size_t>(relaunch+3000)];
    std::printf("%s A -> B pending -> A: swaps %lld -> %lld on pause, late resume %.6f, edited restart %.6f, clip %lld\n",
                nonconstant ? "two-segment" : "steady",static_cast<long long>(swaps),static_cast<long long>(swapsPaused),
                static_cast<double>(resumed),static_cast<double>(restarted),static_cast<long long>(trackState(session).clip));
    require(swapsPaused == swaps && std::abs(resumed - .55f) < 1e-6f && std::abs(restarted - .275f) < 1e-6f &&
            callbackAllocations == 0 && audio::callbackFileIo == 0,
            "equal clock across superseded B preserves old PCM and prepares a correct new start");
}

void pausedPinnedLoopEnd() {
    enum class Edit {Covered, LoopAnchor, Unavailable, NoPhysicalLoop, LocateBefore, LocateAfter, ArrangementLoop,
                     TiedStop, TiedBack, TiedRetrigger, PublicCovered, PublicBrace, PublicLoopCommand, PublicSettings};
    constexpr auto fileFrames = 240000;
    constexpr auto start = 2400, loopBegin = 6000, loopEnd = 144000;
    constexpr auto initialEnd = 194400, newEnd = 168000, cursor = 102400;
    constexpr auto firstLap = loopEnd - start, period = loopEnd - loopBegin;
    constexpr auto elapsed = firstLap + cursor - loopBegin, followStop = firstLap + 3 * period;
    constexpr auto clockTick = quarter;
    constexpr auto ns = [](std::int64_t frame) { return (frame * 1000000000 + rate / 2) / rate; };
    std::vector<float> source(fileFrames);
    for (std::size_t index = 0; index < source.size(); ++index)
        source[index] = .25f + static_cast<float>(index % 349) * .0005f;
    const auto physicalAt = [&](std::int64_t frame) {
        return frame < firstLap ? start + frame : loopBegin + (frame - firstLap) % period;
    };
    bool all = true;
    for (const auto edit : {Edit::Covered, Edit::LoopAnchor, Edit::Unavailable, Edit::NoPhysicalLoop,
                            Edit::LocateBefore, Edit::LocateAfter, Edit::ArrangementLoop, Edit::TiedStop, Edit::TiedBack,
                            Edit::TiedRetrigger, Edit::PublicCovered, Edit::PublicBrace, Edit::PublicLoopCommand, Edit::PublicSettings}) {
        const bool publicEnd = edit == Edit::PublicCovered || edit == Edit::PublicBrace ||
            edit == Edit::PublicLoopCommand || edit == Edit::PublicSettings;
        const bool adopts = edit != Edit::LoopAnchor && edit != Edit::Unavailable && edit != Edit::NoPhysicalLoop &&
            (!publicEnd || edit == Edit::PublicCovered);
        const auto liveGain = publicEnd ? .625f : 1.f;
        const bool abandonsFollow = edit == Edit::LocateBefore || edit == Edit::LocateAfter || edit == Edit::ArrangementLoop;
        const auto* label = std::array{"covered", "loop-anchor", "unavailable", "missing-physical-loop",
            "locate-before", "locate-after", "arrangement-loop", "tied-stop", "tied-back", "tied-retrigger",
            "public-covered", "public-brace", "public-loop-command", "public-settings"}[static_cast<std::size_t>(edit)];
        test::TempDirectory folder{"paused-pinned-loop-end",label};
        auto store = residentLegacyRawSlot(folder,source,false,false);
        pinUnwarpedOneShot(*store, ns(start), ns(initialEnd - start));
        {
            auto& projectDb = store->db();
            projectDb.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=1441440,loop_len_ticks=33153120 WHERE id=101;"
                           "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=4,follow_a=1 WHERE clip_id=101");
            SQLite::Statement loopPins(projectDb,"UPDATE clip_playback_details SET loop_begin_ns=?,loop_end_ns=? WHERE clip_id=101");
            loopPins.bind(1,ns(loopBegin));
            loopPins.bind(2,ns(loopEnd));
            loopPins.exec();
            if (edit == Edit::ArrangementLoop) {
                SQLite::Statement brace(projectDb,"INSERT INTO session_state(key,value) VALUES('transport.loop',?)");
                brace.bind(1,Payload{{"on",true},{"start",0},{"end",32*quarter}}.dump());
                brace.exec();
            }
        }
        store.reset();
        StoreError error{};
        store = Store::open(folder.path() / "song.adi",error);
        require(static_cast<bool>(store),"reopen independent saved source End and physical Loop pins");

        Session session;
        session.graph().setFadeFrames(0);
        require(session.load(*store,{}, {2,rate,blockFrames}),"load the native pinned paged loop");
        require(session.problems().empty(),"the original pinned loop has PCM");
        std::vector<float> heard(followStop + blockFrames);
        Playback playback{session,heard};
        playback.paged = true;
        scene(*store,session,10);
        if (publicEnd) {
            playback.through(elapsed-1);
            const auto run = trackState(session).run;
            require(run && session.postLaunchClipGainEdit({1,101,session.launchIncarnation(),run,liveGain,ClipUpdateRate::None}),
                    "preserve live gain across the public loop End handover");
        }
        playback.through(elapsed);
        const auto before = trackState(session);
        const auto oldSwaps = session.graph().stats().swaps;
        require(edit != Edit::ArrangementLoop || session.transport().looping(),
                "activate the saved Arrangement brace around the held playhead");
        require(before.clip == 101 && before.run > 0 && before.completedLoops == 1 &&
                session.transport().position() == elapsed && heard[elapsed - 1] == source[cursor - 1]*liveGain,
                "the adopted loop is held after a wrap at a validated late source position");

        auto& db = store->db();
        if (publicEnd) {
            const auto originalEndTick = db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64();
            OpRequest marker;
            marker.opType = "clip.setEndMarker";
            marker.payload = {{"id",101},{"ticks",adi::edit::TimeMap(db).ticks(ns(newEnd))}};
            require(OpJournal(*store).commit(marker).ok,"persist the independent End through the real marker command");
            SQLite::Statement pins(db,"SELECT content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns "
                                      "FROM clip_playback_details WHERE clip_id=101");
            require(pins.executeStep() && pins.getColumn(0).getInt64() == ns(start) &&
                    pins.getColumn(1).getInt64() == ns(newEnd) && pins.getColumn(2).getInt64() == ns(loopBegin) &&
                    pins.getColumn(3).getInt64() == ns(loopEnd) &&
                    db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64() != originalEndTick,
                    "the public End command changes the End projection while keeping the exact Start and Loop pins");
        } else {
            SQLite::Statement endPin(db,"UPDATE clip_playback_details SET source_end_ns=? WHERE clip_id=101");
            endPin.bind(1,ns(newEnd));
            endPin.exec();
        }
        if (edit == Edit::LoopAnchor || edit == Edit::PublicBrace) {
            SQLite::Statement changed(db,"UPDATE clip_playback_details SET loop_end_ns=? WHERE clip_id=101");
            changed.bind(1,ns(loopEnd + 1200));
            changed.exec();
        }
        if (edit == Edit::PublicLoopCommand || edit == Edit::PublicSettings) {
            OpRequest changed;
            if (edit == Edit::PublicLoopCommand) {
                changed.opType = "clip.setLoop";
                changed.payload = {{"id",101},{"on",true},{"start",quarter},{"length",5*quarter}};
            } else {
                changed.opType = "session.setLaunchSettings";
                changed.payload = {{"clip",101},{"velocity",.25}};
            }
            require(OpJournal(*store).commit(changed).ok,"alter the saved loop geometry or launch settings");
        }
        if (edit == Edit::Unavailable)
            db.exec("UPDATE media_files SET rel_path='missing-loop.wav' WHERE id=101");
        if (edit == Edit::NoPhysicalLoop)
            db.exec("UPDATE clip_playback_details SET loop_begin_ns=NULL,loop_end_ns=NULL WHERE clip_id=101");
        SQLite::Statement clock(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,150)");
        clock.bind(1,clockTick);
        clock.exec();
        require(session.refresh(*store),"ready the saved source End and the edited authored clock");
        require(session.beginRender().bpmAtTick(clockTick) == 120 && session.graph().stats().swaps == oldSwaps,
                "the rolling publication cannot replace the adopted pager");
        const auto locateRoundTrip = [&] {
            session.transport().locate(elapsed + 379);
            session.transport().locate(elapsed);
        };
        session.transport().play(false);
        if (edit == Edit::LocateBefore) locateRoundTrip();
        playback.through(elapsed + 1);
        const auto paused = trackState(session);
        const auto adoptedClock = session.beginRender().bpmAtTick(clockTick);
        (void)session.graph().collect();
        const bool correctHandover = session.transport().position() == elapsed && paused.run == before.run &&
            paused.completedLoops == before.completedLoops && paused.sourceTick == before.sourceTick &&
            (adopts ? (adoptedClock == 150 && session.graph().stats().swaps > oldSwaps)
                    : (adoptedClock == 120 && session.graph().stats().swaps == oldSwaps));

        if (edit == Edit::LocateAfter) locateRoundTrip();
        session.transport().play();
        const auto heardFirst = playback.first;
        const auto lastSample = adopts ? followStop : elapsed + 64;
        const auto outputAtEnd = heardFirst + lastSample - elapsed;
        playback.through(outputAtEnd);
        if (edit == Edit::TiedStop || edit == Edit::TiedBack || edit == Edit::TiedRetrigger) {
            require(session.transport().position() == followStop && trackState(session).run == before.run,
                    "queue user intent at the pending physical Follow sample");
            OpRequest user;
            user.opType = edit == Edit::TiedStop ? "session.stopTrack" :
                edit == Edit::TiedBack ? "session.backToArrangement" : "session.launchClip";
            user.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
            if (edit == Edit::TiedRetrigger) {
                user.payload["clip"] = 101;
                user.payload["scene"] = 10;
            }
            require(OpJournal(*store).commit(user).ok,"submit tied user intent to the real Session");
        }
        playback.through(outputAtEnd + 1);
        std::int64_t different = 0;
        for (auto position = elapsed; position < lastSample; ++position) {
            if (heard[static_cast<std::size_t>(heardFirst + position - elapsed)] !=
                source[static_cast<std::size_t>(physicalAt(position))]*liveGain) ++different;
        }
        const auto endState = trackState(session);
        const auto endFrame = heard[static_cast<std::size_t>(outputAtEnd)];
        const bool endEdge = playback.count == 2 && playback.edges[1].sample == followStop;
        bool validEnd = endState.clip == 101 && endState.run == before.run && endState.completedLoops == 1;
        if (abandonsFollow)
            validEnd = endState.clip == 101 && endState.run == before.run && endState.completedLoops == 4 &&
                playback.count == 1 && endFrame == source[loopBegin];
        else if (edit == Edit::TiedRetrigger)
            validEnd = endEdge && playback.edges[1].newClip == 101 && endState.clip == 101 &&
                endState.run != before.run && endState.completedLoops == 0 && endFrame == source[start];
        else if (adopts)
            validEnd = endEdge && playback.edges[1].newClip == 0 && endState.clip == 0 && endFrame == 0 &&
                endState.source == (edit == Edit::TiedBack ? LaunchTrackSource::Arrangement : LaunchTrackSource::Silence);

        bool validStop = true;
        if (!adopts) {
            OpRequest stop;
            stop.opType = "session.stopTrack";
            stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
            require(OpJournal(*store).commit(stop).ok,"explicitly Stop the protected outdated loop");
            playback.through(playback.first + 2);
            validStop = trackState(session).clip == 0 &&
                session.beginRender().bpmAtTick(clockTick) == 150;
        }
        const bool exact = correctHandover && different == 0 && validEnd && validStop &&
            callbackAllocations == 0 && audio::callbackFileIo.load() == 0;
        std::printf("Paused pinned Loop End %s old %d new %d cursor %d clock %.0f, "
                    "lap %llu, differing PCM %lld, transition sample %lld, valid decision %d, exact %d\n",
                    label,initialEnd,newEnd,cursor,adoptedClock,
                    static_cast<unsigned long long>(paused.completedLoops), static_cast<long long>(different),
                    static_cast<long long>(playback.count > 1 ? playback.edges[1].sample : -1),validEnd && validStop,exact);
        all = all && exact;
    }
    require(all,"paused pinned Loop source End edits keep the same native reader and linked Follow boundary");
}

void pausedPhysicalLoopEdit() {
    constexpr auto start = 2400, loopBegin = 6000, loopEnd = 144000, sourceEnd = 194400;
    constexpr auto trimmedBegin = 7200, trimmedEnd = 132000, heldFrame = 102400;
    constexpr auto elapsed = loopEnd - start + heldFrame - loopBegin;
    constexpr auto rekeyedBeginFrame = trimmedBegin + (elapsed - (loopEnd - start)) % (loopEnd - trimmedBegin);
    constexpr auto rekeyedEndFrame = loopBegin + (elapsed - (trimmedEnd - start)) % (trimmedEnd - loopBegin);
    constexpr auto oldWrap = elapsed + loopEnd - heldFrame;
    constexpr auto ns = [](std::int64_t frame) { return (frame * 1000000000 + rate / 2) / rate; };
    struct Case {
        const char* name;
        std::int64_t beginNs, endNs;
        int beginFrame, endFrame;
        bool sameBeginTick, sameEndTick;
    };
    constexpr auto cases = std::array{
        Case{"equivalent-begin", ns(loopBegin) + 1, ns(loopEnd), loopBegin, loopEnd, true, true},
        Case{"different-begin-tick", ns(loopBegin) + 1000, ns(loopEnd), loopBegin, loopEnd, false, true},
        Case{"different-begin-frame", ns(trimmedBegin), ns(loopEnd), trimmedBegin, loopEnd, false, true},
        Case{"equivalent-end", ns(loopBegin), ns(loopEnd) + 1, loopBegin, loopEnd, true, true},
        Case{"different-end-tick", ns(loopBegin), ns(loopEnd) + 1000, loopBegin, loopEnd, true, false},
        Case{"different-end-frame", ns(loopBegin), ns(trimmedEnd), loopBegin, trimmedEnd, true, false},
        Case{"equivalent-both", ns(loopBegin) + 1, ns(loopEnd) + 1, loopBegin, loopEnd, true, true}
    };
    std::vector<float> source(240000);
    for (std::size_t frame = 0; frame < source.size(); ++frame) {
        const auto value = .125f + static_cast<float>((frame * 413u + 153u) % 521u) / 2048.f;
        source[frame] = frame % 2u == 0 ? value : -value;
    }
    source[heldFrame] = .625f;
    source[rekeyedBeginFrame] = -.375f;
    source[rekeyedEndFrame] = -.375f;
    source[trimmedBegin] = .875f;
    source[loopBegin] = -.75f;

    for (const auto& testCase : cases) {
        test::TempDirectory folder{"paused-physical-loop",testCase.name};
        auto store = residentLegacyRawSlot(folder,source,false,false);
        pinUnwarpedOneShot(*store,ns(start),ns(sourceEnd-start));
        {
            auto& db = store->db();
            SQLite::Statement loop(db,"UPDATE clips SET loop_enabled=1,loop_start_ticks=?,loop_len_ticks=? WHERE id=101");
            loop.bind(1,quarter/4);
            loop.bind(2,6*quarter-quarter/4);
            loop.exec();
            SQLite::Statement pins(db,"UPDATE clip_playback_details SET loop_begin_ns=?,loop_end_ns=? WHERE clip_id=101");
            pins.bind(1,ns(loopBegin));
            pins.bind(2,ns(loopEnd));
            pins.exec();
        }
        store.reset();
        StoreError error{};
        store = Store::open(folder.path()/"song.adi",error);
        require(static_cast<bool>(store),"reopen the signed WAV and pinned physical loop");

        Session session;
        session.graph().setFadeFrames(0);
        require(session.load(*store,{}, {2,rate,blockFrames}) && session.problems().empty(),"load signed native paged loop");
        std::vector<float> heard(oldWrap + loopEnd - start + 2 * blockFrames);
        Playback playback{session,heard};
        playback.paged = true;
        scene(*store,session,10);
        playback.through(elapsed);
        const auto before = trackState(session);
        const auto* bank = TimedSceneOverlayTestAccess::loopEditBank(session,elapsed);
        const auto* clip = bank ? bank->clip(101) : nullptr;
        auto* reader = clip ? clip->pageReader() : nullptr;
        require(reader && bank->view().slots.size()==1 && before.run && before.completedLoops==1 &&
                session.transport().position()==elapsed && heard[elapsed-1]==source[heldFrame-1],
                "validate the adopted original reader and held phase after a physical wrap");
        const auto originalSlot = bank->view().slots.front();
        require(originalSlot.physicalStartFrame==start && originalSlot.physicalFrames==sourceEnd-start &&
                originalSlot.physicalLoopBeginFrame==loopBegin && originalSlot.physicalLoopEndFrame==loopEnd,
                "validate original physical extent");
        session.transport().play(false);
        playback.through(elapsed+1);
        const auto swaps = session.graph().stats().swaps;
        require(heard[elapsed]==0 && trackState(session).run==before.run,"ordinary Pause is silent and keeps the run");

        // The public loop command clears both absolute pins. Keep the
        // remainder of the authored geometry fixed in the saved model.
        SQLite::Statement update(store->db(),"UPDATE clip_playback_details "
                                             "SET loop_begin_ns=?,loop_end_ns=? WHERE clip_id=101");
        update.bind(1,testCase.beginNs);
        update.bind(2,testCase.endNs);
        update.exec();
        require(session.refresh(*store),"prepare the saved physical loop edit at the same clock");
        const auto* pending = TimedSceneOverlayTestAccess::loopEditBank(session,elapsed,true);
        const auto* pendingClip = pending ? pending->clip(101) : nullptr;
        require(pendingClip && pendingClip->pageReader() && pending->view().slots.size()==1,
                "build the real pending paged candidate");
        const auto nextSlot = pending->view().slots.front();
        require(nextSlot.physicalStartFrame==start && nextSlot.physicalFrames==sourceEnd-start &&
                nextSlot.physicalLoopBeginFrame==testCase.beginFrame && nextSlot.physicalLoopEndFrame==testCase.endFrame &&
                (nextSlot.loopStartTick==originalSlot.loopStartTick)==testCase.sameBeginTick &&
                (nextSlot.loopEndTick==originalSlot.loopEndTick)==testCase.sameEndTick,
                "distinguish changed physical bounds, different projected ticks, and equivalent loop edits");
        const bool equivalent = testCase.sameBeginTick && testCase.sameEndTick &&
            testCase.beginFrame == loopBegin && testCase.endFrame == loopEnd;
        const bool sameReader = pendingClip->pageReader()==reader;
        playback.through(playback.first+1);
        const auto paused = trackState(session);
        const auto* adopted = TimedSceneOverlayTestAccess::loopEditBank(session,elapsed);
        const bool handover = session.graph().stats().swaps>swaps;
        if (sameReader!=equivalent || handover!=equivalent)
            std::fprintf(stderr,"%s pending original reader %d, paused graph adoption %d\n",
                         testCase.name,sameReader,handover);
        require(sameReader==equivalent,"only the equivalent frame and tick can reuse the original opened reader");
        require(handover==equivalent &&
                adopted && adopted->clip(101) && adopted->clip(101)->pageReader()==reader &&
                session.transport().position()==elapsed && paused.run==before.run &&
                paused.completedLoops==1 && paused.sourceTick==before.sourceTick,
                "equivalent loop pins publish during Pause, preserving the run and its original reader");

        session.transport().play();
        const auto resumed = playback.first;
        playback.through(resumed + oldWrap - elapsed + 1);
        for (auto sample = elapsed; sample < oldWrap; ++sample)
            require(heard[static_cast<std::size_t>(resumed+sample-elapsed)]==source[static_cast<std::size_t>(heldFrame+sample-elapsed)],
                    "resumed signed audio follows the held frame to the original wrap");
        require(heard[static_cast<std::size_t>(resumed)]==.625f &&
                heard[static_cast<std::size_t>(resumed+oldWrap-elapsed)]==source[loopBegin] &&
                trackState(session).run==before.run && trackState(session).completedLoops==2 &&
                reader->underrunSamples()==0,
                "same signed phase and original exact wrap, without a rekey or underrun");

        OpRequest stop;
        stop.opType = "session.stopTrack";
        stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
        const auto stopSample = session.transport().position();
        const auto stopOutput = static_cast<std::size_t>(playback.first);
        require(OpJournal(*store).commit(stop).ok,"submit explicit Stop to the running loop");
        playback.through(playback.first+2);
        require(trackState(session).clip==0 && playback.count==2 && playback.edges[1].sample==stopSample && heard[stopOutput]==0,
                "explicit Stop cuts the old run on its target sample");
        scene(*store,session,10);
        const auto fresh = playback.first;
        const auto freshLap = testCase.endFrame - start;
        playback.through(fresh+freshLap+1);
        require(playback.count==3 && trackState(session).run!=before.run && trackState(session).completedLoops==1 &&
                heard[static_cast<std::size_t>(fresh)]==source[start] &&
                heard[static_cast<std::size_t>(fresh+freshLap-1)]==source[static_cast<std::size_t>(testCase.endFrame-1)] &&
                heard[static_cast<std::size_t>(fresh+freshLap)]==source[static_cast<std::size_t>(testCase.beginFrame)],
                "the fresh run wraps to the saved Loop Begin at the saved Loop End");
        require(callbackAllocations==0 && audio::callbackFileIo.load()==0,"physical loop paths allocate and read off callback");
        std::printf("Paused physical loop %s frames %d..%d, tick deltas %lld / %lld, %d exact resumed samples\n",
                    testCase.name,testCase.beginFrame,testCase.endFrame,
                    static_cast<long long>(nextSlot.loopStartTick-originalSlot.loopStartTick),
                    static_cast<long long>(nextSlot.loopEndTick-originalSlot.loopEndTick),oldWrap-elapsed+1);
    }
}

void pausedPinnedStart(std::string_view filter = {}) {
    struct Case {
        std::string_view name;
        int oldStart, newStart, held;
        bool adopts = false;
    };
    constexpr auto cases = std::array{
        Case{"covered",2400,3840,122400,true},
        Case{"at-held",2400,4200,4200},
        Case{"past-held",2400,4201,4200},
        Case{"uncovered-page",7700,8000,122400},
        Case{"changed-gain",2400,3840,122400},
        Case{"changed-config",2400,3840,122400},
        Case{"changed-source",2400,3840,122400},
        Case{"seek-before-adoption",2400,3840,122400},
    };
    constexpr int fileFrames = 264000, end = 194400;
    constexpr auto ns = [](std::int64_t frame) { return (frame * 1000000000 + rate / 2) / rate; };
    std::vector<float> source(fileFrames);
    for (std::size_t index = 0; index < source.size(); ++index)
        source[index] = .25f + static_cast<float>(index % 349) * .0005f;
    bool all = true;
    for (const auto test : cases) {
        if (!filter.empty() && filter != test.name) continue;
        const auto elapsed = test.held - test.oldStart;
        const auto remaining = end - test.held;
        const auto seek = test.name == "seek-before-adoption" ? 237 : 0;
        const auto liveGain = test.adopts ? .75f : 1.f;
        test::TempDirectory folder{"paused-pinned-start",test.name.data()};
        auto store = residentLegacyRawSlot(folder,source,false,false);
        pinUnwarpedOneShot(*store,ns(test.oldStart),ns(end-test.oldStart));
        store.reset();
        StoreError error{};
        store = Store::open(folder.path()/"song.adi",error);
        require(static_cast<bool>(store),"reopen the pinned one-shot before editing Start");
        auto& db = store->db();
        const auto oldEnd = db.execAndGet("SELECT source_end_ns FROM clip_playback_details WHERE clip_id=101").getInt64();
        Session session;
        session.graph().setFadeFrames(0);
        require(session.load(*store,{}, {2,rate,blockFrames}) && session.problems().empty(),
                "load the long raw native slot with its old Start");
        std::vector<float> heard(2*fileFrames+blockFrames);
        Playback playback{session,heard};
        playback.paged = true;
        scene(*store,session,10);
        playback.through(elapsed-1);
        const auto before = trackState(session);
        if (test.adopts)
            require(session.postLaunchClipGainEdit({1,101,session.launchIncarnation(),before.run,liveGain,ClipUpdateRate::None}),
                    "post a live gain on the launched old reader");
        playback.through(elapsed);
        require(before.clip == 101 && before.run && playback.count == 1 && playback.edges[0].sample == 0 &&
                session.transport().position() == elapsed && trackState(session).remainingSamples == remaining &&
                heard[static_cast<std::size_t>(elapsed-1)] == source[static_cast<std::size_t>(test.held-1)]*liveGain,
                "verify the held absolute cursor against the old native PCM");
        const auto swaps = session.graph().stats().swaps;
        session.transport().play(false);
        OpRequest marker;
        marker.opType = "clip.setStartMarker";
        marker.payload = {{"id",101},{"ticks",std::int64_t{test.newStart}*quarter/(rate/2)}};
        require(OpJournal(*store).commit(marker).ok,"persist Start through the public marker operation");
        if (test.name == "changed-config") {
            OpRequest config;
            config.opType = "session.setLaunchSettings";
            config.payload = {{"clip",101},{"velocity",.25}};
            require(OpJournal(*store).commit(config).ok,"also change saved launch velocity");
        }
        if (test.name == "changed-gain")
            db.exec("UPDATE clips SET gain_db=-6.020599913279624 WHERE id=101");
        if (test.name == "changed-source") {
            const auto file = folder.path()/"replacement.wav";
            std::vector<float> replacement = source;
            for (auto& sample : replacement) sample = -sample;
            audio::WavWriter wav(file,rate,1,audio::WavFormat::Float32);
            wav.write(replacement.data(),static_cast<std::uint32_t>(replacement.size()));
            wav.close();
            const auto hash = media::blake3File(file);
            require(static_cast<bool>(hash),"hash the replacement opened source");
            SQLite::Statement media(db,"UPDATE media_files SET rel_path='replacement.wav',hash_blake3=? WHERE id=101");
            media.bind(1,hash.hex);
            media.exec();
        }
        const auto savedStart = db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=101").getInt64();
        require(std::llround(static_cast<double>(savedStart)*rate/1e9) == test.newStart &&
                db.execAndGet("SELECT source_end_ns FROM clip_playback_details WHERE clip_id=101").getInt64() == oldEnd,
                "save the requested physical Start without moving the physical End");
        SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,150)");
        tempo.bind(1,quarter);
        tempo.exec();
        require(session.refresh(*store),"offer the saved Start under a changed clock");
        if (seek) session.transport().locate(elapsed+seek);
        playback.through(playback.first+1);
        const auto held = trackState(session);
        const auto adoptedClock = session.beginRender().bpmAtTick(quarter);
        const bool adopted = adoptedClock == 150 && session.graph().stats().swaps > swaps;
        const auto resume = playback.first;
        session.transport().play();
        playback.through(resume+1);
        const auto resumed = trackState(session);
        playback.through(resume+remaining+1);
        std::int64_t mismatch = -1;
        for (int frame = 0; frame < remaining && mismatch < 0; ++frame)
            if (heard[static_cast<std::size_t>(resume+frame)] != source[static_cast<std::size_t>(test.held+frame)]*liveGain) mismatch = frame;
        const auto stop = elapsed+seek+remaining;
        const auto tail = trackState(session);
        const auto stoppedAt = playback.count == 2 && playback.edges[1].newClip == 0 ? playback.edges[1].sample : -1;
        bool exact = adopted == test.adopts && (test.adopts || adoptedClock == 120) &&
            held.run == before.run && held.remainingSamples == remaining && resumed.run == before.run &&
            resumed.remainingSamples == remaining-1 && mismatch < 0 && stoppedAt == stop &&
            heard[static_cast<std::size_t>(resume+remaining)] == 0 && tail.clip == 0;
        playback.through(playback.first+1);
        const auto restart = playback.first;
        scene(*store,session,10);
        playback.through(restart+blockFrames);
        const auto restartGain = test.name == "changed-gain" ? .5f : test.name == "changed-source" ? -1.f : 1.f;
        const auto expectedRestart = source.begin()+test.newStart;
        const bool fresh = std::equal(expectedRestart,expectedRestart+blockFrames,heard.begin()+restart,
            [restartGain](float expected,float actual) { return expected*restartGain == actual; });
        exact = exact && fresh && callbackAllocations == 0 && audio::callbackFileIo.load() == 0;
        std::printf("Pinned Start %.*s old %d new %d held %d clock %.0f, run %llu/%llu, first mismatch %lld, "
                    "Stop %lld/%d, fresh Start %d, allocations %u, file I/O %u, exact %d\n",
            static_cast<int>(test.name.size()),test.name.data(),test.oldStart,test.newStart,test.held,adoptedClock,
            static_cast<unsigned long long>(before.run),static_cast<unsigned long long>(resumed.run),
            static_cast<long long>(mismatch),static_cast<long long>(stoppedAt),stop,fresh,callbackAllocations,
            audio::callbackFileIo.load(),exact);
        all = all && exact;
    }
    require(all,"a paused saved Start behind the cursor preserves the held native run and exact End");
}

void pausedPinnedStartChain() {
    constexpr int fileFrames = 264000, originalStart = 2400, originalEnd = 194400, cursor = 122400;
    constexpr int parkedAt = cursor-originalStart, secondStart = 3840, thirdStart = 6120, locatedStart = 7200;
    constexpr int shorterEnd = 149917;
    constexpr float liveGain = .625f;
    constexpr auto ns = [](std::int64_t frame) { return (frame * 1000000000 + rate / 2) / rate; };
    std::vector<float> source(fileFrames);
    for (std::size_t index = 0; index < source.size(); ++index)
        source[index] = .25f + static_cast<float>(index % 349) * .0005f;
    bool all = true;
    for (const std::string_view label : {"pin-end","public-end","public-end-changed-config","stop-at-end","locate"}) {
        const bool locate = label == "locate";
        const bool tiedStop = label == "stop-at-end";
        const bool changedConfig = label == "public-end-changed-config";
        const bool publicEnd = label == "public-end" || changedConfig;
        const bool defers = locate || changedConfig;
        const int seek = locate ? 237 : 0;
        const int wantedEnd = locate ? originalEnd : tiedStop ? cursor : shorterEnd;
        const int remainder = (defers ? originalEnd : wantedEnd)-cursor;
        test::TempDirectory folder{"paused-pinned-start-chain",label.data()};
        auto store = residentLegacyRawSlot(folder,source,false,false);
        pinUnwarpedOneShot(*store,ns(originalStart),ns(originalEnd-originalStart));
        store.reset();
        StoreError error{};
        store = Store::open(folder.path()/"song.adi",error);
        require(static_cast<bool>(store),"reopen the saved native Start and End before launching");
        auto& db = store->db();
        const auto originalSavedEnd = db.execAndGet(
            "SELECT source_end_ns FROM clip_playback_details WHERE clip_id=101").getInt64();
        Session session;
        session.graph().setFadeFrames(0);
        require(session.load(*store,{}, {2,rate,blockFrames}) && session.problems().empty(),
                "load and prime the real paged source");
        std::vector<float> pcm(2*fileFrames+blockFrames);
        Playback play{session,pcm};
        play.paged = true;
        scene(*store,session,10);
        play.through(parkedAt-1);
        const auto run = trackState(session).run;
        require(run && session.postLaunchClipGainEdit({1,101,session.launchIncarnation(),run,liveGain,ClipUpdateRate::None}),
                "put a live gain on the original run");
        play.through(parkedAt);
        require(play.count == 1 && pcm[parkedAt-1] == source[cursor-1]*liveGain &&
                trackState(session).remainingSamples == originalEnd-cursor, "verify exact old held phase on the original reader");
        session.transport().play(false);
        const auto swaps = session.graph().stats().swaps;
        const auto changeClock = [&](double bpm) {
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,?) "
                                      "ON CONFLICT(pos_ticks) DO UPDATE SET bpm=excluded.bpm");
            tempo.bind(1,quarter);
            tempo.bind(2,bpm);
            tempo.exec();
            require(session.refresh(*store),"publish saved geometry and a new ordinary clock");
        };
        const auto saveStart = [&](int frame,double clock) {
            OpRequest marker;
            marker.opType = "clip.setStartMarker";
            marker.payload = {{"id",101},{"ticks",std::int64_t{frame}*quarter/(rate/2)}};
            require(OpJournal(*store).commit(marker).ok,"persist Start through the normal marker operation");
            changeClock(clock);
        };
        const auto clock = [&] { return session.beginRender().bpmAtTick(quarter); };
        const auto advancePausedGraph = [&] {
            play.through(play.first+1);
            require(!session.transport().playing() && session.transport().position() == parkedAt &&
                    trackState(session).run == run && play.count == 1,
                    "the same run and physical playhead remain held while the clock offer settles");
        };
        saveStart(3000,145);
        saveStart(secondStart,150);
        require(session.graph().stats().swaps == swaps,"the first Start offer is superseded before driver observation");
        advancePausedGraph();
        require(clock() == 150 && session.graph().stats().swaps == swaps+1,"only the 150 BPM Start offer was adopted");
        (void)session.graph().collect();
        saveStart(thirdStart,155);
        advancePausedGraph();
        require(clock() == 155 && session.graph().stats().swaps == swaps+2 &&
                db.execAndGet("SELECT source_end_ns FROM clip_playback_details WHERE clip_id=101").getInt64() == originalSavedEnd,
                "the second actual Start adoption keeps the saved native End");
        (void)session.graph().collect();

        const auto oldStartNs = db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=101").getInt64();
        const auto oldEndTick = db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64();
        if (locate) {
            saveStart(locatedStart,160);
            session.transport().locate(parkedAt+seek);
            play.through(play.first+1);
        } else {
            if (publicEnd) {
                OpRequest marker;
                marker.opType = "clip.setEndMarker";
                marker.payload = {{"id",101},{"ticks",adi::edit::TimeMap(db).ticks(ns(wantedEnd))}};
                require(OpJournal(*store).commit(marker).ok,"persist End through the normal marker operation");
            } else {
                SQLite::Statement pin(db,"UPDATE clip_playback_details SET source_end_ns=? WHERE clip_id=101");
                pin.bind(1,ns(wantedEnd));
                pin.exec();
            }
            const auto savedEnd = db.execAndGet("SELECT source_end_ns FROM clip_playback_details WHERE clip_id=101").getInt64();
            require(std::llround(static_cast<double>(savedEnd)*rate/1e9) == wantedEnd &&
                    db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=101").getInt64() == oldStartNs,
                    "the covered End operation preserves the exact Start pin");
            if (publicEnd)
                require(db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=101").getInt64() != oldEndTick,
                        "the normal End operation also projects the new boundary to saved musical ticks");
            if (changedConfig) {
                OpRequest config;
                config.opType = "session.setLaunchSettings";
                config.payload = {{"clip",101},{"velocity",.25}};
                require(OpJournal(*store).commit(config).ok,"also change saved launch velocity");
            }
            changeClock(160);
            advancePausedGraph();
        }
        const auto finalClock = clock();
        const auto finalSwaps = session.graph().stats().swaps;
        (void)session.graph().collect();
        if (tiedStop) {
            std::array<OpRequest,2> commands;
            commands[0].opType = "session.launchClip";
            commands[0].payload = {{"track",1},{"clip",101},{"scene",10},{"incarnation",session.launchIncarnation()}};
            commands[1].opType = "session.stopTrack";
            commands[1].payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
            require(OpJournal(*store).commit(commands).ok,"queue a relaunch and Stop tied with the held End at resume");
        }
        const auto resume = play.first;
        session.transport().play();
        play.through(resume+1);
        const auto resumed = trackState(session);
        play.through(resume+originalEnd-cursor+1);
        std::int64_t mismatch = -1;
        for (int frame = 0; frame < remainder && mismatch < 0; ++frame)
            if (pcm[static_cast<std::size_t>(resume+frame)] != source[static_cast<std::size_t>(cursor+frame)]*liveGain)
                mismatch = frame;
        const auto expectedStop = parkedAt+seek+remainder;
        const auto stop = play.count == 2 && play.edges[1].newClip == 0 ? play.edges[1].sample : -1;
        bool exact = finalClock == (defers ? 155 : 160) && finalSwaps == swaps+(defers ? 2u : 3u) &&
            mismatch < 0 && stop == expectedStop && pcm[static_cast<std::size_t>(resume+remainder)] == 0 &&
            trackState(session).clip == 0 &&
            (tiedStop ? resumed.clip == 0 : resumed.run == run && resumed.remainingSamples == remainder-1);
        const auto restart = play.first;
        scene(*store,session,10);
        play.through(restart+blockFrames);
        const auto expected = source.begin()+(locate ? locatedStart : thirdStart);
        const bool freshStart = std::equal(expected,expected+blockFrames,pcm.begin()+restart);
        exact = exact && freshStart && callbackAllocations == 0 && audio::callbackFileIo.load() == 0;
        std::printf("Pinned Start chain %.*s clock %.0f, swaps %llu/%llu, held %d, run %llu/%llu, "
                    "mismatch %lld, Stop %lld/%d, restart %d, allocations %u, I/O %u, exact %d\n",
            static_cast<int>(label.size()),label.data(),finalClock,static_cast<unsigned long long>(swaps),
            static_cast<unsigned long long>(finalSwaps),cursor,static_cast<unsigned long long>(run),
            static_cast<unsigned long long>(resumed.run),static_cast<long long>(mismatch),static_cast<long long>(stop),
            expectedStop,freshStart,callbackAllocations,audio::callbackFileIo.load(),exact);
        all = all && exact;
    }
    require(all,"each observed Start adjusts the held phase exactly once and a covered End keeps that run");
}

void pausedPinnedEnd() {
    enum class Edit {Shorten, Tie, Behind, Regrow, Extend, ChangedStart, ChangedGain, DifferentHeldReader,
                     MissingPins, InvalidEnd, Muted};
    constexpr auto fileFrames=264000;
    constexpr auto start=2400, initialEnd=194400, cursor=122400, elapsed=cursor-start;
    constexpr auto stepTick=quarter;
    constexpr auto ns=[](std::int64_t f) { return (f*1000000000+rate/2)/rate; };
    std::vector<float> source(fileFrames);
    for (std::size_t index=0;index<source.size();++index)
        source[index]=.25f + static_cast<float>(index%349)*.0005f;
    bool all=true;
    for (const auto edit:{Edit::Shorten,Edit::Tie,Edit::Behind,Edit::Regrow,Edit::Extend,Edit::ChangedStart,Edit::ChangedGain,Edit::DifferentHeldReader,
                          Edit::MissingPins,Edit::InvalidEnd,Edit::Muted}) {
        const char* label=std::array{"shorten","tie","behind","covered-regrow","extend","changed-start","changed-gain","different-held-reader",
                                   "missing-pins","invalid-end","muted"}[
            static_cast<std::size_t>(edit)];
        const bool muted = edit == Edit::Muted;
        const bool malformed = edit == Edit::MissingPins || edit == Edit::InvalidEnd;
        const bool adopted = !malformed && edit!=Edit::Extend && edit!=Edit::ChangedStart &&
            edit!=Edit::ChangedGain && edit!=Edit::DifferentHeldReader;
        auto end=cursor+2617;
        if(edit==Edit::Tie) end=cursor;
        if(edit==Edit::Behind) end=cursor-111;
        if(edit==Edit::Extend) end=initialEnd+27317;
        test::TempDirectory folder{"pinned-end",label};
        auto store=residentLegacyRawSlot(folder,source,false,false);
        pinUnwarpedOneShot(*store,ns(start),ns(initialEnd-start));
        store.reset();
        StoreError error{};
        store=Store::open(folder.path()/"song.adi",error);
        require(static_cast<bool>(store),"reopen actual saved pins");
        auto& db=store->db();
        Session session;
        session.graph().setFadeFrames(0);
        require(session.load(*store,{}, {2,rate,blockFrames}),"load a longer-than-warm-aperture pinned paged slot");
        require(session.problems().empty(),"initial pager has no problems");
        std::vector<float> heard(2*fileFrames+4096);
        Playback playback{session,heard};
        playback.paged=true;
        scene(*store,session,10);
        playback.through(elapsed);
        const auto before=trackState(session);
        auto oldSwaps=session.graph().stats().swaps;
        require(before.clip==101 && before.run>0 && before.remainingSamples==initialEnd-cursor &&
                session.transport().position()==elapsed && heard[elapsed-1]==source[cursor-1],
                "initial physical cursor is validated by dense PCM and exact distance to End");

        const auto saveEnd=[&](std::int64_t target,double clock) {
            SQLite::Statement pins(db,"UPDATE clip_playback_details SET source_end_ns=? WHERE clip_id=101");
            pins.bind(1,ns(target));
            pins.exec();
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,?) "
                                      "ON CONFLICT(pos_ticks) DO UPDATE SET bpm=excluded.bpm");
            tempo.bind(1,stepTick);
            tempo.bind(2,clock);
            tempo.exec();
        };
        auto prefixClock=120.;
        auto liveGain=1.f;
        if(edit==Edit::Regrow) {
            liveGain=.75f;
            require(session.postLaunchClipGainEdit({1,101,session.launchIncarnation(),before.run,liveGain,ClipUpdateRate::None}),
                    "keep a live gain on the actual raw run across both End changes");
        }
        auto playhead=playback.first;
        if(edit==Edit::DifferentHeldReader) {
            db.exec("UPDATE clips SET gain_db=-6.020599913279624 WHERE id=101");
            saveEnd(initialEnd,140);
            require(session.refresh(*store),"stage a same-geometry, changed-gain bank");
            session.transport().play(false);
            playback.through(++playhead);
            require(trackState(session).run==before.run && session.beginRender().bpmAtTick(stepTick)==140,
                    "the declared current bank has changed, while the actual 120 BPM raw reader lease remains");
            oldSwaps=session.graph().stats().swaps;
            prefixClock=140;
        }
        saveEnd(end,150);
        if(edit==Edit::ChangedStart) db.exec("UPDATE clip_playback_details SET content_offset_ns=80000000 WHERE clip_id=101");
        if(edit==Edit::ChangedGain) db.exec("UPDATE clips SET gain_db=-6.020599913279624 WHERE id=101");
        if(edit==Edit::MissingPins)
            db.exec("UPDATE clip_playback_details SET source_end_ns=NULL WHERE clip_id=101");
        if(edit==Edit::InvalidEnd)
            db.exec("UPDATE clip_playback_details SET source_end_ns=25000000 WHERE clip_id=101");
        if(muted) db.exec("UPDATE clips SET muted=1 WHERE id=101");
        require(session.refresh(*store),"publish the saved End with a new clock");
        require(session.beginRender().bpmAtTick(stepTick)==prefixClock &&
                session.graph().stats().swaps==oldSwaps,"a rolling End change cannot silently switch reader");
        session.transport().play(false);
        playback.through(++playhead);
        auto actualClock=session.beginRender().bpmAtTick(stepTick);
        bool exact=session.transport().position()==elapsed && trackState(session).run==before.run &&
            (adopted ? actualClock==150 && session.graph().stats().swaps>oldSwaps
                     : actualClock==prefixClock && session.graph().stats().swaps==oldSwaps);
        (void)session.graph().collect();

        if(edit==Edit::Regrow) {
            const auto prior=actualClock;
            end=cursor+40037;
            saveEnd(end,155);
            require(session.refresh(*store),"regrow only inside the original held reader coverage");
            playback.through(playback.first+1);
            actualClock=session.beginRender().bpmAtTick(stepTick);
            exact=exact && prior==150 && actualClock==155 && trackState(session).run==before.run;
            (void)session.graph().collect();
        }
        const auto resume=playback.first;
        session.transport().play();
        const auto expectedStop=muted ? 0 : adopted ? std::max(0,end-cursor) : 16;
        playback.through(resume+expectedStop+1);
        for(auto i=0;i<expectedStop;++i)
            exact=exact && heard[static_cast<std::size_t>(resume+i)]==source[static_cast<std::size_t>(cursor+i)]*liveGain;
        const auto endState=trackState(session);
        if(muted) {
            exact=exact && heard[static_cast<std::size_t>(resume)]==0;
        } else if(adopted) {
            exact=exact && heard[static_cast<std::size_t>(resume+expectedStop)]==0 &&
                endState.clip==0 && playback.count==2 && playback.edges[1].sample==elapsed+expectedStop;
        } else {
            exact=exact && endState.run==before.run && session.beginRender().bpmAtTick(stepTick)==prefixClock &&
                heard[static_cast<std::size_t>(resume+expectedStop)]==source[static_cast<std::size_t>(cursor+expectedStop)];
            OpRequest stop;
            stop.opType="session.stopTrack";
            stop.payload={{"track",1},{"incarnation",session.launchIncarnation()}};
            require(OpJournal(*store).commit(stop).ok,"explicitly end the old reader's run");
            playback.through(playback.first+2);
            exact=exact && session.beginRender().bpmAtTick(stepTick)==150 && trackState(session).clip==0;
            if(malformed) {
                saveEnd(end,150);
                require(session.refresh(*store),"restore the bad geometry after old run Stop");
                playback.through(playback.first+1);
                exact=exact && session.problems().empty();
            }
            const auto restart=playback.first;
            scene(*store,session,10);
            const auto restartStart=edit==Edit::ChangedStart ? 3840 : start;
            const auto multiplier=edit==Edit::ChangedGain || edit==Edit::DifferentHeldReader ? .5f : 1.f;
            const auto beyond=edit==Edit::Extend ? (initialEnd+64-restartStart) : 16;
            playback.through(restart+beyond+1);
            for(auto i=0;i<=beyond;++i)
                exact=exact && heard[static_cast<std::size_t>(restart+i)]==source[static_cast<std::size_t>(restartStart+i)]*multiplier;
        }
        const auto persisted= db.execAndGet("SELECT source_end_ns FROM clip_playback_details WHERE clip_id=101").getInt64();
        exact=exact && persisted==ns(end) && callbackAllocations==0 && audio::callbackFileIo.load()==0;
        std::printf("Pinned End %s oldEnd %d newEnd %d held %d clock %.0f resume %.7f wanted %.7f "
                    "remaining %lld, clip %lld, edges %zu, exact %d\n",
                    label,initialEnd,end,cursor,actualClock,static_cast<double>(heard[static_cast<std::size_t>(resume)]),
                    expectedStop ? static_cast<double>(source[cursor]*liveGain) : 0.,
                    static_cast<long long>(endState.remainingSamples),static_cast<long long>(endState.clip),playback.count,exact);
        all=all && exact;
    }
    require(all,"paused End changes use only the actual raw reader extent and preserve exact phase and stopping");

    for(const auto physicalRate:{static_cast<unsigned>(rate),2u*static_cast<unsigned>(rate)}) {
        test::TempDirectory folder{"pinned-end","aperture-metadata"};
        auto store=residentLegacyRawSlot(folder,source,false,false);
        pinUnwarpedOneShot(*store,ns(start),ns(initialEnd-start));
        // Make the saved rate stale without making the file's saved content
        // identity stale. Reader eligibility must follow the open source.
        if(physicalRate!=rate) {
            const auto path=folder.path()/"dense.wav";
            audio::WavWriter wav(path,physicalRate,1,audio::WavFormat::Float32);
            wav.write(source.data(),static_cast<std::uint32_t>(source.size()));
            wav.close();
            const auto hash=media::blake3File(path);
            require(static_cast<bool>(hash),"hash the real nonnative WAV");
            SQLite::Statement identity(store->db(),"UPDATE media_files SET hash_blake3=? WHERE id=101");
            identity.bind(1,hash.hex);
            identity.exec();
        }
        const auto model=rows::readModel(*store);
        const auto project=readClipProject(*store,model,true);
        const auto clock=TempoMap::fromRows(model.tempo);
        std::vector<std::string> problems;
        const auto bank=prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,1,problems);
        const auto* clip=bank ? bank->clip(101) : nullptr;
        require(clip && clip->pageReader() && problems.empty() && clip->frames()==initialEnd,
                "both files build the same declared pager extent");
        const auto confirmed=clip->pageReader()->nativeRawEnd(101);
        require(confirmed==(physicalRate==rate ? initialEnd : -1),
                "reader eligibility checks actual native PCM geometry rather than the stored rate or claimed extent");
        std::printf("Pinned End aperture file %u Hz declared End %d, confirmed %lld\n",
                    physicalRate,initialEnd,static_cast<long long>(confirmed));
    }
}

void pausedSupersessionAdoptsChangedClock(float originalGain, bool capture) {
    test::TempDirectory folder{"session_unwarped_one_shot","different-clock-pause"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
    addClip(*store,folder.path(),101,10,17,false,5402,1,12000);
    pinUnwarpedOneShot(*store,50031250,4000000000);
    db.exec("UPDATE clip_launch SET ram_mode=0,clip_fade=1 WHERE clip_id=101");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    constexpr auto firstPulse = 123000;
    constexpr auto secondPulse = firstPulse + 12000;
    constexpr auto thirdPulse = secondPulse + 12000;
    constexpr auto tailPulse = thirdPulse + 12000 + 1;
    constexpr auto tempoTick = quarter;
    std::vector<float> pcm(tailPulse + 6000);
    Playback playback{session,pcm};
    playback.paged = true;
    scene(*store,session,10);
    playback.through(firstPulse - 1);
    const auto before = trackState(session);
    const auto swaps = session.graph().stats().swaps;
    if (originalGain != 1.0f)
        require(session.postLaunchClipGainEdit({1,101,session.launchIncarnation(),before.run,originalGain,ClipUpdateRate::None}),
                "set a live multiplier on the old baseline before the authored edit");
    require(before.clip == 101 && before.run > 0 && session.beginRender().bpmAtTick(tempoTick) == 120,
            "play late into the original four-second source at 120 BPM");

    SQLite::Statement editTempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,150)");
    editTempo.bind(1,tempoTick);
    editTempo.exec();
    db.exec("UPDATE clips SET gain_db=-6.020599913279624 WHERE id=101");
    require(session.refresh(*store),"publish the changed clip and 150 BPM step");
    playback.through(firstPulse);
    require(session.beginRender().bpmAtTick(tempoTick) == 120 && session.graph().stats().swaps == swaps,
            "the rolling old source holds the new clock pending");

    session.transport().play(false);
    playback.through(firstPulse + 1);
    require(session.beginRender().bpmAtTick(tempoTick) == 150 && trackState(session).run == before.run,
            "global pause adopts the new clock while preserving the active slot run");
    (void)session.graph().collect();
    session.transport().play();
    playback.through(firstPulse + 2);
    const auto resumed = pcm[firstPulse + 1];

    const auto publishAgain = [&](std::int64_t until) {
        const auto adopted = session.graph().stats().swaps;
        require(session.refresh(*store),"publish an ordinary refresh on the adopted clock");
        playback.through(until);
        require(session.graph().stats().swaps > adopted && trackState(session).run == before.run &&
                session.beginRender().bpmAtTick(tempoTick) == 150,
                "another graph actually adopts while the same physical run continues");
        (void)session.graph().collect();
    };
    publishAgain(secondPulse + 2);
    const auto refreshed = pcm[secondPulse + 1];
    auto editedScene = std::int64_t{10};
    auto editedClip = std::int64_t{101};
    if (capture) {
        std::array<LaunchTrackStatus,8> rows{};
        LaunchStatusHeader header;
        require(session.readLaunchStatus(rows,header),"snapshot the playing held source for Capture Scene");
        const SceneCaptureSnapshot snapshot{header,rows,session.launchIncarnation(),session.realisedAppliedSequence(),
                                            OpJournal(*store).headSeq()};
        const auto sceneCopy = prepareCaptureAndInsertScene(*store,snapshot,editedScene,"Captured while retained");
        require(sceneCopy.edit.ok && sceneCopy.transfers.size() == 1,
                "prepare one authored copy from the saved Session source");
        const auto copied = commitCaptureAndInsertScene(*store,session,sceneCopy);
        require(copied.durable.ok && copied.retargetQueued,"commit the scene copy and its non-retriggering handover");
        editedScene = sceneCopy.scene;
        editedClip = sceneCopy.transfers.front().newClip;
        const auto edgeCount = playback.count;
        playback.through(playback.first + 1);
        const auto retained = trackState(session);
        require(retained.run == before.run && retained.clip == editedClip && retained.scene == editedScene &&
                playback.count == edgeCount,"Capture Scene rekeys the old audible run without emitting a launch edge");
        (void)session.graph().collect();
    }
    publishAgain(thirdPulse + 2);
    const auto refreshedAgain = pcm[thirdPulse + 1];

    constexpr auto tailDelay = 6;
    playback.through(tailPulse - tailDelay);
    OpRequest stop;
    stop.opType = "session.stopTrack";
    stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(stop).ok,"stop the retained source explicitly");
    playback.through(tailPulse - tailDelay + 1);
    require(trackState(session).clip == 0,"the explicit Stop releases the retained run");
    require(session.refresh(*store),"replace the graph while the outgoing raw fade is still rendering");
    (void)session.graph().collect();
    playback.through(tailPulse + 2);
    const auto tail = pcm[tailPulse];
    playback.through(tailPulse + launchFadeFrames(rate) + 2);
    (void)session.graph().collect();
    const auto relaunched = playback.first;
    OpRequest launch;
    launch.opType = "session.launchClip";
    launch.payload = {{"track",1},{"scene",editedScene},{"clip",editedClip},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(launch).ok,"relaunch the edited clip");
    playback.through(relaunched + 3001);
    const auto restarted = pcm[static_cast<std::size_t>(relaunched + 3000)];
    std::printf("Different clock paused adoption: 150 BPM, resume %.6f, post-refresh %.6f / %.6f, tail %.6f, restart %.6f\n",
                static_cast<double>(resumed),static_cast<double>(refreshed),
                static_cast<double>(refreshedAgain),static_cast<double>(tail),static_cast<double>(restarted));
    const auto expected = .55f * originalGain;
    require(std::abs(resumed - expected) < 1e-6f && std::abs(refreshed - expected) < 1e-6f &&
            std::abs(refreshedAgain - expected) < 1e-6f && tail > .45f * originalGain && tail < expected &&
            std::abs(restarted - .275f) < 1e-6f && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "resuming and Capture keep the old PCM and phase, while the new run uses the saved edit");
}

void pausedPagedPrecisionChange(bool replaceGain) {
    constexpr std::int64_t start = 2400, park = 120000, resumedFrames = 21037;
    constexpr auto pauseFrames = 3 * blockFrames;
    constexpr auto stopAt = park + resumedFrames;
    constexpr auto stopStream = stopAt + pauseFrames;
    constexpr auto capacity = static_cast<std::size_t>(stopStream + blockFrames);
    std::vector<float> source(220000);
    for (std::size_t frame = 0; frame < source.size(); ++frame)
        source[frame] = (static_cast<float>(frame) + 1.f) / 524288.f;
    test::TempDirectory folder{"session_paused_paged_precision",replaceGain ? "replaced" : "same"};
    auto store = residentLegacyRawSlot(folder,source,false,false);
    pinUnwarpedOneShot(*store,50000000,4000000000);
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the unchanged pinned paged source");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames,Precision::Float32})) throw std::runtime_error(session.error());
    std::vector<float> pcm(capacity);
    std::vector<double> pcm64(capacity, -1.0);
    Playback playback{session,pcm};
    playback.paged = true;
    playback.pcm64 = pcm64;
    scene(*store,session,10);
    playback.through(park-1);
    const auto original = trackState(session);
    require(original.clip == 101 && original.run && playback.precision == Precision::Float32 &&
            session.postLaunchClipGainEdit({1,101,session.launchIncarnation(),original.run,.5f,ClipUpdateRate::None}),
            "start late into the Float32 pinned run and apply half gain");
    playback.through(park);
    require(pcm[park-1] == source[start+park-1] * .5f,"hear exact old source cursor and live gain before pause");
    const auto held = trackState(session);
    const auto swaps = session.graph().stats().swaps;
    session.transport().play(false);
    playback.through(park + blockFrames);
    require(session.transport().position() == park && trackState(session).sourceTick == held.sourceTick,
            "pause holds the playhead and original source phase");

    if (replaceGain) {
        std::array<OpRequest,2> edits;
        edits[0].opType = "project.insertTempoEvent";
        edits[0].payload = {{"pos",quarter},{"bpm",150},{"curve",0}};
        edits[1].opType = "clip.setGain";
        edits[1].payload = {{"id",101},{"gain",-6.020599913279624}};
        require(OpJournal(*store).commit(edits).ok && session.refresh(*store),
                "publish the authored step and saved gain while keeping the file and source window");
    } else {
        require(session.setExternalTempoAt(*store,150,quarter),"publish the ordinary performed 150 BPM step");
    }
    require(session.setPrecision(Precision::Float64),
            "supersede the ordinary retime publication with its Float64 rebuild");
    playback.through(park + 2 * blockFrames);
    const auto afterAdoption = trackState(session);
    const auto retimed = session.beginRender().bpmAtTick(quarter);
    const auto adoptedSwaps = session.graph().stats().swaps;
    require(playback.precision == Precision::Float64 && adoptedSwaps == swaps + 1 && retimed == 150 &&
            !session.transport().playing() && session.transport().position() == park &&
            afterAdoption.run == original.run && afterAdoption.sourceTick == held.sourceTick,
            "the paused driver adopts only the Float64 generation, with the new clock and frozen source phase");
    (void)session.graph().collect();
    playback.through(park + pauseFrames);
    (void)session.graph().collect();
    require(std::all_of(pcm64.begin() + park + blockFrames,pcm64.begin() + park + pauseFrames,
                        [](double sample) { return sample == 0; }) && session.transport().position() == park,
            "two Float64 paused blocks emit silence at the held playhead");

    session.transport().play();
    playback.through(stopStream);
    const auto beforeStop = trackState(session);
    const auto exactResume = std::equal(pcm64.begin() + park + pauseFrames,pcm64.begin() + stopStream,
        source.begin() + start + park,[](double output, float input) {
            return output == static_cast<double>(input) * .5;
        });
    require(beforeStop.run == original.run && playback.count == 1 && session.transport().position() == stopAt,
            "the old run remains active through the late Float64 source pages");
    OpRequest stop;
    stop.opType = "session.stopTrack";
    stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(stop).ok,"submit the exact Stop at the resumed playhead");
    playback.through(static_cast<std::int64_t>(capacity));
    const auto silent = std::all_of(pcm64.begin() + stopStream,pcm64.end(),[](double sample) { return sample == 0; });
    const auto actualStop = playback.count == 2 ? playback.edges[1].sample : -1;
    std::printf("Paused Float64 %s backing: swaps %llu -> %llu, parked %lld, resumed frames %lld exact %d, "
                "Stop %lld with silence %d, allocations %u, I/O %u\n",
                replaceGain ? "replacement" : "unchanged",static_cast<unsigned long long>(swaps),
                static_cast<unsigned long long>(adoptedSwaps),static_cast<long long>(park),
                static_cast<long long>(resumedFrames),exactResume,static_cast<long long>(actualStop),silent,
                callbackAllocations,audio::callbackFileIo.load());
    require(exactResume && actualStop == stopAt && silent && trackState(session).clip == 0 &&
            callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the old paged reader and live gain survive width change until exact Stop");
}

void coldPagedOneShotOnAuthoredRamp() {
    test::TempDirectory folder{"session_unwarped_one_shot", "cold-ramp"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(?,140,0)");
    tempo.bind(1,lastBeat * quarter);
    tempo.exec();
    constexpr auto span = 4 * rate;
    constexpr auto pinNs = 50031250; // 2401.5 samples at 48 kHz
    addClip(*store,folder.path(),101,10,17,false,5402,1,12000);
    pinUnwarpedOneShot(*store,pinNs,4000000000);
    db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    session.transport().play();
    const auto launch = frameAtBeat(4);
    const auto finish = launch + span + blockFrames;
    std::vector<float> pcm(static_cast<std::size_t>(finish));
    Playback playback{session,pcm};
    playback.paged = true;
    playback.through(blockFrames);
    scene(*store,session,10);
    playback.through(finish);

    int pulses = 0;
    for (auto frame = launch + 3000; frame < launch + span; frame += 12000)
        if (std::abs(pcm[static_cast<std::size_t>(frame)] - .55f) < 1e-6f) ++pulses;
    const auto stop = playback.count == 2 ? playback.edges[1].sample : -1;
    std::printf("Cold paged one-shot on authored ramp: %d/16 attacks, launch %lld, stop %lld\n",
        pulses,static_cast<long long>(playback.edges[0].sample),static_cast<long long>(stop));
    require(session.problems().empty() && pulses == 16, "a fresh project primes and streams the long physical slot");
    require(playback.count == 2 && playback.edges[0].newClip == 101 && playback.edges[0].sample == launch &&
            playback.edges[1].newClip == 0 && stop == launch + span,
            "the ramp quantizes the launch but preserves the complete physical one-shot");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "cold paged playback starts without allocation or file reads in the callback");
}

void physicalOneShotToWarpLegato() {
    test::TempDirectory folder{"session_unwarped_one_shot", "legato-source"};
    auto store = sceneProject(folder.path());
    enableTempoScene(*store);
    addClip(*store,folder.path(),101,10,17,false,0,1,12000);
    pinUnwarpedOneShot(*store,100000000,4000000000);
    addClip(*store,folder.path(),102,20,3,true);

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    std::vector<float> pcm(static_cast<std::size_t>(tempoSceneFrame + blockFrames));
    Playback playback{session, pcm};
    scene(*store,session,10);
    playback.through(blockFrames);
    scene(*store,session,20);
    playback.through(tempoSceneFrame + blockFrames);
    checkTempoScene(*store,session,playback);
    require(playback.count == 2 && playback.edges[1].newClip == 102 &&
            playback.edges[1].sample == tempoSceneFrame && playback.edges[1].sourceTick == quarter,
            "the native Legato target inherits four elapsed beats modulo its three-beat source loop");
    require(std::abs(pcm[static_cast<std::size_t>(tempoSceneFrame)] + .6f) < .02f,
            "the changed-tempo native Warp attack keeps the inherited phase after a pinned source");
}

void physicalOneShotRetainedByTempoScene() {
    for (const bool ram : {true,false}) {
        test::TempDirectory folder{"session_unwarped_one_shot", ram ? "no-stop-ram" : "no-stop-paged"};
        auto store = sceneProject(folder.path());
        enableTempoScene(*store);
        constexpr auto span = 4 * rate;
        addClip(*store,folder.path(),101,10,17,false,5402,1,12000);
        pinUnwarpedOneShot(*store,50031250,4000000000); // Start is 2401.5 frames.
        store->db().exec("INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(1,20,0)");
        if (!ram) store->db().exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");

        const auto render = [&](bool change, bool changeGain = false) {
            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
            std::vector<float> pcm(span + blockFrames);
            Playback playback{session,pcm};
            playback.paged = !ram;
            scene(*store,session,10);
            playback.through(blockFrames);
            const auto status = [&] {
                std::array<LaunchTrackStatus,1> tracks{};
                LaunchStatusHeader header;
                require(session.readLaunchStatus(tracks,header) && header.trackCount == 1 && tracks[0].clip == 101,
                        "the pinned one-shot keeps its active Session slot");
                return tracks[0];
            };
            const auto before = status();
            require(session.postLaunchClipGainEdit({1,101,session.launchIncarnation(),before.run,0.5f,ClipUpdateRate::None}),
                    "set live gain on the active pinned run");
            playback.through(tempoSceneFrame - 2 * blockFrames);
            if (changeGain) sceneWithGain(*store,session,20,101,-6.0);
            else if (change) scene(*store,session,20);
            if (change && !changeGain && !session.error().empty())
                throw std::runtime_error("No Stop one-shot: " + session.error());
            playback.through(tempoSceneFrame + 1);
            const auto after = status();
            require(after.run == before.run && after.remainingSamples == span - tempoSceneFrame - 1,
                    "the scene preserves the run and its exact physical remaining frames");
            if (change && !changeGain) checkTempoScene(*store,session,playback);
            if (changeGain) {
                require(session.error().find("unchanged unwarped") != std::string::npos && playback.sceneCount == 1 &&
                        session.beginRender().bpmAtTick(4 * quarter) == 120,
                        "No Stop refuses a different source gain and keeps the old scene clock");
            }
            playback.through(span + blockFrames);
            require(playback.count == 2 && playback.edges[0].sample == 0 && playback.edges[1].newClip == 0 &&
                    playback.edges[1].sample == span, "the one-shot stops exactly on its original physical end");
            require(pcm[3000] == .275f && pcm[span - 9000] == .275f && callbackAllocations == 0 && audio::callbackFileIo == 0,
                    "the pinned source and live gain stay audible without callback allocation or file I/O");
            return pcm;
        };

        const auto reference = render(false);
        require(render(true) == reference, "No Stop keeps every physical one-shot PCM sample across the tempo scene");
        if (!ram)
            require(render(true,true) == reference, "a refused source change leaves the entire active page bank sounding");
        std::printf("No Stop physical %s one-shot: scene %lld, stop %d, identical PCM\n",ram ? "RAM" : "paged",
                    static_cast<long long>(tempoSceneFrame),span);
    }
}

std::unique_ptr<Store> physicalLoopProject(const std::filesystem::path& folder, bool ram) {
    auto store = sceneProject(folder);
    addClip(*store,folder,101,10,5,false,3000,1,6000);
    pinUnwarpedOneShot(*store,50000000,450000000);
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "UPDATE clips SET loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=2882880;"
            "UPDATE clip_playback_details SET loop_begin_ns=100000000,loop_end_ns=350000000;");
    db.exec(ram ? "UPDATE clip_launch SET ram_mode=1" : "UPDATE clip_launch SET ram_mode=0");
    return store;
}

void physicalLoopRetainedByTempoScene() {
    constexpr auto firstLap = 14400;
    constexpr auto period = 12000;
    constexpr auto followStop = firstLap + 8 * period;
    for (const bool ram : {true, false}) {
        test::TempDirectory folder{"unwarped_loop_scene", ram ? "ram" : "paged"};
        auto store = physicalLoopProject(folder.path(), ram);
        store->db().exec("UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20;"
                         "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(1,20,0);"
                         "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=9,follow_a=1 "
                         "WHERE clip_id=101");
        store.reset();
        StoreError openError{};
        store = Store::open(folder.path() / "song.adi", openError);
        require(static_cast<bool>(store), "reopen the saved pinned-loop scene");

        const auto render = [&](bool launchTempoScene, bool changeGain = false) {
            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store, {}, {2, rate, blockFrames})) throw std::runtime_error(session.error());
            std::vector<float> pcm(followStop + blockFrames);
            Playback playback{session, pcm};
            playback.paged = !ram;
            scene(*store, session, 10);
            playback.through(blockFrames);
            const auto initial = trackState(session);
            require(initial.clip == 101 && initial.run != 0 &&
                    session.postLaunchClipGainEdit({1, 101, session.launchIncarnation(), initial.run,
                                                    0.5f, ClipUpdateRate::None}),
                    "set live gain on the running pinned loop");
            playback.through(tempoSceneFrame - 2 * blockFrames);
            if (changeGain) sceneWithGain(*store, session, 20, 101, -6.0);
            else if (launchTempoScene) {
                scene(*store, session, 20);
                if (!session.error().empty()) throw std::runtime_error("No Stop pinned loop: " + session.error());
            }
            playback.through(tempoSceneFrame + 1);
            const auto retained = trackState(session);
            require(retained.clip == 101 && retained.run == initial.run && retained.completedLoops == 7 &&
                    playback.count == 1, "the scene retains the active clip, run and physical lap count");
            if (changeGain) {
                require(session.error().find("unchanged unwarped") != std::string::npos &&
                        playback.sceneCount == 1 && session.beginRender().bpmAtTick(4 * quarter) == 120,
                        "a changed saved source gain blocks the tempo scene without interrupting playback");
            } else if (launchTempoScene) {
                checkTempoScene(*store, session, playback);
            }

            playback.through(followStop - 1);
            const auto finalLap = trackState(session);
            require(finalLap.clip == 101 && finalLap.run == initial.run && finalLap.completedLoops == 8,
                    "the original run finishes the eighth wrap before linked Follow Stop");
            playback.through(followStop + blockFrames);
            require(playback.count == 2 && playback.edges[0].sample == 0 && playback.edges[1].newClip == 0 &&
                    playback.edges[1].sample == followStop && trackState(session).clip == 0,
                    "linked Follow Stop ends the same run after its ninth physical lap");
            require(pcm[18600] == .275f && pcm[108600] == .275f &&
                    std::all_of(pcm.begin() + followStop, pcm.end(), [](float frame) { return frame == 0; }),
                    "the original gain is audible on both sides of the scene and the stop is silent");
            require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
                    "the retained loop has ready PCM with no callback allocation or file I/O");
            return pcm;
        };

        const auto steady = render(false);
        require(render(true) == steady, "the tempo scene preserves every sample of the pinned loop");
        if (!ram) require(render(true, true) == steady, "a refused source edit keeps the original paged run");
        std::printf("No Stop physical %s loop: scene %lld, Follow Stop %d, identical PCM\n",
                    ram ? "RAM" : "paged", static_cast<long long>(tempoSceneFrame), followStop);
    }
}

void physicalLoopRegionRetainedByTempoScene() {
    test::TempDirectory folder{"unwarped_loop_scene", "live-region"};
    auto store = physicalLoopProject(folder.path(), true);
    store->db().exec("UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20;"
                     "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(1,20,0)");
    const auto render = [&](bool change) {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store, {}, {2, rate, blockFrames})) throw std::runtime_error(session.error());
        std::vector<float> pcm(110000);
        Playback playback{session, pcm};
        scene(*store, session, 10);
        playback.through(blockFrames);
        const auto initial = trackState(session);
        const LaunchClipRegionEdit edit{1, 101, session.launchIncarnation(), initial.run,
            {quarter / 8, quarter * 8 / 10, LaunchClipLoopRegion{quarter / 4, quarter * 6 / 10}}, ClipUpdateRate::None};
        require(session.postLaunchClipRegionEdit(edit), "queue live loop bounds on the pinned RAM clip");
        playback.through(70000);
        require(trackState(session).loopStartTick == quarter / 4, "the live loop bounds apply before the tempo scene");
        if (change) scene(*store, session, 20);
        playback.through(static_cast<std::int64_t>(pcm.size()));
        if (change) checkTempoScene(*store, session, playback);
        require(trackState(session).run == initial.run && playback.count == 1,
                "No Stop keeps the original run after the live loop edit");
        return pcm;
    };
    const auto steady = render(false);
    require(render(true) == steady, "No Stop preserves every PCM sample with the live loop bounds");
}

void persistedPhysicalLoopTempo() {
    bool matched = true;
    for (const bool ram : {true,false}) {
        for (const bool linkedFollow : {false,true}) {
            test::TempDirectory folder{"unwarped_loop_link",ram ? "ram" : "paged"};
            auto store = physicalLoopProject(folder.path(),ram);
            auto& db = store->db();
            if (linkedFollow)
                db.exec("UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=3,follow_a=1");
            if (!ram) addClip(*store,folder.path(),102,20,3,false);
            constexpr auto firstLap = 14400;
            constexpr auto period = 12000;
            constexpr auto linkedStop = firstLap + 2 * period;
            constexpr auto performedStop = 84000;
            const auto render = [&](bool retime) {
                Session session;
                session.graph().setFadeFrames(0);
                if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
                std::vector<float> pcm(97000);
                Playback playback{session,pcm};
                playback.paged = !ram;
                scene(*store,session,10);
                playback.through(6000);
                if (retime)
                    require(session.setExternalTempoAt(*store,140,quarter/2), "perform the ordinary 140 BPM boundary");
                if (retime && !ram) {
                    playback.through(6001);
                    const auto swaps = session.graph().stats().swaps;
                    OpRequest edit;
                    edit.opType = "clip.setGain";
                    edit.payload = {{"id", 102}, {"gain", -6.0}};
                    require(OpJournal(*store).commit(edit).ok && session.refresh(*store),
                            "refresh a different slot during the pinned paged loop");
                    playback.through(6002);
                    require(session.graph().stats().swaps > swaps && session.problems().empty(),
                            "the changed graph adopts with the original loop reader still warm");
                }
                playback.through(firstLap);
                const auto beforeWrap = trackState(session);
                playback.through(firstLap+1);
                const auto afterWrap = trackState(session);
                if (!linkedFollow) {
                    OpRequest stop;
                    stop.opType = "session.stopTrack";
                    stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
                    require(OpJournal(*store).commit(stop).ok, "queue manual Slot Stop on the active clock");
                }
                playback.through(static_cast<std::int64_t>(pcm.size()));
                const auto stop = playback.count == 2 && playback.edges[1].newClip == 0 ? playback.edges[1].sample : -1;
                const auto expected = linkedFollow ? linkedStop : retime ? performedStop : 96000;
                std::printf("Physical loop %s %s link=%d: wraps %llu/%llu; pulse .55 -> %.6f at 18600; stop %lld (expected %d)\n",
                    ram ? "RAM" : "paged",linkedFollow ? "linked Follow" : "manual",
                    retime, static_cast<unsigned long long>(beforeWrap.completedLoops),
                    static_cast<unsigned long long>(afterWrap.completedLoops),static_cast<double>(pcm[18600]),
                    static_cast<long long>(stop),expected);
                for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
                matched &= playback.count == 2 && playback.edges[0].sample == 0 && stop == expected &&
                    beforeWrap.run != 0 && beforeWrap.run == afterWrap.run &&
                    beforeWrap.completedLoops == 0 && afterWrap.completedLoops == 1 &&
                    session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0;
                return pcm;
            };
            const auto steady = render(false);
            const auto retimed = render(true);
            const auto end = linkedFollow ? linkedStop : performedStop;
            matched &= std::equal(steady.begin(),steady.begin()+end,retimed.begin()) &&
                std::all_of(retimed.begin()+end,retimed.end(),[](float frame) {return frame == 0;});
        }
    }
    require(matched, "pinned loops preserve physical laps, follow and quantized stop under ordinary tempo");
}

void physicalLoopFollowUsesTargetGrid() {
    test::TempDirectory folder{"unwarped_loop_link","follow-target-grid"};
    auto store = physicalLoopProject(folder.path(),true);
    addClip(*store,folder.path(),102,20,2,false,1200);
    store->db().exec("UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=3,follow_a=4 WHERE clip_id=101;"
                    "UPDATE clip_launch SET launch_quant=12 WHERE clip_id=102");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    constexpr auto earlyGrid = 37714, actualGrid = 42857;
    constexpr auto attack = actualGrid + 1029; // 1200 source frames at 120→140 BPM
    std::vector<float> pcm(attack + blockFrames);
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(6000);
    require(session.setExternalTempoAt(*store,140,quarter / 2), "perform tempo before the linked lap deadline");
    playback.through(earlyGrid + 1);
    require(playback.count == 1 && trackState(session).clip == 101,
            "the earlier musical grid does not steal time from the linked physical lap");
    playback.through(attack + blockFrames);
    require(playback.count == 2 && playback.edges[1].newClip == 102 && playback.edges[1].sample == actualGrid,
            "linked Follow resolves the explicit sixteenth grid after the actual third lap");
    const auto peak = std::max_element(pcm.begin()+attack-4,pcm.begin()+attack+5);
    require(std::abs((peak - pcm.begin()) - attack) <= 1 && std::abs(*peak - .55f) < .03f &&
            session.problems().empty() &&
            callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the quantized target plays the correct source and adds no callback I/O or allocation");
}

void physicalFollowKeepsCoincidentGridSample() {
    test::TempDirectory folder{"unwarped_loop_link","follow-grid-tie"};
    auto store = physicalLoopProject(folder.path(),true);
    addClip(*store,folder.path(),102,20,2,false);
    store->db().exec("UPDATE tempo_map SET bpm=140 WHERE pos_ticks=0;"
                    "UPDATE clip_playback_details SET loop_end_ns=157145833 WHERE clip_id=101;"
                    "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=1,follow_a=4 WHERE clip_id=101;"
                    "UPDATE clip_launch SET launch_quant=12 WHERE clip_id=102");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    constexpr auto coincident = 5143; // source frames 2400–7543, and tick quarter/4 rounds here
    std::vector<float> pcm(10543);
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(coincident);
    require(playback.count == 1, "linked Follow waits for its complete physical lap");
    playback.through(static_cast<std::int64_t>(pcm.size()));
    std::printf("Physical Follow at a coincident sixteenth grid: %lld (expected %d)\n",
        static_cast<long long>(playback.edges[1].sample),coincident);
    require(playback.count == 2 && playback.edges[1].newClip == 102 && playback.edges[1].sample == coincident &&
            playback.edges[1].tick == quarter / 4,
            "a target sixteenth rounded onto the physical lap is eligible on that sample");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "settling the coincident grid is allocation and I/O free");
}

void laterFollowKeepsEarlierLegatoForecast() {
    test::TempDirectory folder{"unwarped_loop_link","legato-before-follow"};
    auto store = physicalLoopProject(folder.path(),true);
    // The inherited source at 82,288 is beyond the native bank's initial pages.
    addClip(*store,folder.path(),102,20,2,true,82288,1,192000);
    store->db().exec("UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=20,follow_a=1 WHERE clip_id=101;"
                    "UPDATE clip_launch SET launch_quant=8,ram_mode=0 WHERE clip_id=102");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    constexpr auto due = 22286; // one quarter under the performed 120→140 clock
    const auto expected = std::int64_t{10286} * quarter / (rate / 2);
    std::vector<float> pcm(due + blockFrames);
    Playback playback{session,pcm};
    playback.paged = true;
    scene(*store,session,10);
    playback.through(6000);
    require(session.setExternalTempoAt(*store,140,quarter / 2), "retime with the linked physical Follow still queued");
    playback.through(17000);
    const LaunchRequest request{LaunchRequestKind::SlotPress,1,20,102,session.launchIncarnation()};
    require(session.postLaunchGesture(std::array{request}), "queue the earlier native paged Legato slot");
    playback.through(17000 + blockFrames);
    const auto queued = trackState(session).queued;
    require(queued.clip == 102 && queued.tick == quarter && queued.legatoSourceTick &&
            std::abs(*queued.legatoSourceTick - expected) <= 1,
            "a much later linked Follow permits prefetch of the earlier physical Legato phase");
    playback.through(due + blockFrames);
    require(playback.count == 2 && playback.edges[1].newClip == 102 && playback.edges[1].sample == due &&
            std::abs(playback.edges[1].sourceTick - expected) <= 1 && pcm[due] < -.4f,
            "the actual earlier Legato launch starts on its prefetched source attack");
    require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "prefetching the earlier Legato phase keeps callback work allocation and I/O free");
}

void pinnedLiveRegionEdit(std::string_view kind, bool retime, bool flatRebase = false) {
    test::TempDirectory folder{"physical_live_region","resident"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);");
    addClip(*store,folder.path(),101,10,7,false,3000,1,12000);
    pinUnwarpedOneShot(*store,100000000,1000000000);
    constexpr auto tick = [](std::int64_t frame) { return frame * quarter / (rate / 2); };
    if (kind == "loop") {
        db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=2306304,loop_len_ticks=8072064;"
                "UPDATE clip_playback_details SET loop_begin_ns=200000000,loop_end_ns=900000000;");
    }
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(), "open a resident non-Legato source with absolute pins");
    std::vector<float> pcm(54000);
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(6000);
    if (retime) require(session.setExternalTempoAt(*store,140,quarter / 2), "perform 140 BPM after frame 12000");
    constexpr auto editAt = 18000;
    playback.through(editAt);
    const auto before = trackState(session);
    require(before.clip == 101 && before.run != 0 && before.completedLoops == 0, "the non-Legato run is active at edit time");
    require(session.beginRender().bpmAtTick(quarter / 2) == (retime ? 140 : 120), "the driver has selected the expected clock");
    LaunchClipRegion region{tick(4800),tick(52800),{}};
    std::int64_t expected = 0;
    if (kind == "end") {
        region.end = tick(40000);
        expected = 40000 - 4800;
    } else if (kind == "start") {
        region.start = tick(30000);
        expected = editAt + 52800 - 30000;
    } else if (kind == "loop") {
        region.loop = LaunchClipLoopRegion{tick(12000),tick(36000)};
        expected = 36000 - 4800;
    } else {
        throw std::runtime_error("expected end, start, or loop");
    }
    const LaunchClipRegionEdit edit{1,101,session.launchIncarnation(),before.run,region,ClipUpdateRate::None};
    require(session.postLaunchClipRegionEdit(edit), "the exact physical marker edit is accepted by the RAM path");
    if (flatRebase) {
        playback.through(editAt + 1);
        require(session.setExternalTempo(*store,20), "keep the active physical edit across a new tick-zero tempo");
    }
    std::int64_t actual = -1;
    if (kind == "loop") {
        while (playback.first <= expected) {
            const auto at = playback.first;
            playback.through(at + 1);
            if (trackState(session).completedLoops != 0) {
                actual = at;
                break;
            }
        }
    } else {
        playback.through(expected + blockFrames);
        if (playback.count == 2) actual = playback.edges[1].sample;
    }
    const auto pulse = kind == "end" ? 34200 : 27000;
    std::printf("%.*s at %d BPM: expected boundary %lld, actual %lld, difference %lld, pulse[%d]=%.6f\n",
        static_cast<int>(kind.size()),kind.data(),flatRebase ? 20 : retime ? 140 : 120,static_cast<long long>(expected),
        static_cast<long long>(actual),static_cast<long long>(actual-expected),pulse,static_cast<double>(pcm[static_cast<std::size_t>(pulse)]));
    if (kind != "loop") require(actual == expected && pcm[static_cast<std::size_t>(pulse)] == .55f,
                                "stop at the physical End without dropping the selected source pulse");
    else require(actual == expected,"wrap exactly on the edited physical Loop End");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "physical marker editing adds no callback allocations or file reads");
}

void pinnedRepeatUsesItsLaunchClock() {
    for (const bool ram : {true,false}) {
        for (const auto variant : {0,1,2}) {
            const bool loop = variant == 1;
            const bool explicitGrid = variant == 2;
            test::TempDirectory folder{"session_pinned_repeat",ram ? "ram" : "paged"};
            auto store = sceneProject(folder.path());
            auto& db = store->db();
            SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(?,140,0)");
            tempo.bind(1,lastBeat * quarter);
            tempo.exec();
            db.exec("INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
            addClip(*store,folder.path(),101,10,2,false,5400);
            pinUnwarpedOneShot(*store,50000000,loop ? 400000000 : 200000000);
            if (loop) {
                db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=2882880;"
                        "UPDATE clip_playback_details SET loop_begin_ns=100000000,loop_end_ns=350000000");
            }
            SQLite::Statement controls(db,"UPDATE clip_launch SET launch_mode=3,launch_quant=?,ram_mode=?");
            controls.bind(1,explicitGrid ? 12 : 0); // explicit sixteenth, otherwise Global None
            controls.bind(2,ram ? 1 : 0);
            controls.exec();

            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
            const auto press = [&](bool release) {
                OpRequest gesture;
                gesture.opType = "session.launchClip";
                gesture.payload = {{"track",1},{"scene",10},{"clip",101},
                                   {"incarnation",session.launchIncarnation()},{"release",release}};
                require(OpJournal(*store).commit(gesture).ok,"send a persisted Repeat gesture");
            };
            const auto physical = static_cast<std::int64_t>(loop ? 14400 : 9600);
            const std::array<std::int64_t,3> starts{0,explicitGrid ? frameAtBeat(.25) : physical,
                explicitGrid ? frameAtBeat(.5) : 2 * physical};
            const auto through = starts.back() + physical + (loop ? 12601 : blockFrames);
            std::vector<float> pcm(static_cast<std::size_t>(through));
            Playback playback{session,pcm};
            playback.paged = !ram;
            press(false);
            playback.through(starts.back() + 1);
            press(true);
            playback.through(through);
            std::printf("Pinned Repeat %s %s: starts %lld/%lld/%lld, pulse %.6f, transitions %zu\n",
                        ram ? "RAM" : "paged",loop ? "loop" : explicitGrid ? "grid" : "one-shot",
                        static_cast<long long>(playback.edges[0].sample),static_cast<long long>(playback.edges[1].sample),
                        static_cast<long long>(playback.edges[2].sample),static_cast<double>(pcm[3000]),playback.count);
            for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
            for (std::size_t i = 0; i < starts.size(); ++i) {
                require(playback.edges[i].newClip == 101 && playback.edges[i].sample == starts[i] &&
                        playback.edges[i].sourceTick == quarter / 10 &&
                        std::abs(pcm[static_cast<std::size_t>(starts[i] + 3000)] - .55f) < 1e-6f,
                        "held Repeat starts at the selected timer and restarts from the pinned source Start");
            }
            if (loop) {
                const auto wrap = starts.back() + physical;
                require(playback.count == 3 && trackState(session).completedLoops == 2 &&
                        std::abs(pcm[static_cast<std::size_t>(wrap + 600)] - .55f) < 1e-6f &&
                        std::abs(pcm[static_cast<std::size_t>(wrap + 12600)] - .55f) < 1e-6f,
                        "release cancels retriggers and resumes the ordinary pinned Loop Begin");
            } else {
                require(playback.count == 4 && playback.edges[3].newClip == 0 &&
                        playback.edges[3].sample == starts.back() + physical,
                        "release cancels retriggers and leaves the final physical one-shot to finish");
            }
            require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
                    "pinned Repeat runs on the ramp without callback allocation or I/O");
        }
    }
}

std::unique_ptr<Store> physicalLegatoProject(const std::filesystem::path& folder, bool ram, int targetBeats = 5,
                                            int targetPulse = 3086, int targetStep = 12000) {
    auto store = sceneProject(folder);
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    addClip(*store,folder,101,10,7,false,3000,1,12000);
    pinUnwarpedOneShot(*store,50000000,1500000000);
    // The inherited target frame 27,086 carries the third signed pulse.
    addClip(*store,folder,102,20,targetBeats,true,targetPulse,1,targetStep);
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=1000000000,"
            "loop_enabled=0,loop_len_ticks=NULL WHERE id=102;"
            "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
            "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(102,100000000,1100000000);"
            "UPDATE clip_launch SET launch_quant=8 WHERE clip_id=102;");
    if (!ram) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=102");
    return store;
}

void physicalLegatoTempoScene(bool loop) {
    constexpr auto targetStart = 4800;
    constexpr auto loopBegin = 3086, loopEnd = 40000, sourceEnd = 51600;
    static_assert(sourceEnd - loopBegin <= 3 * ClipPlayback::readAheadFrames(rate));
    const auto cue = loopBegin + (loop ? 2 : 1) * 12000;
    const auto elapsed = cue - targetStart;
    const auto oldLaunch = tempoSceneFrame - elapsed;
    const auto wrap = tempoSceneFrame + loopEnd - cue;
    const auto stop = loop ? wrap + 2 * (loopEnd - loopBegin) : oldLaunch + rate;
    enum class Scene { Steady, Tempo, ChangedSource, EditedWhilePending, ToggledWhilePending, LongPaged };
    const auto render = [&](bool ram, Scene type) {
        test::TempDirectory folder{"physical_legato_scene", ram ? "ram" : "paged"};
        const bool longTarget = type == Scene::LongPaged;
        auto store = physicalLegatoProject(folder.path(), ram, longTarget ? 17 : 5);
        auto& db = store->db();
        db.exec("UPDATE clip_launch SET launch_quant=1 WHERE clip_id=101");
        if (type != Scene::Steady) db.exec("UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20");
        if (loop) {
            const auto ns = [](std::int64_t frame) { return (frame * 1'000'000'000 + rate / 2) / rate; };
            SQLite::Statement loopRow(db, "UPDATE clips SET loop_enabled=1,loop_start_ticks=?,loop_len_ticks=?,"
                                          "length_ns=975000000 WHERE id=102");
            loopRow.bind(1, loopBegin * quarter / (rate / 2));
            loopRow.bind(2, (loopEnd - loopBegin) * quarter / (rate / 2));
            loopRow.exec();
            SQLite::Statement pins(db, "UPDATE clip_playback_details SET loop_begin_ns=?,loop_end_ns=?,source_end_ns=? "
                                       "WHERE clip_id=102");
            pins.bind(1, ns(loopBegin));
            pins.bind(2, ns(loopEnd));
            pins.bind(3, ns(sourceEnd));
            pins.exec();
            db.exec("UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=3,follow_a=1 "
                    "WHERE clip_id=102");
        }
        if (longTarget) db.exec("UPDATE clip_playback_details SET source_end_ns=4100000000 WHERE clip_id=102;"
                                "UPDATE clips SET length_ns=4000000000 WHERE id=102");
        store.reset();
        StoreError openError{};
        store = Store::open(folder.path() / "song.adi", openError);
        require(static_cast<bool>(store), "reopen the saved unwarped Legato scene");

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store, {}, {2, rate, blockFrames})) throw std::runtime_error(session.error());
        session.transport().play();
        std::vector<float> pcm(static_cast<std::size_t>(stop + blockFrames));
        Playback playback{session, pcm};
        playback.paged = !ram;
        playback.through(oldLaunch);
        OpRequest start;
        start.opType = "session.launchClip";
        start.payload = {{"track", 1}, {"scene", 10}, {"clip", 101}, {"incarnation", session.launchIncarnation()}};
        require(OpJournal(*store).commit(start).ok, "launch the saved outgoing unwarped slot");
        playback.through(tempoSceneFrame - 3 * blockFrames);
        const auto previous = trackState(session);
        require(previous.clip == 101 && previous.run != 0 && playback.count == 1 &&
                playback.edges[0].sample == oldLaunch, "the outgoing run starts at its exact physical sample");
        if (type == Scene::ChangedSource) sceneWithGain(*store, session, 20, 102, -6.0);
        else scene(*store, session, 20);

        if (type == Scene::LongPaged || type == Scene::ChangedSource) {
            require(!session.error().empty(), "reject a cold page target or a changed saved source");
            playback.through(tempoSceneFrame + 1);
            require(playback.count == 1 && playback.sceneCount == 0 && trackState(session).run == previous.run &&
                    session.beginRender().bpmAtTick(4 * quarter) == 120,
                    "refusing the tempo scene preserves the old physical run and tempo");
            return pcm;
        }
        if (!session.error().empty()) throw std::runtime_error("Physical Legato tempo scene: " + session.error());
        if (type == Scene::EditedWhilePending || type == Scene::ToggledWhilePending) {
            OpRequest edit;
            if (type == Scene::EditedWhilePending) {
                edit.opType = "clip.setStartMarker";
                edit.payload = {{"id", 101}, {"ticks", quarter / 4}};
            } else {
                edit.opType = "session.setLaunchSettings";
                edit.payload = {{"clip", 102}, {"legato", false}};
            }
            require(OpJournal(*store).commit(edit).ok && !session.refresh(*store),
                    "a pending scene keeps its exact source and Legato target despite later saved edits");
        }
        playback.through(tempoSceneFrame + 1);
        const auto active = trackState(session);
        require(playback.count == 2 && playback.edges[1].sample == tempoSceneFrame &&
                playback.edges[1].newClip == 102 && active.clip == 102 && active.run != previous.run &&
                (loop ? active.completedLoops == 0 : active.remainingSamples == rate - elapsed - 1) &&
                pcm[tempoSceneFrame] == (loop ? -.7f : -.6f),
                "the scene starts at the inherited physical cue on the new run");
        require(playback.sceneCount == 1 && playback.scenes[0].scene == 20 &&
                playback.scenes[0].sample == tempoSceneFrame &&
                session.beginRender().bpmAtTick(4 * quarter) == (type == Scene::Steady ? 120 : 140),
                "the scene event and its clock coincide with the inherited-cue launch");
        if (loop) {
            playback.through(wrap);
            require(trackState(session).completedLoops == 0, "the inherited partial lap has no early wrap");
            playback.through(wrap + 1);
            const auto wrapped = trackState(session);
            require(wrapped.run == active.run && wrapped.completedLoops == 1 &&
                    pcm[static_cast<std::size_t>(wrap)] == -.5f,
                    "the original run wraps to the prewarmed Loop Begin before its saved Start");
            playback.through(stop - 1);
            require(trackState(session).run == active.run && trackState(session).completedLoops == 2,
                    "the linked Follow waits for the original run's third physical boundary");
        }
        playback.through(stop + blockFrames);
        require(playback.count == 3 && playback.edges[2].sample == stop && playback.edges[2].newClip == 0 &&
                std::all_of(pcm.begin() + stop, pcm.end(), [](float sample) { return sample == 0; }) &&
                session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
                "the inherited raw slot stops on its physical boundary without callback allocation or file I/O");
        if (loop) {
            audio::WavReader source(folder.path() / "102.wav");
            std::vector<float> raw(loopEnd);
            require(source.read(raw.data(), loopEnd) == raw.size(), "read the source of the admitted loop");
            auto read = cue;
            bool identical = true;
            for (auto sample = tempoSceneFrame; sample < stop; ++sample) {
                identical &= pcm[static_cast<std::size_t>(sample)] == raw[static_cast<std::size_t>(read++)];
                if (read == loopEnd) read = loopBegin;
            }
            require(identical, "the partial and wrapped laps return the exact source PCM");
        }
        std::printf("Physical Legato %s %s scene: cue %d, launch %lld, wrap %lld, stop %lld, attack %.6f\n",
                    ram ? "RAM" : "paged", loop ? "loop" : "one-shot", cue,
                    static_cast<long long>(tempoSceneFrame), static_cast<long long>(loop ? wrap : 0),
                    static_cast<long long>(stop), static_cast<double>(pcm[tempoSceneFrame]));
        return pcm;
    };
    for (const bool ram : {true, false}) {
        const auto steady = render(ram, Scene::Steady);
        require(render(ram, Scene::Tempo) == steady, "tempo does not change any physical cue PCM");
        if (!ram) {
            require(render(false, Scene::EditedWhilePending) == steady,
                    "a saved outgoing Start edit preserves the pending handover PCM");
            require(render(false, Scene::ToggledWhilePending) == steady,
                    "a saved Legato toggle preserves the pending handover PCM");
        }
    }
    (void)render(false, Scene::LongPaged);
    (void)render(true, Scene::ChangedSource);
}

void physicalLegatoRetainedByTempoScene(bool ram, bool loop) {
    constexpr std::int64_t from = 60000, switchAt = 72000;
    constexpr std::int64_t loopBegin = 3600, loopEnd = 42000, savedStart = 4800, cue = 16800;
    constexpr auto firstWrap = switchAt + loopEnd - cue;
    const auto finish = loop ? firstWrap + 2 * (loopEnd - loopBegin) : 108000;
    enum class Change { None, Tempo, SavedGain, PendingLoopEdit };
    const auto render = [&](Change change) {
        test::TempDirectory folder{"physical_legato_no_stop", ram ? "ram" : "paged"};
        auto store = sceneProject(folder.path());
        enableTempoScene(*store);
        auto& db = store->db();
        db.exec("UPDATE scenes SET ord=2 WHERE id=20;"
                "INSERT INTO scenes(id,ord) VALUES(15,1);"
                "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(1,20,0);");
        addClip(*store, folder.path(), 101, 10, 5, false, 3000, 1, 12000);
        pinUnwarpedOneShot(*store, 50000000, 800000000);
        addClip(*store, folder.path(), 102, 15, 5, true, savedStart, 1, 12000);
        db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=1000000000,"
                "loop_enabled=0,loop_len_ticks=NULL WHERE id=102;"
                "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(102,100000000,1100000000);"
                "UPDATE clip_launch SET launch_quant=1 WHERE clip_id IN (101,102);");
        if (loop) {
            SQLite::Statement edit(db, "UPDATE clips SET loop_enabled=1,loop_start_ticks=?,loop_len_ticks=?,"
                                       "length_ns=980000000 WHERE id=102");
            edit.bind(1, loopBegin * quarter / (rate / 2));
            edit.bind(2, (loopEnd - loopBegin) * quarter / (rate / 2));
            edit.exec();
            db.exec("UPDATE clip_playback_details SET loop_begin_ns=75000000,loop_end_ns=875000000,"
                    "source_end_ns=1080000000 WHERE clip_id=102;"
                    "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=3,follow_a=1 "
                    "WHERE clip_id=102");
        }
        if (!ram) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=102");
        store.reset();
        StoreError openError{};
        store = Store::open(folder.path() / "song.adi", openError);
        require(static_cast<bool>(store), "reopen the saved Legato No Stop project");

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store, {}, {2, rate, blockFrames})) throw std::runtime_error(session.error());
        std::vector<float> pcm(static_cast<std::size_t>(finish + blockFrames));
        Playback playback{session, pcm};
        playback.paged = !ram;
        session.transport().play();
        const auto press = [&](std::int64_t sceneId, std::int64_t clip) {
            const LaunchRequest request{LaunchRequestKind::SlotPress, 1, sceneId, clip, session.launchIncarnation()};
            require(session.postLaunchGesture(std::array{request}), "post a regular persisted slot press");
        };
        playback.through(from);
        press(10, 101);
        playback.through(switchAt);
        press(15, 102);
        playback.through(switchAt + 1);
        const auto before = trackState(session);
        require(playback.count == 2 && playback.edges[1].newClip == 102 && playback.edges[1].sample == switchAt &&
                (loop ? before.completedLoops == 0 : before.remainingSamples == finish - switchAt - 1) &&
                pcm[switchAt] == -.6f,
                "ordinary Legato enters on its inherited 16,800-frame source cue");
        require(session.postLaunchClipGainEdit({1, 102, session.launchIncarnation(), before.run, 0.5f, ClipUpdateRate::None}),
                "set live gain on the inherited Legato run");
        playback.through(tempoSceneFrame - 2 * blockFrames);
        if (change == Change::SavedGain) sceneWithGain(*store, session, 20, 102, -6.0);
        else if (change != Change::None) {
            scene(*store, session, 20);
            if (!session.error().empty()) throw std::runtime_error("Legato No Stop: " + session.error());
        }
        if (change == Change::PendingLoopEdit) {
            OpRequest edit;
            edit.opType = "clip.setLoop";
            edit.payload = {{"id", 102}, {"on", true}, {"start", quarter / 4}, {"length", quarter}};
            require(OpJournal(*store).commit(edit).ok && !session.refresh(*store),
                    "the pending No Stop graph keeps the originally admitted physical loop");
        }
        playback.through(tempoSceneFrame + 1);
        const auto after = trackState(session);
        const auto bpm = session.beginRender().bpmAtTick(4 * quarter);
        require(after.clip == 102 && after.run == before.run &&
                (loop ? after.completedLoops == 0 : after.remainingSamples == finish - tempoSceneFrame - 1) &&
                pcm[tempoSceneFrame] == -.4f,
                "No Stop keeps the same run, physical cue and live gain");
        if (change == Change::Tempo || change == Change::PendingLoopEdit) {
            require(playback.sceneCount == 1 && playback.scenes[0].scene == 20 &&
                    playback.scenes[0].sample == tempoSceneFrame && playback.scenes[0].bpm == 140 && bpm == 140,
                    "the actual No Stop scene performs once at 140 BPM");
        }
        if (change == Change::SavedGain)
            require(session.error().find("unchanged") != std::string::npos && bpm == 120 && playback.sceneCount == 0,
                    "refuse a saved gain change and keep the existing source and clock");
        if (loop) {
            playback.through(firstWrap);
            require(trackState(session).completedLoops == 0, "retain the complete inherited partial lap");
            playback.through(firstWrap + 1);
            require(trackState(session).run == before.run && trackState(session).completedLoops == 1,
                    "wrap the retained run at the physical loop boundary");
            playback.through(finish - 1);
            require(trackState(session).run == before.run && trackState(session).completedLoops == 2 &&
                    pcm[firstWrap + savedStart - loopBegin] == -.25f,
                    "the linked Follow keeps counting the same wraps and the retained live gain");
        }
        playback.through(finish + blockFrames);
        require(playback.count == 3 && playback.edges[2].newClip == 0 && playback.edges[2].sample == finish &&
                std::all_of(pcm.begin() + finish, pcm.end(), [](float frame) { return frame == 0; }) &&
                session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
                "the inherited slot stops at its physical boundary without callback work");
        return pcm;
    };

    const auto reference = render(Change::None);
    require(render(Change::Tempo) == reference, "No Stop keeps the entire inherited Legato signal sample-exact");
    require(render(Change::SavedGain) == reference, "refused source gain replacement leaves the run sample-exact");
    if (loop)
        require(render(Change::PendingLoopEdit) == reference, "a saved loop edit during the cut preserves admitted PCM");
    std::printf("No Stop inherited Legato %s %s: cue 16800 at 72000, scene 96000, wrap %lld, stop %lld, identical PCM\n",
                ram ? "RAM" : "paged", loop ? "loop" : "one-shot",
                static_cast<long long>(loop ? firstWrap : 0), static_cast<long long>(finish));
}

void physicalLegatoOneShotFollowsExternalTempo() {
    bool matched = true;
    enum class Case { Resident, Paged, Trimmed };
    for (const auto kind : {Case::Resident,Case::Paged,Case::Trimmed}) {
        const bool ram = kind != Case::Paged, trimEnd = kind == Case::Trimmed;
        test::TempDirectory folder{"physical_legato",trimEnd ? "trimmed" : ram ? "ram" : "paged"};
        auto store = physicalLegatoProject(folder.path(),ram);
        auto& db = store->db();
        if (ram) db.exec("UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_a=1 WHERE clip_id=102");

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        constexpr auto due = 22286;
        constexpr auto cue = 4800 + due;
        const auto end = trimEnd ? 35200 : 48000;
        const auto pause = ram ? 0 : 2 * blockFrames;
        std::vector<float> pcm(static_cast<std::size_t>(end + pause + blockFrames));
        Playback playback{session,pcm};
        playback.paged = !ram;
        scene(*store,session,10);
        playback.through(6000);
        require(session.setExternalTempoAt(*store,140,quarter / 2), "perform tempo before the queued unwarped Legato");
        playback.through(16000);
        const LaunchRequest request{LaunchRequestKind::SlotPress,1,20,102,session.launchIncarnation()};
        require(session.postLaunchGesture(std::array{request}), "queue the physical one-shot Legato target");
        playback.through(16000 + blockFrames);
        const auto forecast = trackState(session).queued;
        playback.through(due + 1);
        const auto active = trackState(session);
        if (trimEnd) {
            playback.through(due + 3000);
            const auto tick = [](std::int64_t frame) { return frame * quarter / (rate / 2); };
            const LaunchClipRegionEdit edit{1,102,session.launchIncarnation(),active.run,
                {tick(4800),tick(40000),{}},ClipUpdateRate::None};
            require(session.postLaunchClipRegionEdit(edit), "trim the cued RAM one-shot's physical End");
        }
        if (!ram) {
            constexpr auto pausedAt = due + 6000;
            playback.through(pausedAt);
            session.transport().play(false);
            playback.through(pausedAt + blockFrames);
            db.exec("UPDATE clips SET gain_db=-6 WHERE id=102");
            require(session.refresh(*store), "rebuild the different bounded page bank while transport is stopped");
            playback.through(pausedAt + pause);
            session.transport().play();
        }
        playback.through(end + pause + blockFrames);
        const auto stop = playback.count == 3 ? playback.edges[2].sample : -1;
        std::printf("Physical Legato %s: frame %lld, expected cue %d, attack %.6f, remaining %lld, stop %lld\n",
            trimEnd ? "RAM with End edit" : ram ? "RAM" : "paged",
            static_cast<long long>(playback.edges[1].sample),cue,static_cast<double>(pcm[due]),
            static_cast<long long>(active.remainingSamples),static_cast<long long>(stop));
        for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
        matched &= forecast.clip == 102 && forecast.legatoSourceTick &&
            forecast.legatoSourceFrame && *forecast.legatoSourceFrame == cue && playback.count == 3 &&
            playback.edges[1].newClip == 102 && playback.edges[1].sample == due && playback.edges[2].newClip == 0 &&
            stop == end && active.remainingSamples == 48000 - due - 1 && std::abs(pcm[due] + .7f) < 1e-6f &&
            std::abs(pcm[static_cast<std::size_t>(due+12000+pause)] + (ram ? .8f : .8f * std::pow(10.f,-.3f))) < 1e-6f &&
            session.problems().empty();
    }
    require(matched, "both physical Legato backends keep the exact cue and remaining duration across tempo");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the physical Legato cue performs no callback allocation or file I/O");
}

void physicalLegatoRebasesItsCueOnLaterBank() {
    test::TempDirectory folder{"physical_legato","later-flat-clock"};
    auto store = physicalLegatoProject(folder.path(),true);
    store->db().exec("INSERT INTO scenes(id,ord) VALUES(30,2)");
    addClip(*store,folder.path(),103,30,2,true,2107,1,12000);
    store->db().exec("UPDATE clip_launch SET launch_quant=1 WHERE clip_id=103");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    constexpr auto due = 22286, rebase = due + 3000, next = rebase + 2;
    const auto clipTickAt20 = [](std::int64_t sourceFrame) { return sourceFrame * quarter / (3 * rate); };
    std::vector<float> pcm(next + blockFrames);
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(6000);
    require(session.setExternalTempoAt(*store,140,quarter / 2), "prepare the positive performed tempo boundary");
    playback.through(16000);
    const LaunchRequest first{LaunchRequestKind::SlotPress,1,20,102,session.launchIncarnation()};
    require(session.postLaunchGesture(std::array{first}), "take the first physical Legato cue");
    playback.through(rebase);
    require(playback.edges[1].sample == due && trackState(session).clip == 102, "start the original physical Legato run");
    require(session.setExternalTempo(*store,20), "replace the clock with a new tick-zero tempo");
    playback.through(rebase+1);
    const auto before = trackState(session);
    playback.through(next);
    const auto after = trackState(session);
    const LaunchRequest third{LaunchRequestKind::SlotPress,1,30,103,session.launchIncarnation()};
    require(session.postLaunchGesture(std::array{third}), "launch the next Warp Legato target on the new clock");
    playback.through(next + blockFrames);
    std::printf("Rebased physical Legato: 20 BPM source ticks %lld/%lld, next inherited %lld at %lld\n",
        static_cast<long long>(before.sourceTick),static_cast<long long>(after.sourceTick),
        static_cast<long long>(playback.edges[2].sourceTick),static_cast<long long>(playback.edges[2].sample));
    require(before.run == after.run && before.clip == 102 &&
            std::abs(before.sourceTick - clipTickAt20(4800 + rebase + 1)) <= 1 &&
            std::abs(after.sourceTick - clipTickAt20(4800 + next)) <= 1 && after.sourceTick > before.sourceTick,
            "physical source ticks advance in the new bank's geometry");
    require(playback.count == 3 && playback.edges[2].newClip == 103 && playback.edges[2].sample == next &&
            std::abs(playback.edges[2].sourceTick - clipTickAt20(next)) <= 1 && pcm[next] < -.4f,
            "the subsequent Warp Legato inherits the physical phase on the new geometry");
}

void physicalLegatoRepeat() {
    constexpr auto first = 22286; // Beat one with 120 BPM for half a beat, then 140 BPM.
    constexpr auto gridSecond = 42857, gridThird = 63429;
    for (const bool ram : {true, false}) {
        for (const auto variant : {0, 1, 2}) {
            const bool explicitGrid = variant == 1, loop = variant == 2;
            const auto start = loop ? 4801 : 4800;
            test::TempDirectory folder{"physical_legato_repeat", ram ? "ram" : "paged"};
            auto store = physicalLegatoProject(folder.path(), ram, 5, start, first);
            auto& db = store->db();
            db.exec("UPDATE clip_launch SET launch_mode=3 WHERE clip_id=102");
            if (!explicitGrid) db.exec("UPDATE clip_launch SET launch_quant=1 WHERE clip_id=102");
            if (loop) {
                // Start lies inside the loop. It rounds up by one sample
                // while the two loop pins round down.
                SQLite::Statement edit(db, "UPDATE clips SET loop_enabled=1,loop_start_ticks=?,loop_len_ticks=? WHERE id=102");
                edit.bind(1, quarter / 10);
                edit.bind(2, 8 * quarter / 5);
                edit.exec();
                db.exec("UPDATE clip_playback_details SET content_offset_ns=100010625,"
                        "loop_begin_ns=50010208,loop_end_ns=850010208,source_end_ns=1050000000 WHERE clip_id=102;"
                        "UPDATE clips SET length_ns=949989375 WHERE id=102");
            }
            store.reset();
            StoreError openError{};
            store = Store::open(folder.path() / "song.adi", openError);
            require(static_cast<bool>(store), "reopen the saved physical Legato Repeat clip");

            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store, {}, {2, rate, blockFrames})) throw std::runtime_error(session.error());
            const auto span = loop ? 40800 - start : rate;
            const auto second = explicitGrid ? gridSecond : span;
            const auto third = explicitGrid ? gridThird : 2 * span;
            const auto finish = third + span;
            const auto loopAttack = start - 2400;
            std::vector<float> pcm(static_cast<std::size_t>(finish + blockFrames + (loop ? loopAttack : 0)));
            Playback playback{session, pcm};
            playback.paged = !ram;
            scene(*store, session, 10);
            playback.through(6000);
            require(session.setExternalTempoAt(*store, 140, quarter / 2), "publish the performed tempo before Repeat");
            playback.through(explicitGrid ? 16000 : first);
            const auto press = [&](bool released) {
                OpRequest gesture;
                gesture.opType = "session.launchClip";
                gesture.payload = {{"track", 1}, {"scene", 20}, {"clip", 102},
                                   {"incarnation", session.launchIncarnation()}, {"release", released}};
                require(OpJournal(*store).commit(gesture).ok, "post the saved Repeat press or release");
            };
            press(false);
            if (explicitGrid) {
                playback.through(16000 + blockFrames);
                const auto queued = trackState(session).queued;
                require(queued.legatoSourceFrame == start + first, "the queued Repeat forecasts the exact physical cue");
            }
            playback.through(first + 1);
            const auto inherited = trackState(session);
            std::printf("Physical Repeat Legato %s %s: initial sample %.6f at %lld, remaining %lld\n",
                        ram ? "RAM" : "paged", loop ? "loop" : explicitGrid ? "grid" : "end",
                        static_cast<double>(pcm[first]), static_cast<long long>(playback.edges[1].sample),
                        static_cast<long long>(inherited.remainingSamples));
            require(playback.count == 2 && playback.edges[1].sample == first && inherited.clip == 102 &&
                    (loop || inherited.remainingSamples == span - first - 1) && pcm[first] == -.6f,
                    "the held Repeat first inherits the outgoing physical frame and remaining extent");
            playback.through(third + 1);
            press(true);
            playback.through(static_cast<std::int64_t>(pcm.size()));
            std::printf("  repeats at %lld/%lld, expected %d/%d\n",
                        static_cast<long long>(playback.edges[2].sample), static_cast<long long>(playback.edges[3].sample),
                        second, third);
            require(playback.edges[2].sample == second && playback.edges[2].newClip == 102 &&
                    playback.edges[3].sample == third && playback.edges[3].newClip == 102,
                    "subsequent repeats restart on the physical End or selected launch grid");
            require(pcm[static_cast<std::size_t>(second)] == -.5f && pcm[static_cast<std::size_t>(third)] == -.5f,
                    "the first sample of each held restart is audible at the literal physical Start");
            if (loop) {
                require(playback.count == 4 && trackState(session).completedLoops == 1 &&
                        pcm[static_cast<std::size_t>(finish + loopAttack)] == -.5f,
                        "release cancels loop retriggers and restores the ordinary physical loop");
            } else {
                require(playback.count == 5 && playback.edges[4].sample == finish && playback.edges[4].newClip == 0 &&
                        std::all_of(pcm.begin() + finish, pcm.end(), [](float frame) { return frame == 0; }),
                        "release cancels retriggers and leaves the final one-shot to finish normally");
            }
            require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
                    "Repeat uses the admitted pages without callback allocation or file I/O");
        }
    }
}

void longPagedRepeatKeepsStart() {
    test::TempDirectory folder{"session_repeat", "long-paged"};
    auto store = sceneProject(folder.path());
    {
        auto& db = store->db();
        db.exec("INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
        SQLite::Statement tempo(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(?,140,0)");
        tempo.bind(1, lastBeat * quarter);
        tempo.exec();
    }
    constexpr auto span = 4 * rate;
    static_assert(span > 3 * ClipPlayback::readAheadFrames(rate));
    // Start at the last sample of a page so the restarted block spans two.
    constexpr auto start = 8191;
    constexpr auto startNs = (1'000'000'000LL * start + rate / 2) / rate;
    addClip(*store, folder.path(), 101, 10, 17, false, start, 1, 12000);
    pinUnwarpedOneShot(*store, startNs, 4000000000);
    store->db().exec("UPDATE clip_launch SET launch_mode=3,ram_mode=0 WHERE clip_id=101");
    store.reset();
    StoreError openError{};
    store = Store::open(folder.path() / "song.adi", openError);
    require(static_cast<bool>(store), "reopen the long paged Repeat slot");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2, rate, blockFrames})) throw std::runtime_error(session.error());
    const auto press = [&](bool release) {
        OpRequest gesture;
        gesture.opType = "session.launchClip";
        gesture.payload = {{"track", 1}, {"scene", 10}, {"clip", 101},
                           {"incarnation", session.launchIncarnation()}, {"release", release}};
        require(OpJournal(*store).commit(gesture).ok, "post a persisted Repeat gesture");
    };
    constexpr auto after = blockFrames - 1;
    std::vector<float> pcm(2 * span + blockFrames);
    Playback playback{session, pcm};
    playback.paged = true;
    press(false);
    // One frame of the old run precedes the wide restart section.
    playback.through(span - 1);
    playback.through(span + after);
    require(playback.count == 2 && playback.edges[0].sample == 0 &&
            playback.edges[1].sample == span && playback.edges[1].newClip == 101,
            "the held Repeat retriggers inside the callback after four physical seconds");
    require(pcm[0] == .55f && pcm[span - 12000] == .55f, "the first run renders its start and distant source PCM");
    std::printf("Long paged Repeat: first sample %.6f, restart sample %.6f at %d\n",
                static_cast<double>(pcm[0]), static_cast<double>(pcm[span]), span);
    require(std::equal(pcm.begin(), pcm.begin() + after, pcm.begin() + span),
            "the long paged Repeat keeps its audible Start through the restart callback");
    press(true);
    playback.through(2 * span + blockFrames);
    require(playback.count == 3 && playback.edges[2].sample == 2 * span && playback.edges[2].newClip == 0 &&
            session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the released long run completes with no callback allocation or file I/O");
}

void physicalOneShotLinkedFollow(std::string_view action, bool ram, bool retime) {
    test::TempDirectory folder{"unwarped_follow", ram ? "one-shot-ram" : "one-shot-paged"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);");
    addClip(*store,folder.path(),101,10,5,false,4200,1,12000);
    pinUnwarpedOneShot(*store,50000000,800000000);
    if (!ram) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=101");
    const bool stops = action == "stop";
    const bool grid = action == "grid";
    if (!stops) {
        addClip(*store,folder.path(),102,20,2,false,1200);
        db.exec(grid ? "UPDATE clip_launch SET launch_quant=12 WHERE clip_id=102"
                     : "UPDATE clip_launch SET launch_quant=1 WHERE clip_id=102");
    }
    db.exec(stops ? "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_a=1 WHERE clip_id=101"
                  : "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_a=4 WHERE clip_id=101");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    constexpr auto end = 38400;
    constexpr auto lastSourcePulse = 37800;
    const auto target = grid ? (retime ? 42857 : 42000) : end;
    const auto attack = target + (retime ? 1029 : 1200);
    std::vector<float> pcm(static_cast<std::size_t>(attack + blockFrames));
    Playback playback{session,pcm};
    playback.paged = !ram;
    scene(*store,session,10);
    playback.through(6000);
    if (retime) require(session.setExternalTempoAt(*store,140,quarter/2), "apply 140 BPM before the linked deadline");
    playback.through(static_cast<std::int64_t>(pcm.size()));
    const auto count = grid ? std::size_t{3} : std::size_t{2};
    const auto at = playback.count >= 2 ? playback.edges[1].sample : -1;
    const auto last = playback.count >= 2 ? playback.edges[playback.count-1].sample : -1;
    std::printf("Pinned %s %.*s %d BPM: first edge=%lld final=%lld expected End=%d target=%d late PCM=%0.6f\n",
        ram ? "RAM" : "paged",static_cast<int>(action.size()),action.data(),retime ? 140 : 120,
        static_cast<long long>(at),static_cast<long long>(last),end,target,static_cast<double>(pcm[lastSourcePulse]));
    const auto expectedFinalClip = stops ? 0 : 102;
    require(playback.count == count && playback.edges[0].sample == 0 && playback.edges[0].newClip == 101 &&
            at == end && last == target && playback.edges[count-1].newClip == expectedFinalClip &&
            (!grid || playback.edges[1].newClip == 0) && pcm[lastSourcePulse] == .55f &&
            session.problems().empty(),"linked Follow waits for the complete physical one-shot, then respects the target grid");
    if (!stops) {
        const auto peak = std::max_element(pcm.begin()+attack-4,pcm.begin()+attack+5);
        require(std::abs((peak-pcm.begin())-attack) <= 1 && std::abs(*peak-.55f) < .04f,
                "an independent target PCM pulse confirms the exact launch phase");
    }
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "linked physical Follow performs no callback allocation or file I/O");
}

void physicalLegatoLoopFollowsExternalTempo() {
    enum class Entry { PastTargetEnd, AtOutgoingWrap, AtTargetEnd, FarCueAfterEdit };
    constexpr auto due = 22286;
    constexpr auto shortLoopEnd = 19200;
    constexpr auto manualStop = 84000;
    for (const bool ram : {true,false}) {
        for (const auto kind : {Entry::PastTargetEnd,Entry::AtOutgoingWrap,Entry::AtTargetEnd,Entry::FarCueAfterEdit}) {
            const bool editLegato = kind == Entry::FarCueAfterEdit;
            if (ram && editLegato) continue;
            const auto tag = kind == Entry::PastTargetEnd ? "past-end"
                : kind == Entry::AtOutgoingWrap ? "outgoing-wrap"
                : editLegato ? "exact-grid-saved-edit" : "target-wrap";
            const auto token = ram ? std::string(tag) : std::string(tag) + "-paged";
            test::TempDirectory folder{"physical_loop_legato",token.c_str()};
            auto store = physicalLegatoProject(folder.path(),ram);
            auto& db = store->db();
            const bool stopByFollow = kind != Entry::AtTargetEnd;
            const auto start = kind == Entry::AtTargetEnd ? 9600 : 4800;
            const auto loopBegin = kind == Entry::AtTargetEnd ? 3600 : editLegato ? 6000 : 9600;
            const auto loopEnd = kind == Entry::AtTargetEnd ? start + due : editLegato ? 40000 : shortLoopEnd;
            const auto cue = editLegato ? start + due : kind == Entry::AtOutgoingWrap ? start + 2400
                : loopBegin + (start + due - loopEnd) % (loopEnd - loopBegin);
            const auto wrap = due + loopEnd - cue;
            const auto stop = stopByFollow ? wrap + 2 * (loopEnd - loopBegin) : manualStop;
            const auto nanoseconds = [](std::int64_t frame) {
                return (frame * 1000000000 + rate / 2) / rate;
            };
            const auto setLoop = [&](int clip, int begin, int end) {
                db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760 WHERE id=" +
                        std::to_string(clip));
                SQLite::Statement update(db, "UPDATE clip_playback_details SET loop_begin_ns=?,loop_end_ns=? WHERE clip_id=?");
                update.bind(1,nanoseconds(begin)); update.bind(2,nanoseconds(end)); update.bind(3,clip); update.exec();
            };
            if (kind == Entry::AtTargetEnd)
                db.exec("UPDATE clip_playback_details SET content_offset_ns=200000000,source_end_ns=1083333333 WHERE clip_id=102");
            setLoop(102,loopBegin,loopEnd);
            if (editLegato) db.exec("UPDATE clip_launch SET legato=0 WHERE clip_id=102");
            if (kind == Entry::AtOutgoingWrap) setLoop(101,4800,2400+due);
            if (stopByFollow)
                db.exec("UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=3,follow_a=1 WHERE clip_id=102");
            store.reset();
            StoreError openError{};
            store = Store::open(folder.path() / "song.adi",openError);
            require(static_cast<bool>(store),"reopen the saved physical Legato loop");

            Session session;
            session.graph().setFadeFrames(0);
            if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
            std::vector<float> pcm(static_cast<std::size_t>(stop+blockFrames));
            Playback playback{session,pcm};
            playback.paged = !ram;
            scene(*store,session,10);
            playback.through(6000);
            require(session.setExternalTempoAt(*store,140,quarter / 2),"perform the clock change before loop Legato");
            if (editLegato) {
                playback.through(6001);
                OpRequest edit;
                edit.opType = "session.setLaunchSettings";
                edit.payload = {{"clip",102},{"legato",true}};
                require(OpJournal(*store).commit(edit).ok && session.refresh(*store),
                        "publish saved Legato for an idle paged loop");
                // The cue's page lies past both normal Start and loop-head
                // read-ahead, and the launch gives no earlier phase hint.
                playback.through(due);
            } else {
                playback.through(16000);
            }
            const LaunchRequest launch{LaunchRequestKind::SlotPress,1,20,102,session.launchIncarnation()};
            require(session.postLaunchGesture(std::array{launch}),"queue Legato into the physical loop");
            if (!editLegato) playback.through(16000+blockFrames);
            const auto forecast = trackState(session).queued;
            playback.through(wrap);
            const auto first = trackState(session);
            playback.through(wrap+1);
            const auto wrapped = trackState(session);
            if (!stopByFollow) {
                const LaunchRequest halt{LaunchRequestKind::StopTrack,1,{},{},session.launchIncarnation()};
                require(session.postLaunchGesture(std::array{halt}),"queue manual Stop after the cued loop wraps");
            }
            playback.through(static_cast<std::int64_t>(pcm.size()));

            audio::WavReader source(folder.path() / "102.wav");
            std::vector<float> raw(static_cast<std::size_t>(loopEnd));
            require(source.read(raw.data(),static_cast<std::uint32_t>(raw.size())) == raw.size(),
                    "read original PCM for the comparison");
            bool identical = true;
            auto read = cue;
            for (auto sample = due; sample < stop; ++sample) {
                identical &= pcm[static_cast<std::size_t>(sample)] == raw[static_cast<std::size_t>(read++)];
                if (read == loopEnd) read = loopBegin;
            }
            const auto actualStop = playback.count == 3 ? playback.edges[2].sample : -1;
            std::printf("Physical Legato loop %s %s: forecast %lld, cue %d, attack %.6f, wrap %d, stop %lld/%d, exact PCM %d\n",
                tag,ram ? "RAM" : "paged",static_cast<long long>(forecast.legatoSourceFrame.value_or(-1)),
                cue,static_cast<double>(pcm[due]),wrap,static_cast<long long>(actualStop),stop,identical);
            for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
            const bool matchedCue = editLegato ? pcm[due] == -.7f : forecast.legatoSourceFrame == cue;
            require(matchedCue && playback.count == 3 && playback.edges[1].sample == due &&
                    playback.edges[1].newClip == 102 && first.clip == 102 && first.run == wrapped.run &&
                    first.completedLoops == 0 && wrapped.completedLoops == 1 && playback.edges[2].newClip == 0 &&
                    actualStop == stop && identical && session.problems().empty() &&
                    std::all_of(pcm.begin()+stop,pcm.end(),[](float sample) { return sample == 0; }),
                    "physical Legato uses the exact inherited sample, lap boundaries, and Stop");
        }
    }
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
            "physical loop Legato performs no callback allocation or file I/O");
}

void nativeWarpToPhysicalLegatoScene(const char* mode, bool paged, bool targetLoop = false) {
    constexpr auto targetStart = 4800, cue = 15086;
    constexpr auto phaseFrames = cue - targetStart;
    constexpr auto loopBegin = 9600, loopEnd = 21600, loopLength = loopEnd - loopBegin;
    constexpr auto firstWrap = tempoSceneFrame + loopEnd - cue;
    const auto render = [&](bool tempo,bool wraps,bool pendingRefresh = false) {
        test::TempDirectory folder{"native_warp_to_raw_legato",wraps ? "wrap" : "advance"};
        auto store = sceneProject(folder.path());
        auto& db = store->db();
        // Keep the outgoing reader native in both takes.
        db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
                "INSERT INTO scenes(id,ord,tempo_enabled,tempo_bpm) VALUES(30,2,1,150);");
        if (tempo) db.exec("UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20");
        // The wider paged lap crosses multiple page boundaries beyond
        // the normal Start and Loop Begin warm ranges.
        addClip(*store,folder.path(),101,10,6,false,paged ? 4029 : 0,1,rate/2);
        addClip(*store,folder.path(),102,20,5,true,3086,1,12000);
        SQLite::Statement warpMode(db, "UPDATE audio_clips SET warp_mode=? WHERE clip_id=101");
        warpMode.bind(1,mode);
        warpMode.exec();
        db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=1000000000,"
                "loop_enabled=0,loop_len_ticks=NULL WHERE id=102;"
                "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(102,100000000,1100000000);"
                "UPDATE clip_launch SET launch_quant=1 WHERE clip_id=101;");
        if (paged) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id IN (101,102)");
        if (targetLoop) {
            db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=2306304,loop_len_ticks=2882880 WHERE id=102;"
                    "UPDATE clip_playback_details SET loop_begin_ns=200000000,loop_end_ns=450000000 WHERE clip_id=102;"
                    "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=3,follow_a=1 WHERE clip_id=102;");
        }
        constexpr auto oldStart = quarter/5;
        constexpr auto phaseTick = phaseFrames * quarter / (rate/2);
        SQLite::Statement oldGeometry(db,"UPDATE clips SET content_offset_ticks=?,loop_enabled=?,"
                "loop_start_ticks=?,loop_len_ticks=? WHERE id=101");
        oldGeometry.bind(1,oldStart);
        oldGeometry.bind(2,static_cast<int>(wraps));
        oldGeometry.bind(3,wraps ? oldStart+phaseTick : 0);
        const auto wrapQuarters = paged ? 3 : 1;
        if (wraps) oldGeometry.bind(4,wrapQuarters*quarter-phaseTick);
        else oldGeometry.bind(4);
        oldGeometry.exec();

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
        session.transport().play();
        const auto launch = tempoSceneFrame - (wraps ? wrapQuarters*rate/2 : phaseFrames);
        const auto stop = targetLoop ? firstWrap + 2*loopLength : tempoSceneFrame + rate - phaseFrames;
        std::vector<float> pcm(static_cast<std::size_t>(stop+blockFrames));
        Playback playback{session,pcm};
        playback.paged = paged;
        playback.through(launch);
        OpRequest start;
        start.opType = "session.launchClip";
        start.payload = {{"track",1},{"scene",10},{"clip",101},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(start).ok,"start the native Warp slot before the scene");
        playback.through(tempoSceneFrame - 3*blockFrames);
        require(playback.count == 1 && playback.edges[0].sample == launch,
                "the native source starts at the intended frame");
        if (pendingRefresh) {
            require(session.refresh(*store),"publish a compatible stored refresh with a replacement pager");
            require(session.graph().currentTransportState() != session.graph().adoptedTransportState(),
                    "the audio driver has yet to adopt the refreshed graph");
        }
        const auto* before = session.graph().currentTransportState();
        scene(*store,session,20);
        if (pendingRefresh) {
            require(session.error().find("waits for the adopted outgoing bank") != std::string::npos &&
                    session.graph().currentTransportState() == before,
                    "a pending paged replacement cannot supply the scene's before bank");
            return pcm;
        }
        bool exactLaps = true;
        if (targetLoop) {
            playback.through(firstWrap);
            const auto partial = trackState(session);
            playback.through(firstWrap+1);
            const auto firstFull = trackState(session);
            playback.through(firstWrap+loopLength+1);
            const auto finalLap = trackState(session);
            exactLaps = partial.clip == 102 && partial.run == firstFull.run && partial.run == finalLap.run &&
                partial.completedLoops == 0 && firstFull.completedLoops == 1 && finalLap.completedLoops == 2;
        }
        playback.through(stop+blockFrames);
        if (targetLoop) {
            audio::WavReader original(folder.path() / "102.wav");
            std::array<float,loopEnd> raw;
            require(original.read(raw.data(),static_cast<std::uint32_t>(raw.size())) == raw.size(),"read saved raw loop PCM");
            auto source = cue;
            for (auto sample=tempoSceneFrame; sample<stop; ++sample) {
                exactLaps &= pcm[static_cast<std::size_t>(sample)] == raw[static_cast<std::size_t>(source++)];
                if (source == loopEnd) source = loopBegin;
            }
            exactLaps &= std::all_of(pcm.begin()+stop,pcm.end(),[](float sample) { return sample == 0; });
            std::printf("Mixed physical loop: first wrap %lld, linked Stop %lld, exact phase and PCM %d\n",
                static_cast<long long>(firstWrap),static_cast<long long>(stop),exactLaps);
        }
        const auto* edge = playback.count >= 2 ? &playback.edges[1] : nullptr;
        const auto actualStop = playback.count >= 3 ? playback.edges[2].sample : -1;
        std::printf("Native %s %s Warp to raw Legato wraps=%d tempo=%d, cut %lld, source tick %lld, stop %lld/%lld, attack %.6f, clock %.0f\n",
            paged ? "paged" : "RAM",mode,wraps,tempo,static_cast<long long>(edge ? edge->sample : -1),
            static_cast<long long>(edge ? edge->sourceTick : -1),static_cast<long long>(actualStop),
            static_cast<long long>(stop),static_cast<double>(pcm[tempoSceneFrame]),
            session.beginRender().bpmAtTick(4*quarter));
        if (!session.error().empty()) std::printf("  %s\n",session.error().c_str());
        require(playback.sceneCount == 1 && playback.scenes[0].sample == tempoSceneFrame &&
                session.beginRender().bpmAtTick(4*quarter) == (tempo ? 140 : 120) && edge &&
                edge->newClip == 102 && edge->sample == tempoSceneFrame && playback.count == 3 &&
                playback.edges[2].newClip == 0 && actualStop == stop && pcm[tempoSceneFrame] == -.6f &&
                session.graph().renderedLatency() == 0 && session.problems().empty() &&
                exactLaps && callbackAllocations == 0 && audio::callbackFileIo == 0,
                "native outgoing source phase maps to the exact raw cue and End on the scene clock");
        return pcm;
    };
    for (bool wraps : {false,true}) {
        if ((paged || targetLoop) && !wraps) continue;
        const auto steady = render(false,wraps);
        const auto moved = render(true,wraps);
        require(steady == moved,"the tempo scene inherits the same source phase as the unchanged clock");
    }
    if (paged) (void)render(true,true,true);
}

void residentModeRamp(const char* mode, std::int64_t tolerance) {
    test::TempDirectory folder{"session_native_warp", mode};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    SQLite::Statement tempo(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(?,140,0)");
    tempo.bind(1, lastBeat * quarter); tempo.exec();
    // An interior pulse leaves room for Texture's grain jitter at launch and
    // across each loop wrap without changing the musical timing oracle.
    addClip(*store, folder.path(), 101, 10, 3, false, rate / 8);
    SQLite::Statement setting(db, "UPDATE audio_clips SET warp_mode=? WHERE clip_id=101");
    setting.bind(1, mode); setting.exec();

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    for (const auto& problem : session.problems()) std::printf("%s preparation: %s\n", mode, problem.c_str());
    session.transport().play();
    const auto end = frameAtBeat(10);
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session, pcm};
    playback.through(blockFrames);
    scene(*store, session, 10);
    playback.through(end);
    require(playback.count == 1 && playback.edges[0].sample == frameAtBeat(4) && playback.edges[0].newClip == 101,
        "resident Warp launches at the exact analytically integrated bar");
    require(std::all_of(pcm.begin(), pcm.begin() + frameAtBeat(4), [](float value) { return value == 0; }),
        "the resident slot is silent before its launch");

    constexpr auto searchRadius = 1200;
    std::int64_t worst = 0;
    unsigned audible = 0;
    for (int beat = 4; beat < 10; ++beat) {
        const auto expected = frameAtBeat(beat + 0.25);
        const auto peak = std::max_element(pcm.begin() + expected - searchRadius,
            pcm.begin() + expected + searchRadius + 1);
        if (*peak < 0.08f) continue;
        worst = std::max(worst, std::abs((peak - pcm.begin()) - expected));
        ++audible;
    }
    std::printf("Resident %s: %u/6 audible, maximum grid error %lld samples, C++ allocations %u, file I/O %u\n",
        mode, audible, static_cast<long long>(worst), callbackAllocations, audio::callbackFileIo.load());
    require(audible == 6 && worst <= tolerance && session.problems().empty(),
        "resident Warp follows the authored ramp across the slot loop");
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,
        "resident Warp performs no callback allocation or file I/O");
}
void scheduledPhysicalPagedLegato(bool ramp, bool queueStop) {
    test::TempDirectory directory{"long_paged_legato", ramp ? "variable" : "steady"};
    auto store = sceneProject(directory.path());
    auto& db = store->db();
    db.exec(ramp ? "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1)"
                 : "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    if (ramp) {
        SQLite::Statement change(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,140)");
        change.bind(1,quarter / 2);
        change.exec();
    }
    // Integrate the 120→140 ramp over the first half beat, then apply
    // the constant 140 BPM tail to the sixth/eighth quarter note.
    const auto due = ramp ? 124242 : 144000;
    const auto stopAt = ramp ? 165385 : 192000;
    constexpr auto oldStart = 2400;
    constexpr auto newStart = 4800;
    constexpr auto end = 216000;
    constexpr auto tail = 3000;
    static_assert(end > 3 * ClipPlayback::readAheadFrames(rate));
    addClip(*store,directory.path(),101,10,1,false,oldStart + due + tail,1,240000);
    pinUnwarpedOneShot(*store,50000000,4500000000);
    addClip(*store,directory.path(),102,20,1,true,newStart + due,1,240000);
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=4500000000,"
            "loop_enabled=0,loop_len_ticks=NULL WHERE id=102;"
            "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
            "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(102,100000000,4600000000);"
            "UPDATE clip_launch SET launch_quant=8,ram_mode=0 WHERE clip_id=102;");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    std::vector<float> pcm(end + blockFrames);
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(due-12000);
    require(playback.count == 1 && playback.edges[0].sample == 0 && playback.edges[0].newClip == 101,
            "play outgoing raw one-shot through actual persisted graph");
    const auto run = trackState(session).run;
    OpRequest press;
    press.opType = "session.launchClip";
    press.payload = {{"clip",102},{"track",1},{"scene",20},{"incarnation",session.launchIncarnation()}};
    require(OpJournal(*store).commit(press).ok,"audit the persisted slot press");
    playback.paged = true;
    playback.through(playback.first + blockFrames);
    const auto forecast = trackState(session).queued;
    if (queueStop) {
        playback.through(due-6000);
        OpRequest stop;
        stop.opType = "session.stopTrack";
        stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(stop).ok,"audit Stop superseding the posted slot press");
        playback.through(playback.first + blockFrames);
        const auto queued = trackState(session).queued;
        require(queued.clip == 0 && queued.action == LaunchQueuedAction::Stop,
                "Stop replaced the pending launch");
    }
    playback.through(due + tail + 1);
    const auto after = trackState(session);
    playback.through(end + blockFrames);
    require(session.problems().empty() && forecast.legatoSourceFrame == newStart + due,
            "a long raw slot forecasts the exact physical Legato cue");
    if (queueStop) {
        require(playback.count == 2 && playback.edges[1].sample == stopAt && playback.edges[1].newClip == 0 &&
                after.run == run && pcm[static_cast<std::size_t>(due+tail)] == .55f,
                "Stop holds the old PCM until its own quantized grid");
    } else {
        require(playback.count == 3 && playback.edges[1].newClip == 102 && playback.edges[1].sample == due &&
                pcm[static_cast<std::size_t>(due)] == -.5f && playback.edges[2].newClip == 0 &&
                playback.edges[2].sample == end,
                "a warm scheduled one-shot takes over at the exact cue and stops at its physical End");
    }
    require(callbackAllocations == 0 && audio::callbackFileIo == 0,"physical launch probe allocates no callback memory or file I/O");
}

void longPagedRepeatLegato(bool loop) {
    constexpr auto due = 144000, next = due + rate / 2, last = next + rate / 2;
    constexpr auto start = 7 * 8192 - 1, stride = rate, head = start - stride;
    constexpr auto cue = start + due, wrapTail = 37, loopEnd = cue + wrapTail, end = 236000;
    constexpr auto cueFrames = blockFrames - 17;
    static_assert(end - start > 3 * ClipPlayback::readAheadFrames(rate));
    const auto ns = [](std::int64_t frame) { return (frame * 1'000'000'000 + rate / 2) / rate; };
    test::TempDirectory folder{"long_paged_repeat_legato", loop ? "loop" : "one-shot"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    addClip(*store, folder.path(), 101, 10, 1, false, 2400, 1, 260000);
    pinUnwarpedOneShot(*store, 50000000, 5000000000);
    // The saved Start, wrapped head and far inherited cue all have
    // distinct audible markers. Start also straddles a page boundary.
    addClip(*store, folder.path(), 102, 20, 5, true, head, 1, stride);
    db.exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
            "UPDATE clip_launch SET launch_mode=3,launch_quant=8,ram_mode=0 WHERE clip_id=102");
    {
        SQLite::Statement clip(db, "UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,"
                                   "length_ns=?,loop_enabled=?,loop_start_ticks=?,loop_len_ticks=? WHERE id=102");
        clip.bind(1, ns(end - start));
        clip.bind(2, static_cast<int>(loop));
        clip.bind(3, loop ? head * quarter / (rate / 2) : 0);
        if (loop) clip.bind(4, (loopEnd - head) * quarter / (rate / 2));
        else clip.bind(4);
        clip.exec();
        SQLite::Statement pins(db, "INSERT INTO clip_playback_details"
                                   "(clip_id,content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns) VALUES(102,?,?,?,?)");
        pins.bind(1, ns(start));
        pins.bind(2, ns(end));
        if (loop) {
            pins.bind(3, ns(head));
            pins.bind(4, ns(loopEnd));
        } else {
            pins.bind(3);
            pins.bind(4);
        }
        pins.exec();
    }
    store.reset();
    StoreError openError{};
    store = Store::open(folder.path() / "song.adi", openError);
    require(static_cast<bool>(store), "reopen the saved long paged Repeat");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, {2, rate, blockFrames})) throw std::runtime_error(session.error());
    const auto finish = last + (loop ? loopEnd : end) - start;
    std::vector<float> pcm(static_cast<std::size_t>(finish + blockFrames));
    Playback playback{session, pcm};
    scene(*store, session, 10);
    playback.through(due - rate / 4);
    const auto press = [&](bool release) {
        OpRequest gesture;
        gesture.opType = "session.launchClip";
        gesture.payload = {{"clip", 102}, {"track", 1}, {"scene", 20}, {"release", release},
                           {"incarnation", session.launchIncarnation()}};
        require(OpJournal(*store).commit(gesture).ok, "post the persisted Repeat gesture");
    };
    press(false);
    playback.paged = true;
    playback.through(playback.first + blockFrames);
    const auto forecast = trackState(session).queued;
    require(forecast.legatoSourceFrame == cue, "forecast the exact far cue for the held Repeat press");
    playback.through(due - 17);
    playback.through(due + cueFrames);
    require(playback.count == 2 && playback.edges[1].sample == due && playback.edges[1].newClip == 102 &&
            pcm[due] == -.9f && (!loop || pcm[due + wrapTail] == -.5f),
            "reserve and play the complete first held cue including its immediate physical wrap");
    playback.through(last + cueFrames);
    press(true);
    playback.through(finish + blockFrames);

    audio::WavReader file(folder.path() / "102.wav");
    std::vector<float> raw(end);
    require(file.read(raw.data(), end) == raw.size(), "read the immutable saved source for comparison");
    for (int i = 0; i < cueFrames; ++i) {
        const auto source = loop && i >= wrapTail ? head + i - wrapTail : cue + i;
        require(pcm[static_cast<std::size_t>(due + i)] == raw[static_cast<std::size_t>(source)] &&
                pcm[static_cast<std::size_t>(next + i)] == raw[static_cast<std::size_t>(start + i)] &&
                pcm[static_cast<std::size_t>(last + i)] == raw[static_cast<std::size_t>(start + i)],
                "the exact inherited block and both page-crossing saved Starts match the source");
    }
    require(playback.edges[2].sample == next && playback.edges[3].sample == last && pcm[next] == -.6f && pcm[last] == -.6f,
            "the held retriggers land on the next grids at the audible saved physical Start");
    if (loop) {
        require(playback.count == 4 && trackState(session).completedLoops == 1 &&
                pcm[static_cast<std::size_t>(finish)] == -.5f,
                "release cancels later retriggers and allows the ordinary physical loop wrap");
    } else {
        require(playback.count == 5 && playback.edges[4].newClip == 0 && playback.edges[4].sample == finish &&
                std::all_of(pcm.begin() + finish, pcm.end(), [](float frame) { return frame == 0; }),
                "release cancels later retriggers and leaves the last physical one-shot to finish");
    }
    require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "long paged Repeat Legato performs no callback allocation or file I/O");
    std::printf("Long paged Repeat Legato %s: cue %d at %d, Starts at %d/%d, end/wrap %d\n",
                loop ? "loop" : "one-shot", cue, due, next, last, finish);
}

enum class StalledLegato { User, Linked, TiedUser, Repeat };

void coldPhysicalPagedLegato(bool queueStop, StalledLegato mode = StalledLegato::User, bool noGrid = false) {
    const auto linked = mode == StalledLegato::Linked || mode == StalledLegato::TiedUser;
    const auto coldUser = mode == StalledLegato::TiedUser;
    test::TempDirectory directory{"long_paged_legato", queueStop ? "cold-stop" : "missing-page"};
    auto store = sceneProject(directory.path());
    auto& db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    constexpr auto due = 144000;
    constexpr auto oldStart = 2400;
    constexpr auto loopBegin = 124800;
    constexpr auto tail = 3000;
    constexpr auto stopAt = 192000;
    constexpr auto cuePage = 18;
    constexpr auto cue = cuePage * 8192 - 1;
    const auto stalledPage = coldUser ? 15 : cuePage;
    constexpr std::uint64_t incarnation = 111;
    addClip(*store,directory.path(),101,10,1,false,(linked ? loopBegin : oldStart + due) + tail,1,240000);
    pinUnwarpedOneShot(*store,50000000,4500000000);
    if (linked) db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=2882880 WHERE id=101;"
            "UPDATE clip_playback_details SET loop_begin_ns=2600000000,loop_end_ns=3050000000 WHERE clip_id=101;"
            "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_a=4 WHERE clip_id=101;");
    static_assert(oldStart + due == 146400);
    addClip(*store,directory.path(),102,20,1,true,cue,1,linked ? 260000 : 240000);
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=4500000000,"
            "loop_enabled=0,loop_len_ticks=NULL WHERE id=102;"
            "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
            "UPDATE clip_launch SET launch_quant=8,ram_mode=0 WHERE clip_id=102;");
    db.exec(linked ? "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(102,521979167,5021979167)"
                   : "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(102,71979167,4571979167)");
    if (mode == StalledLegato::Repeat) db.exec("UPDATE clip_launch SET launch_mode=3 WHERE clip_id=102");
    if (noGrid) db.exec("UPDATE clip_launch SET launch_quant=1 WHERE clip_id=102");
    if (coldUser) {
        db.exec("INSERT INTO scenes(id,ord) VALUES(30,2)");
        addClip(*store,directory.path(),103,30,1,true,127200,1,240100);
        db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=4500000000,"
                "loop_enabled=0,loop_len_ticks=NULL WHERE id=103;"
                "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=103;"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(103,100000000,4600000000);"
                "UPDATE clip_launch SET launch_quant=8,ram_mode=0 WHERE clip_id=103;");
    }
    struct Gate { std::int64_t page; std::atomic<bool> blocked{false}, resume{false}; } gate{stalledPage};
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&gate,
        .beforePageClaim=[](void* opaque,std::int64_t,std::int64_t requestedPage) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            if (requestedPage != state.page) return;
            state.blocked.store(true,std::memory_order_release);
            while (!state.resume.load(std::memory_order_acquire)) std::this_thread::yield();
        }};
    const auto project = readClipProject(*store,rows::readModel(*store),true);
    std::vector<std::string> problems;
    TempoMap clock;
    clock.events.push_back({0,120,0});
    const auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,incarnation,problems,
        kSessionResidentPcmBudget,{}, {},{},true);
    const auto* target = bank ? bank->clip(102) : nullptr;
    require(target && target->pageReader() && problems.empty(),"prime only the long physical Start window");
    auto& pages = *target->pageReader();
    // The guard releases the worker on assertion failures and outlives the
    // driver. The probe's storage survives until the reader is destroyed.
    struct ResumeOnExit { Gate& gate; ~ResumeOnExit(){ gate.resume.store(true,std::memory_order_release); } } resume{gate};
    pages.setRequestSnapshotProbeForTest(&probe);
    LaunchAudioRuntime runtime(bank,{1},blockFrames);
    LaunchAudioDriver driver(1);
    Transport transport;
    transport.play();
    std::vector<float> pcm(stopAt + blockFrames);
    struct Events { std::array<LaunchTransition,4> edges{}; std::size_t count = 0; } events;
    const auto through = [&](std::int64_t end) {
        while (transport.position() < end) {
            LaunchBlock block;
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames,end - transport.position()));
            block.clock = &clock;
            block.tickAtSample = [](const void* context,std::int64_t sample) noexcept {
                return static_cast<const TempoMap*>(context)->secondsToTicks(static_cast<double>(sample) / rate);
            };
            block.sampleAtTick = [](const void* context,std::int64_t tick) noexcept -> std::int64_t {
                return std::llround(static_cast<const TempoMap*>(context)->ticksToSeconds(tick) * rate);
            };
            std::array<float,blockFrames> right{};
            float* channels[]{pcm.data() + transport.position(), right.data()};
            NodeIo io;
            io.out = channels;
            io.channels = 2;
            io.frames = block.frames;
            io.sampleRate = rate;
            {
                const audio::CallbackScope scope;
                runtime.begin(driver,block,transport,transport.position(),&events,
                    [](void* opaque,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& out = *static_cast<Events*>(opaque);
                        if (out.count < out.edges.size()) out.edges[out.count++] = edge;
                    });
                runtime.overlay(1,io);
                runtime.finish();
            }
            transport.advance(block.frames);
        }
    };
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,incarnation}}),"queue old clip");
    through(132000);
    std::array<LaunchTrackStatus,1> rows{};
    LaunchStatusHeader status;
    if (linked) {
        require(driver.readStatus(rows,status) && rows[0].queued.action == LaunchQueuedAction::None,
                "private linked cue does not become a user-queued action");
    } else {
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,20,102,incarnation}}),"queue far cue");
        through(132000 + blockFrames);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    if (coldUser) {
        const auto ready = [&] {
            const audio::CallbackScope scope;
            if (!pages.reserveCue(102,cue,blockFrames)) return false;
            pages.releaseCue(102);
            return true;
        };
        while (!ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        require(ready(),"the tied Follow is already warm before queuing the manual cue");
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,30,103,incarnation}}),"queue the manual candidate on the same grid as the warmed Follow");
        through(132000 + blockFrames);
        require(driver.readStatus(rows,status) && rows[0].queued.clip == 103 && rows[0].queued.legatoSourceFrame == 127200,
                "the public forecast belongs to the coincident manual candidate");
    }
    while (!gate.blocked.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(gate.blocked.load(std::memory_order_acquire),"the worker reached the stalled page of the exact cue");
    if (queueStop) require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}}),"replace pending cue with Stop");
    through(due + tail + 1);
    require(events.count == 1 && events.edges[0].newClip == 101 && pcm[due + tail] == .55f,
        "the unready cue leaves the outgoing PCM and previous run intact");
    gate.resume.store(true,std::memory_order_release);
    through(stopAt + 1);
    require((queueStop ? events.count == 2 && events.edges[1].newClip == 0 && events.edges[1].sample == stopAt
                       : events.count == 1) && pages.underrunSamples() == 0 && callbackAllocations == 0 &&
            audio::callbackFileIo == 0,
        "a rejected cue never becomes a run, even after worker completion, while a newer Stop keeps its own grid");
    std::printf("Mandatory page seam: frame %d, held page %d, old tail %.6f, target underruns %u, Stop %lld, mode %d\n",
        cue,stalledPage,static_cast<double>(pcm[due+tail]),pages.underrunSamples(),
        static_cast<long long>(events.count == 2 ? events.edges[1].sample : -1),static_cast<int>(mode));
}

enum class LinkedPagedLegato { Follow, EarlierUser, CoincidentUser, Stop };

void linkedLongPagedLegato(bool ramp, LinkedPagedLegato action, bool noGrid = false) {
    test::TempDirectory folder{"long_paged_linked_legato",ramp ? "ramp" : "steady"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    db.exec(ramp ? "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1)"
                 : "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    if (ramp) {
        SQLite::Statement change(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,140)");
        change.bind(1,quarter / 2);
        change.exec();
    }
    const auto firstLap = ramp ? 110000 : 120000;
    const auto followAt = noGrid ? firstLap : ramp ? 124242 : 120000;
    const auto stopAt = ramp ? 165385 : 192000;
    const auto due = action == LinkedPagedLegato::EarlierUser ? 113956 : followAt;
    const auto user = action == LinkedPagedLegato::EarlierUser || action == LinkedPagedLegato::CoincidentUser;
    constexpr auto oldStart = 2400;
    constexpr auto loopBegin = 100800;
    constexpr auto targetStart = 4800;
    constexpr auto tail = 3000;
    const auto period = oldStart + firstLap - loopBegin;
    const auto phase = [&](int at) { return loopBegin + (at - firstLap) % period; };
    const auto cue = targetStart + phase(due) - oldStart;
    const auto followedCue = targetStart + phase(followAt) - oldStart;
    addClip(*store,folder.path(),101,10,1,false,phase(followAt + tail),1,240000);
    pinUnwarpedOneShot(*store,50000000,4500000000);
    db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=2882880 WHERE id=101;"
            "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_a=4 WHERE clip_id=101;");
    {
        SQLite::Statement loop(db,"UPDATE clip_playback_details SET loop_begin_ns=2100000000,loop_end_ns=? WHERE clip_id=101");
        loop.bind(1,static_cast<std::int64_t>(ramp ? 2341666667 : 2550000000));
        loop.exec();
    }
    const auto target = [&](int id, int sceneId, int pulse, int quantization) {
        addClip(*store,folder.path(),id,sceneId,1,true,pulse,1,id == 103 ? 240100 : 240000);
        SQLite::Statement clip(db,"UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=4500000000,"
                                  "loop_enabled=0,loop_len_ticks=NULL WHERE id=?");
        clip.bind(1,id); clip.exec();
        SQLite::Statement audio(db,"UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=?");
        audio.bind(1,id); audio.exec();
        SQLite::Statement pin(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(?,100000000,4600000000)");
        pin.bind(1,id); pin.exec();
        SQLite::Statement setting(db,"UPDATE clip_launch SET launch_quant=?,ram_mode=0 WHERE clip_id=?");
        setting.bind(1,quantization); setting.bind(2,id); setting.exec();
    };
    target(102,20,followedCue,noGrid ? 1 : 8);
    if (user) {
        db.exec("INSERT INTO scenes(id,ord) VALUES(30,2)");
        target(103,30,cue,action == LinkedPagedLegato::EarlierUser ? 12 : 8);
    }
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    std::vector<float> pcm(static_cast<std::size_t>(stopAt + blockFrames));
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(firstLap-12000);
    const auto original = trackState(session);
    require(original.clip == 101 && original.queued.action == LaunchQueuedAction::None,
            "internal Linked Follow never appears as a user-queued action");
    playback.paged = true;
    const auto postAt = firstLap - (action == LinkedPagedLegato::EarlierUser ? 100 : 5000);
    playback.through(postAt);
    if (user || action == LinkedPagedLegato::Stop) {
        OpRequest gesture;
        gesture.opType = user ? "session.launchClip" : "session.stopTrack";
        gesture.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
        if (user) {
            gesture.payload["clip"] = 103;
            gesture.payload["scene"] = 30;
        }
        require(OpJournal(*store).commit(gesture).ok,"publish a saved user action before the physical follow lap");
        playback.through(postAt+1);
        const auto planned = trackState(session).queued;
        if (user) require(planned.clip == 103 && planned.legatoSourceFrame == cue,
            "the actual earlier or tied user launch keeps its public physical forecast");
        else require(planned.action == LaunchQueuedAction::Stop,"the explicit Stop replaces the follow");
    }
    const auto take = action == LinkedPagedLegato::Stop ? stopAt + 1 : due + blockFrames;
    playback.through(take);
    const auto peak = pcm[static_cast<std::size_t>(due)];
    std::printf("%s action %d: physical lap %d, wanted %d, target cue %d, clip %lld, cut %lld, PCM %.6f, retained %.6f\n",
        ramp ? "ramp" : "steady",static_cast<int>(action),firstLap,due,cue,
        static_cast<long long>(playback.edges[1].newClip),static_cast<long long>(playback.edges[1].sample),
        static_cast<double>(peak),static_cast<double>(pcm[static_cast<std::size_t>(followAt+tail)]));
    for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
    if (action == LinkedPagedLegato::Stop) {
        require(playback.count == 2 && playback.edges[1].newClip == 0 && playback.edges[1].sample == stopAt &&
                playback.edges[1].sourceTick == 0 && pcm[static_cast<std::size_t>(followAt+tail)] == .55f,
                "Stop suppresses the linked launch and the old pinned loop remains audible through its own grid");
    } else {
        require(playback.count == 2 && playback.edges[1].newClip == (user ? 103 : 102) &&
                playback.edges[1].sample == due && peak == -.5f && trackState(session).queued.action == LaunchQueuedAction::None,
                "the valid successor lands at its grid with the inherited raw sample");
    }
    require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "Linked Follow prefetch and physical cue admission do no callback allocation or file IO");
}

void attachedRawFollow(std::string_view mode) {
    constexpr std::int64_t sourceOffset = 64000, targetOffset = 145000;
    const bool longTarget = mode.starts_with("long-");
    const bool noPriorBank = mode == "long-no-bank";
    const bool coldManual = mode == "long-cold";
    const bool nonLegato = mode == "long-no-legato";
    const bool steady = mode == "steady";
    const bool performed = mode == "retime" || mode == "long-retime";
    // Two quarters on the authored 120-to-140 ramp, or on a performed
    // 120-to-140 step at half a quarter, rounded to the device sample.
    const std::int64_t lap = longTarget ? (performed ? 42857 : 42769) : 8200;
    const std::int64_t targetFrames = longTarget ? 131100 : 16800;
    const std::int64_t fileFrames = longTarget ? 320000 : 200000;
    const bool badDuration = mode == "duration";
    const bool badWindow = mode == "window";
    const bool staleFrames = mode == "stale-frames";
    const bool shortData = mode == "short-wav";
    const bool staleRate = mode == "stale-rate";
    const bool wrongFileMetadata = staleFrames || shortData || staleRate;
    const bool refuses = badDuration || badWindow || wrongFileMetadata || noPriorBank || nonLegato;
    const bool needStop = mode == "stop" || mode == "long-ramp" || refuses || coldManual;
    const auto stopAt = refuses || coldManual ? lap - 137 : needStop ? lap + 3137 : targetFrames;
    std::vector<float> source(static_cast<std::size_t>(fileFrames));
    for (std::size_t i = 0; i < source.size(); ++i)
        source[i] = (static_cast<float>(i) + 1.f) / 524288.f;
    const std::string label(mode);
    test::TempDirectory folder{"session_attached_raw_follow",label.c_str()};
    auto store = sceneProject(folder.path());
    const auto writeWave = [&](const char* name, std::uint32_t actualRate, std::int64_t actualFrames) {
        const auto file = folder.path()/name;
        {
            audio::WavWriter writer(file,actualRate,1,audio::WavFormat::Float32);
            writer.write(source.data(),static_cast<std::uint32_t>(actualFrames));
            writer.close();
        }
        const auto hash = media::blake3File(file);
        require(static_cast<bool>(hash),"hash the actual native PCM used by the attachment");
        return hash.hex;
    };
    const auto sourceHash = writeWave("raw.wav",rate,fileFrames);
    const auto targetHash = wrongFileMetadata ? writeWave("target.wav",staleRate ? rate/2 : rate,
        staleFrames ? 170000 : shortData ? targetOffset + targetFrames - 1 : fileFrames) : sourceHash;
    {
        auto& db = store->db();
        db.exec(steady || performed ? "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)"
                                    : "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1),(5765760,140,0)");
        db.exec("INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
        const auto addMedia = [&](int id, const char* file, const std::string& hash) {
            SQLite::Statement mediaRow(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                                         " VALUES(?,?,?,'wav',48000,1,?)");
            mediaRow.bind(1,id);
            mediaRow.bind(2,hash);
            mediaRow.bind(3,file);
            mediaRow.bind(4,fileFrames);
            mediaRow.exec();
        };
        addMedia(201,"raw.wav",sourceHash);
        if (wrongFileMetadata) addMedia(202,"target.wav",targetHash);
        const auto add = [&](int clip, int sceneId, int mediaId, std::int64_t offset, std::int64_t frames,
                             std::int64_t ns, bool legato) {
            std::array<OpRequest,4> ops;
            ops[0].opType = "clip.create";
            ops[0].payload = {{"id",clip},{"track",1},{"kind","audio"},{"pos",quarter},{"length",quarter}};
            ops[1].opType = "clip.attachAudio";
            ops[1].payload = {{"id",clip},{"media",mediaId},{"frames",frames}};
            ops[2].opType = "session.setSlotClip";
            ops[2].payload = {{"track",1},{"scene",sceneId},{"clip",clip}};
            ops[3].opType = "session.setLaunchSettings";
            ops[3].payload = {{"clip",clip},{"ram",false},{"fade",false},{"legato",legato}};
            require(OpJournal(*store).commit(ops).ok,"save the paged raw attachment and its slot");
            SQLite::Statement attached(db,"UPDATE audio_clips SET src_start_frames=? WHERE clip_id=?");
            attached.bind(1,offset);
            attached.bind(2,clip);
            attached.exec();
            SQLite::Statement absolute(db,"UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,"
                                          "length_ns=? WHERE id=?");
            absolute.bind(1,ns);
            absolute.bind(2,clip);
            absolute.exec();
        };
        const auto ns = [](std::int64_t frames) {
            return std::llround(static_cast<long double>(frames) * 1000000000 / rate);
        };
        add(101,10,201,sourceOffset,lap,ns(lap),false);
        add(102,20,wrongFileMetadata ? 202 : 201,badWindow ? fileFrames - 4096 : targetOffset,targetFrames,
            ns(targetFrames + (badDuration ? 1 : 0)),!nonLegato);
        if (!coldManual)
            db.exec("UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_a=4 WHERE clip_id=101");
        SQLite::Statement targetGrid(db,"UPDATE clip_launch SET launch_quant=? WHERE clip_id=102");
        targetGrid.bind(1,static_cast<int>(longTarget && !coldManual ? LaunchQuantization::Half : LaunchQuantization::None) + 1);
        targetGrid.exec();
    }
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(store && store->db().execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id IN (101,102)").getInt() == 0,
            "reopen the absolute slots without stored source pins");

    const auto rows = rows::readModel(*store);
    const auto project = readClipProject(*store,rows,true);
    auto clock = TempoMap::fromRows(rows.tempo);
    std::vector<std::string> problems;
    const auto prepared = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,1,problems,
        kSessionResidentPcmBudget,{}, {},{},longTarget && !noPriorBank);
    const auto* exactSource = prepared ? prepared->clip(101) : nullptr;
    const auto* exactTarget = prepared ? prepared->clip(102) : nullptr;
    auto* sourceReader = exactSource ? exactSource->pageReader() : nullptr;
    auto* targetReader = exactTarget ? exactTarget->pageReader() : nullptr;
    const bool sourceReady = sourceReader && exactSource->frames() == static_cast<std::uint64_t>(lap) &&
        sourceReader->matchesFormat(rate,2,blockFrames) && sourceReader->allPhysicalPhasesPrimed(101);
    const bool targetReady = targetReader && exactTarget->frames() == static_cast<std::uint64_t>(targetFrames) &&
        targetReader->matchesFormat(rate,2,blockFrames) &&
        targetReader->allPhysicalPhasesPrimed(102) == !longTarget;
    bool exactCue = false, rejectsPastEnd = false, coldCue = false, warmStart = false;
    if (targetReady) {
        const audio::CallbackScope callback;
        coldCue = !targetReader->reserveCue(102,lap,blockFrames,false);
        if (!coldCue && targetReader->read(102,lap,blockFrames)) {
            const auto channel = targetReader->channel(0);
            exactCue = channel.size() == blockFrames && std::equal(channel.begin(),channel.end(),source.begin()+targetOffset+lap);
        }
        targetReader->releaseCue(102);
        rejectsPastEnd = !targetReader->reserveCue(102,targetFrames,blockFrames,false);
        targetReader->releaseCue(102);
        if (longTarget && targetReader->reserveCue(102,0,blockFrames,false) && targetReader->read(102,0,blockFrames)) {
            const auto channel = targetReader->channel(0);
            warmStart = channel.size() == blockFrames && std::equal(channel.begin(),channel.end(),source.begin()+targetOffset);
        }
        targetReader->releaseCue(102);
    }
    std::printf("Prepared %.*s: source %d, target %d, warm Start %d, inherited cue exact %d, cold %d, past End rejected %d, diagnostics %zu\n",
        static_cast<int>(mode.size()),mode.data(),sourceReady,targetReady,warmStart,exactCue,coldCue,rejectsPastEnd,problems.size());
    if (refuses) {
        const std::string_view diagnostic = shortData ? "clips#102: source window outside audio; silent"
            : wrongFileMetadata ? "Session clips#102: opened PCM does not match its native attachment"
            : noPriorBank ? "Session clips#102: Session unwarped source needs an identical running page bank"
            : "Session clips#102: Session audio requires a constant prepared tempo";
        require(sourceReady && !exactTarget && problems.size() == 1 && problems.front() == diagnostic,
                "saved geometry and actual native PCM must both cover the complete attachment");
    }
    if (noPriorBank) return;
    if (mode == "long-retime" && targetReady) {
        auto stepClock = clock;
        stepClock.events.push_back({quarter/2,140,0});
        std::vector<std::string> retimeProblems;
        const auto retimed = prepareStoredLaunchProject(*project,stepClock,rate,2,blockFrames,1,retimeProblems,
            kSessionResidentPcmBudget,{}, {},{project.get(),prepared.get()},false);
        const auto* reused = retimed ? retimed->clip(102) : nullptr;
        require(reused && reused->pageReader() == targetReader && retimeProblems.empty(),
                "a performed step keeps the original validated long page reader");
    }

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    std::vector<float> pcm(static_cast<std::size_t>(stopAt + blockFrames));
    Playback playback{session,pcm};
    playback.paged = true;
    scene(*store,session,10);
    if (performed) {
        playback.through(1000);
        require(session.setExternalTempoAt(*store,longTarget ? 140 : 90,longTarget ? quarter/2 : quarter/8),
                "retime the stable running raw slot with a performed step");
    }
    if (coldManual) {
        const auto pressAt = lap - 2000;
        playback.through(pressAt);
        const auto old = trackState(session);
        OpRequest press;
        press.opType = "session.launchClip";
        press.payload = {{"track",1},{"scene",20},{"clip",102},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(press).ok,"press the manual None target at a cold late cue");
        playback.through(pressAt+64);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        require(OpJournal(*store).commit(press).ok,"press again within the same cold source page");
        playback.through(pressAt+128);
        const auto after = trackState(session);
        require(old.run != 0 && after.run == old.run && after.clip == 101 && playback.count == 1 &&
                after.queued.action == LaunchQueuedAction::None,
                "manual None refuses the cold cue without fetching it or scheduling a deferred launch");
    }
    playback.through(lap-257);
    const auto initial = trackState(session);
    const auto step = session.beginRender().bpmAtTick(quarter);
    playback.through(stopAt);
    const auto beforeStop = trackState(session);
    if (needStop) {
        OpRequest stop;
        stop.opType = "session.stopTrack";
        stop.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(stop).ok,"send manual Stop on the same timeline");
    }
    playback.through(static_cast<std::int64_t>(pcm.size()));
    std::int64_t mismatch = -1;
    for (std::int64_t at = 0; at < static_cast<std::int64_t>(pcm.size()); ++at) {
        const auto index = (at < lap ? sourceOffset : targetOffset) + at;
        const auto expected = at < stopAt ? source[static_cast<std::size_t>(index)] : 0.f;
        if (pcm[static_cast<std::size_t>(at)] != expected) {
            mismatch = at;
            break;
        }
    }
    const auto count = refuses || coldManual ? std::size_t{2} : std::size_t{3};
    const auto oldStop = playback.count == count ? playback.edges[count-1].sample : -1;
    std::printf("Linked %.*s: launch edges %zu, next clip %lld at %lld, Stop %lld, first PCM mismatch %lld, alloc %u, IO %u\n",
        static_cast<int>(mode.size()),mode.data(),playback.count,
        static_cast<long long>(playback.edges[1].newClip),static_cast<long long>(playback.edges[1].sample),
        static_cast<long long>(oldStop),static_cast<long long>(mismatch),callbackAllocations,audio::callbackFileIo.load());
    require(step == (steady ? 120 : performed && !longTarget ? 90 : 140) && (steady || sourceReady) &&
            initial.clip == 101 && initial.queued.action == LaunchQueuedAction::None &&
            mismatch == -1 && playback.count == count && playback.edges[0].sample == 0 &&
            oldStop == stopAt && trackState(session).clip == 0 && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "the stored raw Session preserves exact output and physical Stop on the varying clock");
    if (!refuses) {
        require((steady || (targetReady && (longTarget ? coldCue && warmStart : exactCue) && rejectsPastEnd)) &&
                problems.empty() && session.problems().empty(),"prepare exactly the short window or saved long Start");
        if (!coldManual) {
            require(beforeStop.clip == 102 && playback.edges[1].newClip == 102 && playback.edges[1].sample == lap,
                    "private Linked Follow leases its exact inherited frame on the physical lap and grid boundary");
        }
    }
}

enum class LongLoopLaunch { Scheduled, Immediate, Linked, LinkedUser, LinkedStop };

struct LongLoopTiming {
    static constexpr int oldStart = 2400, start = 60000, head = 9600, tail = 37;
    bool ramp;
    LongLoopLaunch launch;
    bool noGrid = false;
    bool linked() const { return launch != LongLoopLaunch::Scheduled && launch != LongLoopLaunch::Immediate; }
    int due() const { return noGrid && linked() ? oldLap() : ramp ? 124242 : 120000; }
    int oldLap() const { return ramp ? 110000 : 120000; }
    int oldHead() const { return ramp ? 100800 : 112800; }
    int oldFrame(int frame) const {
        return linked() && frame >= oldLap() ? oldHead() + (frame - oldLap()) % (oldStart + oldLap() - oldHead())
                                             : oldStart + frame;
    }
    int cue() const { return start + oldFrame(due()) - oldStart; }
};

std::unique_ptr<Store> longPagedLoopLegatoProject(const std::filesystem::path& folder, LongLoopTiming timing) {
    auto store = sceneProject(folder);
    auto& db = store->db();
    db.exec(timing.ramp ? "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,1)"
                        : "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    if (timing.ramp) {
        SQLite::Statement change(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(?,140)");
        change.bind(1,quarter / 2);
        change.exec();
    }
    const auto nsAt = [](int frame) { return static_cast<std::int64_t>(std::llround(static_cast<double>(frame)*1e9/rate)); };
    addClip(*store,folder,101,10,1,false,timing.oldFrame(timing.due()+timing.tail),1,260000);
    pinUnwarpedOneShot(*store,50000000,4500000000);
    if (timing.linked()) {
        db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=2882880 WHERE id=101;"
                "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_a=4 WHERE clip_id=101;");
        SQLite::Statement loop(db,"UPDATE clip_playback_details SET loop_begin_ns=?,loop_end_ns=? WHERE clip_id=101");
        loop.bind(1,nsAt(timing.oldHead()));
        loop.bind(2,nsAt(timing.oldStart+timing.oldLap()));
        loop.exec();
    }
    // The pulse at the inherited tail cue and the pulse at the loop head
    // lie in separate pages on either side of the clip's saved Start.
    addClip(*store,folder,102,20,2,true,timing.head,1,timing.cue()-timing.head);
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=4000000000,"
            "loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=2882880 WHERE id=102;"
            "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;");
    SQLite::Statement pins(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns)"
                              " VALUES(102,1250000000,5250000000,200000000,?)");
    pins.bind(1,nsAt(timing.cue()+timing.tail));
    pins.exec();
    db.exec(timing.noGrid || timing.launch == LongLoopLaunch::Immediate
        ? "UPDATE clip_launch SET launch_quant=1,ram_mode=0 WHERE clip_id=102;"
        : "UPDATE clip_launch SET launch_quant=8,ram_mode=0 WHERE clip_id=102;");
    if (timing.launch == LongLoopLaunch::LinkedUser) {
        db.exec("INSERT INTO scenes(id,ord) VALUES(30,2)");
        addClip(*store,folder,103,30,2,false);
        db.exec("UPDATE clip_launch SET launch_quant=8 WHERE clip_id=103");
    }
    return store;
}

void longPagedLoopLegato(bool ramp, LongLoopLaunch launch = LongLoopLaunch::Scheduled, bool noGrid = false) {
    const LongLoopTiming timing{ramp,launch,noGrid};
    const auto immediate = launch == LongLoopLaunch::Immediate;
    const auto stop = launch == LongLoopLaunch::LinkedStop;
    const auto user = launch == LongLoopLaunch::LinkedUser;
    test::TempDirectory folder{"long_paged_loop_legato",ramp ? "ramp" : "steady"};
    auto store = longPagedLoopLegatoProject(folder.path(),timing);
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    const auto due = timing.due();
    const auto wrap = due + timing.tail;
    const auto firstEnd = due + blockFrames - 17;
    const auto stopAt = ramp ? 165385 : 192000;
    std::vector<float> pcm(static_cast<std::size_t>(stop ? stopAt + 1 : firstEnd));
    Playback playback{session,pcm};
    scene(*store,session,10);
    playback.through(immediate ? due : due-10000);
    const auto prior = trackState(session);
    require(prior.clip == 101 && prior.queued.action == LaunchQueuedAction::None,
            "the outgoing run is live and a Linked Follow stays out of public queued status");
    if (launch != LongLoopLaunch::Linked) {
        OpRequest press;
        press.opType = stop ? "session.stopTrack" : "session.launchClip";
        press.payload = {{"track",1},{"incarnation",session.launchIncarnation()}};
        if (!stop) {
            press.payload["scene"] = user ? 30 : 20;
            press.payload["clip"] = user ? 103 : 102;
        }
        require(OpJournal(*store).commit(press).ok,"post the saved user action");
    }
    playback.paged = !immediate;
    if (!immediate) playback.through(playback.first+1);
    const auto queued = trackState(session).queued;
    const auto forecast = queued.legatoSourceFrame.value_or(-1);
    if (launch == LongLoopLaunch::Linked) require(queued.action == LaunchQueuedAction::None,"the automatic cue stays private");
    if (user) require(queued.clip == 103,"the coincident user launch owns the public queue");
    if (stop) require(queued.action == LaunchQueuedAction::Stop,"Stop replaces the linked loop");
    playback.through(due - 17);
    playback.through(firstEnd);
    const auto after = trackState(session);
    if (stop) playback.through(stopAt+1);
    const auto attack = pcm[static_cast<std::size_t>(due)];
    const auto head = pcm[static_cast<std::size_t>(wrap)];
    std::printf("Long paged loop %s mode %d: forecast %lld, cut %lld, cue %.6f, wrap %d/head %.6f, laps %llu, same run %d\n",
        ramp ? "ramp" : "steady",static_cast<int>(launch),static_cast<long long>(forecast),
        static_cast<long long>(playback.edges[1].sample),static_cast<double>(attack),wrap,static_cast<double>(head),
        static_cast<unsigned long long>(after.completedLoops),after.run == prior.run);
    for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
    if (immediate) {
        require(playback.count == 1 && after.run == prior.run && head == .55f,
            "a cold immediate inherited loop cue leaves the previous run and PCM intact");
    } else if (stop) {
        require(playback.count == 2 && playback.edges[1].newClip == 0 && playback.edges[1].sample == stopAt &&
                after.run == prior.run && head == .55f,"Stop keeps the old loop audible until its own grid");
    } else if (user) {
        require(playback.count == 2 && playback.edges[1].newClip == 103 && playback.edges[1].sample == due,
                "the coincident user press wins over the Linked loop");
    } else {
        const auto cue = timing.cue();
        audio::WavReader file(folder.path()/"102.wav");
        std::vector<float> raw(static_cast<std::size_t>(cue + 37));
        require(file.read(raw.data(),static_cast<std::uint32_t>(raw.size())) == raw.size(),"read original loop PCM");
        auto same = true;
        for (auto at = due; at < firstEnd; ++at) {
            const auto source = at < wrap ? cue + at - due : timing.head + at - wrap;
            same &= pcm[static_cast<std::size_t>(at)] == raw[static_cast<std::size_t>(source)];
        }
        require(forecast == (timing.linked() ? -1 : cue) && playback.count == 2 && playback.edges[1].newClip == 102 &&
                playback.edges[1].sample == due && after.completedLoops == 1 && attack == -.6f && head == -.5f && same,
            "the scheduled cue and first wrap read exact PCM from both disjoint pages in one callback");
    }
    require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "scheduled physical loop Legato preserves the real-time callback budget");
}

void longPagedLoopCuePages(bool holdCue, bool linked = false, bool noGrid = false) {
    test::TempDirectory folder{"long_paged_loop_legato",holdCue ? "hold-head" : "missing-head"};
    const LongLoopTiming timing{false,linked ? LongLoopLaunch::Linked : LongLoopLaunch::Scheduled,noGrid};
    auto store = longPagedLoopLegatoProject(folder.path(),timing);
    const auto due = timing.due();
    const auto cue = timing.cue();
    const auto wrap = due + timing.tail;
    constexpr auto headPage = 1;
    constexpr std::uint64_t incarnation = 112;
    struct Gate {
        std::atomic<bool> evicted{false}, disjoint{false}, arm{false}, held{false}, resume{false};
    } gate;
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&gate,
        .beforePageClaim=[](void* opaque,std::int64_t,std::int64_t requestedPage) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            if (requestedPage != headPage || !state.arm.load(std::memory_order_acquire)) return;
            state.held.store(true,std::memory_order_release);
            while (!state.resume.load(std::memory_order_acquire)) std::this_thread::yield();
        },
        .afterPageClaimAttempt=[](void* opaque,std::int64_t oldPage,std::int64_t requestedPage,bool claimed) noexcept {
            if (!claimed) return;
            auto& state = *static_cast<Gate*>(opaque);
            if (oldPage == headPage && requestedPage != headPage) state.evicted.store(true,std::memory_order_release);
            if (requestedPage == 14) state.disjoint.store(true,std::memory_order_release);
        }};
    const auto model = rows::readModel(*store);
    const auto project = readClipProject(*store,model,true);
    std::vector<std::string> problems;
    TempoMap clock;
    clock.events.push_back({0,120,0});
    const auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,incarnation,problems,
        kSessionResidentPcmBudget,{}, {},{},true);
    const auto* target = bank ? bank->clip(102) : nullptr;
    require(target && target->pageReader() && problems.empty(),"prepare the real persisted loop's saved Start and head");
    auto& pages = *target->pageReader();
    struct ResumeOnExit { Gate& gate; ~ResumeOnExit(){ gate.resume.store(true,std::memory_order_release); } } resume{gate};
    pages.setRequestSnapshotProbeForTest(&probe);
    // Read through the unrolled file near the cue. Its three requested
    // pages displace the initially warmed loop-head page from the bank.
    const auto read = [&](std::int64_t frame) {
        const audio::CallbackScope scope;
        if (!pages.read(102,frame,1,false)) return 0.f;
        return pages.channel(0)[0];
    };
    if (holdCue) {
        const auto reserve = [&] {
            const audio::CallbackScope scope;
            pages.prefetch(102,cue);
            return pages.reserveCue(102,cue,blockFrames);
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        auto ready = reserve();
        while (!ready && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ready = reserve();
        }
        require(ready,"tail and head are ready for the accepted cue lease");
        // This private subread requests three disjoint pages and would evict
        // the head if TrackSource trimmed the lease to its own local range.
        (void)read(100000);
        while (!gate.disjoint.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        gate.arm.store(true,std::memory_order_release);
        const auto retainedTail = read(cue);
        const auto retainedHead = read(9600);
        const auto disjointWhileHeld = gate.disjoint.load(std::memory_order_acquire);
        const auto evictedWhileHeld = gate.evicted.load(std::memory_order_acquire);
        pages.releaseCue(102);
        std::printf("Leased loop: disjoint worker request %d, head evicted %d, tail %.6f, head %.6f\n",
            disjointWhileHeld,evictedWhileHeld,static_cast<double>(retainedTail),static_cast<double>(retainedHead));
        require(disjointWhileHeld && !evictedWhileHeld && retainedTail == -.6f && retainedHead == -.5f,
                "later speculative reads cannot release either mandatory cue page");
        return;
    }
    (void)read(cue-128);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!gate.evicted.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(gate.evicted.load(std::memory_order_acquire) && read(cue) == -.6f,
            "the loop-head page was evicted while the exact tail cue is already warm");
    gate.arm.store(true,std::memory_order_release);
    const auto underrunsBefore = pages.underrunSamples();
    LaunchAudioRuntime runtime(bank,{1},blockFrames);
    LaunchAudioDriver driver(1);
    Transport transport;
    transport.play();
    std::vector<float> pcm(static_cast<std::size_t>(due + blockFrames));
    struct Events { std::array<LaunchTransition,4> edges{}; std::size_t count = 0; } events;
    const auto through = [&](std::int64_t end) {
        while (transport.position() < end) {
            LaunchBlock block;
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames,end - transport.position()));
            block.clock = &clock;
            block.tickAtSample = [](const void* context,std::int64_t sample) noexcept {
                return static_cast<const TempoMap*>(context)->secondsToTicks(static_cast<double>(sample) / rate);
            };
            block.sampleAtTick = [](const void* context,std::int64_t tick) noexcept -> std::int64_t {
                return std::llround(static_cast<const TempoMap*>(context)->ticksToSeconds(tick) * rate);
            };
            std::array<float,blockFrames> right{};
            float* channels[]{pcm.data() + transport.position(), right.data()};
            NodeIo io;
            io.out = channels;
            io.channels = 2;
            io.frames = block.frames;
            io.sampleRate = rate;
            {
                const audio::CallbackScope scope;
                runtime.begin(driver,block,transport,transport.position(),&events,
                    [](void* opaque,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& out = *static_cast<Events*>(opaque);
                        if (out.count < out.edges.size()) out.edges[out.count++] = edge;
                    });
                runtime.overlay(1,io);
                runtime.finish();
            }
            transport.advance(block.frames);
        }
    };
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,incarnation}}),"queue outgoing resident clip");
    through(due-12000);
    if (linked) {
        std::array<LaunchTrackStatus,1> rows{};
        LaunchStatusHeader status;
        require(driver.readStatus(rows,status) && rows[0].queued.action == LaunchQueuedAction::None,
                "the stalled automatic loop cue remains out of public queued status");
    } else {
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,20,102,incarnation}}),"queue distant loop tail");
        through(due-12000+blockFrames);
    }
    const auto wait = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!gate.held.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < wait)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(gate.held.load(std::memory_order_acquire),"the forecast requested the missing loop head");
    through(due-17);
    through(due-17+blockFrames);
    const auto retained = pcm[static_cast<std::size_t>(wrap)];
    std::printf("Cold %s loop head: tail %.6f at %d, held page %d, outgoing %.6f at %d, target underruns %u\n",
        linked ? "linked" : "scheduled", -.6, cue, headPage, static_cast<double>(retained), wrap, pages.underrunSamples()-underrunsBefore);
    require(events.count == 1 && events.edges[0].newClip == 101 && retained == .55f &&
            pages.underrunSamples() == underrunsBefore && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "a warm tail and cold head leave the outgoing run and raw PCM intact across the whole callback");
}

void immediateLongPagedLegato(bool loop, bool warm) {
    test::TempDirectory folder{"warm_immediate_legato",loop ? "loop" : "one-shot"};
    auto store = longPagedLoopLegatoProject(folder.path(),{false,LongLoopLaunch::Immediate});
    auto& db = store->db();
    db.exec("UPDATE clip_launch SET launch_quant=1 WHERE clip_id=101");
    if (!loop) db.exec("UPDATE clips SET loop_enabled=0,loop_start_ticks=0,loop_len_ticks=NULL WHERE id=102;"
                      "UPDATE clip_playback_details SET loop_begin_ns=NULL,loop_end_ns=NULL WHERE clip_id=102;");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    const auto press = [&](int sceneId, int clip) {
        OpRequest gesture;
        gesture.opType = "session.launchClip";
        gesture.payload = {{"track",1},{"scene",sceneId},{"clip",clip},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(gesture).ok,"submit the saved unquantized clip press");
    };
    constexpr auto elapsed = 120000;
    constexpr auto beforeWrap = 37;
    const auto switchAt = warm ? elapsed + 10 : 0;
    const auto handoff = switchAt + elapsed;
    const auto end = handoff + 8 * blockFrames;
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm};
    if (warm) {
        press(20,102);
        playback.paged = true;
        playback.through(switchAt);
        require(playback.count == 1 && playback.edges[0].sample == 0 && playback.edges[0].newClip == 102 &&
                pcm[elapsed] == -.6f,"normal target playback audibly crosses the future inherited tail");
        playback.paged = false;
    }
    press(10,101);
    playback.through(switchAt+1);
    const auto prior = trackState(session);
    require(prior.clip == 101,"the old raw run starts normally");
    playback.through(handoff);
    press(20,102);
    playback.through(handoff+(!warm && !loop ? 64 : blockFrames));
    const auto after = trackState(session);
    const auto attack = pcm[static_cast<std::size_t>(handoff)];
    const auto head = pcm[static_cast<std::size_t>(handoff+beforeWrap)];
    if (!warm) {
        // A rejected ready-only press must not queue I/O or retry itself.
        // Wait longer than a normal worker fill. A one-shot's next cue is
        // in the same page, so a separate press there must still be cold.
        playback.paged = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        if (!loop) press(20,102);
    }
    playback.through(end);
    std::printf("Immediate %s %s: cut %lld, tail %.6f, +37 %.6f, same run %d, laps %llu\n",
        loop ? "loop" : "one-shot",warm ? "warm" : "cold",
        static_cast<long long>(playback.edges[2].sample),static_cast<double>(attack),static_cast<double>(head),
        after.run == prior.run,static_cast<unsigned long long>(after.completedLoops));
    if (warm) {
        require(playback.count == 3 && playback.edges[2].newClip == 102 && playback.edges[2].sample == handoff &&
                after.run != prior.run && attack == -.6f &&
                (loop ? head == -.5f && after.completedLoops == 1 : after.completedLoops == 0),
                "a warm immediate cue starts on that sample and the loop head remains leased through the wrap");
    } else {
        require(playback.count == 1 && after.run == prior.run && head == .55f && trackState(session).run == prior.run,
                "cold immediate presses leave the old PCM intact and never launch later");
    }
    require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "ready-only immediate cue admission does no callback allocation or file I/O");
}

void heldImmediateLongPagedLegato(bool loop, bool warm) {
    test::TempDirectory folder{"held_immediate_legato",loop ? "loop" : "one-shot"};
    auto store = sceneProject(folder.path());
    auto& db = store->db();
    constexpr auto elapsed = 120000;
    constexpr auto tail = 37;
    constexpr auto start = 60000;
    constexpr auto head = 9600;
    constexpr auto lap = elapsed + tail;
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    addClip(*store,folder.path(),101,10,1,false,2400+lap,1,260000);
    pinUnwarpedOneShot(*store,50000000,4500000000);
    addClip(*store,folder.path(),102,20,2,true,start,1,elapsed);
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=2500770833,"
            "loop_enabled=0,loop_start_ticks=0,loop_len_ticks=NULL WHERE id=102;"
            "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=102;"
            "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(102,1250000000,3750770833);"
            "UPDATE clip_launch SET launch_quant=1;"
            "UPDATE clip_launch SET launch_mode=3,ram_mode=0 WHERE clip_id=102;");
    if (loop) db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=2882880 WHERE id=102;"
                      "UPDATE clip_playback_details SET loop_begin_ns=200000000,loop_end_ns=3750770833 WHERE clip_id=102;");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    const auto press = [&](int sceneId, int clip, bool release = false) {
        OpRequest gesture;
        gesture.opType = "session.launchClip";
        gesture.payload = {{"track",1},{"scene",sceneId},{"clip",clip},{"release",release},
            {"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(gesture).ok,"submit the saved None Repeat gesture");
    };
    const auto switchAt = warm ? elapsed + 10 : 0;
    const auto handoff = switchAt + elapsed;
    const auto first = handoff + tail;
    const auto second = first + lap;
    const auto final = second + lap;
    const auto end = warm ? final + (loop ? start-head : 0) + 1 : handoff + 8 * blockFrames;
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm};
    if (warm) {
        press(20,102);
        playback.paged = true;
        playback.through(1);
        press(20,102,true);
        playback.through(switchAt);
        require(playback.count == 1 && playback.edges[0].sample == 0 && pcm[0] == -.5f && pcm[elapsed] == -.6f,
                "normal saved None Repeat starts at saved Start and its released first run warms the tail");
        playback.paged = false;
    }
    press(10,101);
    playback.through(switchAt+1);
    const auto prior = trackState(session);
    require(prior.clip == 101,"launch the outgoing physical clip normally");
    playback.through(handoff);
    press(20,102);
    playback.paged = true;
    playback.through(handoff+blockFrames);
    if (warm) {
        require(playback.count == 4 && playback.edges[2].newClip == 102 && playback.edges[2].sample == handoff &&
                playback.edges[3].newClip == 102 && playback.edges[3].sample == first &&
                pcm[static_cast<std::size_t>(handoff)] == -.6f && pcm[static_cast<std::size_t>(first)] == -.5f,
                "first held cue and return to saved Start share one leased callback");
        playback.through(second+1000);
        require(playback.count == 5 && playback.edges[4].newClip == 102 && playback.edges[4].sample == second &&
                pcm[static_cast<std::size_t>(second)] == -.5f,
                "the next retrigger lands on the exact physical saved-Start lap");
    }
    press(20,102,true);
    playback.through(end);
    std::printf("Held None %s %s: handoff %d/%.6f, first %d/%.6f, second %d, final %d, transitions %zu\n",
        loop ? "loop" : "one-shot",warm ? "warm" : "cold",handoff,
        static_cast<double>(pcm[static_cast<std::size_t>(handoff)]),first,
        static_cast<double>(pcm[static_cast<std::size_t>(first)]),second,final,playback.count);
    if (warm && loop) {
        require(playback.count == 5 && trackState(session).completedLoops == 1 &&
                pcm[static_cast<std::size_t>(final + start-head)] == -.5f,
                "Release leaves the loop to wrap normally to its earlier loop head, without a retrigger");
    } else if (warm) {
        require(playback.count == 6 && playback.edges[5].newClip == 0 && playback.edges[5].sample == final,
                "Release lets the final one-shot stop at its physical end");
    } else {
        require(playback.count == 1 && trackState(session).run == prior.run && pcm[static_cast<std::size_t>(first)] == .55f,
                "a cold held press leaves the old PCM intact and never schedules a later launch or repeat");
    }
    require(session.problems().empty() && callbackAllocations == 0 && audio::callbackFileIo == 0,
            "held None cue reservation and retriggers perform no callback allocation or file I/O");
}

void heldRepeatProtectsSavedStart() {
    test::TempDirectory folder{"held_immediate_legato","saved-start-lease"};
    auto store = longPagedLoopLegatoProject(folder.path(),{false,LongLoopLaunch::Scheduled});
    store->db().exec("DELETE FROM clip_slots WHERE clip_id=102;"
                     "UPDATE clips SET pos_ns=0,length_ns=5250000000,loop_enabled=0,loop_start_ticks=0,loop_len_ticks=NULL WHERE id=102;"
                     "UPDATE clip_playback_details SET content_offset_ns=0,loop_begin_ns=NULL,loop_end_ns=NULL WHERE clip_id=102;");
    const auto model = rows::readModel(*store);
    const auto project = readClipProject(*store,model);
    // Disable ordinary Start read-ahead to isolate what the cue lease pins.
    const std::array sources{LaunchPagedSource{102,1,60000,9600,180037,252000,false,false}};
    struct Observed { std::atomic<bool> evicted{false}, disjoint{false}; } observed;
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&observed,
        .afterPageClaimAttempt=[](void* state,std::int64_t oldPage,std::int64_t wanted,bool claimed) noexcept {
            if (!claimed) return;
            auto& status=*static_cast<Observed*>(state);
            if (oldPage==7 && wanted!=7) status.evicted.store(true,std::memory_order_release);
            if (wanted==14) status.disjoint.store(true,std::memory_order_release);
        }};
    LaunchPagedAudio pages(project,sources,rate,2,blockFrames,false);
    require(pages.prime(),"prime authored Start and loop head on the source worker");
    pages.setRequestSnapshotProbeForTest(&probe);
    const auto reserve = [&] {
        const audio::CallbackScope scope;
        pages.prefetch(102,180000);
        return pages.reserveCue(102,180000,blockFrames,false,true);
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    auto ready = reserve();
    while (!ready && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ready=reserve();
    }
    require(ready,"reserve inherited tail, ordinary loop head, and saved Start");
    {
        const audio::CallbackScope scope;
        (void)pages.read(102,100000,1,false);
    }
    const auto disjointDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!observed.disjoint.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < disjointDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto displaced = observed.evicted.load(std::memory_order_acquire);
    pages.releaseCue(102);
    std::printf("Held saved Start lease: disjoint page %d, saved Start evicted %d\n",observed.disjoint.load(),displaced);
    require(observed.disjoint.load() && !displaced,"the worker cannot reclaim the saved Start while the first Repeat cue is leased");
}

}

int main(int argc, char** argv) {
    try {
        if (argc > 1) { attachedRawFollow(argv[1]); return 0; }
        const auto resident = exercise();
        require(exercise(false, 7) == resident,
            "resident Re-Pitch follows the same ramp and Legato phase with a saved pitch edit");
        require(exercise(true, 7) == resident,
            "paged Re-Pitch follows the same ramp and Legato phase with a saved pitch edit");
        preparedTempoScene(false);
        preparedTempoScene(true);
        continuingTempoScene(false);
        continuingTempoScene(false, false, true);
        continuingTempoScene(true);
        continuingTempoScene(true, true);
        mixedTempoScene(MixedScene::Retain);
        mixedTempoScene(MixedScene::Legato);
        mixedTempoScene(MixedScene::KeepFixed);
        mixedTempoScene(MixedScene::ColdWarp);
        mixedTempoScene(MixedScene::ChangeNativeGain);
        absoluteWarpFallback();
        physicalOneShotsFollowExternalTempo();
        musicalPlacementPhysicalPins(true);
        musicalPlacementPhysicalPins(false);
        unpinnedAbsoluteOneShotFollowsItsSource();
        steadyLegacyOneShotAperture();
        steadyLegacyOneShotAperture(true);
        legacyMusicalOneShotPlaysRawPcm();
        legacyMusicalOneShotPlaysRawPcm(true);
        pagedLegacyStartReaders();
        pagedLegacyNonzeroStart("steady");
        pagedLegacyNonzeroStart("step");
        pagedLegacyNonzeroStart("whole");
        pagedLegacyNonzeroStart("repeated");
        pagedLegacyNonzeroStart("gain");
        pagedLegacyNonzeroStart("source");
        residentLegacyNonzeroStart();
        legacyTickLoopIgnoresOneShotEnd();
        persistedLegacyRawLoopRetime(120);
        persistedLegacyRawLoopRetime(140);
        persistedLegacyRawLoopRetime(120,false);
        persistedLegacyRawLoopRetime(140,false);
        protectResidentLegacyNonzeroStartAdoption();
        residentLegacyBudgetKeepsBothSlots();
        fadedLegacyRawSceneAtFirstAdoption();
        fadedLegacyRawSceneAtFirstAdoption(true);
        retainPagedOneShotOnSlotRefresh();
        relaunchEditedPinnedOneShot();
        pausedPinnedEnd();
        pausedPinnedStart();
        pausedPinnedStartChain();
        pausedPinnedLoopEnd();
        pausedPhysicalLoopEdit();
        pausedSupersessionReturnsToSameClock(false);
        pausedSupersessionReturnsToSameClock(true);
        pausedSupersessionAdoptsChangedClock(1.0f,false);
        pausedSupersessionAdoptsChangedClock(.8f,true);
        pausedPagedPrecisionChange(false);
        pausedPagedPrecisionChange(true);
        coldPagedOneShotOnAuthoredRamp();
        physicalOneShotToWarpLegato();
        physicalOneShotRetainedByTempoScene();
        persistedPhysicalLoopTempo();
        physicalLoopRetainedByTempoScene();
        physicalLoopRegionRetainedByTempoScene();
        physicalLoopFollowUsesTargetGrid();
        for (const auto* action : {"stop","next","grid"})
            for (const bool ram : {true,false})
                for (const bool retime : {false,true})
                    physicalOneShotLinkedFollow(action,ram,retime);
        physicalFollowKeepsCoincidentGridSample();
        laterFollowKeepsEarlierLegatoForecast();
        for (const auto kind : {"end","start","loop"}) {
            pinnedLiveRegionEdit(kind,false);
            pinnedLiveRegionEdit(kind,true);
        }
        pinnedLiveRegionEdit("end",true,true);
        physicalLegatoOneShotFollowsExternalTempo();
        for (const bool ram : {true, false}) {
            physicalLegatoRetainedByTempoScene(ram, false);
            physicalLegatoRetainedByTempoScene(ram, true);
        }
        physicalLegatoTempoScene(false);
        physicalLegatoTempoScene(true);
        nativeWarpToPhysicalLegatoScene("re-pitch",false,true);
        nativeWarpToPhysicalLegatoScene("re-pitch",true,true);
        for (const auto* mode : {"re-pitch","beats","texture"}) {
            nativeWarpToPhysicalLegatoScene(mode,false);
            nativeWarpToPhysicalLegatoScene(mode,true);
        }
        physicalLegatoRebasesItsCueOnLaterBank();
        physicalLegatoLoopFollowsExternalTempo();
        pinnedRepeatUsesItsLaunchClock();
        longPagedRepeatKeepsStart();
        physicalLegatoRepeat();
        longPagedRepeatLegato(false);
        longPagedRepeatLegato(true);
        coldPhysicalPagedLegato(false, StalledLegato::Repeat);
        for (const auto stop : {false,true}) {
            scheduledPhysicalPagedLegato(false,stop);
            scheduledPhysicalPagedLegato(true,stop);
            coldPhysicalPagedLegato(stop);
        }
        for (const auto* mode : {"steady", "natural", "stop", "retime", "duration", "window",
                                "stale-frames", "short-wav", "stale-rate", "long-ramp", "long-retime",
                                "long-cold", "long-no-bank", "long-no-legato"})
            attachedRawFollow(mode);
        linkedLongPagedLegato(false,LinkedPagedLegato::Follow);
        linkedLongPagedLegato(true,LinkedPagedLegato::Follow);
        linkedLongPagedLegato(true,LinkedPagedLegato::EarlierUser);
        linkedLongPagedLegato(false,LinkedPagedLegato::CoincidentUser);
        linkedLongPagedLegato(true,LinkedPagedLegato::CoincidentUser);
        linkedLongPagedLegato(true,LinkedPagedLegato::Stop);
        coldPhysicalPagedLegato(false,StalledLegato::Linked);
        coldPhysicalPagedLegato(true,StalledLegato::Linked);
        coldPhysicalPagedLegato(false,StalledLegato::TiedUser);
        longPagedLoopLegato(false);
        longPagedLoopLegato(true);
        longPagedLoopLegato(false,LongLoopLaunch::Immediate);
        longPagedLoopCuePages(false);
        longPagedLoopCuePages(true);
        longPagedLoopLegato(false,LongLoopLaunch::Linked);
        longPagedLoopLegato(true,LongLoopLaunch::Linked);
        longPagedLoopLegato(true,LongLoopLaunch::LinkedUser);
        longPagedLoopLegato(true,LongLoopLaunch::LinkedStop);
        longPagedLoopCuePages(false,true);
        linkedLongPagedLegato(true,LinkedPagedLegato::Follow,true);
        linkedLongPagedLegato(false,LinkedPagedLegato::CoincidentUser,true);
        coldPhysicalPagedLegato(false,StalledLegato::Linked,true);
        coldPhysicalPagedLegato(false,StalledLegato::TiedUser,true);
        longPagedLoopLegato(true,LongLoopLaunch::Linked,true);
        longPagedLoopLegato(true,LongLoopLaunch::LinkedStop,true);
        longPagedLoopCuePages(false,true,true);
        for (const auto loop : {false,true}) {
            immediateLongPagedLegato(loop,true);
            immediateLongPagedLegato(loop,false);
        }
        for (const auto loop : {false,true}) {
            heldImmediateLongPagedLegato(loop,true);
            heldImmediateLongPagedLegato(loop,false);
        }
        heldRepeatProtectsSavedStart();
        residentModeRamp("beats", 12);
        // At 48 kHz allow 23 ms for the 65 ms grain's 25% fluctuation
        // and for the overlap of grains while the tempo changes.
        residentModeRamp("texture", 1100);
    }
    catch (const std::exception& error) { std::fprintf(stderr, "FAIL -- %s\n", error.what()); return 1; }
}
