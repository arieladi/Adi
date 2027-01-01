// SPDX-License-Identifier: GPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/engine/session.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/media/blake3.hpp"
#include "adi/render/freeze_capture.hpp"
#include "adi/store.hpp"
#include "adi/history.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <stdexcept>
using namespace adi;
using namespace adi::engine;
namespace {
int checks=0, failures=0;
void check(bool ok,const char* name) { ++checks; if(!ok) { ++failures; std::printf("FAIL %s\n",name); } }
bool settleScopes(Session& session) {
    for (int attempt=0; attempt<4; ++attempt) {
        const auto pending=session.scopeStats();
        if (!pending.awaitingAudio && !pending.deferredPlans) return true;
        { auto boundary=session.beginRender(); static_cast<void>(boundary); }
        session.collectScopeTaps();
    }
    const auto pending=session.scopeStats();
    return !pending.awaitingAudio && !pending.deferredPlans;
}
struct Synth : device::DeviceInstance {
    device::DeviceIdentity id;
    bool active=false;
    double level=1.0;
    device::ParamDescriptor volume;
    Synth() {
        id={"vst3","synth","Synth","ADI","1"};
        volume.id="1";
        volume.automatable=true;
        volume.defaultValue=device::ParamValue::fromNormalized(1);
    }
    std::int32_t paramCount() const noexcept override {return 1;}
    const device::ParamDescriptor* paramAt(std::int32_t i) const noexcept override {
        return i==0 ? &volume : nullptr;
    }
    const device::DeviceIdentity& identity() const noexcept override { return id; }
    bool loaded() const noexcept override { return true; }
    EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
    void process(const NodeIo& io) noexcept override {
        for(const auto& e : io.events) {
            if(e.type==EventType::NoteOn) active=true;
            if(e.type==EventType::NoteOff) active=false;
            if(e.type==EventType::ParamValue && e.paramId==1) level=e.value;
        }
        for(int i=0;i<io.frames;++i) for(int c=0;c<io.channels;++c)
            io.out[c][io.blockOffset+i]=static_cast<float>((active ? 0.05*level : 0.0)*std::sin(2*std::numbers::pi*1000*
                static_cast<double>(io.transport->timelineSample+io.blockOffset+i)/48000.0));
    }
};
struct Fixture {
    test::TempDirectory dir{"gain_stage","project"};
    std::unique_ptr<Store> store;
    Session session;
    explicit Fixture(int block=512,double amplitude=0.1,bool synth=true,bool silence=false) {
        StoreError error{}; store=Store::createEmpty(dir.path()/"stage.adi",error);
        if(!store) throw std::runtime_error("store");
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
            "(1,'audio','Audio',0),(2,'midi','Instrument',1),(3,'group','Group',2),(9,'master','Master',3);"
            "INSERT INTO mixer_strip(track_id,input_gain_db) VALUES(1,6),(2,-3),(3,2);"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'test','audio.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,2000000000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,96000);");
        if(synth) store->db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','synth','Synth','instrument');"
            "INSERT INTO device_chains(id,track_id) VALUES(1,2);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Synth');");
        if(synth) {
            store->db().exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(2,2,'midi',0,0,23063040);");
            NoteRecord note{}; note.start_ticks=0; note.dur_ticks=23063040; note.note_id=1;
            note.key=60; note.vel_on=127; note.probability=10000;
            if(!store->putEventStream(2,"notes",writeStream<NoteRecord>(FourCC::Notes,std::vector<NoteRecord>{note})))
                throw std::runtime_error("notes");
        }
        std::vector<float> samples(192000);
        for(std::size_t i=0;i<96000;++i) samples[2*i]=samples[2*i+1]=silence ? 0.0f :
            static_cast<float>(amplitude*std::sin(2*std::numbers::pi*1000*static_cast<double>(i)/48000));
        audio::WavWriter wav(dir.path()/"audio.wav",48000,2,audio::WavFormat::Float32);
        wav.write(samples.data(),96000); wav.close();
        session.graph().setFadeFrames(0);
        if(!session.load(*store,[](const DeviceRequest&,std::string&) { return std::make_unique<Synth>(); },{2,48000,block}))
            throw std::runtime_error(session.error());
    }
    double gain(int id) { SQLite::Statement q(store->db(),"SELECT input_gain_db FROM mixer_strip WHERE track_id=?");q.bind(1,id);q.executeStep();return q.getColumn(0).getDouble(); }
};
void transaction() {
    Fixture f;
    f.session.transport().locate(1234); f.session.transport().play();
    auto r=f.session.autoGainStage(*f.store);
    if(!r.commit.ok) std::printf("gain-stage error: %s\n",r.commit.error.c_str());
    check(r.commit.ok && r.commit.seqs.size()==2,"one batch stages audio and instrument");
    if(!r.commit.ok || r.tracks.size()!=2) return;
    check(std::abs(r.tracks[0].measuredDb-(-23.0102999566))<0.001,"clips measured before existing input gain");
    check(std::abs(r.tracks[1].measuredDb-(-29.0308998699))<0.001,"instrument is rendered offline");
    check(std::abs(f.gain(1)-5.0102999566)<0.001 && std::abs(f.gain(2)-11.0308998699)<0.001,"default -18 dBFS RMS absolute gains");
    check(f.gain(3)==2,"groups not staged");
    check(f.session.transport().position()==1234 && f.session.transport().playing(),"live transport untouched");
    const auto logs=OpJournal(*f.store).recent();
    check(logs.size()==2 && logs[0].txnId==logs[1].txnId && logs[0].opType=="mixer.setInputGain","only existing gain ops in one transaction");
    check(History(*f.store).undo().ok && f.gain(1)==6 && f.gain(2)==-3,"one undo restores both original gains");
    const auto again=f.session.autoGainStage(*f.store);
    check(again.commit.ok && again.tracks[0].gainDb==r.tracks[0].gainDb && again.tracks[1].gainDb==r.tracks[1].gainDb,"repeat is deterministic");
}
void overriddenInstrument() {
    Fixture f;
    f.store->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(91,'device',1,'1')");
    const std::array<AutomationPoint,1> points{{{0,0.25,0,1,0,0,1}}};
    const auto data=writeStream<AutomationPoint>(FourCC::Automation,points);
    check(f.store->putAutomationData(91,std::nullopt,data) && f.session.refresh(*f.store),
          "add active instrument level automation");
    const auto measured=[&](double expected) {
        const auto result=f.session.autoGainStage(*f.store);
        return result.commit.ok && result.tracks.size()==2 &&
               std::abs(result.tracks[1].measuredDb-expected)<0.001;
    };
    constexpr double manual=-29.0308998699;
    const auto automated=manual+20.0*std::log10(0.25);
    check(measured(automated),"Auto Gain Stage measures active instrument automation");
    check(f.session.overrideAutomationLane(91) && measured(manual),
          "Auto Gain Stage keeps an overridden instrument at the manual level");
    check(f.session.reenableAutomation(91) && measured(automated),
          "Auto Gain Stage follows a re-enabled instrument lane");
}
void firstBlockMeasurement() {
    for (const int block : {32,512}) {
        Fixture f(block);
        f.store->db().exec("UPDATE tracks SET index_in_parent=4 WHERE id=9;"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(4,'audio','First block stereo',3);"
            "INSERT INTO mixer_strip(track_id,input_gain_db) VALUES(4,7);"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(2,'first-block','first-block.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(3,4,'audio',1,0,1000000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(3,2,0,48);");
        std::array<float,96> samples{};
        for (std::size_t i=0; i<48; ++i) { samples[2*i]=.125f; samples[2*i+1]=-.25f; }
        audio::WavWriter wav(f.dir.path()/"first-block.wav",48000,2,audio::WavFormat::Float32);
        wav.write(samples.data(),48);wav.close();
        struct Trace { int calls=0, noteOns=0; std::int64_t frames=0, first=-1; } trace;
        struct WatchedSynth final : Synth {
            explicit WatchedSynth(Trace& value) : trace(value) {}
            Trace& trace;
            void process(const NodeIo& io) noexcept override {
                if (!trace.calls) trace.first=io.transport->timelineSample+io.blockOffset;
                ++trace.calls;trace.frames+=io.frames;
                for (const auto& event : io.events) if (event.type==EventType::NoteOn) ++trace.noteOns;
                Synth::process(io);
            }
        };
        Session session;session.graph().setFadeFrames(0);
        const bool loaded=session.load(*f.store,[&](const DeviceRequest&,std::string&) {
            return std::make_unique<WatchedSynth>(trace);
        },{2,48000,block});
        check(loaded,"first-block three-track measurement project loads");
        if (!loaded) continue;
        GainStageOptions options;options.endSample=48;
        const auto result=session.autoGainStage(*f.store,options);
        check(result.commit.ok && result.tracks.size()==3 && result.commit.seqs.size()==3,
              "every audio and MIDI track is measured from the first callback");
        const std::array<std::pair<std::int64_t,double>,3> expected{{
            {1,10*std::log10(.1*.1*.5*48/19200)},
            {2,10*std::log10(.05*.05*.5*48/19200)},
            {4,10*std::log10((.125*.125+.25*.25)*.5*48/19200)}
        }};
        for (const auto& [track,db] : expected) {
            const auto measured=std::find_if(result.tracks.begin(),result.tracks.end(),[trackId=track](const auto& item) {
                return item.trackId==trackId;
            });
            check(result.commit.ok && measured!=result.tracks.end() && !measured->silent &&
                      std::abs(measured->measuredDb-db)<.001,
                  "first selection retains both stereo channels and the sample-zero MIDI note");
        }
        check(trace.first==0 && trace.frames==48 && trace.calls==(48+block-1)/block && trace.noteOns==1,
              "tap startup neither renders extra samples nor consumes the initial MIDI event");
    }
}
struct Square : Synth {
    EventFlow eventFlow() const noexcept override { return EventFlow::Through; }
    void process(const NodeIo& io) noexcept override {
        for(int c=0;c<io.channels;++c) for(int i=0;i<io.frames;++i) {
            const float v=io.in[c][io.blockOffset+i]; io.out[c][io.blockOffset+i]=v*v;
        }
    }
};
void placement() {
    Fixture f;
    f.store->db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(2,'vst3','square','Square','effect');"
        "INSERT INTO device_chains(id,track_id) VALUES(2,1);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,2,0,2,'Square');");
    Session s; s.graph().setFadeFrames(0);
    check(s.load(*f.store,[](const DeviceRequest& rq,std::string&) -> std::unique_ptr<device::DeviceInstance> {
        if(rq.ref->subtype=="instrument") return std::make_unique<Synth>();
        return std::make_unique<Square>();
    },{2,48000,512}),"gain-placement project loads");
    auto tap=s.openScope(1,1,ScopePoint::PreFader);
    auto instrument=s.openScope(2,1,ScopePoint::PreFader);
    check(settleScopes(s) && tap->written()==0 && instrument->written()==0 && s.transport().position()==0,
          "gain-placement taps adopt without consuming source samples or MIDI");
    s.transport().play();
    std::array<float,512> l{},r{};float* output[]{l.data(),r.data()};
    check(s.clips()->prime(),"gain-placement media ready");
    s.process({output,nullptr,2,0,512,0});std::int64_t stamp=0;
    check(tap->read(l,r,stamp),"gain-placement tap readable");
    check(std::abs(l[12]-0.01*std::pow(10.0,6.0/10.0))<1e-6,"input gain precedes nonlinear audio insert");
    check(instrument->read(l,r,stamp) && std::abs(l[12]-0.05*std::pow(10.0,-3.0/20.0))<1e-6,
          "instrument input gain follows its audio generation");
}
struct RackTestEffect final : device::DeviceInstance {
    explicit RackTestEffect(float multiplier) : gain(multiplier) {}
    float gain;
    device::DeviceIdentity id;
    const device::DeviceIdentity& identity() const noexcept override { return id; }
    bool loaded() const noexcept override { return true; }
    EventFlow eventFlow() const noexcept override { return EventFlow::Through; }
    void process(const NodeIo& io) noexcept override {
        for (int c = 0; c < io.channels; ++c)
            for (int i = 0; i < io.frames; ++i)
                io.out[c][io.blockOffset + i] = io.in && io.in[c] ? io.in[c][io.blockOffset + i] * gain : 0.0f;
    }
};
void rackTracks() {
    Fixture f(512, 0.1, false);
    auto& db = f.store->db();
    // Keep input_gain_db=0 on both tracks so no InputGainNode sits ahead of the first rack.
    db.exec("UPDATE mixer_strip SET input_gain_db=0 WHERE track_id IN (1,2);"
            "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
            "(1,'vst3','synth','Synth','instrument'),"
            "(2,'vst3','boost','Boost','effect'),"
            "(3,'vst3','midi-fx','MidiFX','midi_effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(10,1),(20,2);"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES"
            "(10,10,0,'FX Rack',1,'audio_effect'),"
            "(21,20,1,'Inst Rack',1,'instrument'),"
            "(22,20,2,'Post FX Rack',1,'audio_effect');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(20,20,0,3,'MidiFX');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES"
            "(11,10,0,'Wet'),(23,21,0,'Keys'),(24,22,0,'Drive');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
            "(11,11,0,2,'Boost'),(23,23,0,1,'Synth'),(24,24,0,2,'Boost');"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(2,2,'midi',0,0,23063040);");
    NoteRecord note{}; note.start_ticks = 0; note.dur_ticks = 23063040; note.note_id = 1;
    note.key = 60; note.vel_on = 127; note.probability = 10000;
    check(f.store->putEventStream(2, "notes", writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>{note})),
          "rack gain-stage notes stream");
    Session s;
    s.graph().setFadeFrames(0);
    const auto loader = [](const DeviceRequest& rq, std::string&) -> std::unique_ptr<device::DeviceInstance> {
        if (rq.ref->subtype == "instrument") return std::make_unique<Synth>();
        return std::make_unique<RackTestEffect>(rq.ref->subtype == "midi_effect" ? 1.0f : 4.0f);
    };
    check(s.load(*f.store, loader, {2, 48000, 512}), "rack gain-stage project loads");
    const auto first = s.autoGainStage(*f.store);
    check(first.commit.ok && first.tracks.size() == 2 && first.commit.seqs.size() == 2,
          "Auto Gain Stage resolves Instrument Rack and stages both rack tracks");
    if (!first.commit.ok || first.tracks.size() != 2) return;
    check(std::abs(first.tracks[0].measuredDb - (-23.0102999566)) < 0.001,
          "Audio Effect Rack input tap measures pre-rack dry clip audio, not +12 dB boosted output");
    check(!first.tracks[1].silent && std::abs(first.tracks[1].measuredDb - (-29.0308998699)) < 0.001,
          "MIDI Effect -> Instrument Rack -> Audio Effect Rack measures pre-FX instrument audio");
    const auto repeat = s.autoGainStage(*f.store);
    check(repeat.commit.ok && repeat.tracks.size() == 2 &&
              std::abs(repeat.tracks[0].gainDb - first.tracks[0].gainDb) < 1e-6 &&
              std::abs(repeat.tracks[1].gainDb - first.tracks[1].gainDb) < 1e-6,
          "repeat Auto Gain Stage after InputGainNode creation matches the initial pre-rack reading");
}
void stale() {
    Fixture f(4096);
    bool edit=false;
    Session s;
    check(s.load(*f.store,[&](const DeviceRequest&,std::string&) {
        if(edit) {
            edit=false;
            OpRequest rename; rename.opType="track.rename"; rename.payload={{"id",1},{"name","Changed during analysis"}};
            if(!OpJournal(*f.store).commit(rename).ok) throw std::runtime_error("concurrent edit");
        }
        return std::make_unique<Synth>();
    },{2,48000,4096}),"stale-head project loads");
    edit=true;
    const auto result=s.autoGainStage(*f.store);
    check(!result.commit.ok && result.commit.stale && f.gain(1)==6 && f.gain(2)==-3,
          "edit during offline load refuses all gains, including initially empty history");
}
void frozenTracksSkipped() {
    const auto identify = [](Fixture& fixture) {
        const auto hash = media::blake3File(fixture.dir.path()/"audio.wav");
        if (!hash) throw std::runtime_error("cannot hash test audio");
        SQLite::Statement row(fixture.store->db(), "UPDATE media_files SET hash_blake3=?,frames=96000,sample_rate=48000,channels=2 WHERE id=1");
        row.bind(1,hash.hex);
        row.exec();
    };
    // 1. Frozen audio and MIDI tracks are skipped so unfrozen tracks still gain-stage atomically.
    {
        Fixture f;
        f.store->db().exec("UPDATE tracks SET index_in_parent=4 WHERE id=9;"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(4,'audio','Unfrozen',3);"
            "INSERT INTO mixer_strip(track_id,input_gain_db) VALUES(4,4);"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(3,4,'audio',1,0,2000000000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(3,1,0,96000);");
        render::FreezeCaptureSpec spec;
        identify(f);
        spec.tracks = {1, 2};
        spec.endSample = 96000;
        spec.session.sampleRate = 48000;
        spec.session.maxFrames = 512;
        spec.session.channels = 2;
        auto captured = render::captureFreezeAudio(*f.store, spec, [](const DeviceRequest&, std::string&) {
            return std::make_unique<Synth>();
        });
        if (!captured.ready()) std::printf("Capture error: %s\n", captured.error().c_str());
        check(captured.ready(), "capture frozen audio and MIDI tracks");
        if (captured.ready()) {
            auto prepared = freeze::prepareFreeze(*f.store, std::move(captured), 0, 10);
            check(prepared.ready(), "prepare frozen audio and MIDI tracks");
            if (!prepared.ready()) return;
            const auto frozen = freeze::commitFreeze(*f.store, prepared, 0);
            if (!frozen.ok) std::printf("Freeze error: %s\n",frozen.error.c_str());
            check(frozen.ok && f.session.refresh(*f.store), "reload both frozen tracks");
            if (!frozen.ok) return;
            check(f.store->db().execAndGet("SELECT COUNT(*) FROM tracks WHERE frozen=1").getInt() == 2,
                  "commit frozen audio and MIDI tracks");
            const auto result = f.session.autoGainStage(*f.store);
            if (!result.commit.ok) std::printf("Stage error: %s\n",result.commit.error.c_str());
            check(result.commit.ok && result.tracks.size() == 1 && result.tracks[0].trackId == 4 &&
                      result.commit.seqs.size() == 1 && f.gain(1) == 6 && f.gain(2) == -3 &&
                      std::abs(f.gain(4) - 5.0102999566) < 0.001,
                  "autoGainStage skips frozen audio and MIDI tracks and stages unfrozen tracks");
            check(History(*f.store).undo().ok && f.gain(4) == 4 && f.gain(1) == 6 && f.gain(2) == -3,
                  "Undo restores the unfrozen track's gain without touching frozen tracks");
        }
    }
    // 2. A frozen Group's child tracks are skipped rather than failing openScope.
    {
        Fixture fg;
        fg.store->db().exec("UPDATE tracks SET parent_id=3 WHERE id=1;");
        render::FreezeCaptureSpec spec;
        identify(fg);
        spec.tracks = {3};
        spec.wholeGroups = true;
        spec.endSample = 96000;
        spec.session.sampleRate = 48000;
        spec.session.maxFrames = 512;
        spec.session.channels = 2;
        auto captured = render::captureFreezeAudio(*fg.store, spec, [](const DeviceRequest&, std::string&) {
            return std::make_unique<Synth>();
        });
        if (!captured.ready()) std::printf("Capture error: %s\n", captured.error().c_str());
        check(captured.ready(), "capture frozen group");
        if (captured.ready()) {
            auto prepared = freeze::prepareFreeze(*fg.store, std::move(captured), 0, 10);
            check(prepared.ready() && freeze::commitFreeze(*fg.store, prepared, 0).ok && fg.session.refresh(*fg.store),
                  "commit frozen group");
            const auto result = fg.session.autoGainStage(*fg.store);
            if (!result.commit.ok) std::printf("Stage error: %s\n",result.commit.error.c_str());
            check(result.commit.ok && result.tracks.size() == 1 && result.tracks[0].trackId == 2 &&
                      fg.gain(1) == 6 && std::abs(fg.gain(2) - 11.0308998699) < 0.001,
                  "autoGainStage skips children of a frozen group and stages unfrozen tracks");
        }
    }
}
void modes() {
    frozenTracksSkipped();
    Fixture small(32),large(4096);
    auto a=small.session.autoGainStage(*small.store),b=large.session.autoGainStage(*large.store);
    check(a.commit.ok && b.commit.ok && a.tracks[0].gainDb==b.tracks[0].gainDb && a.tracks[1].gainDb==b.tracks[1].gainDb,"block-size independent measurements");
    GainStageOptions o; o.measure=GainStageMeasure::IntegratedLufs;
    auto lufs=large.session.autoGainStage(*large.store,o);
    // Stereo 1 kHz -20 dBFS peak: standard K weighting gives about -20 LUFS.
    check(lufs.commit.ok && std::abs(lufs.tracks[0].measuredDb+20)<0.1,"LUFS-I K weighting and stereo calibration");
    o.measure=GainStageMeasure::GatedRms; o.targetDb=0;
    auto limited=large.session.autoGainStage(*large.store,o);
    check(limited.commit.ok && limited.tracks[0].ceilingLimited &&
          limited.tracks[0].gainDb+limited.tracks[0].peakDbTP<=-1+1e-10,"true peak overrides loudness target");
    Fixture gated(4096,0.1,false);
    GainStageOptions range; range.endSample=192000;
    auto g=gated.session.autoGainStage(*gated.store,range);
    check(g.commit.ok && std::abs(g.tracks[0].measuredDb+23.0103)<0.4,"silence gated out rather than lowering RMS by 3 dB");
    gated.store->db().exec("UPDATE clips SET gain_db=-6");
    auto clipGain=gated.session.autoGainStage(*gated.store);
    check(clipGain.commit.ok && std::abs(clipGain.tracks[0].measuredDb+29.0103)<0.001,"clip gain included in analysis");
    Fixture muted(4096);
    muted.store->db().exec("UPDATE clips SET muted=1 WHERE id=2");
    auto noNotes=muted.session.autoGainStage(*muted.store);
    check(noNotes.commit.ok && noNotes.tracks[1].silent && muted.gain(2)==-3,"instrument sound comes from MIDI clip notes");
    Fixture silent(512,0.1,false,true);
    auto s=silent.session.autoGainStage(*silent.store);
    check(s.commit.ok && s.commit.seqs.empty() && silent.gain(1)==6,"silent tracks unchanged without empty undo entry");
    o.targetDb=std::numeric_limits<double>::quiet_NaN();
    check(!silent.session.autoGainStage(*silent.store,o).commit.ok,"nonfinite target rejected");
    Fixture missing;
    missing.store->db().exec("UPDATE media_files SET rel_path='missing.wav'");
    check(!missing.session.autoGainStage(*missing.store).commit.ok && missing.gain(1)==6 && missing.gain(2)==-3,
          "missing media fails atomically");

    for (const double badDb : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        InputGainNode gain;
        gain.setDb(badDb);
        std::array<float, 32> inL{}, inR{}, outL{}, outR{};
        inL.fill(0.25f);
        inR.fill(-0.25f);
        const float* ins[2] = {inL.data(), inR.data()};
        float* outs[2] = {outL.data(), outR.data()};
        NodeIo io{};
        io.in = ins;
        io.out = outs;
        io.channels = 2;
        io.frames = 32;
        io.sampleRate = 48000.0;
        gain.process(io);
        bool allFinite = true;
        for (std::size_t i = 0; i < 32; ++i)
            allFinite = allFinite && std::isfinite(outL[i]) && std::isfinite(outR[i]);
        check(allFinite, "InputGainNode::setDb guards non-finite values");
    }
}
}
int main(int argc, char** argv) {
    std::setvbuf(stdout,nullptr,_IONBF,0);
    if(argc==2 && std::string(argv[1])=="--placement") placement();
    else { transaction(); overriddenInstrument(); modes(); firstBlockMeasurement(); placement(); rackTracks(); stale(); }
    std::printf("%s -- %d checks, %d failures\n",failures?"FAIL":"PASS",checks,failures);
    return failures?1:0;
}
