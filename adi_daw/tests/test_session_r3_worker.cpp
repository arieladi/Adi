// SPDX-License-Identifier: AGPL-3.0-or-later
#include "replace_operator_new.hpp"
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/launch_audio.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/session.hpp"
#include "adi/media/blake3.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace adi::engine {
struct TimedSceneOverlayTestAccess {
    static std::shared_ptr<const LaunchAudioProject> rawBank(const Session& session,std::int64_t sample,bool adopted) {
        const auto* timing=dynamic_cast<const Session::TimingView*>(adopted ? session.graph_.adoptedTransportState()
                                                                         : session.graph_.currentTransportState());
        return timing && timing->launchAudio ? timing->launchAudio->mediaAt(sample) : nullptr;
    }
};
}

namespace { unsigned allocations = 0; }
void adi::test::countReplacedNew() noexcept { if (adi::audio::onAudioThread) ++allocations; }

namespace {
using namespace adi;
using namespace adi::engine;
constexpr std::uint32_t rate = 48000;
constexpr std::int32_t blockFrames = 257;
constexpr std::int64_t quarter = textproj::kPPQ;
constexpr std::int64_t sceneFrame = 2 * rate;
constexpr std::int64_t toneOffset = 6000;
constexpr std::int64_t dryOffset = 1500;
constexpr std::int64_t legatoOffset = 11400;
constexpr std::int64_t legatoSource = 2 * quarter / 5;

void require(bool pass, const char* message) {
    if (!pass) throw std::runtime_error(message);
}

struct Pulse { std::int64_t frame; float level; };

void writeSource(Store& store, int id, std::uint32_t frames, std::size_t channel, std::span<const Pulse> pulses) {
    const auto name = std::to_string(id) + ".wav";
    const auto path = store.path().parent_path() / name;
    std::vector<float> pcm(static_cast<std::size_t>(frames) * 2);
    constexpr int halfWidth = 96;
    for (const auto pulse : pulses) {
        for (int offset = -halfWidth; offset <= halfWidth; ++offset) {
            const auto frame = static_cast<std::size_t>(pulse.frame + offset);
            const auto window = static_cast<float>(0.5 * (1 + std::cos(std::numbers::pi * offset / halfWidth)));
            pcm[frame * 2 + channel] = pulse.level * window;
        }
    }
    audio::WavWriter writer(path, rate, 2, audio::WavFormat::Float32);
    writer.write(pcm.data(), frames);
    writer.close();
    const auto hash = media::blake3File(path);
    require(static_cast<bool>(hash), "hash worker R3 slot source");
    SQLite::Statement media(store.db(), "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                                         "VALUES(?,?,?,'wav',48000,2,?)");
    media.bind(1,id); media.bind(2,hash.hex); media.bind(3,name); media.bind(4,frames); media.exec();
}

void addSlot(Store& store, int clip, int scene, float level, std::int64_t duration,
             std::int64_t pulseOffset, bool legato, std::span<const Pulse> extra = {},
             std::uint32_t framesPerQuarter = rate / 2) {
    const auto frames = static_cast<std::uint32_t>(duration * framesPerQuarter / quarter);
    std::vector<Pulse> pulses{{pulseOffset,level}};
    pulses.insert(pulses.end(),extra.begin(),extra.end());
    writeSource(store,clip,frames,0,pulses);
    auto& db = store.db();
    SQLite::Statement placement(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,loop_enabled,loop_len_ticks) "
                                    "VALUES(?,1,'audio',0,?,1,?)");
    placement.bind(1,clip); placement.bind(2,duration); placement.bind(3,duration); placement.exec();
    const auto markers = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{frames,duration}}},frames);
    require(static_cast<bool>(markers), "encode worker R3 markers");
    SQLite::Statement audioClip(db, "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                                    "VALUES(?,?,?,1,'complex',?)");
    audioClip.bind(1,clip); audioClip.bind(2,clip); audioClip.bind(3,frames);
    audioClip.bind(4,markers.bytes.data(),static_cast<int>(markers.bytes.size())); audioClip.exec();
    SQLite::Statement cell(db, "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,?,?)");
    cell.bind(1,scene); cell.bind(2,clip); cell.exec();
    SQLite::Statement launch(db, "INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade) VALUES(?,?,0,0)");
    launch.bind(1,clip); launch.bind(2,legato ? 1 : 0); launch.exec();
}

bool launchScene(Store& store, const Session& session, int scene) {
    OpRequest request;
    request.opType = "session.launchScene";
    request.payload = {{"scene",scene},{"incarnation",session.launchIncarnation()}};
    return OpJournal(store).commit(request).ok;
}

struct Playback {
    Session& session;
    std::array<std::vector<float>,2> pcm;
    std::int64_t first = 0, performedAt = -1;
    std::int64_t enteredPhase = -1, rawStoppedAt = -1;
    double performedBpm = 0;
    std::size_t sceneReceipts = 0;
    std::uint64_t enteredOldRun = 0, enteredNewRun = 0;

    void through(std::int64_t end) {
        std::array<float,blockFrames> left{}, right{};
        float* channels[]{left.data(),right.data()};
        while (first < end) {
            if (session.transport().playing())
                require(session.clips()->prime(std::chrono::seconds(5)),"prime parallel dry PCM off the callback");
            const auto frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames,end-first));
            AudioIo io{channels,nullptr,2,0,frames,first};
            bool rendered;
            {
                audio::CallbackScope callback;
                auto block = session.beginRender();
                block.observeLaunchTransitions(this,[](void* context,const LaunchTransition& edge,std::int64_t) noexcept {
                    auto& playback = *static_cast<Playback*>(context);
                    if (edge.newClip == 102) {
                        playback.enteredPhase = edge.sourceTick;
                        playback.enteredOldRun = edge.oldRun;
                        playback.enteredNewRun = edge.newRun;
                    }
                    if (edge.oldClip == 102 && edge.newClip == 0) playback.rawStoppedAt = edge.sample;
                });
                block.observeSceneLaunches(this,[](void* context,const LaunchSceneTransition& scene,std::int64_t) noexcept {
                    auto& playback = *static_cast<Playback*>(context);
                    if (scene.scene == 20) {
                        playback.performedAt = scene.sample;
                        playback.performedBpm = scene.tempoBpm;
                        ++playback.sceneReceipts;
                    }
                });
                rendered = block.process(io);
            }
            require(rendered,"render R3 slot and parallel dry source through Session");
            std::copy_n(left.begin(),frames,pcm[0].begin()+first);
            std::copy_n(right.begin(),frames,pcm[1].begin()+first);
            first += frames;
        }
    }
};

void retainedWorkerTempoScene(bool beyondRetained) {
    constexpr auto cut=std::int64_t{96'000}, stop=std::int64_t{128'000}, delay=std::int64_t{2048};
    constexpr auto firstWrap=std::int64_t{101'867}, secondWrap=std::int64_t{120'533};
    constexpr auto oldLap=std::int64_t{14'400}, cue=std::int64_t{12'800};
    constexpr auto inherited=2*quarter/5;
    const auto extentTick=beyondRetained ? 33*quarter/16 : 7*quarter/12;
    const auto oldFrames=beyondRetained ? 49'500 : 14'000;
    const auto newFrames=beyondRetained ? 66'000 : 18'667;
    const auto end=beyondRetained ? cut+delay+3*blockFrames : stop+delay+blockFrames;
    test::TempDirectory folder{"retained_r3_scene_90","song"};
    StoreError error{};
    const auto path=folder.path()/"song.adi";
    auto store=Store::createEmpty(path,error);
    require(static_cast<bool>(store),"create the saved retained R3 Scene");
    test::applySessionSchema(store->db());
    {
        auto& db=store->db();
        db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Retained Complex Scene',48000);"
                "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                "(1,'audio','Worker slots',0),(2,'audio','Dry calibration',1),(9,'master','Main',2);"
                "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(10,0,120,0),(20,1,90,1);"
                "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(2,10,0),(2,20,0);"
                "INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.launchQuantization','7');");
        addSlot(*store,101,10,.65f,3*quarter/5,toneOffset,false);
        addSlot(*store,102,20,-.78f,extentTick,legatoOffset,true);
        const auto putPcm=[&](int clip,std::span<const float> pcm) {
            const auto wav=folder.path()/(std::to_string(clip)+".wav");
            {
                audio::WavWriter writer(wav,rate,2,audio::WavFormat::Float32);
                writer.write(pcm.data(),static_cast<std::uint32_t>(pcm.size()/2));
                writer.close();
            }
            const auto hash=media::blake3File(wav);
            require(static_cast<bool>(hash),"hash the signed source after writing its real samples");
            SQLite::Statement update(db,"UPDATE media_files SET hash_blake3=? WHERE id=?");
            update.bind(1,hash.hex); update.bind(2,clip); update.exec();
        };
        for (const auto clip:{101,102}) {
            const auto count=static_cast<std::size_t>(clip==101 ? oldLap : oldFrames);
            const float direction=clip==101 ? 1.f : -1.f;
            std::vector<float> pcm(count*2);
            for (std::size_t frame=0;frame<count;++frame) {
                pcm[2*frame]=direction*(.25f+static_cast<float>((frame*29)%251)/4096.f);
                pcm[2*frame+1]=-direction*(.35f+static_cast<float>((frame*43)%257)/4096.f);
            }
            putPcm(clip,pcm);
        }
        constexpr std::uint32_t dryFrames=136'000;
        writeSource(*store,103,dryFrames,1,std::array<Pulse,0>{});
        std::vector<float> dry(static_cast<std::size_t>(dryFrames)*2);
        for (const auto sample:{cut-2,cut+2,stop-2,stop+2}) dry[static_cast<std::size_t>(2*sample+1)]=.125f;
        putPcm(103,dry);
        db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(103,2,'audio',0,46126080);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(103,103,136000);");
    }
    store.reset();
    store=Store::open(path,error);
    require(static_cast<bool>(store),"reopen the saved signed R3 Scene and dry calibration");
    require(store->db().execAndGet("SELECT count(*) FROM clip_launch WHERE clip_id IN (101,102) AND ram_mode=0").getInt()==2,
            "the two actual saved complex slots are RAM Off");

    const auto checkTarget=[&](const LaunchAudioProject& bank,double bpm,int frames,bool retained) -> const LaunchAudioClip& {
        const auto view=bank.view();
        const auto slot=std::ranges::find(view.slots,std::int64_t{102},&LaunchSlot::clip);
        const auto* clip=bank.clip(102);
        require(bank.bpm()==bpm && slot!=view.slots.end() && slot->legato && !slot->fade && !slot->startTick &&
                !slot->loopStartTick && slot->loopEndTick==extentTick && slot->endTick==extentTick &&
                clip && clip->pageReader() && !clip->followsTempo() && clip->latencySamples()==delay &&
                clip->rate()==rate && clip->stereoOutput() && clip->frames()==static_cast<std::uint64_t>(frames) &&
                clip->pageReader()->workerSourceRateMatches(102) &&
                clip->pageReader()->retainsRange(102,0,frames)==retained,
                "inspect the full physical page ownership and authored loop in an actual R3 bank");
        {
            const audio::CallbackScope callback;
            require(clip->pageReader()->reserveWorkerCue(102,0,1,false),"the first real target frame has a ready page");
            clip->pageReader()->releaseCue(102);
        }
        std::printf("retained R3 bank %.0f: %d frames, retained %d, legacy readiness %d\n",
                    bpm,frames,retained,clip->allWorkerPhasesPrimed());
        return *clip;
    };
    const auto project=readClipProject(*store,rows::readModel(*store),true);
    TempoMap clock;
    clock.events.push_back({0,120,0});
    const auto independentBank=[&](double bpm) {
        std::vector<std::string> problems;
        auto bank=prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,117,problems,
                                             kSessionResidentPcmBudget,bpm);
        require(bank && problems.empty(),"prepare independent fixed-clock stereo page references");
        return bank;
    };
    const auto oldReference=independentBank(120), selectedReference=independentBank(90);
    (void)checkTarget(*oldReference,120,oldFrames,true);
    const auto& newReference=checkTarget(*selectedReference,90,newFrames,!beyondRetained);
    require(!newReference.allWorkerPhasesPrimed(),"the retimed case is above the historical first-prime threshold");
    const auto copyPcm=[](const LaunchAudioClip& clip) {
        std::array<std::vector<float>,2> pcm;
        for (auto& channel:pcm) channel.resize(static_cast<std::size_t>(clip.frames()));
        auto& pages=*clip.pageReader();
        for (std::int64_t first=0;first<static_cast<std::int64_t>(clip.frames());) {
            const auto count=static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames,static_cast<std::int64_t>(clip.frames())-first));
            const audio::CallbackScope callback;
            require(pages.reserveWorkerCue(clip.clip(),first,count,false),"lease each independently rendered PCM range");
            require(pages.read(clip.clip(),first,count,false),"copy independent unwrapped worker PCM");
            for (std::size_t channel=0;channel<pcm.size();++channel)
                std::ranges::copy(pages.channel(static_cast<std::int32_t>(channel)),pcm[channel].begin()+first);
            pages.releaseCue(clip.clip());
            first+=count;
        }
        require(pages.underrunSamples()==0,"the independent page oracle has no misses");
        return pcm;
    };
    const auto oldPcm=copyPcm(*oldReference->clip(101));
    const auto newPcm=beyondRetained ? std::array<std::vector<float>,2>{} : copyPcm(newReference);
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{},SessionSpec{2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.graph().currentGraph()->latencySamples()==delay,"the actual saved Warp and dry graph declares 2048 frames");
    Playback play{session,{std::vector<float>(static_cast<std::size_t>(end)),std::vector<float>(static_cast<std::size_t>(end))}};
    const auto state=[&] {
        std::array<LaunchTrackStatus,2> rows;
        LaunchStatusHeader header;
        require(session.readLaunchStatus(rows,header) && rows.front().track==1,"read the actual Complex source status");
        return rows.front();
    };
    auto initial=session.transport();
    initial.play();
    require(session.clips()->primeAt(initial,std::chrono::seconds(5)),
            "prime the dry Arrangement at the first auto-start callback's actual position");
    require(launchScene(*store,session,10),"launch the saved outgoing Complex loop");
    play.through(cut-512);
    const auto old=state();
    const auto prior=TimedSceneOverlayTestAccess::rawBank(session,cut-1,true);
    const auto* before=session.graph().adoptedTransportState();
    require(prior && old.clip==101 && old.run,"hold the audible original saved worker on the real driver");
    (void)checkTarget(*prior,120,oldFrames,true);
    require(session.clips()->underrunSamples()==0 && prior->clip(101)->pageReader()->underrunSamples()==0,
            "the real outgoing PCM and dry calibration were ready from the first block");
    const auto allocationCount=allocations;
    const auto fileCalls=audio::callbackFileIo.load();
    const auto ready=session.prepareSceneLaunch(*store,20,4*quarter);
    std::printf("retained R3 90 preparation %d, beyond capacity %d, error %s\n",ready,beyondRetained,session.error().c_str());
    require(ready!=beyondRetained,"admit only the two complete retained Scene banks");
    if (beyondRetained) {
        require(session.error().find("complete bounded playback window")!=std::string::npos &&
                session.graph().currentTransportState()==before && session.graph().adoptedTransportState()==before,
                "a missing complete new window leaves the old graph published and adopted");
        play.through(end);
        require(state().run==old.run && play.performedAt<0 && play.enteredPhase<0 &&
                session.beginRender().bpmAtTick(4*quarter)==120 &&
                TimedSceneOverlayTestAccess::rawBank(session,cut,true)==prior,
                "no receipt or replacement source can follow the refused cut");
    } else {
        const auto now=TimedSceneOverlayTestAccess::rawBank(session,cut,false);
        require(now && now!=prior && TimedSceneOverlayTestAccess::rawBank(session,cut-1,false)==prior,
                "the exact published 90 bank follows the original immutable 120 bank");
        const auto& selected=checkTarget(*now,90,newFrames,true);
        require(selected.frameForTick(inherited,90)==cue,"the independent inherited tick addresses frame 12800");
        play.through(firstWrap-7);
        const auto started=state();
        require(play.performedAt==cut && play.performedBpm==90 && play.sceneReceipts==1 && play.enteredPhase==inherited &&
                play.enteredOldRun==old.run && play.enteredNewRun==started.run && started.run!=old.run &&
                started.clip==102 && !started.completedLoops,"the elected clock launches exactly once at its inherited source tick");
        play.through(firstWrap+31);
        require(state().run==started.run && state().completedLoops==1,"cross the actual first authored wrap at frame 101867");
        play.through(secondWrap+31);
        require(state().run==started.run && state().completedLoops==2,"cross the actual second authored wrap at frame 120533");
        OpRequest request;
        request.opType="session.stopTrack";
        request.payload={{"track",1},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(request).ok,"schedule the actual requested Stop on the selected Quarter grid");
        play.through(secondWrap+31+blockFrames);
        require(state().queued.action==LaunchQueuedAction::Stop && state().queued.tick==5*quarter,
                "the old saved loop is stopped by the explicit new-grid command");
        play.through(end);
        require(state().clip==0 && state().run==0 && play.rawStoppedAt==stop && play.sceneReceipts==1 &&
                selected.pageReader()->underrunSamples()==0,
                "the exact requested Stop retires the new run and produces no late launch or read miss");
    }
    const auto renderedDelay=session.graph().renderedLatency();
    const auto dryMisses=session.clips()->underrunSamples();
    const auto oldMisses=prior->clip(101)->pageReader()->underrunSamples();
    const auto allocationDelta=allocations-allocationCount;
    const auto fileDelta=audio::callbackFileIo.load()-fileCalls;
    std::printf("retained R3 physical audit: delay %d, dry/old misses %u/%u, callback allocations %u, file I/O %u\n",
                renderedDelay,dryMisses,oldMisses,allocationDelta,fileDelta);
    for (std::int64_t physical=0;physical<end;++physical) {
        const auto logical=physical-delay;
        for (std::size_t channel=0;channel<play.pcm.size();++channel) {
            auto expected=0.F;
            if (logical>=0) {
                if (beyondRetained || logical<cut) expected=oldPcm[channel][static_cast<std::size_t>(logical%oldLap)];
                else if (logical<firstWrap) expected=newPcm[channel][static_cast<std::size_t>(cue+logical-cut)];
                else if (logical<secondWrap) expected=newPcm[channel][static_cast<std::size_t>(logical-firstWrap)];
                else if (logical<stop) expected=newPcm[channel][static_cast<std::size_t>(logical-secondWrap)];
                if (channel==1 && (logical==cut-2 || logical==cut+2 || logical==stop-2 || logical==stop+2)) expected+=.125f;
            }
            const auto got=play.pcm[channel][static_cast<std::size_t>(physical)];
            if (got!=expected) {
                std::fprintf(stderr,"retained 90 signed PCM mismatch at %lld/%lld channel %zu: %.9g expected %.9g\n",
                             static_cast<long long>(physical),static_cast<long long>(logical),channel,got,expected);
                throw std::runtime_error("the physical stereo matches the independent unwrapped pages across each clock and boundary");
            }
        }
    }
    require(store->db().execAndGet("SELECT bpm FROM tempo_map WHERE pos_ticks=0").getDouble()==120,
            "the private performance leaves the authored project clock unchanged");
    require(renderedDelay==delay && dryMisses==0 && oldMisses==0 && allocationDelta==0 && fileDelta==0,
            "the real delayed graph uses no callback allocations, file I/O or empty source pages");
    std::printf("retained R3 90 %s: exact signed stereo at 2048 delay, receipt %zu, wrap %lld/%lld, Stop %lld\n",
                beyondRetained ? "beyond retained cap refused" : "selected",play.sceneReceipts,
                static_cast<long long>(firstWrap),static_cast<long long>(secondWrap),static_cast<long long>(play.rawStoppedAt));
}

enum class SceneCase { Restart, Legato };

void workerTempoScene(SceneCase variant) {
    const auto useLegato = variant != SceneCase::Restart;
    test::TempDirectory folder{"session_r3_worker","tempo scene"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path()/"r3_slot.adi",error);
    require(static_cast<bool>(store),"create worker R3 project");
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Worker R3 slots',48000);"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
            "(1,'audio','R3 slots',0),(2,'audio','Dry',1),(9,'master','Main',2);"
            "INSERT INTO scenes(id,ord) VALUES(10,0),(20,1);"
            "UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20;"
            "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(2,10,0),(2,20,0)");
    addSlot(*store,101,10,0.65f,useLegato ? 3 * quarter / 5 : quarter / 2,toneOffset,false);
    addSlot(*store,102,20,-0.78f,useLegato ? 7 * quarter / 12 : quarter / 2,
            useLegato ? legatoOffset : toneOffset,useLegato);
    constexpr std::uint32_t dryFrames = 130000;
    // Separate the dry landmarks from the R3 transients so the stereo
    // analysis of a left-only clip cannot move the dry peak measurement.
    const auto dryAfter = sceneFrame + (useLegato ? toneOffset : dryOffset);
    writeSource(*store,103,dryFrames,1,std::array{Pulse{dryOffset,0.5f},Pulse{dryAfter,0.5f}});
    SQLite::Statement dry(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(103,2,'audio',0,?)");
    dry.bind(1,8*quarter); dry.exec();
    SQLite::Statement audioDry(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(103,103,?)");
    audioDry.bind(1,dryFrames); audioDry.exec();

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{},SessionSpec{2,rate,blockFrames})) throw std::runtime_error(session.error());
    const auto delay = session.graph().currentGraph()->latencySamples();
    std::printf("Complex paged slot graph delay %d samples at %u Hz\n",delay,rate);
    require(delay == 2048,"a supported Complex slot declares the worker stretcher latency");
    constexpr std::int64_t finish = sceneFrame+12000;
    const auto frames = static_cast<std::size_t>(finish);
    Playback playback{session,{std::vector<float>(frames),std::vector<float>(frames)}};
    require(launchScene(*store,session,10),"launch initial persisted R3 scene");
    playback.through(blockFrames);
    const auto admitted = launchScene(*store,session,20);
    if (!admitted) throw std::runtime_error("launch persisted tempo scene: " + session.error());
    playback.through(finish);
    require(playback.performedAt == sceneFrame && playback.performedBpm == 140,
            "the new tempo performs on the exact saved scene boundary");
    const auto expectedPhase = useLegato ? legatoSource : 0;
    require(std::abs(playback.enteredPhase-expectedPhase) <= quarter/(rate/2)+1,
            "worker R3 enters at the driver-selected source phase");
    require(session.graph().currentGraph()->latencySamples() == delay,"slot delay stays stable through the tempo scene");

    const auto peak = [&](std::size_t channel,std::int64_t frame,bool negative) {
        const auto& signal = playback.pcm[channel];
        const auto begin = signal.begin()+frame-256, end = signal.begin()+frame+257;
        const auto best = negative ? std::min_element(begin,end) : std::max_element(begin,end);
        if (std::abs(*best) < 0.4f)
            std::fprintf(stderr,"channel %zu near frame %lld has peak %.6f FS\n",channel,
                         static_cast<long long>(frame),static_cast<double>(*best));
        require(std::abs(*best) >= 0.4f,"the R3 slot and dry landmarks remain audible");
        return static_cast<std::int64_t>(best-signal.begin())-frame;
    };
    const auto before = peak(0,toneOffset+delay,false);
    const auto stepOffset = useLegato ? legatoOffset-legatoSource*(rate/2)/quarter : toneOffset;
    const auto fasterToneOffset = (stepOffset * 120 + 70) / 140;
    const auto after = peak(0,sceneFrame+fasterToneOffset+delay,true);
    require(std::abs(before) <= 160 && std::abs(after) <= 160,"R3 slot landmarks follow both scene clocks");
    require(peak(1,dryOffset+delay,false) == 0 && peak(1,dryAfter+delay,false) == 0,
            "parallel dry audio aligns to the reported slot delay exactly once");
    require(db.execAndGet("SELECT bpm FROM tempo_map WHERE pos_ticks=0").getDouble() == 120,
            "performing the tempo scene leaves the authored clock intact");
    require(session.problems().empty() && session.clips()->underrunSamples() == 0 &&
            allocations == 0 && audio::callbackFileIo == 0,
            "the worker-backed scene has no source problems, callback allocation or file I/O");
    std::printf("Complex %s scene at %lld, inherited %lld ticks, 120 to 140 BPM peak errors %lld/%lld samples, "
                "dry error 0, callback allocations %u\n",useLegato ? "Legato" : "restart",
                static_cast<long long>(playback.performedAt),static_cast<long long>(playback.enteredPhase),
                static_cast<long long>(before),static_cast<long long>(after),allocations);
}
enum class ExternalCase { Active, Idle, StartsDuringPreparation };

void workerExternalTempo(ExternalCase variant) {
    const bool active = variant == ExternalCase::Active;
    const bool late = variant == ExternalCase::StartsDuringPreparation;
    test::TempDirectory folder{"session_r3_worker","external tempo"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path()/"r3_external.adi",error);
    require(static_cast<bool>(store),"create the external-tempo R3 project");
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'External Worker R3',48000);"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
            "(1,'audio','R3 slots',0),(9,'master','Main',1);"
            "INSERT INTO scenes(id,ord) VALUES(10,0);"
            "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
    addSlot(*store,101,10,0.65f,quarter/2,toneOffset,false);

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{},SessionSpec{2,rate,blockFrames})) throw std::runtime_error(session.error());
    const auto delay = session.graph().currentGraph()->latencySamples();
    require(delay == 2048,"the persisted Complex slot starts with worker PDC");
    constexpr std::int64_t finish = 40000;
    const auto frames = static_cast<std::size_t>(finish);
    Playback playback{session,{std::vector<float>(frames),std::vector<float>(frames)}};
    if (active) require(launchScene(*store,session,10),"launch the persisted R3 slot");
    else session.transport().play();
    playback.through(blockFrames);
    std::array<LaunchTrackStatus,2> tracks{};
    LaunchStatusHeader status;
    require(session.readLaunchStatus(tracks,status) && status.trackCount == 1 &&
        (active ? tracks[0].clip == 101 && tracks[0].run != 0 : tracks[0].clip == 0),
        "observe the driver-owned source before preparing the new clock");
    auto run = tracks[0].run;
    const bool accepted = session.setExternalTempoAt(*store,140,quarter/2,[&] {
        if (!late) return true;
        // Let the old driver start the slot after owner readiness has passed
        // and before publishing the external tempo candidate.
        require(launchScene(*store,session,10),"start the slot during preparation");
        playback.through(2 * blockFrames);
        require(session.readLaunchStatus(tracks,status) && tracks[0].clip == 101 && tracks[0].run != 0,
            "observe the newly started driver-owned R3 run");
        run = tracks[0].run;
        return true;
    });
    const auto diagnostic = session.error();
    playback.through(finish);
    if (active || late) {
        const auto later = 12000 + toneOffset + (late ? blockFrames : 0);
        const auto nearest = playback.pcm[0].begin()+later+delay;
        const auto peak = *std::max_element(nearest-256,nearest+257);
        std::printf("Active R3 external prepare %s, later peak %.6f, BPM %.0f\n",accepted ? "accepted" : "refused",
                    static_cast<double>(peak),session.beginRender().bpmAtTick(quarter/2));
        if (late) require(accepted,"the owner observed the idle old bank before the slot started");
        else require(!accepted && diagnostic.find("Session clips#101") != std::string::npos,
            "name the unsupported active R3 slot before publishing external tempo");
        require(session.readLaunchStatus(tracks,status) && tracks[0].run == run && peak > 0.4f &&
            session.beginRender().bpmAtTick(quarter/2) == 120 && session.beginRender().latencySamples() == delay,
            "keep the old run, clock and audible compensated loop until adoption is safe");
        if (late) {
            session.transport().play(false);
            require(session.beginRender().bpmAtTick(quarter/2) == 140,
                "adopt the held clock after stopping the protected R3 run");
        }
    } else {
        require(accepted && session.beginRender().bpmAtTick(quarter/2) == 140,
            "an idle fixed slot does not block the ordinary external tempo path");
    }
}
void preparedWarpToRawScene(bool loop) {
    constexpr auto oldElapsed = std::int64_t{6000};
    constexpr auto rawStart = std::int64_t{4800};
    constexpr auto rawCue = rawStart + oldElapsed;
    constexpr auto oldLaunch = sceneFrame - oldElapsed;
    constexpr auto loopBegin = 9600, loopEnd = 21600, loopLength = loopEnd - loopBegin;
    constexpr auto firstWrap = sceneFrame + loopEnd - rawCue;
    constexpr auto linkedStop = firstWrap + 2*loopLength;
    constexpr auto dryBefore = sceneFrame - 600, dryAfter = sceneFrame + 1200;
    constexpr auto finish = sceneFrame + 48000 + 4096;
    const auto render = [&](bool tempo,bool fade,bool pending = false) {
        test::TempDirectory folder{"r3_to_raw_scene",fade ? "fade" : "no-fade"};
        StoreError error{};
        auto store = Store::createEmpty(folder.path()/"song.adi",error);
        require(static_cast<bool>(store),"create worker-to-raw scene project");
        test::applySessionSchema(store->db());
        auto& db = store->db();
        db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Worker Warp to raw',48000);"
                "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                "(1,'audio','Warp and raw',0),(2,'audio','Dry',1),(9,'master','Main',2);"
                "INSERT INTO scenes(id,ord) VALUES(10,0),(20,1);"
                "INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(2,10,0),(2,20,0)");
        if (tempo) db.exec("UPDATE scenes SET tempo_bpm=140,tempo_enabled=1 WHERE id=20");
        addSlot(*store,101,10,.8f,2*quarter,oldElapsed+96,false);
        db.exec("UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL WHERE id=101;"
                "UPDATE clip_launch SET launch_quant=1 WHERE clip_id=101");
        if (fade) db.exec("UPDATE clip_launch SET clip_fade=1 WHERE clip_id=101");

        writeSource(*store,102,60000,0,std::array{Pulse{rawCue,-.6f},Pulse{rawCue+12000,-.7f}});
        db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,loop_enabled)"
                "VALUES(102,1,'audio',1,0,1000000000,0);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled) VALUES(102,102,60000,0);"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns)"
                "VALUES(102,100000000,1100000000);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,20,102);"
                "INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade) VALUES(102,1,0,0);");
        if (loop) {
            db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=2306304,loop_len_ticks=2882880 WHERE id=102;"
                    "UPDATE clip_playback_details SET loop_begin_ns=200000000,loop_end_ns=450000000 WHERE clip_id=102;"
                    "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=3,follow_a=1 WHERE clip_id=102;");
        }

        constexpr auto dryFrames = 150000;
        writeSource(*store,103,dryFrames,1,std::array{Pulse{dryBefore,.5f},Pulse{dryAfter,.5f}});
        db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,loop_enabled)"
                "VALUES(103,2,'audio',1,0,3000000000,0);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled) VALUES(103,103,150000,0);");

        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{},SessionSpec{2,rate,blockFrames})) throw std::runtime_error(session.error());
        const auto delay = session.graph().currentGraph()->latencySamples();
        require(delay == 2048,"the outgoing Complex worker declares 2048 frames");
        session.transport().play();
        Playback playback{session,{std::vector<float>(finish),std::vector<float>(finish)}};
        playback.through(oldLaunch);
        OpRequest start;
        start.opType="session.launchClip";
        start.payload={{"track",1},{"scene",10},{"clip",101},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(start).ok,"launch the persisted outgoing worker Warp");
        playback.through(sceneFrame-3*blockFrames);
        if (pending) {
            require(session.refresh(*store),"publish a fresh replacement for the outgoing prepared reader");
            require(session.graph().currentTransportState() != session.graph().adoptedTransportState(),
                    "the replacement reader is not adopted");
        }
        const auto* before = session.graph().currentTransportState();
        require(launchScene(*store,session,20),"queue the raw Legato scene");
        if (pending) {
            require(session.error().find("prepared Warp scene waits for the adopted outgoing bank") != std::string::npos &&
                    session.graph().currentTransportState() == before,"the scene refuses a fresh prepared replacement bank");
            return playback.pcm;
        }
        playback.through(sceneFrame+1);
        LaunchStatusHeader status{};
        std::array<LaunchTrackStatus,2> rows{};
        require(session.readLaunchStatus(rows,status),"read the driver-selected run");
        const auto incoming = rows[0];
        bool exactLoop = true;
        if (loop) {
            playback.through(firstWrap);
            require(session.readLaunchStatus(rows,status),"read the partial lap up to its boundary");
            exactLoop &= rows[0].run == incoming.run && rows[0].completedLoops == 0;
            playback.through(firstWrap+1);
            require(session.readLaunchStatus(rows,status),"read the first physical wrap");
            exactLoop &= rows[0].run == incoming.run && rows[0].completedLoops == 1;
            playback.through(firstWrap+loopLength+1);
            require(session.readLaunchStatus(rows,status),"read the second physical wrap");
            exactLoop &= rows[0].run == incoming.run && rows[0].completedLoops == 2;
        }
        playback.through(finish);
        const auto& left=playback.pcm[0];
        const auto& right=playback.pcm[1];
        const auto heardHead=static_cast<std::size_t>(sceneFrame+delay);
        if (loop) {
            audio::WavReader original(folder.path() / "102.wav");
            std::vector<float> raw(static_cast<std::size_t>(2*loopEnd));
            require(original.read(raw.data(),loopEnd) == loopEnd,"read saved stereo loop PCM");
            auto source = rawCue;
            const auto fadeEnd = heardHead + static_cast<std::size_t>(fade ? launchFadeFrames(rate) : 0);
            const auto delayedStop = static_cast<std::size_t>(linkedStop+delay);
            for (auto frame=heardHead; frame<delayedStop; ++frame) {
                if (frame >= fadeEnd)
                    exactLoop &= left[frame] == raw[static_cast<std::size_t>(2*source)];
                if (++source == loopEnd) source = loopBegin;
            }
            exactLoop &= playback.rawStoppedAt == linkedStop &&
                std::all_of(left.begin()+linkedStop+delay,left.end(),[](float sample) { return sample == 0; });
            std::printf("Prepared Warp to raw loop: first wrap %lld, linked Stop %lld/%lld, exact PCM %d\n",
                static_cast<long long>(firstWrap),static_cast<long long>(playback.rawStoppedAt),
                static_cast<long long>(linkedStop),exactLoop);
        }
        const auto rightPeak = [&](std::int64_t at) {
            const auto peak=std::max_element(right.begin()+at-96,right.begin()+at+97);
            const auto position=static_cast<std::int64_t>(peak-right.begin());
            if (std::abs(*peak - .5f) > 1e-4f || position != at)
                std::printf("    dry expected %lld, peak %lld at %.8f, exact sample %.8f\n",
                    static_cast<long long>(at),static_cast<long long>(position),static_cast<double>(*peak),
                    static_cast<double>(right[static_cast<std::size_t>(at)]));
            return std::abs(*peak - .5f) <= 1e-4f && position == at;
        };
        std::printf("R3 to raw tempo=%d fade=%d: scene %lld/%g, phase %lld, graph delay %d, dry aligned %d/%d, raw head %.6f\n",
            tempo,fade,static_cast<long long>(playback.performedAt),playback.performedBpm,
            static_cast<long long>(playback.enteredPhase),session.graph().currentGraph()->latencySamples(),
            rightPeak(dryBefore+delay),rightPeak(dryAfter+delay),static_cast<double>(left[heardHead]));
        if (!session.error().empty()) std::printf("  %s\n",session.error().c_str());
        for (const auto& problem : session.problems()) std::printf("  %s\n",problem.c_str());
        std::printf("    active %lld, raw later %.8f, allocations %u, I/O %u\n",
            static_cast<long long>(rows[0].clip),static_cast<double>(left[heardHead+12000]),
            allocations,audio::callbackFileIo.load());
        require(playback.performedAt == sceneFrame && (tempo ? playback.performedBpm == 140 :
                    session.beginRender().bpmAtTick(4*quarter) == 120) &&
                playback.enteredPhase == rawCue*quarter/(rate/2) && incoming.clip == 102 &&
                session.graph().currentGraph()->latencySamples() == delay &&
                rightPeak(dryBefore+delay) && rightPeak(dryAfter+delay) &&
                (loop ? exactLoop : left[heardHead+12000] == -.7f) &&
                session.problems().empty() && audio::callbackFileIo == 0 && allocations == 0,
                "the worker exits at the scene and its raw replacement remains PDC aligned");
        if (!fade) require(left[heardHead] == -.6f,"the raw attack follows one physical graph delay");
        return playback.pcm;
    };

    const auto steadyFade=render(false,true);
    const auto tempoFade=render(true,true);
    const auto steadyDry=render(false,false);
    const auto tempoDry=render(true,false);
    require(steadyFade == tempoFade && steadyDry == tempoDry,
            "the outgoing old bank and its bounded fade match the unchanged clock exactly");
    constexpr auto delay = 2048;
    const auto from = sceneFrame+delay;
    const auto to = from+launchFadeFrames(rate);
    float greatest = 0;
    auto leaked = false;
    for (auto frame = sceneFrame; frame < finish; ++frame) {
        const auto delta = std::abs(tempoFade[0][static_cast<std::size_t>(frame)]-tempoDry[0][static_cast<std::size_t>(frame)]);
        if (frame < from || frame >= to) leaked |= delta != 0;
        else greatest=std::max(greatest,delta);
    }
    std::printf("Old prepared R3 fade: largest residual %.6f only in physical frames [%lld,%lld)\n",
        static_cast<double>(greatest),static_cast<long long>(from),static_cast<long long>(to));
    require(greatest > .05f && !leaked,"only the finite old before-bank fade follows the logical cut");
    (void)render(true,true,true);
}

enum class WorkerCueCase {
    Warm, ColdCue, WarmWrap, ColdWrap, ColdDistantHead, RepeatWrap,
    ColdRepeatStart, ColdLaterStart, ReleasedBeforeCut, ImmediateDeferred, ImmediateDeferredStop,
    ShortTwoWraps, ColdShortTwoWraps, ShortThreeWraps, ShortFourWraps, RoundedShortFourWraps,
    RapidRepeat, ColdRapidRepeat, StopRapidRepeat, ShortInheritedRepeat,
    ShortFiveWraps, ShortSixWraps, ColdShortSixWraps, RoundedShortSixWraps,
};

void workerLegato(WorkerCueCase testCase, bool immediate = false, int rapidResets = 2) {
    const auto coldRapid = testCase == WorkerCueCase::ColdRapidRepeat;
    const auto stopRapid = testCase == WorkerCueCase::StopRapidRepeat;
    const auto shortInherited = testCase == WorkerCueCase::ShortInheritedRepeat;
    const auto rapid = testCase == WorkerCueCase::RapidRepeat || coldRapid || stopRapid || shortInherited;
    const auto manyWraps = testCase == WorkerCueCase::ShortFiveWraps ||
        testCase == WorkerCueCase::ShortSixWraps || testCase == WorkerCueCase::ColdShortSixWraps ||
        testCase == WorkerCueCase::RoundedShortSixWraps;
    const auto beatsPerMinute = rapid ? 80 * (rapidResets + 1) : manyWraps ? 125 : 120;
    const auto bpm = static_cast<double>(beatsPerMinute);
    const auto framesPerQuarter = 60 * rate / static_cast<std::uint32_t>(beatsPerMinute);
    const auto deferred = testCase == WorkerCueCase::ImmediateDeferred || testCase == WorkerCueCase::ImmediateDeferredStop;
    const auto stopAtRestart = testCase == WorkerCueCase::ImmediateDeferredStop;
    const auto coldShortWrap = testCase == WorkerCueCase::ColdShortTwoWraps || testCase == WorkerCueCase::ColdShortSixWraps;
    const auto roundedWrap = testCase == WorkerCueCase::RoundedShortFourWraps || testCase == WorkerCueCase::RoundedShortSixWraps;
    const auto shortWraps = manyWraps ? (testCase == WorkerCueCase::ShortFiveWraps ? 5 : 6)
        : testCase == WorkerCueCase::ShortTwoWraps || coldShortWrap ? 2
        : testCase == WorkerCueCase::ShortThreeWraps ? 3
        : testCase == WorkerCueCase::ShortFourWraps || roundedWrap ? 4 : 0;
    const auto shortWrap = shortWraps != 0;
    constexpr int longestShortLap = 105;
    const auto shortLap = manyWraps ? (shortWraps == 5 ? 40 : 36)
        : shortWraps == 4 ? 48 : shortWraps == 3 ? 70 : longestShortLap;
    const auto coldStart = testCase == WorkerCueCase::ColdRepeatStart || testCase == WorkerCueCase::ColdLaterStart ||
        testCase == WorkerCueCase::ReleasedBeforeCut || coldRapid;
    const auto repeat = testCase == WorkerCueCase::RepeatWrap || coldStart || deferred || rapid;
    const auto restarted = testCase == WorkerCueCase::RepeatWrap;
    const auto laterRestart = testCase == WorkerCueCase::ColdLaterStart;
    const auto heldImmediate = immediate && repeat;
    const auto loop = testCase == WorkerCueCase::WarmWrap || testCase == WorkerCueCase::ColdWrap ||
        testCase == WorkerCueCase::ColdDistantHead || restarted || deferred || shortWrap;
    const auto coldHead = testCase == WorkerCueCase::ColdWrap || testCase == WorkerCueCase::ColdDistantHead;
    const auto refused = testCase == WorkerCueCase::ColdCue || testCase == WorkerCueCase::ColdWrap ||
        testCase == WorkerCueCase::ColdRepeatStart || coldShortWrap || roundedWrap || coldRapid;
    const auto immediateWrap = loop && testCase != WorkerCueCase::ColdDistantHead && !deferred;
    const auto due = manyWraps ? 6 * static_cast<int>(framesPerQuarter) : 144000;
    constexpr int maxFrames = 4096;
    const auto repeatPeriod = static_cast<int>(framesPerQuarter) / 8;
    const auto onset = due + 140;
    constexpr auto page = 8192, nearTail = 37, prefix = 17;
    const auto firstWrap = manyWraps ? (shortWraps == 5 ? 44 : coldShortWrap ? 24 : 40)
        : shortWraps == 4 ? 49 : nearTail;
    const auto blockSize = repeat ? maxFrames : blockFrames;
    const auto firstSlice = (laterRestart || heldImmediate ? blockFrames : blockSize) - prefix;
    // The cold immediate one-shot still reaches End 37 frames after the cue.
    // Its older outgoing run puts the inherited cue beyond the pager's
    // eight-page retention cap, so the real saved Start can be evicted.
    const auto longImmediateCold = heldImmediate && coldStart;
    const auto initialAge = heldImmediate ? repeatPeriod + (longImmediateCold ? 8*page : 0) : due;
    const auto restartDelay = deferred ? 750 : heldImmediate ? nearTail : repeatPeriod;
    const auto wrapsBeforeRestart = immediateWrap && !heldImmediate && !shortWrap;
    const auto savedStart = repeat ? 8*page-1 : manyWraps ? (coldShortWrap ? 147460 : 147400) - due
        : coldShortWrap ? 3500 : shortWrap ? 3400 : 3455;
    const auto cue = savedStart + initialAge;
    // Keep Loop Begin on the cue's page in the deferred case. A look-ahead
    // for the ordinary wrap must not accidentally warm saved Start.
    const auto loopHead = shortWrap ? cue+firstWrap-shortLap : deferred ? savedStart+500
        : heldImmediate ? savedStart-1000 : repeat ? 4*page-1 : page-1;
    const auto nextAt = due+restartDelay;
    const auto releaseWrap = nextAt+initialAge+(deferred ? restartDelay : nearTail);
    const auto extent = 240000 * quarter / framesPerQuarter;
    const auto stopGrid = due+(rapidResets+1)*repeatPeriod;
    require(!rapid || (rapidResets*repeatPeriod < firstSlice && stopGrid >= due+firstSlice),
            "the following saved-grid reset lies outside the shortened due callback");
    constexpr std::uint64_t incarnation = 111;
    test::TempDirectory folder{"scheduled_r3_legato",refused ? "cold" : "warm"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"create the scheduled worker Legato project");
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Scheduled worker Legato',48000);"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Slots',0),(9,'master','Main',1);"
            "INSERT INTO scenes(id,ord) VALUES(10,0),(20,1)");
    if (beatsPerMinute != 120) {
        SQLite::Statement tempo(db,"UPDATE tempo_map SET bpm=?");
        tempo.bind(1,bpm);
        tempo.exec();
    }
    addSlot(*store,101,10,.55f,extent,initialAge+140,false,{},framesPerQuarter);
    const std::array restartAttack{Pulse{savedStart+120,-.65f},Pulse{loopHead+300,.7f},
                                   Pulse{savedStart+repeatPeriod+120,.7f}};
    addSlot(*store,102,20,-.8f,extent,cue+(immediateWrap ? 20 : 40),true,
            repeat ? std::span<const Pulse>{restartAttack} : std::span<const Pulse>{},framesPerQuarter);
    db.exec("UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL;"
            "UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=101;"
            "UPDATE clip_launch SET ram_mode=1,launch_quant=1 WHERE clip_id=101;"
            "UPDATE clip_launch SET launch_quant=8 WHERE clip_id=102");
    if (repeat) db.exec("UPDATE clip_launch SET launch_mode=3,launch_quant=14 WHERE clip_id=102");
    if (immediate) db.exec("UPDATE clip_launch SET launch_quant=1 WHERE clip_id=102");
    const auto frameToTick = [framesPerQuarter](int frame) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(frame)*quarter/framesPerQuarter));
    };
    const auto startTick = frameToTick(savedStart);
    const auto phase = startTick+frameToTick(initialAge);
    // A fractional saved Begin and End leave both rounded reader frames
    // alone and move only the final projected wrap one frame later.
    const auto headTick = frameToTick(loopHead) - (roundedWrap ? (manyWraps ? 23 : 25) : 0);
    const auto endTick = phase + frameToTick(deferred ? restartDelay : immediateWrap ? firstWrap : 10000) +
        (roundedWrap ? (manyWraps ? 4 : 14) : 0);
    {
        SQLite::Statement trim(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=length_ticks-? WHERE id=102");
        trim.bind(1,startTick);
        trim.bind(2,startTick);
        trim.exec();
    }
    if (loop) {
        SQLite::Statement savedLoop(db,"UPDATE clips SET loop_enabled=1,loop_start_ticks=?,loop_len_ticks=? WHERE id=102");
        savedLoop.bind(1,headTick);
        savedLoop.bind(2,endTick-headTick);
        savedLoop.exec();
    } else if (heldImmediate) {
        SQLite::Statement savedEnd(db,"UPDATE clips SET length_ticks=? WHERE id=102");
        savedEnd.bind(1,frameToTick(initialAge+nearTail));
        savedEnd.exec();
    }
    store.reset();
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the saved long worker slot");
    struct Gate {
        std::int64_t heldPage, cueMarkerPage, evictWith;
        std::atomic<bool> armed{false}, blocked{false}, resume{false};
        std::atomic<bool> cueReady{false}, evicted{false}, headReady{false}, evicting{false};
    } gate{heldImmediate ? 7 : coldShortWrap ? 17 : coldStart ? 8 : shortInherited ? 26 : rapid ? 27 : coldHead ? 0 : 18,
           heldImmediate ? 1 : repeat ? 27 : 19, coldShortWrap ? 8 : heldImmediate ? 0 : -1};
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&gate,
        .afterService=[](void* opaque) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            if (state.evicting.exchange(false,std::memory_order_acq_rel))
                state.evicted.store(true,std::memory_order_release);
        },
        .beforePageClaim=[](void* opaque,std::int64_t,std::int64_t number) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            if (number == state.heldPage && state.armed.load(std::memory_order_acquire)) {
                state.blocked.store(true,std::memory_order_release);
                while (!state.resume.load(std::memory_order_acquire)) std::this_thread::yield();
            }
            if (number == state.cueMarkerPage) state.cueReady.store(true,std::memory_order_release);
            if (number == 1 && state.blocked.load(std::memory_order_acquire))
                state.headReady.store(true,std::memory_order_release);
        },
        .afterPageClaimAttempt=[](void* opaque,std::int64_t previous,std::int64_t number,bool claimed) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            if (claimed && previous == state.heldPage && (number == state.evictWith || number >= 17))
                state.evicting.store(true,std::memory_order_release);
        }};
    const auto project = readClipProject(*store,rows::readModel(*store),true);
    TempoMap clock;
    clock.events.push_back({0,bpm,0});
    if (rapid) {
        const auto entry = frameToTick(due);
        require(entry % (quarter/8) == 0 && extent * framesPerQuarter == 240000 * quarter,
                "the quantized entry and saved 1:1 R3 markers use the same frame clock");
        for (int reset = 0; reset <= rapidResets+1; ++reset) {
            const auto tick = entry+reset*(quarter/8);
            require(std::llround(clock.ticksToSeconds(tick)*rate) == due+reset*repeatPeriod,
                    "each authored reset has its independently specified frame at this tempo");
        }
    }
    std::vector<std::string> problems;
    const auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockSize,incarnation,problems);
    const auto* target = bank ? bank->clip(102) : nullptr;
    require(target && target->pageReader() && target->latencySamples() == 2048 &&
            !target->allWorkerPhasesPrimed() && problems.empty(),"prepare the long aligned worker bank");
    if (shortWrap) {
        require(target->frameForTick(headTick,bpm) == loopHead &&
                target->frameForTick(endTick,bpm) == cue+firstWrap,
                "the reader's rounded short-loop endpoints are exact");
        for (int lap = 0; lap <= shortWraps; ++lap) {
            const auto tick = frameToTick(due)+endTick-phase+lap*(endTick-headTick);
            const auto offset = std::llround(clock.ticksToSeconds(tick)*rate)-due;
            if (lap == shortWraps) {
                require(offset >= firstSlice,"the following wrap lies outside the shortened due slice");
            } else {
                const auto expectedWrap = firstWrap+lap*shortLap+(roundedWrap && lap == shortWraps-1 ? 1 : 0);
                require(offset == expectedWrap && offset < firstSlice,"each authored wrap has the expected sample offset");
            }
        }
    }
    auto& pages = *target->pageReader();
    if (longImmediateCold)
        require(target->frames() == static_cast<std::uint64_t>(cue+nearTail) &&
                !pages.retainsRange(102,savedStart,cue+nearTail),
                "the cold immediate one-shot keeps its exact End and an evictable saved Start");
    struct ResumeOnExit {
        Gate& gate;
        ~ResumeOnExit() { gate.resume.store(true,std::memory_order_release); }
    } resume{gate};
    pages.setRequestSnapshotProbeForTest(&probe);
    auto runtime = std::make_shared<LaunchAudioRuntime>(bank,std::vector<std::int64_t>{1},blockSize);
    LaunchAudioDriver driver(1);
    Transport transport;
    ClipPlayback track(project,transport,rate,2,blockSize);
    track.attachLaunchAudio(1,runtime);
    auto* source = track.sourcesFor(1).front();
    const auto delay = source->latencySamples();
    require(delay == 2048,"the actual track source declares worker latency");
    transport.play();
    const auto heardAttack = static_cast<std::size_t>(onset+delay);
    const auto finish = rapid ? stopGrid+repeatPeriod+delay+blockFrames
        : heldImmediate ? releaseWrap+delay+512
        : repeat ? due+2*repeatPeriod+delay+blockFrames : onset+delay+blockFrames;
    std::vector<float> pcm(static_cast<std::size_t>(finish));
    struct Events { std::array<LaunchTransition,7> edges{}; std::size_t count = 0; } events;
    const auto through = [&](std::int64_t end) {
        while (transport.position() < end) {
            LaunchBlock block;
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockSize,end-transport.position()));
            if (stopRapid) block.global = LaunchQuantization::ThirtySecond;
            else if (stopAtRestart) block.global = LaunchQuantization::None;
            block.clock = &clock;
            block.tickAtSample = [](const void* raw,std::int64_t frame) noexcept {
                return static_cast<const TempoMap*>(raw)->secondsToTicks(static_cast<double>(frame)/rate);
            };
            block.sampleAtTick = [](const void* raw,std::int64_t tick) noexcept -> std::int64_t {
                return std::llround(static_cast<const TempoMap*>(raw)->ticksToSeconds(tick)*rate);
            };
            std::array<float,maxFrames> right{};
            float* channels[]{pcm.data()+transport.position(),right.data()};
            NodeIo io;
            io.out = channels;
            io.channels = 2;
            io.frames = block.frames;
            io.sampleRate = rate;
            {
                audio::CallbackScope callback;
                runtime->begin(driver,block,transport,transport.position(),&events,
                    [](void* opaque,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& report = *static_cast<Events*>(opaque);
                        const auto index = report.count++;
                        if (index < report.edges.size()) report.edges[index] = edge;
                    },nullptr,nullptr,nullptr,manyWraps ? static_cast<std::uint32_t>(beatsPerMinute) : 0);
                source->process(io);
                runtime->finish();
            }
            transport.advance(block.frames);
        }
    };
    const auto waitUntil = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
            if (ready()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    const auto waitFor = [&](const std::atomic<bool>& reached) {
        return waitUntil([&]{ return reached.load(std::memory_order_acquire); });
    };
    const auto readReady = [&](LaunchPagedAudio& reader,int frame,std::span<float> destination) {
        {
            const audio::CallbackScope callback;
            reader.prefetch(102,frame);
        }
        const auto count = static_cast<std::int32_t>(destination.size());
        return waitUntil([&] {
            const audio::CallbackScope callback;
            if (!reader.reserveWorkerCue(102,frame,count,false)) return false;
            const auto ready = reader.read(102,frame,count,false);
            if (ready) std::ranges::copy(reader.channel(0),destination.begin());
            reader.releaseCue(102);
            return ready;
        });
    };
    const auto readyFor = [&](int frame,int count) {
        const audio::CallbackScope callback;
        if (!pages.reserveWorkerCue(102,frame,count,false)) return false;
        pages.releaseCue(102);
        return true;
    };
    if (coldHead || coldStart || deferred) {
        // A disjoint idle read evicts Start or Loop Begin while warming the cue.
        {
            const audio::CallbackScope callback;
            (void)pages.read(102,heldImmediate ? 0 : cue,1,false);
        }
        require(waitFor(gate.cueReady) && waitFor(gate.evicted),
                "prepare the cue while evicting its disjoint alternate phase");
    }
    if (coldShortWrap) {
        bool leasedStart = false;
        {
            const audio::CallbackScope callback;
            // Hold the three already warm opening pages so the disjoint
            // read replaces the old Loop Begin through the normal worker.
            const auto openingPage = (savedStart / page) * page;
            leasedStart = pages.reserveWorkerCue(102,openingPage+page-1,blockFrames,false,openingPage+2*page,true);
            if (leasedStart) (void)pages.read(102,8*page,1,false);
        }
        require(leasedStart && waitFor(gate.evicted),"evict the primed Loop Begin with an ordinary worker read");
        {
            const audio::CallbackScope callback;
            pages.releaseCue(102);
        }
    }
    if (deferred || coldShortWrap || longImmediateCold) {
        // Warm the inherited phase without pulling in the disjoint boundary page.
        {
            const audio::CallbackScope callback;
            (void)pages.read(102,cue,1,false);
        }
        const auto coldPhase = coldShortWrap ? loopHead : savedStart;
        const auto coldFrames = coldShortWrap ? shortLap : blockFrames;
        require(waitUntil([&] { return readyFor(cue,firstSlice); }) && !readyFor(coldPhase,coldFrames),
                "only the inherited phase is ready before the gesture");
    }
    const auto underrunsBefore = pages.underrunSamples();
    if (coldHead || coldStart || deferred || shortWrap || rapid || (!immediate && refused))
        gate.armed.store(true,std::memory_order_release);
    through(due-initialAge);
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,incarnation}}),"start the saved dry slot");
    const auto pressAt = immediate ? due : due - (rapid ? repeatPeriod / 2 : repeat ? 2000 : 12000);
    through(pressAt);
    std::array<LaunchTrackStatus,1> rows{};
    LaunchStatusHeader status{};
    require(driver.readStatus(rows,status) && rows[0].clip == 101,"read the outgoing run");
    const auto run = rows[0].run;
    if (immediate && coldStart) {
        {
            const audio::CallbackScope callback;
            pages.prefetch(102,cue);
        }
        require(waitFor(gate.blocked) && readyFor(cue,nearTail) && !readyFor(savedStart,1),
                "the real first cue is warm while the first saved Start page is held cold");
    } else if (immediate && !refused && !deferred) {
        std::array<float,blockFrames> prepared{};
        require(readReady(pages,heldImmediate ? savedStart : cue,prepared),"prepare the exact immediate cue before pressing");
    }
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,20,102,incarnation}}),"post the worker Legato cue");
    if (!immediate) {
        through(pressAt+blockFrames);
        require(driver.readStatus(rows,status) && rows[0].queued.legatoSourceTick == phase &&
                !rows[0].queued.legatoSourceFrame && target->frameForTick(phase,bpm) == cue,
                "forecast the same exact aligned PCM cue across the page boundary");
        require(waitFor(coldHead || coldStart || refused || shortWrap || rapid ? gate.blocked : gate.cueReady),
                "the forecast requested the cue or its disjoint alternate phase");
    }
    if (shortWrap)
        require(readyFor(cue,firstWrap) && (coldShortWrap ? !readyFor(loopHead,shortLap)
                    : readyFor(loopHead,shortLap) && !readyFor(cue,firstSlice)),
                "the gated worker holds the intended page while the inherited prefix remains ready");
    if (shortInherited) {
        require(readyFor(cue,repeatPeriod) && readyFor(savedStart,repeatPeriod) && !readyFor(cue,firstSlice),
                "the inherited prefix and saved Start are ready while the unused linear page is cold");
    } else if (rapid) {
        require(readyFor(cue,firstSlice) && readyFor(savedStart,firstSlice) != coldRapid,
                "the inherited window is ready and the held worker cannot alter the saved Start window");
    }
    std::vector<float> expected(static_cast<std::size_t>(firstSlice));
    std::array<float,blockFrames> expectedLater{};
    std::array<float,512> expectedAfterRelease{};
    if (!refused) {
        const auto readReference = [&](int frame,std::span<float> destination) {
            const audio::CallbackScope callback;
            if (!pages.read(102,frame,static_cast<std::int32_t>(destination.size()),false)) return false;
            std::ranges::copy(pages.channel(0),destination.begin());
            return true;
        };
        std::span<float> oracle{expected};
        if (repeat || immediate || shortWrap) {
            const auto reference = prepareStoredLaunchProject(*project,clock,rate,2,blockSize,incarnation,problems);
            const auto* referenceClip = reference ? reference->clip(102) : nullptr;
            require(referenceClip && referenceClip->pageReader(),"prepare the separate aligned PCM reference");
            auto& reader = *referenceClip->pageReader();
            if (rapid) {
                const auto oneLap = static_cast<std::size_t>(repeatPeriod);
                const auto saved = oracle.subspan(oneLap,oneLap);
                require(readReady(reader,savedStart,saved) && *std::min_element(saved.begin(),saved.end()) < -.5f,
                        "measure the exact page-crossing saved Start away from the gated worker");
                auto remaining = oracle.subspan(2*oneLap);
                while (!remaining.empty()) {
                    const auto count = std::min(remaining.size(),saved.size());
                    std::ranges::copy(saved.first(count),remaining.begin());
                    remaining = remaining.subspan(count);
                }
                oracle = oracle.first(oneLap);
            }
            if (shortWrap) {
                std::array<float,longestShortLap> lapBuffer{};
                const auto lap = std::span{lapBuffer}.first(static_cast<std::size_t>(shortLap));
                require(readReady(reader,loopHead,lap),"read each saved short-loop lap from the independent bank");
                auto remaining = oracle.subspan(static_cast<std::size_t>(firstWrap));
                while (!remaining.empty()) {
                    const auto take = std::min(remaining.size(),lap.size());
                    std::ranges::copy(lap.first(take),remaining.begin());
                    remaining = remaining.subspan(take);
                }
                oracle = oracle.first(static_cast<std::size_t>(firstWrap));
            }
            if (laterRestart || deferred)
                require(readReady(reader,savedStart,expectedLater),"read the separate later saved Start");
            if (restarted) {
                auto restart = oracle.subspan(static_cast<std::size_t>(restartDelay));
                require(readReady(reader,savedStart,restart) && *std::min_element(restart.begin(),restart.end()) < -.5f,
                        "the saved page-crossing Start is audibly distinct");
                oracle = oracle.first(static_cast<std::size_t>(restartDelay));
            }
            if (heldImmediate) require(readReady(reader,loopHead,expectedAfterRelease),"read the ordinary loop head after Release");
            if (wrapsBeforeRestart) {
                auto head = oracle.subspan(nearTail);
                require(readReady(reader,loopHead,head) && *std::max_element(head.begin(),head.end()) > .5f,
                        "the disjoint loop head supplies the rest of the first lap");
                oracle = oracle.first(nearTail);
            }
            require(readReady(reader,cue,oracle),"read the independently prepared worker cue");
        } else {
            if (immediateWrap) {
                require(readReference(loopHead,oracle.subspan(nearTail)),"read the ready wrap head");
                oracle = oracle.first(nearTail);
            }
            require(readReference(cue,oracle),"read the ready worker cue");
        }
        require(*std::min_element(oracle.begin(),oracle.end()) < -.5f,"the inherited cue has audible worker PCM");
    }
    const auto release = [&] {
        require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotRelease,1,20,102,incarnation}}),
                "release the held Repeat");
    };
    if (!immediate) through(due-prefix);
    if (testCase == WorkerCueCase::ReleasedBeforeCut) release();
    through(due+firstSlice);
    require(driver.readStatus(rows,status),"read the post-grid state");
    const auto loopsAtDue = rows[0].completedLoops;
    const auto rapidEdges = 2 + static_cast<std::size_t>(rapidResets);
    if (rapid) {
        if (coldRapid) {
            require(events.count == 1 && rows[0].clip == 101 && rows[0].run == run,
                    "the cold saved Start refuses the entire held Repeat before its first reset");
        } else {
            require(events.count == rapidEdges && rows[0].clip == 102 && events.edges[1].sample == due &&
                    events.edges[1].sourceTick == phase,
                    "every expected same-callback reset is rendered while the worker is held");
            for (int reset = 1; reset <= rapidResets; ++reset) {
                const auto& edge = events.edges[static_cast<std::size_t>(reset+1)];
                require(edge.sample == due+reset*repeatPeriod && edge.newClip == 102 && edge.sourceTick == startTick,
                        "each reset enters the same saved Start on its authored grid");
            }
        }
    }
    if (roundedWrap)
        require(events.count == 1 && rows[0].clip == 101 && rows[0].run == run,
                "the one-frame wrap mismatch keeps the outgoing run at the cut");
    if (deferred) {
        require(events.count == 2 && rows[0].clip == 102 && waitFor(gate.blocked) &&
                !readyFor(savedStart,blockFrames),
                "the admitted immediate cue independently requests its still-cold Start for a later callback");
    }
    gate.resume.store(true,std::memory_order_release);
    if ((immediate && refused) || testCase == WorkerCueCase::ColdRepeatStart || coldRapid) {
        std::array<float,blockFrames> recovered{};
        require(readReady(pages,coldStart ? savedStart : cue,recovered),"the missing phase becomes ready after refusal");
    } else if (coldShortWrap) {
        require(waitUntil([&] { return readyFor(loopHead,shortLap); }),
                "the refused loop head can warm without replaying the launch");
    } else if (roundedWrap) {
        require(waitUntil([&] { return readyFor(cue,firstSlice); }),
                "the conservative window can warm without replaying the refused grid");
    } else if (refused) require(waitFor(coldHead ? gate.headReady : gate.cueReady),
            "the previously missing page completed after the refused grid");
    if (laterRestart) {
        require(waitUntil([&] {
            const audio::CallbackScope callback;
            if (!pages.reserveWorkerCue(102,savedStart,blockFrames,false)) return false;
            pages.releaseCue(102);
            return true;
        }),"the active aligned reader fills its deferred Start from normal read-ahead");
        through(due+repeatPeriod+blockFrames);
    }
    if (deferred) {
        require(waitUntil([&] { return readyFor(savedStart,blockFrames); }),
                "the active reader completes the deferred Start without another launch request");
        through(nextAt);
        if (stopAtRestart)
            require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}}),
                    "stop the track at its deferred source End");
        through(nextAt+blockFrames);
    }
    if (rapid && !coldRapid) {
        if (stopRapid)
            require(driver.post(std::array{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}}),
                    "queue Stop on the next held reset's grid");
        else release();
    } else if (restarted || laterRestart || (deferred && !stopAtRestart)) release();
    through(finish);
    if (heldImmediate && (restarted || (deferred && !stopAtRestart))) {
        require(driver.readStatus(rows,status) && rows[0].clip == 102 && rows[0].completedLoops == 1 &&
                std::equal(expectedAfterRelease.begin(),expectedAfterRelease.end(),pcm.begin()+releaseWrap+delay),
                "Release cancels another restart and the exact normal wrap remains audible through PDC");
    }
    const auto repeated = restarted || laterRestart || (deferred && !stopAtRestart);
    const auto heardAfterRelease = static_cast<std::size_t>(due+2*repeatPeriod+delay+120);
    if (stopAtRestart || stopRapid) require(driver.readStatus(rows,status),"read the final stopped status");
    if (coldShortWrap || roundedWrap || coldRapid || longImmediateCold) {
        const auto* prior = bank->clip(101);
        for (int frame = 0; frame < firstSlice; ++frame)
            require(prior && pcm[static_cast<std::size_t>(due+delay+frame)] == prior->sample(initialAge+frame,0),
                    "a refused worker cue preserves every outgoing sample through PDC");
    }
    const auto exactRapidRepeat = [&] {
        if (!std::equal(expected.begin(),expected.end(),pcm.begin()+due+delay)) return false;
        if (!stopRapid)
            return events.count == rapidEdges && pcm[static_cast<std::size_t>(stopGrid+delay+120)] > .5f;
        return events.count == rapidEdges+1 && rows[0].clip == 0 && events.edges[rapidEdges].sample == stopGrid &&
            events.edges[rapidEdges].newClip == 0 &&
            std::all_of(pcm.begin()+stopGrid+delay,pcm.end(),[](float value) { return value == 0.0f; });
    };
    const auto pass = refused ? (events.count == 1 && rows[0].run == run && pcm[heardAttack] == .55f)
        : rapid ? exactRapidRepeat()
        : stopAtRestart ? (events.count == 3 && events.edges[2].sample == nextAt && events.edges[2].newClip == 0 &&
            rows[0].clip == 0 && std::equal(expected.begin(),expected.end(),pcm.begin()+due+delay) &&
            std::all_of(pcm.begin()+nextAt+delay,pcm.end(),[](float value) { return value == 0.0f; }))
        : (events.count == (repeated ? 3u : 2u) && rows[0].clip == 102 && events.edges[1].sample == due &&
           events.edges[1].sourceTick == phase &&
           (shortWrap ? loopsAtDue : rows[0].completedLoops) == (shortWrap ? static_cast<std::uint64_t>(shortWraps)
                                                      : (immediateWrap && !restarted) || heldImmediate ? 1u : 0u) &&
           (!repeated || (events.edges[2].sample == nextAt && events.edges[2].sourceTick == startTick &&
                          (heldImmediate || pcm[heardAfterRelease] > .5f))) &&
           std::equal(expected.begin(),expected.end(),pcm.begin()+due+delay) &&
           (!(laterRestart || deferred) ||
             std::equal(expectedLater.begin(),expectedLater.end(),pcm.begin()+nextAt+delay)));
    const auto lost = pages.underrunSamples() - underrunsBefore;
    if (rapid)
        std::printf("Rapid worker Repeat: BPM %d, resets %d, period %d, next grid %d, cold Start %d, Stop %d\n",
            beatsPerMinute,rapidResets,repeatPeriod,stopGrid,coldRapid ? 1 : 0,stopRapid ? 1 : 0);
    if (shortWrap)
        std::printf("Short worker loop: %d projected wraps, lap %d, first %d, rounded mismatch %d, clip %lld\n",
            shortWraps,shortLap,firstWrap,roundedWrap ? 1 : 0,static_cast<long long>(rows[0].clip));
    std::printf("%s worker Legato case %d: cue %d, delay %d, clip %lld, events %zu, old attack %.6f, missing %u\n",
        immediate ? "Immediate" : "Scheduled",static_cast<int>(testCase),cue,delay,static_cast<long long>(rows[0].clip),events.count,
        static_cast<double>(pcm[heardAttack]),lost);
    require(pass && lost == 0 && allocations == 0 && audio::callbackFileIo == 0,
            "the warm cue is sample-exact through track PDC and the cold cue keeps the old run with no late replay");
}

enum class WorkerFollowCase { Warm, Cold, Manual, Stop, Region, RegionTie, BeyondRawWindow };
enum class WorkerFollowSource { Physical, Native, Aligned, ResidentRaw, RetainedRaw };

constexpr float rawFollowWitness(std::int64_t frame,std::size_t channel,bool target=false) {
    const auto sign=target ? -1.F : 1.F;
    return channel==0 ? sign*(.55F+static_cast<float>((frame*29)%251)/4096.F) :
                       -sign*(.6F+static_cast<float>((frame*43)%257)/4096.F);
}

void linkedWorkerLegato(bool noGrid, WorkerFollowCase testCase,
                        WorkerFollowSource sourceKind = WorkerFollowSource::Physical) {
    const auto physical = sourceKind == WorkerFollowSource::Physical;
    const auto aligned = sourceKind == WorkerFollowSource::Aligned;
    const auto residentRaw = sourceKind == WorkerFollowSource::ResidentRaw;
    const auto retainedRaw = sourceKind == WorkerFollowSource::RetainedRaw;
    const auto signedRaw = residentRaw || retainedRaw;
    const auto beyondRawWindow = testCase == WorkerFollowCase::BeyondRawWindow;
    constexpr int savedStart = 2400, rawTrimEnd = 43500;
    const auto loopHead = physical ? 124800 : signedRaw ? 29250 : 29280;
    const auto loopEnd = physical ? 134400 : signedRaw ? 39900 : 39937;
    const auto firstEnd = loopEnd - savedStart, period = loopEnd - loopHead;
    constexpr int cue = 18*8192-1, manualCue = 16*8192-1, cutFrames = blockFrames-17;
    constexpr std::uint64_t incarnation = 113;
    constexpr auto extent = 10 * quarter;
    const auto due = noGrid ? firstEnd : physical ? 144000 : 48000;
    const auto phaseAt = [&](int at) { return loopHead + (at - firstEnd) % period; };
    const auto inherited = phaseAt(due) - savedStart;
    const auto cold = testCase == WorkerFollowCase::Cold;
    const auto manual = testCase == WorkerFollowCase::Manual;
    const auto stop = testCase == WorkerFollowCase::Stop;
    const auto region = testCase == WorkerFollowCase::Region;
    const auto regionTie = testCase == WorkerFollowCase::RegionTie;
    const auto frameToTick = [](int frame) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(frame)*quarter/(rate/2)));
    };
    const auto frameToNs = [](std::int64_t frame) {
        return (frame*1'000'000'000 + rate/2)/rate;
    };
    test::TempDirectory folder{"linked_worker_legato",noGrid ? "physical end" : "quarter"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"create the saved linked worker project");
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Linked worker Legato',48000);"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Slots',0),(9,'master','Main',1);"
            "INSERT INTO scenes(id,ord) VALUES(10,0),(20,1),(30,2)");
    addSlot(*store,101,10,.55f,extent,phaseAt(due+140),false);
    addSlot(*store,102,20,-.8f,extent,cue+40,true);
    if (manual) addSlot(*store,103,30,-.7f,extent,manualCue+40,true);
    if (signedRaw) {
        constexpr auto frames=240000u;
        std::vector<float> signedPcm(frames*2);
        for (const auto clip:{101,102}) {
            for (std::uint32_t frame=0;frame<frames;++frame)
                for (std::size_t channel=0;channel<2;++channel)
                    signedPcm[static_cast<std::size_t>(frame)*2+channel]=rawFollowWitness(frame,channel,clip==102);
            const auto path=folder.path()/(std::to_string(clip)+".wav");
            {
                audio::WavWriter writer(path,rate,2,audio::WavFormat::Float32);
                writer.write(signedPcm.data(),frames);
                writer.close();
            }
            const auto hash=media::blake3File(path);
            require(static_cast<bool>(hash),"hash the genuinely signed saved stereo raw and R3 source images");
            SQLite::Statement update(db,"UPDATE media_files SET hash_blake3=? WHERE id=?");
            update.bind(1,hash.hex); update.bind(2,clip); update.exec();
        }
    }
    db.exec("UPDATE clip_launch SET launch_quant=1,follow_enabled=1,follow_linked=1,"
            "follow_loop_count=1,follow_a=4 WHERE clip_id=101;"
            "UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL WHERE id>=102");
    if (signedRaw) {
        db.exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=101");
        if (residentRaw) db.exec("UPDATE clip_launch SET ram_mode=1 WHERE clip_id=101");
        else {
            db.exec("DELETE FROM scenes WHERE id=30");
            if (!beyondRawWindow) {
                SQLite::Statement end(db,"INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(101,?)");
                end.bind(1,frameToTick(rawTrimEnd));
                end.exec();
            }
        }
    } else if (physical)
        db.exec("UPDATE audio_clips SET warp_enabled=0,warp_markers=NULL WHERE clip_id=101;"
                "UPDATE clip_launch SET ram_mode=1 WHERE clip_id=101;"
                "UPDATE clips SET time_base=1,pos_ticks=NULL,pos_ns=0,length_ticks=NULL,length_ns=4500000000 WHERE id=101");
    else if (!aligned)
        db.exec("UPDATE audio_clips SET warp_mode='re-pitch' WHERE clip_id=101;"
                "UPDATE clip_launch SET ram_mode=1 WHERE clip_id=101;"
                "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(40,3,120,1)");
    {
        SQLite::Statement loop(db,"UPDATE clips SET loop_start_ticks=?,loop_len_ticks=? WHERE id=101");
        loop.bind(1,frameToTick(loopHead)); loop.bind(2,frameToTick(period)); loop.exec();
        if (physical) {
            SQLite::Statement pins(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,"
                                      "loop_begin_ns,loop_end_ns) VALUES(101,?,?,?,?)");
            pins.bind(1,frameToNs(savedStart)); pins.bind(2,frameToNs(216000));
            pins.bind(3,frameToNs(loopHead)); pins.bind(4,frameToNs(loopEnd)); pins.exec();
        } else {
            SQLite::Statement sourceStart(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=length_ticks-? WHERE id=101");
            sourceStart.bind(1,frameToTick(savedStart)); sourceStart.bind(2,frameToTick(savedStart)); sourceStart.exec();
        }
        SQLite::Statement quantization(db,"UPDATE clip_launch SET launch_quant=? WHERE clip_id>=102");
        quantization.bind(1,noGrid ? 1 : 8); quantization.exec();
        const auto trim = [&](int id,int desiredCue) {
            const auto start = frameToTick(desiredCue-inherited);
            SQLite::Statement slot(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=length_ticks-? WHERE id=?");
            slot.bind(1,start); slot.bind(2,start); slot.bind(3,id); slot.exec();
        };
        trim(102,cue);
        if (manual) trim(103,manualCue);
    }
    store.reset();
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the linked worker rows");
    struct Gate {
        std::int64_t heldPage;
        std::atomic<bool> entered{false}, warmed{false}, resume{false};
        bool observeTarget = false;
        std::atomic<std::int64_t> firstTargetPage{-1};
        std::atomic<unsigned> targetSnapshots{0};
    } gate{cold ? 18 : manual && !noGrid ? 16 : -1};
    gate.observeTarget = beyondRawWindow;
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&gate,
        .afterSnapshot=[](void* opaque,std::int64_t firstPage) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            // This control's raw Start and loop are in pages 0-4. Its aligned
            // target starts at page 13 and the inherited suffix at page 17.
            if (state.observeTarget && firstPage >= 13) {
                state.firstTargetPage.store(firstPage,std::memory_order_relaxed);
                state.targetSnapshots.fetch_add(1,std::memory_order_release);
            }
        },
        .beforePageClaim=[](void* opaque,std::int64_t,std::int64_t number) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            if (number == 19) state.warmed.store(true,std::memory_order_release);
            if (number != state.heldPage) return;
            state.entered.store(true,std::memory_order_release);
            while (!state.resume.load(std::memory_order_acquire)) std::this_thread::yield();
        }};
    const auto project = readClipProject(*store,rows::readModel(*store),true);
    TempoMap clock;
    clock.events.push_back({0,120,0});
    std::vector<std::string> problems;
    const auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,incarnation,problems);
    const auto* target = bank ? bank->clip(102) : nullptr;
    const auto* outgoing = bank ? bank->clip(101) : nullptr;
    require(target && outgoing && target->pageReader() && target->latencySamples() == 2048 &&
            !target->allWorkerPhasesPrimed() && problems.empty() &&
            bank->view().slots.front().physicalStartFrame == (physical ? savedStart : -1) &&
            outgoing->followsTempo() == (!physical && !aligned && !signedRaw) &&
            outgoing->latencySamples() == (aligned ? 2048 : 0),
            "prepare the requested outgoing loop and a long aligned incoming source");
    if (retainedRaw) {
        const auto view = bank->view();
        const auto& slot = view.slots.front();
        require(slot.nativePcmClock && slot.physicalFrames == 0 && !slot.liveRegionSupported &&
                outgoing->usesPages() && !outgoing->hasDirectPcm() &&
                !outgoing->legacyAperture() && outgoing->pageReader() == target->pageReader() &&
                outgoing->pageReader()->hasPreparedNativeRawRevision(101) &&
                slot.startTick == frameToTick(savedStart) && slot.loopStartTick == frameToTick(loopHead) &&
                slot.loopEndTick == frameToTick(loopEnd) &&
                slot.endTick == frameToTick(beyondRawWindow ? 240000 : rawTrimEnd) &&
                outgoing->frames() == static_cast<std::uint64_t>(beyondRawWindow ? 240000 : rawTrimEnd) &&
                store->db().execAndGet("SELECT ram_mode FROM clip_launch WHERE clip_id=101").getInt() == 0,
                "the two-slot bank is an actual saved native raw pager with no physical pins or legacy one-shot aperture");
    }
    if (residentRaw) {
        const auto view=bank->view();
        const auto& source=view.slots.front();
        require(source.nativePcmClock && source.physicalFrames==0 && outgoing->hasDirectPcm() &&
                !outgoing->usesPages() && !outgoing->legacyAperture() && source.startTick==frameToTick(savedStart) &&
                source.loopStartTick==frameToTick(loopHead) && source.loopEndTick==frameToTick(loopEnd) &&
                store->db().execAndGet("SELECT ram_mode FROM clip_launch WHERE clip_id=101").getInt()==1,
                "the real caller is the tick-only saved resident native raw loop");
    }
    auto& pages = *target->pageReader();
    struct ResumeOnExit { Gate& gate; ~ResumeOnExit(){ gate.resume.store(true,std::memory_order_release); } } resume{gate};
    auto runtime = std::make_shared<LaunchAudioRuntime>(bank,std::vector<std::int64_t>{1},blockFrames);
    LaunchAudioDriver driver(1);
    Transport transport;
    ClipPlayback track(project,transport,rate,2,blockFrames);
    track.attachLaunchAudio(1,runtime);
    auto* source = track.sourcesFor(1).front();
    const auto delay = source->latencySamples();
    require(delay == 2048,"the attached physical source reports the worker compensation");
    transport.play();
    const auto finish = due+delay+blockFrames+100;
    std::vector<float> pcm(static_cast<std::size_t>(finish));
    std::vector<float> rightPcm(signedRaw ? pcm.size() : 0);
    struct Trace { std::array<LaunchTransition,4> edges{}; std::size_t count = 0; } trace;
    const auto through = [&](int end) {
        while (transport.position() < end) {
            LaunchBlock block;
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames,end-transport.position()));
            block.global = stop ? (noGrid ? LaunchQuantization::None : LaunchQuantization::Quarter)
                                : LaunchQuantization::Bar;
            block.clock = &clock;
            block.tickAtSample = [](const void* raw,std::int64_t frame) noexcept {
                return static_cast<const TempoMap*>(raw)->secondsToTicks(static_cast<double>(frame)/rate);
            };
            block.sampleAtTick = [](const void* raw,std::int64_t tick) noexcept -> std::int64_t {
                return std::llround(static_cast<const TempoMap*>(raw)->ticksToSeconds(tick)*rate);
            };
            std::array<float,blockFrames> right{};
            float* channels[]{pcm.data()+transport.position(),
                signedRaw ? rightPcm.data()+transport.position() : right.data()};
            NodeIo io;
            io.out = channels;
            io.channels = 2;
            io.frames = block.frames;
            io.sampleRate = rate;
            {
                const audio::CallbackScope callback;
                runtime->begin(driver,block,transport,transport.position(),&trace,
                    [](void* opaque,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& report = *static_cast<Trace*>(opaque);
                        if (report.count < report.edges.size()) report.edges[report.count++] = edge;
                    },nullptr,nullptr,nullptr,signedRaw ? 120u : 0u);
                source->process(io);
                runtime->finish();
            }
            transport.advance(block.frames);
        }
    };
    const auto waitUntil = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
        do {
            if (ready()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    const auto observed = [&](const std::atomic<bool>& event) {
        return waitUntil([&] { return event.load(std::memory_order_acquire); });
    };
    if (aligned) {
        // Keep the outgoing loop ready before optionally holding the shared
        // worker at the incoming cue. This demand names only the old clip.
        {
            const audio::CallbackScope callback;
            pages.prefetch(101,17000);
        }
        for (const auto frame : {2400,8192,16384,24576,32768}) {
            require(waitUntil([&] {
                const audio::CallbackScope callback;
                if (!pages.reserveWorkerCue(101,frame,blockFrames,false)) return false;
                pages.releaseCue(101);
                return true;
            }),"prime the outgoing aligned loop without filling the incoming cue");
        }
    }
    pages.setRequestSnapshotProbeForTest(&probe);
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,incarnation}}),"start the outgoing loop");
    through(2*blockFrames);
    std::array<LaunchTrackStatus,1> rows{};
    LaunchStatusHeader status{};
    require(driver.readStatus(rows,status) && rows[0].clip == 101 && rows[0].queued.action == LaunchQueuedAction::None,
            "a Linked Follow does not occupy public queued status");
    const auto oldRun = rows[0].run;
    if (beyondRawWindow) {
        constexpr auto pageSize = 8192;
        require(pages.firstFrame(102) / pageSize == 13 && cue / pageSize == 17,
                "the old raw, ordinary target and inherited target page requests are distinct");
        const auto earlier = gate.targetSnapshots.load(std::memory_order_acquire);
        require(waitUntil([&] { return gate.targetSnapshots.load(std::memory_order_acquire) > earlier+1; }) &&
                gate.firstTargetPage.load(std::memory_order_relaxed) == 13 && !gate.warmed.load(std::memory_order_acquire),
                "the oversized old raw aperture leaves the private inherited-page forecast absent");
        { const audio::CallbackScope callback; pages.prefetch(102,cue); }
        require(waitUntil([&] {
            const audio::CallbackScope callback;
            if (!pages.reserveWorkerCue(102,cue,blockFrames,false)) return false;
            pages.releaseCue(102);
            return true;
        }),"warm the ordinary R3 cue explicitly for the unqualified old raw aperture");
    } else {
        require(observed(cold ? gate.entered : gate.warmed),"private forecast requests the exact far R3 PCM pages");
    }
    if (retainedRaw) {
        require(pages.retainsRange(101,savedStart,beyondRawWindow ? 240000 : rawTrimEnd) == !beyondRawWindow,
                "only the bounded old raw aperture has immutable complete retention");
        const audio::CallbackScope callback;
        require(pages.reserveCue(101,loopEnd-17,blockFrames,false),
                "the old pager can read its complete tail and wrap independently while the target is gated");
        pages.releaseCue(101);
    }
    if (signedRaw && cold) {
        const audio::CallbackScope callback;
        require(pages.reserveWorkerCue(102,cue,1,false),"the actual first sample on page 17 is already warm");
        pages.releaseCue(102);
        require(!pages.reserveWorkerCue(102,cue,cutFrames,false),"the actual mandatory page 18 remains cold");
    }
    std::array<float,cutFrames> expected{}, expectedRight{};
    if (testCase == WorkerFollowCase::Warm || beyondRawWindow) {
        std::shared_ptr<const LaunchAudioProject> separate;
        auto* oracle=&pages;
        if (signedRaw) {
            separate=prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,incarnation+1,problems);
            const auto* item=separate ? separate->clip(102) : nullptr;
            require(item && item->pageReader() && item->pageReader()!=&pages && problems.empty(),
                    "prepare independent signed aligned pages from the saved target");
            oracle=item->pageReader();
            { const audio::CallbackScope callback; oracle->prefetch(102,cue); }
            require(waitUntil([&] {
                const audio::CallbackScope callback;
                if (!oracle->reserveWorkerCue(102,cue,cutFrames,false)) return false;
                oracle->releaseCue(102);
                return true;
            }),"wait for the independent complete target suffix");
        }
        const audio::CallbackScope callback;
        require(oracle->read(102,cue,cutFrames,false),"measure the exact aligned cue");
        std::ranges::copy(oracle->channel(0),expected.begin());
        if (signedRaw) std::ranges::copy(oracle->channel(1),expectedRight.begin());
    }
    if (residentRaw && region) {
        through(600);
        const LaunchClipRegionEdit edit{1,101,incarnation,oldRun,
            {frameToTick(savedStart),frameToTick(240000),LaunchClipLoopRegion{frameToTick(loopHead),frameToTick(loopEnd)}},
            ClipUpdateRate::None};
        require(runtime->postRegionEdit(driver,edit,transport.position()),"post a live region that supersedes the saved run authority");
        through(600+blockFrames);
        require(driver.readStatus(rows,status) && rows[0].run==oldRun && rows[0].hasLiveRegion,
                "the applied region keeps the old run and supersedes its pending private cue");
    }
    if (residentRaw && regionTie) {
        through(due-17);
        {
            const audio::CallbackScope callback;
            require(pages.reserveWorkerCue(102,cue,blockFrames,false),"the same-sample region competes with a complete warm cue");
            pages.releaseCue(102);
        }
        const LaunchClipRegionEdit edit{1,101,incarnation,oldRun,
            {frameToTick(savedStart),frameToTick(240000),LaunchClipLoopRegion{frameToTick(loopHead),frameToTick(loopEnd)}},
            ClipUpdateRate::Quarter};
        require(runtime->postRegionEdit(driver,edit,transport.position()),"post the old run region on the Follow quarter");
        through(due+cutFrames);
        require(driver.readStatus(rows,status) && rows[0].run==oldRun && rows[0].hasLiveRegion && trace.count==1,
                "the region at the exact cue sample supersedes the Follow on its original run");
    }
    if (manual || stop) {
        through(noGrid ? due : due-blockFrames);
        const auto request = manual ? LaunchRequest{LaunchRequestKind::SlotPress,1,30,103,incarnation}
            : LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation};
        require(driver.post(std::array{request}),"post the coincident manual Start or Stop");
        if (!noGrid) {
            through(due-17);
            require(driver.readStatus(rows,status) && rows[0].queued.action ==
                (manual ? LaunchQueuedAction::Start : LaunchQueuedAction::Stop),"publish only the coincident user action");
            if (manual) require(observed(gate.entered),"the manual candidate's second cue page remains cold");
        }
    } else {
        through(due-17);
    }
    through(due+cutFrames);
    require(driver.readStatus(rows,status) && rows[0].queued.action == LaunchQueuedAction::None,
            "settle the linked or coincident request once");
    gate.resume.store(true,std::memory_order_release);
    if (cold || manual) {
        const auto id = manual ? 103 : 102;
        const auto frame = manual ? manualCue : cue;
        {
            const audio::CallbackScope callback;
            pages.prefetch(id,frame);
        }
        require(waitUntil([&] {
            const audio::CallbackScope callback;
            if (!pages.reserveWorkerCue(id,frame,blockFrames,false)) return false;
            pages.releaseCue(id);
            return true;
        }),"the refused pages can finish warming without a late replay");
    }
    through(finish);
    const auto heard = due+delay;
    const auto warm = testCase == WorkerFollowCase::Warm || beyondRawWindow;
    const auto pass = warm
        ? (trace.count == 2 && trace.edges[1].newClip == 102 && trace.edges[1].sample == due &&
           target->frameForTick(trace.edges[1].sourceTick,120) == cue &&
           *std::min_element(expected.begin(),expected.end()) < -.5f &&
           std::equal(expected.begin(),expected.end(),pcm.begin()+heard))
        : stop ? (trace.count == 2 && trace.edges[1].newClip == 0 && trace.edges[1].sample == due &&
                  std::all_of(pcm.begin()+heard,pcm.end(),[](float sample) { return sample == 0; }))
               : (trace.count == 1 && rows[0].run == oldRun &&
                  (physical ? pcm[static_cast<std::size_t>(heard+140)] == .55f
                            : *std::max_element(pcm.begin()+heard+124,pcm.begin()+heard+157) > .45f));
    if (signedRaw) {
        for (int frame=0;frame<(warm ? heard+cutFrames : finish);++frame) {
            for (std::size_t channel=0;channel<2;++channel) {
                const auto logical=frame-delay;
                const auto phase=logical<firstEnd ? savedStart+logical : phaseAt(logical);
                const auto wanted=logical<0 || (stop && logical>=due) ? 0.F :
                    warm && logical>=due ? (channel==0 ? expected : expectedRight)[static_cast<std::size_t>(logical-due)] :
                    rawFollowWitness(phase,channel);
                const auto actual=(channel==0 ? pcm : rightPcm)[static_cast<std::size_t>(frame)];
                if (actual!=wanted) {
                    std::fprintf(stderr,"saved raw Follow %d: signed mismatch at %d channel %zu: %.9g vs %.9g\n",
                                 static_cast<int>(testCase),frame,channel,actual,wanted);
                    throw std::runtime_error("the entire old prefix and selected aligned suffix match independent signed PCM");
                }
            }
        }
        require(!warm || (trace.edges[1].oldRun==oldRun && trace.edges[1].newRun!=oldRun &&
                trace.edges[1].sourceTick==frameToTick(cue-inherited)+frameToTick(inherited)),
                "the exact inherited saved tick starts the one-shot on a new run");
    }
    std::printf("Linked worker Legato %s source %d case %d: cut %d, cue %d, clip %lld, transitions %zu, underruns %u\n",
                noGrid ? "None" : "Quarter",static_cast<int>(sourceKind),static_cast<int>(testCase),due,cue,
                static_cast<long long>(rows[0].clip),trace.count,pages.underrunSamples());
    require(pass && pages.underrunSamples() == 0 && allocations == 0 && audio::callbackFileIo == 0,
            "the exact private worker cue obeys the physical lap and manual precedence with no callback faults");
}

enum class WorkerChainCase { WarmTogether, WarmSplit, ColdTogether, ColdSplit, ReuseOutgoing };

void linkedWorkerOneShotChain(WorkerChainCase testCase) {
    const auto split = testCase == WorkerChainCase::WarmSplit || testCase == WorkerChainCase::ColdSplit;
    const auto cold = testCase == WorkerChainCase::ColdTogether || testCase == WorkerChainCase::ColdSplit;
    const auto reuseOutgoing = testCase == WorkerChainCase::ReuseOutgoing;
    constexpr int savedStart = 2400, firstEnd = 30300, middleFrames = 91;
    constexpr int firstCue = 18*8192-1, finalCue = 21*8192-1;
    constexpr int middleStart = firstCue-firstEnd, middleEnd = firstCue+middleFrames;
    constexpr int finalStart = finalCue-(middleEnd-middleStart), finalDue = firstEnd+middleFrames;
    constexpr int prefix = 17, witness = 200;
    constexpr int samplesPerQuarter = static_cast<int>(rate/2);
    constexpr std::uint64_t incarnation = 114;
    constexpr auto extent = 10*quarter;
    constexpr auto tick = [](int frame) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(frame)*quarter/samplesPerQuarter));
    };
    test::TempDirectory folder{"linked_r3_one_shots",split ? "split" : "together"};
    StoreError error{};
    auto store = Store::createEmpty(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"create a saved sequence of aligned R3 one-shots");
    test::applySessionSchema(store->db());
    auto& db = store->db();
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Linked R3 one-shots',48000);"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Slots',0),(9,'master','Main',1);"
            "INSERT INTO scenes(id,ord) VALUES(10,0),(20,1),(30,2)");
    addSlot(*store,101,10,.65f,extent,savedStart+firstEnd-41,reuseOutgoing);
    addSlot(*store,102,20,-.8f,extent,firstCue+67,true);
    addSlot(*store,103,30,.74f,extent,finalCue+57,true);
    db.exec("UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL;"
            "UPDATE clip_launch SET launch_quant=1;"
            "UPDATE clip_launch SET follow_enabled=1,follow_linked=1,follow_loop_count=1,follow_a=4 WHERE clip_id IN (101,102)");
    if (reuseOutgoing) db.exec("UPDATE clip_launch SET follow_a=3 WHERE clip_id=102");
    {
        const auto trim = [&](int id,int first,int length) {
            SQLite::Statement binding(db,"UPDATE clips SET content_offset_ticks=?,length_ticks=? WHERE id=?");
            binding.bind(1,tick(first)); binding.bind(2,tick(first+length)-tick(first)); binding.bind(3,id); binding.exec();
        };
        trim(101,savedStart,firstEnd);
        trim(102,middleStart,middleEnd-middleStart);
        trim(103,finalStart,10*samplesPerQuarter-finalStart);
    }
    store.reset();
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the three real WAV slots and linked natural Ends");
    const auto project = readClipProject(*store,rows::readModel(*store),true);
    TempoMap clock;
    clock.events.push_back({0,120,0});
    const auto prepare = [&] {
        std::vector<std::string> problems;
        auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,incarnation,problems);
        require(bank && problems.empty(),"prepare the saved aligned R3 bank");
        for (auto id : {101,102,103}) {
            const auto* clip = bank->clip(id);
            require(clip && clip->pageReader() && clip->latencySamples() == 2048 && !clip->allWorkerPhasesPrimed(),
                    "each slot uses a separately paged aligned R3 source");
        }
        return bank;
    };
    const auto wait = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
        do {
            if (ready()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    const auto demand = [](LaunchPagedAudio& pages,int id,int frame) {
        const audio::CallbackScope callback;
        pages.prefetch(id,frame);
    };
    const auto ready = [](LaunchPagedAudio& pages,int id,int frame,int count) {
        const audio::CallbackScope callback;
        if (!pages.reserveWorkerCue(id,frame,count,false)) return false;
        pages.releaseCue(id);
        return true;
    };
    const auto expected = [&] {
        const auto control = prepare();
        const auto one = [&](int id,int frame,int count) {
            auto& pages = *control->clip(id)->pageReader();
            demand(pages,id,frame);
            require(wait([&] { return ready(pages,id,frame,count); }),"warm the independent aligned PCM reference");
            const audio::CallbackScope callback;
            require(pages.read(id,frame,count,false),"read the independent source reference");
            std::array<float,witness> pcm{};
            std::ranges::copy(pages.channel(0),pcm.begin());
            return pcm;
        };
        return std::array{one(101,savedStart+firstEnd-witness,witness),one(102,firstCue,middleFrames),
                          one(103,finalCue,witness)};
    }();
    require(*std::max_element(expected[0].begin(),expected[0].end()) > .5f &&
            *std::min_element(expected[1].begin(),expected[1].end()) < -.5f &&
            *std::max_element(expected[2].begin(),expected[2].end()) > .5f,
            "all three independent controls contain audible source landmarks");
    struct Gate { bool cold; std::atomic<bool> entered{false}, resume{false}; } gate{cold};
    const ClipPlayback::RequestSnapshotProbeForTest probe{.context=&gate,
        .beforePageClaim=[](void* opaque,std::int64_t,std::int64_t number) noexcept {
            auto& state = *static_cast<Gate*>(opaque);
            if (!state.cold || number != 21) return;
            state.entered.store(true,std::memory_order_release);
            while (!state.resume.load(std::memory_order_acquire)) std::this_thread::yield();
        }};
    const auto bank = prepare();
    auto& outgoing = *bank->clip(101)->pageReader();
    auto& middle = *bank->clip(102)->pageReader();
    auto& destination = *bank->clip(103)->pageReader();
    demand(outgoing,101,24576);
    for (const auto frame : {savedStart,8192,16384,24576})
        require(wait([&] { return ready(outgoing,101,frame,blockFrames); }),"cover all four outgoing pages including its End");
    demand(middle,102,firstCue);
    require(wait([&] { return ready(middle,102,firstCue,middleFrames); }),"warm the first inherited cue");
    destination.setRequestSnapshotProbeForTest(&probe);
    struct ResumeOnExit {
        Gate& gate;
        LaunchPagedAudio& pages;
        ~ResumeOnExit() {
            gate.resume.store(true,std::memory_order_release);
            pages.setRequestSnapshotProbeForTest(nullptr);
        }
    } resume{gate,destination};
    demand(destination,103,finalCue);
    if (cold) {
        require(wait([&] { return gate.entered.load(std::memory_order_acquire); }) &&
                ready(destination,103,finalCue,1) && !ready(destination,103,finalCue,blockFrames),
                "hold the required second final page after its first sample is already readable");
    } else {
        require(wait([&] { return ready(destination,103,finalCue,blockFrames); }),"warm both pages of the disjoint final cue");
    }
    auto runtime = std::make_shared<LaunchAudioRuntime>(bank,std::vector<std::int64_t>{1},blockFrames);
    LaunchAudioDriver driver(1);
    Transport transport;
    ClipPlayback track(project,transport,rate,2,blockFrames);
    track.attachLaunchAudio(1,runtime);
    auto* source = track.sourcesFor(1).front();
    const auto delay = source->latencySamples();
    require(delay == 2048,"the real launch overlay uses the declared R3 compensation");
    transport.play();
    require(driver.post(std::array{LaunchRequest{LaunchRequestKind::SlotPress,1,10,101,incarnation}}),"start the old one-shot");
    struct Trace { std::array<LaunchTransition,5> edges{}; std::size_t count=0; } trace;
    const auto finish = (cold ? 4*samplesPerQuarter : finalDue)+delay+2*witness;
    std::vector<float> pcm(static_cast<std::size_t>(finish));
    const auto through = [&](int end) {
        while (transport.position() < end) {
            LaunchBlock block;
            block.frames = static_cast<std::int32_t>(std::min<std::int64_t>(blockFrames,end-transport.position()));
            block.global = LaunchQuantization::Bar;
            block.clock = &clock;
            block.tickAtSample = [](const void* raw,std::int64_t frame) noexcept {
                return static_cast<const TempoMap*>(raw)->secondsToTicks(static_cast<double>(frame)/rate);
            };
            block.sampleAtTick = [](const void* raw,std::int64_t at) noexcept -> std::int64_t {
                return std::llround(static_cast<const TempoMap*>(raw)->ticksToSeconds(at)*rate);
            };
            std::array<float,blockFrames> right{};
            float* channels[]{pcm.data()+transport.position(),right.data()};
            NodeIo io;
            io.out = channels;
            io.channels = 2;
            io.frames = block.frames;
            io.sampleRate = rate;
            {
                const audio::CallbackScope callback;
                runtime->begin(driver,block,transport,transport.position(),&trace,
                    [](void* opaque,const LaunchTransition& edge,std::int64_t) noexcept {
                        auto& result = *static_cast<Trace*>(opaque);
                        if (result.count < result.edges.size()) result.edges[result.count++] = edge;
                    },nullptr,nullptr,nullptr,120);
                source->process(io);
                runtime->finish();
            }
            transport.advance(block.frames);
        }
    };
    through(firstEnd-prefix);
    require(ready(middle,102,firstCue,middleFrames) && (cold || ready(destination,103,finalCue,blockFrames)),
            "measure both independent ready apertures immediately before the due callback");
    if (split) through(firstEnd+31);
    through(firstEnd+blockFrames-prefix);
    gate.resume.store(true,std::memory_order_release);
    if (cold) {
        demand(destination,103,finalCue);
        require(wait([&] { return ready(destination,103,finalCue,blockFrames); }),"warm the cold cue after the consumed Follow");
    }
    through(finish);
    require(trace.count == 3 && trace.edges[0].newClip == 101 && trace.edges[0].sample == 0 &&
            trace.edges[1].newClip == 102 && trace.edges[1].sample == firstEnd &&
            trace.edges[2].oldClip == 102 && trace.edges[2].oldRun == trace.edges[1].newRun && trace.edges[2].sample == finalDue,
            "the old and intermediate natural Ends each settle once at the exact sample");
    require(std::equal(expected[0].begin(),expected[0].end(),pcm.begin()+firstEnd+delay-witness) &&
            std::equal(expected[1].begin(),expected[1].begin()+middleFrames,pcm.begin()+firstEnd+delay),
            "the entire first End witness and all intermediate PCM survive the two close edges");
    const auto actual = trace.edges[2].newClip;
    std::printf("Chained R3 natural Ends, case %d: %d and %d, final clip %lld, delay %d, misses %u\n",
        static_cast<int>(testCase),firstEnd,finalDue,static_cast<long long>(actual),delay,destination.underrunSamples());
    if (cold || reuseOutgoing) {
        require(actual == 0 && std::all_of(pcm.begin()+finalDue+delay,pcm.end(),[](float sample) { return sample == 0; }),
                "a cold or already used reader closes the intermediate run and cannot replay later");
    } else {
        const auto phase = tick(finalStart)+tick(middleEnd)-tick(middleStart);
        require(actual == 103 && trace.edges[2].sourceTick == phase && LaunchAudioClip::frameForTick(phase,120,rate) == finalCue &&
                std::equal(expected[2].begin(),expected[2].end(),pcm.begin()+finalDue+delay),
                "the warm second Follow matches the independent compensated head in either callback partition");
    }
    require(ready(middle,102,firstCue,1) && ready(destination,103,finalCue,1),"finishing the callback releases both cue reservations");
    require(outgoing.underrunSamples() == 0 && middle.underrunSamples() == 0 && destination.underrunSamples() == 0 &&
            allocations == 0 && audio::callbackFileIo == 0,"all chain controls run without a missing page, allocation or file call");
}

} // namespace

int main() {
    try {
        for (const auto testCase : {WorkerChainCase::WarmSplit,WorkerChainCase::WarmTogether,WorkerChainCase::ColdTogether,
                                    WorkerChainCase::ColdSplit,WorkerChainCase::ReuseOutgoing})
            linkedWorkerOneShotChain(testCase);
        workerLegato(WorkerCueCase::ShortFiveWraps);
        workerLegato(WorkerCueCase::ShortSixWraps);
        workerLegato(WorkerCueCase::ColdShortSixWraps);
        workerLegato(WorkerCueCase::RoundedShortSixWraps);
        for (const auto resets : {3,4}) {
            workerLegato(WorkerCueCase::ShortInheritedRepeat,false,resets);
            workerLegato(WorkerCueCase::ColdRapidRepeat,false,resets);
        }
        workerLegato(WorkerCueCase::StopRapidRepeat,false,4);
        workerLegato(WorkerCueCase::ShortInheritedRepeat);
        workerLegato(WorkerCueCase::RapidRepeat);
        workerLegato(WorkerCueCase::ColdRapidRepeat);
        workerLegato(WorkerCueCase::StopRapidRepeat);
        workerLegato(WorkerCueCase::ShortTwoWraps);
        workerLegato(WorkerCueCase::ColdShortTwoWraps);
        workerLegato(WorkerCueCase::ShortThreeWraps);
        workerLegato(WorkerCueCase::ShortFourWraps);
        workerLegato(WorkerCueCase::RoundedShortFourWraps);
        workerLegato(WorkerCueCase::ImmediateDeferred,true);
        workerLegato(WorkerCueCase::ImmediateDeferredStop,true);
        for (const auto noGrid : {false,true})
            for (const auto testCase : {WorkerFollowCase::Warm,WorkerFollowCase::Cold,
                                        WorkerFollowCase::Manual,WorkerFollowCase::Stop})
                linkedWorkerLegato(noGrid,testCase);
        for (const auto noGrid : {false,true})
            for (const auto testCase : {WorkerFollowCase::Warm,WorkerFollowCase::Cold,
                                        WorkerFollowCase::Manual,WorkerFollowCase::Stop})
                linkedWorkerLegato(noGrid,testCase,WorkerFollowSource::Native);
        for (const auto noGrid : {false,true})
            for (const auto testCase : {WorkerFollowCase::Warm,WorkerFollowCase::Cold})
                linkedWorkerLegato(noGrid,testCase,WorkerFollowSource::Aligned);
        for (const auto testCase : {WorkerCueCase::Warm,WorkerCueCase::ColdCue,WorkerCueCase::WarmWrap,
                                    WorkerCueCase::ColdWrap,WorkerCueCase::ColdDistantHead,WorkerCueCase::RepeatWrap,
                                    WorkerCueCase::ColdRepeatStart,WorkerCueCase::ColdLaterStart,WorkerCueCase::ReleasedBeforeCut})
            workerLegato(testCase);
        for (const auto testCase : {WorkerCueCase::Warm,WorkerCueCase::ColdCue,WorkerCueCase::RepeatWrap,
                                    WorkerCueCase::ColdRepeatStart})
            workerLegato(testCase,true);
        for (const auto noGrid:{false,true})
            for (const auto testCase:{WorkerFollowCase::Warm,WorkerFollowCase::Cold,WorkerFollowCase::Stop})
                linkedWorkerLegato(noGrid,testCase,WorkerFollowSource::ResidentRaw);
        linkedWorkerLegato(false,WorkerFollowCase::Region,WorkerFollowSource::ResidentRaw);
        linkedWorkerLegato(false,WorkerFollowCase::RegionTie,WorkerFollowSource::ResidentRaw);
        for (const auto noGrid:{false,true})
            for (const auto testCase:{WorkerFollowCase::Warm,WorkerFollowCase::Cold,WorkerFollowCase::Stop})
                linkedWorkerLegato(noGrid,testCase,WorkerFollowSource::RetainedRaw);
        linkedWorkerLegato(false,WorkerFollowCase::BeyondRawWindow,WorkerFollowSource::RetainedRaw);
        workerTempoScene(SceneCase::Restart);
        workerTempoScene(SceneCase::Legato);
        retainedWorkerTempoScene(false);
        retainedWorkerTempoScene(true);
        preparedWarpToRawScene(false);
        preparedWarpToRawScene(true);
        workerExternalTempo(ExternalCase::Active);
        workerExternalTempo(ExternalCase::Idle);
        workerExternalTempo(ExternalCase::StartsDuringPreparation);
    }
    catch (const std::exception& error) { std::fprintf(stderr,"FAIL: %s\n",error.what()); return 1; }
}
