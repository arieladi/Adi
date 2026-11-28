// SPDX-License-Identifier: AGPL-3.0-or-later
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/launch_gain_edits.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/session.hpp"
#include "adi/media/blake3.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace adi::test {
unsigned sceneClockCallbackAllocations() noexcept;
}

namespace {
using namespace adi;
using namespace adi::engine;

constexpr std::uint32_t rate = 48'000;
constexpr std::int32_t blockFrames = 257;
constexpr std::int64_t cut = 96'000, prepareAt = cut - 396, crossing = prepareAt + blockFrames;
constexpr auto continuedEndSample = cut + 37;
constexpr auto bar = 4 * textproj::kPPQ;
constexpr std::uint32_t mediaFrames = 240'000;
constexpr std::int64_t durationNs = 4'000'000'000;
constexpr std::array<std::int64_t,6> clips{101,102,103,201,202,203};
constexpr std::array<std::int64_t,6> starts{2400,3600,4200,4800,6000,7200};
constexpr std::array<std::int64_t,3> nearStarts{88'000,90'000,92'000};
constexpr std::array<float,6> levels{.125f,.25f,.375f,-.125f,-.25f,-.375f};
static_assert(starts[4] + cut - blockFrames > 3 * ClipPlayback::readAheadFrames(rate));
static_assert(starts[5] + cut - blockFrames > 3 * ClipPlayback::readAheadFrames(rate));
static_assert(starts[3] + cut - nearStarts[0] < ClipPlayback::readAheadFrames(rate));
static_assert(starts[4] + cut - nearStarts[1] < ClipPlayback::readAheadFrames(rate));
static_assert(starts[5] + cut - nearStarts[2] < ClipPlayback::readAheadFrames(rate));

void require(bool pass, const char* detail) {
    if (!pass) throw std::runtime_error(detail);
}

float signal(std::size_t index, std::int64_t frame) {
    return levels[index] + static_cast<float>((frame % (239 + 2 * static_cast<std::int64_t>(index))) - 119) / 8192.f;
}

enum class SceneCell { Start, Stop, NoStop };
struct RawPulse { std::size_t clip; std::int64_t frame; float amplitude; };

std::unique_ptr<Store> prepareProject(const test::TempDirectory& folder, SceneCell thirdCell, bool pagedThird,
                                      std::int64_t thirdEnd = 0, std::int32_t delay = 0,
                                      std::span<const RawPulse> pulses = {}) {
    StoreError error{};
    const auto project = folder.path() / "scene.adi";
    auto store = Store::createEmpty(project,error);
    require(static_cast<bool>(store),"create the saved three-track raw tempo Scene");
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Three raw tracks',48000);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
            "(1,'audio','A',0),(2,'audio','B',1),(3,'audio','C',2),(9,'master','Main',3);"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(10,0,120,0),(20,1,140,1);");
    if (delay != 0) {
        SQLite::Statement strip(db,"INSERT INTO mixer_strip(track_id,delay_samples) VALUES(1,?)");
        strip.bind(1,-delay); strip.exec();
    }
    for (std::size_t index = 0; index < clips.size(); ++index) {
        if (index == clips.size() - 1 && thirdCell != SceneCell::Start) {
            SQLite::Statement slot(db,"INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(3,20,NULL,?)");
            slot.bind(1,thirdCell == SceneCell::Stop ? 1 : 0); slot.exec();
            continue;
        }
        const auto id = clips[index];
        const auto lengthNs = index == 2 && thirdEnd != 0 ? thirdEnd * 1'000'000'000 / rate : durationNs;
        const auto track = static_cast<std::int64_t>(index % 3 + 1);
        const bool target = index >= 3;
        const auto name = std::to_string(id) + ".wav";
        const auto path = folder.path() / name;
        std::vector<float> samples(mediaFrames);
        for (std::size_t frame = 0; frame < samples.size(); ++frame)
            samples[frame] = signal(index,static_cast<std::int64_t>(frame));
        for (const auto& pulse : pulses) {
            if (pulse.clip == index) {
                require(pulse.frame >= 0 && pulse.frame < mediaFrames,"place the test impulse inside its raw source");
                samples[static_cast<std::size_t>(pulse.frame)] += pulse.amplitude;
            }
        }
        {
            audio::WavWriter wav(path,rate,1,audio::WavFormat::Float32);
            wav.write(samples.data(),mediaFrames);
            wav.close();
        }
        const auto digest = media::blake3File(path);
        require(static_cast<bool>(digest),"hash a raw Scene WAV");
        SQLite::Statement media(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                                   " VALUES(?,?,?,'wav',48000,1,240000)");
        media.bind(1,id); media.bind(2,digest.hex); media.bind(3,name); media.exec();
        SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,loop_enabled)"
                                  " VALUES(?,?,'audio',1,0,?,0)");
        clip.bind(1,id); clip.bind(2,track); clip.bind(3,lengthNs); clip.exec();
        SQLite::Statement raw(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled)"
                                 " VALUES(?,?,240000,0)");
        raw.bind(1,id); raw.bind(2,id); raw.exec();
        const auto ns = starts[index] * 1'000'000'000 / rate;
        SQLite::Statement pins(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(?,?,?)");
        pins.bind(1,id); pins.bind(2,ns); pins.bind(3,ns + lengthNs); pins.exec();
        SQLite::Statement slot(db,"INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(?,?,?)");
        slot.bind(1,track); slot.bind(2,target ? 20 : 10); slot.bind(3,id); slot.exec();
        SQLite::Statement launch(db,"INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade,launch_quant)"
                                    " VALUES(?,?,?,0,?)");
        launch.bind(1,id); launch.bind(2,target ? 1 : 0); launch.bind(3,target || (pagedThird && index == 2) ? 0 : 1);
        launch.bind(4,target ? 8 : 1); launch.exec();
    }
    store.reset();
    store = Store::open(project,error);
    require(static_cast<bool>(store),"reopen the persisted three-track project");
    return store;
}

struct Playback {
    Session& session;
    std::span<float> pcm;
    std::array<LaunchTransition,12> edges{};
    std::array<std::size_t,12> edgeOrder{};
    LaunchSceneTransition scene{};
    std::size_t edgeCount = 0, sceneCount = 0, noticeOrder = 0, sceneOrder = 0;
    std::int64_t cursor = 0;
    bool crossedOnOldClock = false, pacePaged = false;

    void through(std::int64_t end) {
        std::array<float,blockFrames> left{}, right{};
        float* output[]{left.data(),right.data()};
        while (cursor < end) {
            const auto frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames,end - cursor));
            const AudioIo io{output,nullptr,2,0,frames,cursor};
            {
                auto render = session.beginRender();
                if ((cursor == crossing && frames == blockFrames) || cursor == cut)
                    crossedOnOldClock = render.bpmAtTick(bar) == 120;
                render.observeLaunchTransitions(this,[](void* opaque,const LaunchTransition& edge,std::int64_t) noexcept {
                    auto& playback = *static_cast<Playback*>(opaque);
                    ++playback.noticeOrder;
                    if (playback.edgeCount < playback.edges.size()) {
                        playback.edges[playback.edgeCount] = edge;
                        playback.edgeOrder[playback.edgeCount] = playback.noticeOrder;
                    }
                    ++playback.edgeCount;
                });
                render.observeSceneLaunches(this,[](void* opaque,const LaunchSceneTransition& edge,std::int64_t) noexcept {
                    auto& playback = *static_cast<Playback*>(opaque);
                    playback.scene = edge;
                    playback.sceneOrder = ++playback.noticeOrder;
                    ++playback.sceneCount;
                });
                require(render.process(io),"render the real three-track Session callback");
            }
            require(std::equal(left.begin(),left.begin()+frames,right.begin()),"all three raw voices have matched stereo PCM");
            std::copy_n(left.begin(),frames,pcm.begin()+cursor);
            cursor += frames;
            if (pacePaged) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            else if (cursor >= prepareAt) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};

std::array<LaunchTrackStatus,3> readTracks(const Session& session) {
    std::array<LaunchTrackStatus,3> rows{};
    LaunchStatusHeader header;
    require(session.readLaunchStatus(rows,header) && header.trackCount == rows.size(),"read all three stored audio tracks");
    return rows;
}

enum class Outcome {
    Warm, ColdThird, StopTrack, SavedStop, ColdSavedStop, CompetingSavedStop, ResidentNoStop,
    Continues, ColdContinue, CompetingStopContinue, CompetingBackContinue,
    ShortContinue, ColdShortContinue, StopShortContinue,
    EndAtCut, ColdEndAtCut, EndBeforeCut, IdleNoStop, ColdIdleNoStop, BackIdleNoStop
};

void exercise(Outcome outcome) {
    const bool warm = outcome == Outcome::Warm || outcome == Outcome::SavedStop ||
        outcome == Outcome::Continues || outcome == Outcome::ShortContinue || outcome == Outcome::EndAtCut ||
        outcome == Outcome::EndBeforeCut || outcome == Outcome::IdleNoStop;
    const bool savedStop = outcome == Outcome::SavedStop || outcome == Outcome::ColdSavedStop ||
        outcome == Outcome::CompetingSavedStop;
    const bool endAtCut = outcome == Outcome::EndAtCut || outcome == Outcome::ColdEndAtCut;
    const bool endBeforeCut = outcome == Outcome::EndBeforeCut;
    const bool shortContinue = endAtCut || endBeforeCut || outcome == Outcome::ShortContinue ||
        outcome == Outcome::ColdShortContinue || outcome == Outcome::StopShortContinue;
    const auto naturalEnd = endAtCut ? cut : endBeforeCut ? cut - 1 : continuedEndSample;
    const bool idleInitially = outcome == Outcome::IdleNoStop || outcome == Outcome::ColdIdleNoStop ||
        outcome == Outcome::BackIdleNoStop;
    const bool continues = shortContinue || idleInitially || outcome == Outcome::Continues || outcome == Outcome::ColdContinue ||
        outcome == Outcome::CompetingStopContinue || outcome == Outcome::CompetingBackContinue;
    const bool residentNoStop = outcome == Outcome::ResidentNoStop;
    const bool back = outcome == Outcome::CompetingBackContinue || outcome == Outcome::BackIdleNoStop;
    std::optional<std::size_t> manualStop;
    if (outcome == Outcome::StopTrack) manualStop = 1;
    if (outcome == Outcome::CompetingSavedStop || outcome == Outcome::CompetingStopContinue) manualStop = 0;
    if (outcome == Outcome::CompetingBackContinue || outcome == Outcome::StopShortContinue) manualStop = 2;
    if (outcome == Outcome::BackIdleNoStop) manualStop = 0;
    constexpr std::array names{"warm","cold-third","stop","saved-stop","cold-saved-stop","competing-saved-stop",
                               "resident-no-stop","continue","cold-continue","competing-stop-continue","competing-back-continue",
                               "short-continue","cold-short-continue","stop-short-continue",
                               "end-at-cut","cold-end-at-cut","end-before-cut",
                               "idle-no-stop","cold-idle-no-stop","back-idle-no-stop"};
    const auto* mode = names[static_cast<std::size_t>(outcome)];
    auto startedAt = nearStarts;
    if (outcome == Outcome::ColdThird) startedAt[2] = blockFrames;
    if (outcome == Outcome::ColdSavedStop || outcome == Outcome::ColdContinue ||
        outcome == Outcome::ColdShortContinue || outcome == Outcome::ColdEndAtCut || outcome == Outcome::ColdIdleNoStop)
        startedAt[1] = blockFrames;
    if (continues) startedAt[2] = 0;
    constexpr auto end = cut + 3 * blockFrames;
    constexpr auto gainAt = cut - 1000;
    test::TempDirectory folder{"three_raw_timed_scene",mode};
    auto store = prepareProject(folder,savedStop ? SceneCell::Stop :
        continues || residentNoStop ? SceneCell::NoStop : SceneCell::Start,continues,shortContinue ? naturalEnd : 0);
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load the old stored raw sources");
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm};
    playback.pacePaged = continues;
    const auto initialAllocations = test::sceneClockCallbackAllocations();
    const auto initialFileIo = audio::callbackFileIo.load();
    std::array<std::size_t,3> order{0,1,2};
    std::ranges::sort(order,{},[&](auto index) { return startedAt[index]; });
    for (const auto index : order) {
        if (idleInitially && index == 2) continue;
        playback.through(startedAt[index]);
        LaunchRequest start;
        start.kind = LaunchRequestKind::SlotPress;
        start.incarnation = session.launchIncarnation();
        start.track = static_cast<std::int64_t>(index + 1);
        start.clip = clips[index];
        start.scene = 10;
        require(session.postLaunchGesture({&start,1}),"queue a saved outgoing raw slot");
    }
    if (continues && !idleInitially) {
        playback.through(gainAt);
        const auto source = readTracks(session)[2];
        require(session.postLaunchClipGainEdit({3,clips[2],session.launchIncarnation(),source.run,0.5f,ClipUpdateRate::None}),
                "apply half gain to the live paged run before offering the clock");
    }
    playback.through(prepareAt);
    const auto old = readTracks(session);
    for (std::size_t index = 0; index < old.size(); ++index) {
        if (idleInitially && index == 2)
            require(old[index].clip == 0 && old[index].run == 0,"C has no run before preparing the Scene");
        else
            require(old[index].clip == clips[index] && old[index].run != 0,"keep each outgoing run alive up to the Scene");
    }
    const auto initialEdges = idleInitially ? 2u : 3u;
    require(playback.edgeCount == initialEdges && playback.sceneCount == 0,"only the commanded outgoing slots have launched");
    const bool staged = session.prepareSceneLaunch(*store,20,bar);
    if (residentNoStop) require(!staged,"continuation without an adopted pager is outside timed raw admission");
    else if (!staged) throw std::runtime_error(session.error());
    if (back) {
        playback.through(cut);
        LaunchRequest request;
        request.kind = LaunchRequestKind::BackToArrangement;
        request.incarnation = session.launchIncarnation();
        request.track = static_cast<std::int64_t>(*manualStop + 1);
        require(session.postLaunchGesture({&request,1}),"post competing Back on the queued cut sample");
    } else if (manualStop) {
        playback.through(crossing);
        OpRequest command;
        command.opType = "session.stopTrack";
        command.payload = {{"track",*manualStop + 1},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(command).ok,"queue competing StopTrack on the old clock");
    }
    if (endAtCut || endBeforeCut || idleInitially) {
        playback.through(cut);
        const auto atCut = readTracks(session);
        require(playback.sceneCount == 0,"the audited old prefix has no prepared Scene receipt");
        if (endBeforeCut) {
            const auto& edge = playback.edges[initialEdges];
            require(playback.edgeCount == initialEdges + 1 && edge.track == 3 && edge.oldRun == old[2].run &&
                    edge.newClip == 0 && edge.sample == naturalEnd && atCut[2].clip == 0 && atCut[2].run == 0,
                    "a run already ended in the old prefix has no live identity at the cut");
        } else if (idleInitially) {
            require(playback.edgeCount == initialEdges && atCut[2].clip == 0 && atCut[2].run == 0,
                    "the saved No Stop cell still has no live run at the audited cut opening");
        } else {
            require(playback.edgeCount == initialEdges && atCut[2].clip == old[2].clip && atCut[2].run == old[2].run,
                    "the half-open old prefix reaches End with the same live run and no Stop yet");
        }
    }
    playback.through(end);

    const auto after = readTracks(session);
    const bool naturalStop = shortContinue && !manualStop;
    const auto expectedEdges = initialEdges + (warm ? (continues ? 2u : 3u) : manualStop ? 1u : 0u)
        + (naturalStop ? 1u : 0u);
    const auto firstCommitted = initialEdges + (endBeforeCut ? 1u : 0u);
    require(playback.crossedOnOldClock && session.beginRender().bpmAtTick(bar) == (warm ? 140 : 120) &&
            playback.sceneCount == (warm ? 1u : 0u) && playback.edgeCount == expectedEdges,
            "clock, receipt and every due track action are one driver decision");
    if (warm) require(playback.scene.sample == cut && playback.scene.tempoBpm == 140,
                      "the single receipt uses the same exact 140 BPM cut");
    if (manualStop) {
        const auto index = *manualStop;
        const auto& edge = playback.edges[initialEdges];
        require(edge.track == static_cast<std::int64_t>(index + 1) && edge.oldClip == clips[index] &&
                edge.oldRun == old[index].run && edge.newClip == 0 && edge.sample == cut && edge.tick == bar &&
                edge.arrangement == back,
                "the manual command alone dispatches on the old clock while the timed Scene refuses");
    }
    if (naturalStop) {
        const auto& edge = playback.edges[endBeforeCut ? initialEdges : playback.edgeCount - 1];
        const auto pin = session.beginRender();
        require(edge.track == 3 && edge.oldClip == clips[2] && edge.oldRun == old[2].run && edge.newClip == 0 &&
                edge.oldPhysicalSourceAnchorFrame == starts[2] && edge.oldFramesSinceSourceAnchor == naturalEnd &&
                edge.sample == naturalEnd && edge.tick == pin.tickAtSample(naturalEnd),
                "the same paged run reaches its exclusive physical End on the selected clock");
    }
    if (outcome == Outcome::EndAtCut)
        require(playback.sceneOrder < playback.edgeOrder[3] && playback.edgeOrder[3] < playback.edgeOrder[4] &&
                playback.edgeOrder[4] < playback.edgeOrder[5],
                "the receipt and both Starts precede the sole natural Stop in the same callback");
    if (endBeforeCut)
        require(playback.edgeOrder[initialEdges] < playback.sceneOrder &&
                playback.sceneOrder < playback.edgeOrder[firstCommitted] &&
                playback.edgeOrder[firstCommitted] < playback.edgeOrder[firstCommitted + 1],
                "the sole old-prefix natural Stop precedes the receipt and both Starts");
    const auto stopsAtCut = [&](std::size_t index) {
        return (manualStop && *manualStop == index) || (warm && savedStop && index == 2);
    };
    for (std::size_t index = 0; index < after.size(); ++index) {
        if (warm && !(continues && index == 2)) {
            const auto& edge = playback.edges[firstCommitted + index];
            const auto expectedClip = stopsAtCut(index) ? 0 : clips[index + 3];
            require(edge.sample == cut && edge.tick == bar && edge.oldClip == clips[index] &&
                    edge.oldRun == old[index].run && edge.newClip == expectedClip &&
                    after[index].clip == expectedClip && after[index].run != old[index].run,
                    "every saved Start or Stop takes effect at the exact performed sample");
        } else if (stopsAtCut(index) || (naturalStop && index == 2)) {
            require(after[index].clip == 0,"the stopped run stays silent for the rest of the callback");
        } else {
            require(after[index].clip == old[index].clip && after[index].run == old[index].run,
                    "every track without a Start or Stop keeps its original run");
        }
    }
    for (auto sample = std::int64_t{0}; sample < end; ++sample) {
        auto expected = 0.f;
        for (std::size_t index = 0; index < startedAt.size(); ++index) {
            if (sample < startedAt[index] || (sample >= cut && stopsAtCut(index)) ||
                (index == 2 && (idleInitially || (shortContinue && sample >= naturalEnd)))) continue;
            const auto clip = warm && sample >= cut && !(continues && index == 2) ? index + 3 : index;
            const auto gain = continues && index == 2 && sample >= gainAt ? 0.5f : 1.0f;
            expected += gain * signal(clip,sample - startedAt[index] + starts[clip]);
        }
        require(pcm[static_cast<std::size_t>(sample)] == expected,
                "all three stereo voices or the exact old suffix match saved PCM");
    }
    require(test::sceneClockCallbackAllocations() == initialAllocations && audio::callbackFileIo.load() == initialFileIo,
            "bounded three-track admission performs no callback allocation or file reads");
    std::printf("Three-track raw Scene %s: exact stereo PCM, %zu clip edges, %zu Scene receipts\n",
                mode,playback.edgeCount,playback.sceneCount);
}
constexpr std::int64_t manyClip(std::size_t track, bool target) {
    if (track < 3) return clips[track + (target ? 3 : 0)];
    return (target ? 400 : 300) + static_cast<std::int64_t>(track);
}

constexpr std::int64_t earlyStopFrames = 1024;

std::unique_ptr<Store> prepareManyTrackProject(const test::TempDirectory& folder, std::size_t count,
                                               std::span<const std::size_t> savedStops,
                                               std::optional<std::size_t> shortOutgoing = {},
                                               std::int32_t mixerDelay = 0, std::span<const RawPulse> pulses = {}) {
    auto store = prepareProject(folder,SceneCell::Start,false,0,mixerDelay,pulses);
    auto& db = store->db();
    {
        SQLite::Statement order(db,"UPDATE tracks SET index_in_parent=? WHERE id=9");
        order.bind(1,static_cast<std::int64_t>(count));
        order.exec();
    }
    for (std::size_t index = 3; index < count; ++index) {
        const auto track = static_cast<std::int64_t>(index + 1);
        SQLite::Statement addTrack(db,"INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(?,'audio',?,?)");
        addTrack.bind(1,track); addTrack.bind(2,"Additional raw track");
        addTrack.bind(3,static_cast<std::int64_t>(index)); addTrack.exec();
        for (const bool target : {false,true}) {
            const auto prototype = clips[index % 3 + (target ? 3 : 0)];
            const auto id = manyClip(index,target);
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,loop_enabled)"
                                      " SELECT ?,?,kind,time_base,pos_ns,length_ns,loop_enabled FROM clips WHERE id=?");
            clip.bind(1,id); clip.bind(2,track); clip.bind(3,prototype); clip.exec();
            SQLite::Statement raw(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled)"
                                     " SELECT ?,media_id,src_len_frames,warp_enabled FROM audio_clips WHERE clip_id=?");
            raw.bind(1,id); raw.bind(2,prototype); raw.exec();
            SQLite::Statement pins(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns)"
                                      " SELECT ?,content_offset_ns,source_end_ns FROM clip_playback_details WHERE clip_id=?");
            pins.bind(1,id); pins.bind(2,prototype); pins.exec();
            SQLite::Statement slot(db,"INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(?,?,?)");
            slot.bind(1,track); slot.bind(2,target ? 20 : 10); slot.bind(3,id); slot.exec();
            SQLite::Statement launch(db,"INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade,launch_quant)"
                                        " SELECT ?,legato,ram_mode,clip_fade,launch_quant FROM clip_launch WHERE clip_id=?");
            launch.bind(1,id); launch.bind(2,prototype); launch.exec();
        }
    }
    if (!savedStops.empty()) {
        // Create every cloned media link before removing any template clip.
        SQLite::Transaction replacement(db);
        SQLite::Statement stop(db,"UPDATE clip_slots SET clip_id=NULL,has_stop=1 WHERE clip_id=?");
        SQLite::Statement removeTemplate(db,"DELETE FROM clips WHERE id=?");
        for (const auto track : savedStops) {
            const auto target = manyClip(track,true);
            stop.bind(1,target); stop.exec(); stop.reset();
            removeTemplate.bind(1,target); removeTemplate.exec(); removeTemplate.reset();
        }
        replacement.commit();
    }
    if (shortOutgoing) {
        const auto clip = manyClip(*shortOutgoing,false);
        const auto lengthNs = earlyStopFrames * 1'000'000'000 / rate;
        SQLite::Statement length(db,"UPDATE clips SET length_ns=? WHERE id=?");
        length.bind(1,lengthNs); length.bind(2,clip); length.exec();
        SQLite::Statement end(db,"UPDATE clip_playback_details SET source_end_ns=content_offset_ns+? WHERE clip_id=?");
        end.bind(1,lengthNs); end.bind(2,clip); end.exec();
    }
    store.reset();
    StoreError error{};
    store = Store::open(folder.path() / "scene.adi",error);
    require(static_cast<bool>(store),"reopen every added raw Scene track");
    return store;
}

void exerciseManyTracks(std::size_t count, Outcome outcome, std::size_t savedStopCount, bool idleSavedStop = false) {
    const bool warm = outcome == Outcome::Warm;
    const bool coldLast = outcome == Outcome::ColdThird;
    const bool stop = outcome == Outcome::StopTrack;
    constexpr auto end = cut + 3 * blockFrames;
    constexpr std::array<std::size_t,2> stopTracks{2,1};
    const auto savedStops = std::span(stopTracks).first(savedStopCount);
    const auto userStoppedTrack = savedStopCount == 2 ? std::size_t{0} : std::size_t{1};
    const auto idleTrack = idleSavedStop ? std::optional{savedStops.front()} : std::nullopt;
    const bool back = idleSavedStop && stop;
    const auto* mode = warm ? "warm" : coldLast ? "cold-last" : back ? "back-on-idle" : "stop";
    test::TempDirectory folder{"many_raw_timed_scene",mode};
    auto store = prepareManyTrackProject(folder,count,savedStops,idleTrack);
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load every prepared raw track");
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm};
    const auto initialAllocations = test::sceneClockCallbackAllocations();
    const auto initialFileIo = audio::callbackFileIo.load();

    std::vector<std::int64_t> startedAt(count);
    const auto start = [&](std::size_t index, std::int64_t sample) {
        startedAt[index] = sample;
        playback.through(sample);
        LaunchRequest request;
        request.kind = LaunchRequestKind::SlotPress;
        request.incarnation = session.launchIncarnation();
        request.track = static_cast<std::int64_t>(index + 1);
        request.scene = 10;
        request.clip = manyClip(index,false);
        require(session.postLaunchGesture({&request,1}),"start each saved outgoing raw slot");
    };
    if (coldLast) {
        // The final target has never been read and its inherited frame is
        // far outside its initial raw page window.
        const auto finalTarget = (count - 1) % 3 + 3;
        require(starts[finalTarget] + cut - blockFrames > 3 * ClipPlayback::readAheadFrames(rate),
                "the only cold target lies beyond initial worker read-ahead");
        start(count - 1,blockFrames);
    }
    for (std::size_t index = 0; index < count - (coldLast ? 1u : 0u); ++index)
        start(index,cut - 8000 + 1000 * static_cast<std::int64_t>(index));
    playback.through(prepareAt);
    const auto read = [&] {
        std::vector<LaunchTrackStatus> rows(count);
        LaunchStatusHeader header;
        require(session.readLaunchStatus(rows,header) && header.trackCount == count,"read all saved raw tracks");
        return rows;
    };
    const auto old = read();
    const auto initialEdges = count + (idleTrack ? 1u : 0u);
    require(playback.edgeCount == initialEdges && playback.sceneCount == 0,"only outgoing edges precede the Scene");
    const auto earlyStop = idleTrack ? startedAt[*idleTrack] + earlyStopFrames : 0;
    for (std::size_t index = 0; index < count; ++index) {
        if (idleTrack == index) {
            require(old[index].clip == 0 && old[index].run == 0 && old[index].source == LaunchTrackSource::Silence,
                    "the first saved Stop is already silent after its physical End");
            const auto beforeCut = std::span(playback.edges).first(initialEdges);
            require(std::ranges::any_of(beforeCut,[&](const auto& edge) {
                return edge.track == static_cast<std::int64_t>(index + 1) &&
                    edge.oldClip == manyClip(index,false) && edge.oldRun != 0 && edge.newClip == 0 &&
                    edge.sample == earlyStop && !edge.arrangement;
            }),"the first saved Stop's old run ended once before staging");
        } else {
            require(old[index].clip == manyClip(index,false) && old[index].run != 0,"each other old raw run is active");
        }
    }

    if (!session.prepareSceneLaunch(*store,20,bar)) throw std::runtime_error(session.error());
    if (back) {
        playback.through(cut);
        LaunchRequest request;
        request.kind = LaunchRequestKind::BackToArrangement;
        request.incarnation = session.launchIncarnation();
        request.track = static_cast<std::int64_t>(*idleTrack + 1);
        require(session.postLaunchGesture({&request,1}),"queue Back for the silent Stop track on the old cut");
    } else if (stop) {
        playback.through(cut);
        OpRequest command;
        command.opType = "session.stopTrack";
        command.payload = {{"track",userStoppedTrack + 1},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(command).ok,"queue audited StopTrack at the old cut opening");
    }
    playback.through(end);

    const auto after = read();
    const auto sceneEdges = count - (idleTrack ? 1u : 0u);
    require(playback.crossedOnOldClock && session.beginRender().bpmAtTick(bar) == (warm ? 140 : 120) &&
            playback.sceneCount == (warm ? 1u : 0u) &&
            playback.edgeCount == initialEdges + (warm ? sceneEdges : stop ? 1u : 0u),
            "the clock, receipt and complete raw track group resolve together");
    if (warm) {
        require(playback.scene.sample == cut && playback.scene.tick == bar && playback.scene.tempoBpm == 140,
                "one receipt carries the adopted 140 BPM clock at the exact cut");
    } else if (stop) {
        const auto index = back ? *idleTrack : userStoppedTrack;
        const auto& edge = playback.edges[initialEdges];
        require(edge.track == static_cast<std::int64_t>(index + 1) && edge.oldClip == old[index].clip &&
                edge.oldRun == old[index].run && edge.newClip == 0 && edge.sample == cut && edge.tick == bar &&
                edge.arrangement == back,"only the independent manual command takes effect on the old Bar");
    }
    const auto stopsAtCut = [&](std::size_t index) {
        return (stop && !back && index == userStoppedTrack) ||
            (warm && std::ranges::find(savedStops,index) != savedStops.end());
    };
    auto nextEdge = initialEdges;
    for (std::size_t index = 0; index < count; ++index) {
        if (idleTrack == index) {
            require(after[index].clip == 0 && after[index].run == 0 &&
                    after[index].source == (back ? LaunchTrackSource::Arrangement : LaunchTrackSource::Silence),
                    "the idle saved Stop emits no duplicate transition and preserves its source unless Back wins");
        } else if (warm) {
            const auto& edge = playback.edges[nextEdge++];
            const auto expectedClip = stopsAtCut(index) ? 0 : manyClip(index,true);
            require(edge.track == static_cast<std::int64_t>(index + 1) && edge.sample == cut && edge.tick == bar &&
                    edge.oldClip == old[index].clip && edge.oldRun == old[index].run && edge.newClip == expectedClip &&
                    after[index].clip == expectedClip && after[index].run != old[index].run,
                    "every saved Start and Stop applies at the exact performed sample");
        } else if (stopsAtCut(index)) {
            require(after[index].clip == 0,"the manually stopped track stays stopped");
        } else {
            require(after[index].clip == old[index].clip && after[index].run == old[index].run,
                    "every untouched track keeps its exact outgoing run");
        }
    }
    for (auto sample = std::int64_t{0}; sample < end; ++sample) {
        auto expected = 0.f;
        for (std::size_t index = 0; index < count; ++index) {
            if (sample < startedAt[index] || (idleTrack == index && sample >= earlyStop) ||
                (sample >= cut && stopsAtCut(index))) continue;
            const auto prototype = index % 3 + (warm && sample >= cut ? 3 : 0);
            expected += signal(prototype,sample - startedAt[index] + starts[prototype]);
        }
        require(pcm[static_cast<std::size_t>(sample)] == expected,"exact full-buffer stereo PCM across the group cut");
    }
    require(test::sceneClockCallbackAllocations() == initialAllocations && audio::callbackFileIo.load() == initialFileIo,
            "the bounded larger group performs no driver allocation or file reads");
    std::printf("%zu-track raw Scene with %zu saved Stops %s%s: exact stereo PCM, %zu clip edges, %zu Scene receipts\n",
                count,savedStopCount,idleTrack ? "(one idle) " : "",mode,playback.edgeCount,playback.sceneCount);
}

enum class WideContinueCase { Warm, Cold, UserStop, Idle, StopSecond, Ended, ColdEnded, BackEnded };
enum class WideSavedStop { None, Active, AfterEnd };

void exerciseWideContinue(WideContinueCase scenario, bool twoContinuations = false,
                          WideSavedStop stopCell = WideSavedStop::None) {
    constexpr std::size_t count = 6;
    constexpr std::array<std::size_t,2> continuingTracks{2,4};
    const auto continued = std::span(continuingTracks).first(twoContinuations ? 2u : 1u);
    const auto continues = [&](std::size_t index) { return std::ranges::find(continued,index) != continued.end(); };
    constexpr auto end = cut + 3 * blockFrames;
    constexpr std::array gainAt{cut - 1500,cut - 1000};
    constexpr std::array gains{0.5f,0.25f};
    const bool initiallyIdle = scenario == WideContinueCase::Idle;
    const bool back = scenario == WideContinueCase::BackEnded;
    const bool cold = scenario == WideContinueCase::Cold || scenario == WideContinueCase::ColdEnded;
    const bool endedNoStop = scenario == WideContinueCase::Ended || scenario == WideContinueCase::ColdEnded || back;
    const bool warm = scenario == WideContinueCase::Warm || initiallyIdle || scenario == WideContinueCase::Ended;
    const bool userStop = scenario == WideContinueCase::UserStop || scenario == WideContinueCase::StopSecond;
    const auto stoppedByUser = scenario == WideContinueCase::StopSecond ? continued.back() : continued.front();
    const auto idleTrack = initiallyIdle || endedNoStop ? std::optional{continued.back()} : std::nullopt;
    const bool savedStop = stopCell != WideSavedStop::None;
    const bool stopAlreadyEnded = stopCell == WideSavedStop::AfterEnd;
    constexpr std::array names{"warm","cold","user-stop-first","idle","user-stop-second",
                               "ended-no-stop","cold-ended-no-stop","back-on-ended-no-stop"};
    const auto* mode = names[static_cast<std::size_t>(scenario)];
    test::TempDirectory folder{"wide_raw_timed_continue",mode};
    constexpr std::array<std::size_t,1> stopped{1};
    const auto stoppedTrack = stopped.front();
    const auto endedTrack = endedNoStop ? idleTrack : stopAlreadyEnded ? std::optional{stoppedTrack} : std::nullopt;
    auto store = prepareManyTrackProject(folder,count,
        savedStop ? std::span<const std::size_t>(stopped) : std::span<const std::size_t>{},endedTrack);
    {
        auto& db = store->db();
        SQLite::Transaction change(db);
        SQLite::Statement cell(db,"UPDATE clip_slots SET clip_id=NULL,has_stop=0 WHERE clip_id=?");
        SQLite::Statement discard(db,"DELETE FROM clips WHERE id=?");
        SQLite::Statement paged(db,"UPDATE clip_launch SET ram_mode=0 WHERE clip_id=?");
        for (const auto track : continued) {
            cell.bind(1,manyClip(track,true)); cell.exec(); cell.reset();
            discard.bind(1,manyClip(track,true)); discard.exec(); discard.reset();
            paged.bind(1,manyClip(track,false)); paged.exec(); paged.reset();
        }
        change.commit();
    }
    store.reset();
    StoreError error{};
    store = Store::open(folder.path() / "scene.adi",error);
    require(static_cast<bool>(store),"reopen the wider Scene with a saved No Stop cell");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load the paged continuing raw clip and every saved target");
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm};
    playback.pacePaged = !initiallyIdle || twoContinuations;
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto fileIo = audio::callbackFileIo.load();
    std::array<std::int64_t,count> startedAt{};
    const auto start = [&](std::size_t index, std::int64_t sample) {
        startedAt[index] = sample;
        playback.through(sample);
        LaunchRequest request;
        request.kind = LaunchRequestKind::SlotPress;
        request.incarnation = session.launchIncarnation();
        request.track = static_cast<std::int64_t>(index + 1);
        request.scene = 10;
        request.clip = manyClip(index,false);
        require(session.postLaunchGesture({&request,1}),"launch the saved outgoing slot");
    };
    if (!initiallyIdle || idleTrack != continued.front()) start(continued.front(),0);
    if (cold) {
        require(starts[5] + cut - blockFrames > 3 * ClipPlayback::readAheadFrames(rate),
                "the final inherited target is outside its initially primed window");
        start(count - 1,blockFrames);
    }
    if (twoContinuations && (!initiallyIdle || idleTrack != continued.back())) start(continued.back(),6000);
    for (std::size_t index = 0; index < count; ++index) {
        if (!continues(index) && !(cold && index == count - 1))
            start(index,cut - 8'000 + 1'000 * static_cast<std::int64_t>(index));
    }
    const auto read = [&] {
        std::array<LaunchTrackStatus,count> rows{};
        LaunchStatusHeader header;
        require(session.readLaunchStatus(rows,header) && header.trackCount == count,"read the wider raw Scene tracks");
        return rows;
    };
    for (std::size_t voice = 0; voice < continued.size(); ++voice) {
        const auto track = continued[voice];
        if (idleTrack == track) continue;
        playback.through(gainAt[voice]);
        require(session.postLaunchClipGainEdit({static_cast<std::int64_t>(track + 1),manyClip(track,false),
            session.launchIncarnation(),read()[track].run,gains[voice],ClipUpdateRate::None}),
            "apply separate live gains to the continuing paged runs");
    }
    playback.through(prepareAt);
    const auto old = read();
    const auto naturalEnd = endedTrack ? startedAt[*endedTrack] + earlyStopFrames : 0;
    const auto initialEdges = count - (initiallyIdle ? 1u : 0u) + (endedTrack ? 1u : 0u);
    require(playback.edgeCount == initialEdges && playback.sceneCount == 0,
            "all requested outgoing slots are active before staging");
    for (std::size_t index = 0; index < count; ++index) {
        if (endedTrack == index) {
            require(old[index].clip == 0 && old[index].run == 0 && old[index].source == LaunchTrackSource::Silence,
                    "the naturally ended track is already silent at staging");
            const auto beforeCut = std::span(playback.edges).first(initialEdges);
            require(std::ranges::any_of(beforeCut,[&](const auto& edge) {
                return edge.track == static_cast<std::int64_t>(index + 1) && edge.oldClip == manyClip(index,false) &&
                    edge.oldRun != 0 && edge.newClip == 0 && edge.sample == naturalEnd;
            }),"the physical End occurs exactly before the timed Scene");
        } else if (initiallyIdle && idleTrack == index) {
            require(old[index].clip == 0 && old[index].run == 0 && old[index].source == LaunchTrackSource::Arrangement,
                    "the initially idle No Stop has never started a run");
        } else {
            require(old[index].clip == manyClip(index,false) && old[index].run != 0,"each commanded old run is active");
        }
    }
    require(session.prepareSceneLaunch(*store,20,bar),"the owner stages a wider stored raw Scene for the performed-cut check");
    if (back) {
        playback.through(cut);
        LaunchRequest request;
        request.kind = LaunchRequestKind::BackToArrangement;
        request.incarnation = session.launchIncarnation();
        request.track = static_cast<std::int64_t>(*idleTrack + 1);
        require(session.postLaunchGesture({&request,1}),"queue Back on the already ended No Stop track");
    } else if (userStop) {
        playback.through(cut);
        OpRequest command;
        command.opType = "session.stopTrack";
        command.payload = {{"track",stoppedByUser + 1},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(command).ok,"queue StopTrack on the continued track at the old cut opening");
    }
    playback.through(end);

    const auto after = read();
    const auto sceneEdges = count - continued.size() - (stopAlreadyEnded ? 1u : 0u);
    require(playback.crossedOnOldClock && session.beginRender().bpmAtTick(bar) == (warm ? 140 : 120) &&
            playback.sceneCount == (warm ? 1u : 0u) &&
            playback.edgeCount == initialEdges + (warm ? sceneEdges : (back || userStop) ? 1u : 0u),
            "the clock, receipt, saved Stop and inherited Starts resolve in a single driver decision");
    if (warm) {
        require(playback.scene.sample == cut && playback.scene.tick == bar && playback.scene.tempoBpm == 140,
                "the accepted wider Scene emits one receipt on the exact cut");
    } else if (back || userStop) {
        const auto track = back ? *idleTrack : stoppedByUser;
        const auto& edge = playback.edges[initialEdges];
        require(edge.track == static_cast<std::int64_t>(track + 1) &&
                edge.oldClip == old[track].clip && edge.oldRun == old[track].run && edge.newClip == 0 &&
                edge.sample == cut && edge.tick == bar && after[track].run == 0 && edge.arrangement == back,
                "only the manual action takes effect on the old Bar");
    }
    auto edgeIndex = initialEdges;
    for (std::size_t index = 0; index < count; ++index) {
        if (idleTrack == index || endedTrack == index) {
            require(after[index].clip == 0 && after[index].run == 0 &&
                    after[index].source == (back ? LaunchTrackSource::Arrangement : old[index].source),
                    "the track without a run keeps its source unless tied Back wins");
        } else if (warm && !continues(index)) {
            const auto& edge = playback.edges[edgeIndex++];
            const auto nextClip = savedStop && index == stoppedTrack ? 0 : manyClip(index,true);
            require(edge.track == static_cast<std::int64_t>(index + 1) && edge.sample == cut && edge.tick == bar &&
                    edge.oldClip == old[index].clip && edge.oldRun == old[index].run && edge.newClip == nextClip &&
                    after[index].clip == nextClip && after[index].run != old[index].run,
                    "every saved Stop or replacement takes effect at the same performed sample");
        } else if (!(userStop && index == stoppedByUser)) {
            require(after[index].clip == old[index].clip && after[index].run == old[index].run,
                    "each continued, idle, or refused track keeps its exact old run state");
            if (continues(index)) {
                const auto durationFrames = durationNs * rate / 1'000'000'000;
                require(after[index].remainingSamples == durationFrames - (end - startedAt[index]) &&
                        after[index].completedLoops == 0,
                        "each continued run keeps its own physical age and End on the selected clock");
            }
        }
    }
    for (auto sample = std::int64_t{0}; sample < end; ++sample) {
        auto expected = 0.f;
        for (std::size_t index = 0; index < count; ++index) {
            if (sample < startedAt[index] || (initiallyIdle && idleTrack == index) ||
                (endedTrack == index && sample >= naturalEnd) ||
                (userStop && index == stoppedByUser && sample >= cut) ||
                (savedStop && index == stoppedTrack && warm && sample >= cut)) continue;
            const auto prototype = index % 3 + (warm && !continues(index) && sample >= cut ? 3 : 0);
            auto gain = 1.0f;
            for (std::size_t voice = 0; voice < continued.size(); ++voice)
                if (index == continued[voice] && sample >= gainAt[voice]) gain = gains[voice];
            expected += gain * signal(prototype,sample - startedAt[index] + starts[prototype]);
        }
        require(pcm[static_cast<std::size_t>(sample)] == expected,
                "exact stereo PCM preserves the continuing paged phase and live gain through the cut");
    }
    require(test::sceneClockCallbackAllocations() == allocations && audio::callbackFileIo.load() == fileIo,
            "wider timed continuation performs no callback allocation or file reads");
    const auto* stopMode = stopAlreadyEnded ? " with idle saved Stop" : savedStop ? " with saved Stop" : "";
    std::printf("Six-track raw Scene with %zu No Stop cells%s %s: exact stereo PCM, %zu clip edges, %zu Scene receipts\n",
                continued.size(),stopMode,mode,playback.edgeCount,playback.sceneCount);
}

constexpr auto delay = std::int32_t{2048};

void verifyMixerGraph(const RealizedGraph& realized, std::int64_t earlyTrack = 1, std::size_t tracks = 3) {
    require(realized.graph().latencySamples() == delay && realized.planEdges().size() == tracks,
            "the graph uses the settled 2048-sample plan with one route per track");
    std::array<const DelayLine*,3> dry{};
    auto delayed = std::size_t{0};
    for (const auto& route : realized.planEdges()) {
        const auto* tap = realized.graph().edgeLine(route.from,route.to,route.bus);
        require(tap && route.bus == Bus::Main && route.key.toTrack == 9 &&
                route.key.fromTrack >= 1 && route.key.fromTrack <= static_cast<std::int64_t>(tracks) &&
                tap->delay() == (route.key.fromTrack == earlyTrack ? 0 : delay),
                "only the tracks without the early strip have positive Main compensation");
        if (route.key.fromTrack != earlyTrack) {
            const auto previous = std::span(dry).first(delayed);
            require(delayed < dry.size() && std::ranges::find(previous,tap) == previous.end(),
                    "each audible track owns a distinct keyed dry ring");
            dry[delayed++] = tap;
        }
    }
    require(delayed+1 == tracks,"there is exactly one early track");
    auto midi = 0;
    for (const auto& edge : realized.chainEdges()) {
        const auto* tap = realized.graph().edgeLine(edge.from,edge.to,edge.bus);
        require(tap != nullptr,"find the declared graph line");
        if (tap->delay() == 0) continue;
        require(tap->delay() == delay && edge.key.track == 9 && edge.key.name == 2 &&
                edge.key.leg == RealizedGraph::ChainKey::Leg::Into && edge.bus == Bus::Main,
                "Main's silent MIDI edge is the only other compensated line");
        ++midi;
    }
    require(midi == 1,"there is exactly one silent compensated line");
}

void exerciseThreeMixer(std::string_view mode, SceneCell cell = SceneCell::Start) {
    const bool savedStop = cell == SceneCell::Stop;
    const bool continues = cell == SceneCell::NoStop;
    const bool moved = mode == "moved-delay";
    const bool warm = mode == "warm";
    const bool cold = mode == "cold";
    const bool stop = mode == "stop";
    const bool back = mode == "back";
    const bool manual = stop || back;
    const auto manualTrack = back || continues ? 2u : 1u;
    const auto stopsAtCut = [&](std::size_t index) {
        return (warm && savedStop && index == 2) || (manual && index == manualTrack);
    };
    constexpr auto end = cut + delay + 3 * blockFrames;
    constexpr auto gainAt = cut - 1000;
    constexpr auto continuedPulseAt = cut + 83;
    auto startedAt = nearStarts;
    // The continued run has advanced beyond the candidate's initial raw pages.
    if (continues) startedAt[2] = 0;
    if (cold) startedAt[cell == SceneCell::Start ? 2u : 1u] = blockFrames;
    static_assert(starts[2]+cut > 3*ClipPlayback::readAheadFrames(rate));
    constexpr std::array pulseAt{cut-61,cut-29};
    const std::array pulses{
        RawPulse{1,starts[1]+pulseAt[0]-startedAt[1],0.5f},
        RawPulse{2,starts[2]+pulseAt[1]-startedAt[2],-0.375f},
        RawPulse{2,starts[2]+continuedPulseAt-startedAt[2],0.25f}
    };
    test::TempDirectory folder{"three_mixer_timed_scene",mode.data()};
    auto store = prepareProject(folder,cell,continues,0,delay,std::span(pulses).first(continues ? 3u : 2u));
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load three raw tracks and the saved early mixer strip");
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm};
    playback.pacePaged = continues;
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto fileIo = audio::callbackFileIo.load();
    const auto start = [&](std::size_t index) {
        playback.through(startedAt[index]);
        LaunchRequest request;
        request.kind=LaunchRequestKind::SlotPress;
        request.incarnation=session.launchIncarnation();
        request.track=static_cast<std::int64_t>(index+1);
        request.scene=10;
        request.clip=clips[index];
        require(session.postLaunchGesture({&request,1}),"start a saved raw track");
    };
    std::array<std::size_t,3> startOrder{0,1,2};
    std::ranges::sort(startOrder,{},[&](auto index) { return startedAt[index]; });
    for (const auto index : startOrder) start(index);
    if (continues) {
        playback.through(gainAt);
        const auto source = readTracks(session)[2];
        require(session.postLaunchClipGainEdit({3,clips[2],session.launchIncarnation(),source.run,0.5f,ClipUpdateRate::None}),
                "apply half gain to the compensated paged run before offering the Scene");
    }
    playback.through(prepareAt);
    const auto old = readTracks(session);
    for (std::size_t i=0; i<old.size(); ++i)
        require(old[i].clip==clips[i] && old[i].run,"all three outgoing runs are truly active");
    require(playback.edgeCount==3 && playback.sceneCount==0,"only the old starts have occurred");
    verifyMixerGraph(*session.graph().current());
    const auto* adopted = session.graph().adoptedTransportState();
    const auto carried = session.graph().stats().historyCarried;
    if (moved) store->db().exec("UPDATE mixer_strip SET track_id=2 WHERE track_id=1");
    if (!session.prepareSceneLaunch(*store,20,bar)) throw std::runtime_error(session.error());
    // In the moved case the candidate still reports 2048, but A and C
    // have the delayed routes in that graph. The adopted graph delays B and C.
    verifyMixerGraph(*session.graph().current(),moved ? 2 : 1);
    require(session.graph().adoptedTransportState()==adopted,"before the cut the old graph is still adopted");
    if (manual) playback.through(cut);
    if (back) {
        LaunchRequest command;
        command.kind = LaunchRequestKind::BackToArrangement;
        command.incarnation = session.launchIncarnation();
        command.track = static_cast<std::int64_t>(manualTrack+1);
        require(session.postLaunchGesture({&command,1}),"queue an independent Back for delayed track C at the cut");
    } else if (stop) {
        OpRequest command;
        command.opType="session.stopTrack";
        command.payload={{"track",manualTrack+1},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(command).ok,"queue the independent Stop for a delayed track at the old Bar");
    }
    playback.through(end);
    const auto after = readTracks(session);
    const auto bpm = session.beginRender().bpmAtTick(bar);
    const auto transferred = session.graph().stats().historyCarried-carried;
    if (!warm) require(session.graph().adoptedTransportState()==adopted,
                       "an unaccepted offer keeps the adopted graph and its original tap identities");
    require(playback.crossedOnOldClock && session.graph().renderedLatency()==delay &&
            bpm==(warm ? 140 : 120) && playback.sceneCount==(warm ? 1u : 0u) &&
            playback.edgeCount==(warm ? (continues ? 5u : 6u) : manual ? 4u : 3u) && transferred==(warm ? 3 : 0),
            "select only the complete Scene and retain the same graph on refusal and Stop");
    if (warm) require(playback.scene.sample==cut && playback.scene.tick==bar,"the Scene receipt is exact");
    for (std::size_t i=0; i<old.size(); ++i) {
        if (warm && !(continues && i==2)) {
            const auto& edge=playback.edges[3+i];
            const auto target = stopsAtCut(i) ? 0 : clips[3+i];
            require(edge.track==static_cast<std::int64_t>(i+1) && edge.sample==cut && edge.tick==bar &&
                    edge.oldClip==old[i].clip && edge.oldRun==old[i].run &&
                    edge.newClip==target && after[i].clip==target && after[i].run==edge.newRun &&
                    (target ? edge.newRun!=0 && edge.newRun!=old[i].run : edge.newRun==0 && !edge.arrangement),
                    "each inherited Start and any saved Stop execute on the exact shared sample");
        } else if (manual && i==manualTrack) {
            const auto& edge=playback.edges[3];
            require(edge.track==static_cast<std::int64_t>(i+1) && edge.sample==cut && edge.tick==bar &&
                    edge.oldRun==old[i].run && edge.arrangement==back && edge.newClip==0 &&
                    after[i].clip==0 && after[i].run==0,
                    "the independent command executes alone under 120 and leaves its already queued PCM");
        } else {
            require(after[i].clip==old[i].clip && after[i].run==old[i].run,
                    "the original raw runs stay exact");
        }
    }
    auto mismatches = std::int64_t{0};
    auto firstMismatch = std::int64_t{-1};
    std::array<float,3> heard{};
    for (auto sample=std::int64_t{0}; sample<end; ++sample) {
        auto expected=0.0f, impulse=0.0f;
        for (std::size_t i=0; i<startedAt.size(); ++i) {
            const auto logical=sample-(i==0 ? 0 : delay);
            // A logical Stop leaves the compensated route's queued prefix
            // audible. Its contribution ceases exactly one delay later.
            if (logical<startedAt[i] || (stopsAtCut(i) && logical>=cut)) continue;
            const bool continued = continues && i==2;
            const auto slot=i+(warm && logical>=cut && !continued ? 3u : 0u);
            const auto gain = continued && logical>=gainAt ? 0.5f : 1.0f;
            expected+=gain*signal(slot,starts[slot]+logical-startedAt[i]);
            if (i>0 && logical==pulseAt[i-1]) impulse+=gain*pulses[i-1].amplitude;
            if (continued && logical==continuedPulseAt) impulse+=gain*pulses[2].amplitude;
        }
        const auto actual=pcm[static_cast<std::size_t>(sample)];
        if (sample==pulseAt[0]+delay) heard[0]=actual-expected;
        if (sample==pulseAt[1]+delay) heard[1]=actual-expected;
        if (sample==continuedPulseAt+delay) heard[2]=actual-expected;
        if (actual!=expected+impulse) {
            if (firstMismatch<0) firstMismatch=sample;
            ++mismatches;
        }
    }
    const auto* cellLabel = savedStop ? " with saved Stop" : continues ? " with active No Stop" : "";
    std::printf("Three mixer PCM%s %.*s: %.0f BPM, %zu receipts, carry %lld, B@%lld %.6f, C@%lld %.6f, C@%lld %.6f, "
                "mismatches %lld first %lld, alloc %u I/O %u\n",
        cellLabel,static_cast<int>(mode.size()),mode.data(),bpm,playback.sceneCount,
        static_cast<long long>(transferred),
        static_cast<long long>(pulseAt[0]+delay),heard[0],static_cast<long long>(pulseAt[1]+delay),heard[1],
        static_cast<long long>(continuedPulseAt+delay),heard[2],
        static_cast<long long>(mismatches),static_cast<long long>(firstMismatch),
        test::sceneClockCallbackAllocations()-allocations,audio::callbackFileIo.load()-fileIo);
    require(mismatches==0 && heard[0]==pulses[0].amplitude &&
            heard[1]==pulses[1].amplitude*(continues ? 0.5f : 1.0f) &&
            heard[2]==(continues && !manual ? 0.5f*pulses[2].amplitude : 0.0f),
            "the delayed impulses and full stereo reference match exactly");
    require(test::sceneClockCallbackAllocations()==allocations && audio::callbackFileIo.load()==fileIo,
            "callbacks do no heap allocation or file I/O");
}

void exerciseFourMixer(std::string_view mode, SceneCell cell = SceneCell::Start) {
    constexpr auto tracks = std::size_t{4};
    constexpr auto last = tracks - 1;
    constexpr auto end = cut + delay + 3 * blockFrames;
    constexpr auto gainAt = cut - 1000;
    constexpr std::array pulseAt{cut-61,cut-29,cut-11,cut+83};
    const bool savedStop = cell == SceneCell::Stop;
    const bool continues = cell == SceneCell::NoStop;
    const bool warm = mode == "warm";
    const bool cold = mode == "cold";
    const bool stop = mode == "stop";
    const bool back = mode == "back";
    const bool manual = stop || back;
    const bool moved = mode == "moved-delay";
    const bool earlyCell = mode == "early-stop" || mode == "early-continue";
    const bool idle = mode == "idle";
    const auto continuedTrack = earlyCell ? std::size_t{0} : last;
    const auto stopsAtCut = [&](std::size_t index) { return index == last && ((warm && savedStop) || manual); };
    std::array<std::int64_t,tracks> startedAt{nearStarts[0],nearStarts[1],nearStarts[2],93'000};
    // D's continuation crosses beyond the candidate's initial cached pages.
    if (continues) startedAt[continuedTrack] = 0;
    // With an empty cell on D, C is the last required replacement lease.
    if (cold) startedAt[cell == SceneCell::Start ? last : last - 1] = blockFrames;
    static_assert(starts[3]+cut-blockFrames > 3*ClipPlayback::readAheadFrames(rate));
    static_assert(starts[0]+cut > 3*ClipPlayback::readAheadFrames(rate));
    const std::array pulses{
        RawPulse{1,starts[1]+pulseAt[0]-startedAt[1],0.5f},
        RawPulse{2,starts[2]+pulseAt[1]-startedAt[2],-0.375f},
        RawPulse{0,starts[0]+pulseAt[2]-startedAt[last],0.25f},
        RawPulse{0,starts[0]+pulseAt[3]-startedAt[last],0.375f}
    };
    const auto pulseSource = std::span(pulses).first(continues && !earlyCell && !idle ? 4u : 3u);
    test::TempDirectory folder{"four_mixer_timed_scene",mode.data()};
    const std::array stopped{earlyCell ? std::size_t{0} : last};
    auto store = prepareManyTrackProject(folder,tracks,std::span(stopped).first(cell == SceneCell::Start ? 0u : 1u),
                                         {},delay,pulseSource);
    if (continues) {
        const auto track = static_cast<std::int64_t>(continuedTrack+1);
        SQLite::Statement noStop(store->db(),"UPDATE clip_slots SET has_stop=0 WHERE track_id=? AND scene_id=20");
        noStop.bind(1,track); noStop.exec();
        SQLite::Statement paged(store->db(),"UPDATE clip_launch SET ram_mode=0 WHERE clip_id=?");
        paged.bind(1,manyClip(continuedTrack,false)); paged.exec();
    }
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load four persisted raw tracks and their early mixer strip");
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm};
    playback.pacePaged = continues && !idle;
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto fileIo = audio::callbackFileIo.load();
    const auto read = [&] {
        std::array<LaunchTrackStatus,tracks> rows{};
        LaunchStatusHeader header;
        require(session.readLaunchStatus(rows,header) && header.trackCount == tracks,"read the four raw mixer tracks");
        return rows;
    };
    std::array<std::size_t,tracks> order{0,1,2,3};
    std::ranges::sort(order,{},[&](auto index) { return startedAt[index]; });
    for (const auto index : order) {
        if (idle && index == continuedTrack) continue;
        playback.through(startedAt[index]);
        LaunchRequest request;
        request.kind = LaunchRequestKind::SlotPress;
        request.incarnation = session.launchIncarnation();
        request.track = static_cast<std::int64_t>(index+1);
        request.scene = 10;
        request.clip = manyClip(index,false);
        require(session.postLaunchGesture({&request,1}),"launch each of the four saved outgoing slots");
    }
    if (continues && !idle) {
        playback.through(gainAt);
        const auto source = read()[continuedTrack];
        require(source.run && session.postLaunchClipGainEdit({static_cast<std::int64_t>(continuedTrack+1),
                source.clip,session.launchIncarnation(),source.run,0.5f,ClipUpdateRate::None}),
                "apply half gain to the live paged run before staging the Scene");
    }
    playback.through(prepareAt);
    const auto old = read();
    for (std::size_t i = 0; i < tracks; ++i) {
        if (idle && i == continuedTrack)
            require(old[i].clip == 0 && old[i].run == 0,"the saved No Stop track is idle before the cut");
        else require(old[i].clip == manyClip(i,false) && old[i].run,"each requested original run is live before the cut");
    }
    const auto initialEdges = tracks - (idle ? 1u : 0u);
    require(playback.edgeCount == initialEdges && playback.sceneCount == 0,"only the outgoing Starts have run");
    verifyMixerGraph(*session.graph().current(),1,tracks);
    const auto* adopted = session.graph().adoptedTransportState();
    const auto carried = session.graph().stats().historyCarried;
    if (moved) store->db().exec("UPDATE mixer_strip SET track_id=2 WHERE track_id=1");
    const bool staged = session.prepareSceneLaunch(*store,20,bar);
    if (earlyCell) require(!staged,"an empty cell on the early strip cannot stage the Scene");
    else if (!staged) throw std::runtime_error(session.error());
    verifyMixerGraph(*session.graph().current(),moved ? 2 : 1,tracks);
    require(session.graph().adoptedTransportState() == adopted,"before the cut the old graph is still adopted");
    if (manual) playback.through(cut);
    if (back) {
        LaunchRequest request;
        request.kind = LaunchRequestKind::BackToArrangement;
        request.incarnation = session.launchIncarnation();
        request.track = static_cast<std::int64_t>(tracks);
        require(session.postLaunchGesture({&request,1}),"queue Back for delayed track D at the old cut");
    } else if (stop) {
        OpRequest command;
        command.opType = "session.stopTrack";
        command.payload = {{"track",tracks},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(command).ok,"queue the independent Stop for delayed track D at the old Bar");
    }
    playback.through(end);
    const auto after = read();
    const auto bpm = session.beginRender().bpmAtTick(bar);
    const auto transferred = session.graph().stats().historyCarried - carried;
    const auto newEdges = warm ? tracks - (continues ? 1u : 0u) : manual ? 1u : 0u;
    require(playback.crossedOnOldClock && session.graph().renderedLatency() == delay && bpm == (warm ? 140 : 120) &&
            playback.sceneCount == (warm ? 1u : 0u) && playback.edgeCount == initialEdges + newEdges &&
            transferred == (warm ? 4 : 0) && (session.graph().adoptedTransportState() != adopted) == warm,
            "adopt the complete four-track Scene with four histories or keep the old graph");
    if (warm) require(playback.scene.sample == cut && playback.scene.tick == bar && playback.scene.tempoBpm == 140,
                      "one Scene receipt marks the exact performed cut");
    for (std::size_t i = 0; i < tracks; ++i) {
        if ((warm && !(continues && i == continuedTrack)) || stopsAtCut(i)) {
            const auto& edge = playback.edges[initialEdges + (warm ? i : 0u)];
            const auto next = stopsAtCut(i) ? 0 : manyClip(i,true);
            require(edge.track == static_cast<std::int64_t>(i+1) && edge.sample == cut && edge.tick == bar &&
                    edge.oldClip == old[i].clip && edge.oldRun == old[i].run && edge.newClip == next &&
                    after[i].clip == next && after[i].run == edge.newRun &&
                    (next ? edge.newRun && edge.newRun != old[i].run : edge.newRun == 0 && edge.arrangement == back),
                    "each inherited Start, saved Stop or independent command resolves on the exact Bar");
        } else {
            require(after[i].clip == old[i].clip && after[i].run == old[i].run,"untouched tracks keep the same live runs");
        }
    }
    std::array<float,4> heard{};
    for (auto sample = std::int64_t{0}; sample < end; ++sample) {
        auto expected = 0.f;
        auto impulse = 0.f;
        for (std::size_t index = 0; index < tracks; ++index) {
            const auto logical = sample - (index == 0 ? 0 : delay);
            const bool continued = continues && index == continuedTrack;
            // Stop removes this voice from the first physically compensated
            // sample at cut + delay, after its queued prefix has drained.
            if ((continued && idle) || logical < startedAt[index] || (stopsAtCut(index) && logical >= cut)) continue;
            const auto slot = index % 3 + (warm && logical >= cut && !continued ? 3u : 0u);
            const auto frame = starts[slot] + logical - startedAt[index];
            const auto gain = continued && logical >= gainAt ? 0.5f : 1.0f;
            expected += gain * signal(slot,frame);
            for (const auto& pulse : pulseSource)
                if (pulse.clip == slot && pulse.frame == frame) impulse += gain * pulse.amplitude;
        }
        const auto actual = pcm[static_cast<std::size_t>(sample)];
        for (std::size_t i = 0; i < pulseAt.size(); ++i)
            if (sample == pulseAt[i]+delay) heard[i] = actual-expected;
        require(actual == expected+impulse,"all four raw stereo voices match the compensated sample reference");
    }
    require(heard[0] == pulses[0].amplitude && heard[1] == pulses[1].amplitude &&
            heard[2] == (idle ? 0.0f : pulses[2].amplitude * (continues && !earlyCell ? 0.5f : 1.0f)) &&
            heard[3] == (continues && !earlyCell && !idle && !manual ? 0.5f * pulses[3].amplitude : 0.0f),
            "all delayed prefix pulses and the continuing run's delayed suffix pulse match exactly");
    require(test::sceneClockCallbackAllocations() == allocations && audio::callbackFileIo.load() == fileIo,
            "four-track mixer admission and rendering perform no callback allocation or file reads");
    const auto* cellLabel = savedStop ? " with saved Stop" : continues ? " with active No Stop" : "";
    std::printf("Four mixer PCM%s %.*s: %.0f BPM, %zu receipts, carry %lld, B %.6f C %.6f D %.6f/%.6f, exact stereo\n",
                cellLabel,static_cast<int>(mode.size()),mode.data(),bpm,
                playback.sceneCount,static_cast<long long>(transferred),
                heard[0],heard[1],heard[2],heard[3]);
}

} // namespace

namespace adi::test {
void runThreeTrackTimedRawSceneTests() {
    for (const auto mode : {"warm","cold","stop","moved-delay"}) exerciseFourMixer(mode);
    for (const auto mode : {"warm","cold","stop","back","early-stop"}) exerciseFourMixer(mode,SceneCell::Stop);
    for (const auto mode : {"warm","cold","stop","back","idle","early-continue"}) exerciseFourMixer(mode,SceneCell::NoStop);
    for (const auto mode : {"warm","cold","stop","moved-delay"}) exerciseThreeMixer(mode);
    for (const auto mode : {"warm","cold","stop","back"}) exerciseThreeMixer(mode,SceneCell::Stop);
    for (const auto mode : {"warm","cold","stop","back"}) exerciseThreeMixer(mode,SceneCell::NoStop);
    exerciseWideContinue(WideContinueCase::Idle);
    for (const auto scenario : {WideContinueCase::Idle,WideContinueCase::Ended,WideContinueCase::ColdEnded,
                                WideContinueCase::BackEnded})
        exerciseWideContinue(scenario,true,WideSavedStop::Active);
    for (const auto scenario : {WideContinueCase::Warm,WideContinueCase::Cold,WideContinueCase::UserStop,
                                WideContinueCase::Idle})
        exerciseWideContinue(scenario,false,WideSavedStop::Active);
    exerciseWideContinue(WideContinueCase::Warm,false,WideSavedStop::AfterEnd);
    exerciseWideContinue(WideContinueCase::Warm,true,WideSavedStop::Active);
    for (const auto scenario : {WideContinueCase::Warm,WideContinueCase::Cold,WideContinueCase::UserStop,
                                WideContinueCase::StopSecond})
        exerciseWideContinue(scenario,true);
    for (const auto outcome : {Outcome::Warm,Outcome::ColdThird,Outcome::StopTrack})
        exerciseManyTracks(4,outcome,2,true);
    for (const auto tracks : {std::size_t{4},std::size_t{6}})
        for (const auto savedStops : {std::size_t{0},std::size_t{1},std::size_t{2}})
            for (const auto outcome : {Outcome::Warm,Outcome::ColdThird,Outcome::StopTrack})
                exerciseManyTracks(tracks,outcome,savedStops);
    for (const auto outcome : {Outcome::Warm,Outcome::ColdThird,Outcome::StopTrack,Outcome::SavedStop,
                               Outcome::ColdSavedStop,Outcome::CompetingSavedStop,Outcome::ResidentNoStop,Outcome::Continues,
                               Outcome::ColdContinue,Outcome::CompetingStopContinue,Outcome::CompetingBackContinue})
        exercise(outcome);
    for (const auto outcome : {Outcome::ShortContinue,Outcome::ColdShortContinue,Outcome::StopShortContinue,
                               Outcome::EndAtCut,Outcome::ColdEndAtCut,Outcome::EndBeforeCut})
        exercise(outcome);
    for (const auto outcome : {Outcome::IdleNoStop,Outcome::ColdIdleNoStop,Outcome::BackIdleNoStop})
        exercise(outcome);
    for (const auto scenario : {WideContinueCase::Warm,WideContinueCase::Cold,WideContinueCase::UserStop})
        exerciseWideContinue(scenario);
}
} // namespace adi::test
