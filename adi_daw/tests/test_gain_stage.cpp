// SPDX-License-Identifier: GPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/engine/session.hpp"
#include "adi/audio/wav_file.hpp"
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
    const device::DeviceIdentity& identity() const noexcept override { return id; }
    bool loaded() const noexcept override { return true; }
    EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
    void process(const NodeIo& io) noexcept override {
        for(const auto& e : io.events) {
            if(e.type==EventType::NoteOn) active=true;
            if(e.type==EventType::NoteOff) active=false;
        }
        for(int i=0;i<io.frames;++i) for(int c=0;c<io.channels;++c)
            io.out[c][io.blockOffset+i]=static_cast<float>((active ? 0.05 : 0.0)*std::sin(2*std::numbers::pi*1000*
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
void measureOnLateTempoLeadIn() {
    for (const bool savedAtZero : {false,true}) {
        Fixture f(512, .1, false);
        auto& db = f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(46126080,60,0);"
                "UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,"
                "pos_ticks=17297280,length_ticks=5765760 WHERE id=1;");
        if (savedAtZero) db.exec("INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,0)");
        const auto path = f.store->path();
        if (!f.store->close()) throw std::runtime_error("close the gain-stage project");
        f.store.reset();
        StoreError error{};
        f.store = Store::open(path,error);
        if (!f.store) throw std::runtime_error("reopen the gain-stage project");
        Session session;
        if (!session.load(*f.store,{}, {2,48000,512})) throw std::runtime_error(session.error());
        const auto automatic = session.autoGainStage(*f.store);
        const auto journal = OpJournal(*f.store).recent();
        // At 60 BPM the one-quarter clip occupies physical frames 144000–191999.
        GainStageOptions range;
        range.endSample = 192000;
        const auto exact = session.autoGainStage(*f.store,range);
        const bool sawSignal = exact.commit.ok && !exact.tracks.empty() && exact.tracks[0].trackId==1 && !exact.tracks[0].silent;
        check(sawSignal,"the independent physical range hears the saved musical clip");
        const bool audible = automatic.commit.ok && !automatic.tracks.empty() &&
                             automatic.tracks[0].trackId==1 && !automatic.tracks[0].silent;
        const auto autoDb = audible ? automatic.tracks[0].measuredDb : 0;
        const auto explicitDb = sawSignal ? exact.tracks[0].measuredDb : 0;
        std::printf("Gain Stage saved at zero %d: default audible %d, %.6f/%.6f dBFS\n",
                    savedAtZero,audible,autoDb,explicitDb);
        check(audible && sawSignal && autoDb==explicitDb &&
              automatic.tracks[0].peakDbTP==exact.tracks[0].peakDbTP,
              "default gain staging measures the whole clip on the actual playback lead-in");
        check(automatic.commit.ok && automatic.commit.seqs.size()==1 &&
              journal.size()==1 && journal[0].opType=="mixer.setInputGain",
              "the default measurement commits only the measured track gain");
    }
}
void measureExclusiveArrangementEnd() {
    constexpr auto quarter=textproj::kPPQ;
    constexpr std::uint32_t rate=48000, last=24000;
    for (const bool musical : {false,true}) {
        for (const bool roundsUp : {false,true}) {
            Fixture f(512,.1,false);
            std::vector<float> pcm(last*2);
            for (std::size_t sample=0;sample<last;++sample) {
                const auto amplitude=sample<4800 ? .375f : .125f;
                pcm[sample*2]=amplitude;
                pcm[sample*2+1]=-amplitude;
            }
            {
                audio::WavWriter writer(f.dir.path()/"window.wav",rate,2,audio::WavFormat::Float32);
                writer.write(pcm.data(),last);
                writer.close();
            }
            {
                auto& db=f.store->db();
                db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
                        "UPDATE media_files SET rel_path='window.wav'; UPDATE audio_clips SET src_len_frames=24000");
                if (musical) {
                    SQLite::Statement row(db,"UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=0,length_ticks=?");
                    row.bind(1,quarter-(roundsUp ? 60 : 180));
                    row.exec();
                } else {
                    SQLite::Statement row(db,"UPDATE clips SET length_ns=?");
                    row.bind(1,static_cast<std::int64_t>(roundsUp ? 499994792 : 499984375));
                    row.exec();
                }
            }
            const auto path=f.store->path();
            if (!f.store->close()) throw std::runtime_error("close the fractional-end gain stage project");
            f.store.reset();
            StoreError error{};
            f.store=Store::open(path,error);
            if (!f.store) throw std::runtime_error(toString(error));
            Session session;
            if (!session.load(*f.store,{}, {2,rate,512})) throw std::runtime_error(session.error());
            const auto automatic=session.autoGainStage(*f.store);
            GainStageOptions range;
            range.endSample=last-(roundsUp ? 0 : 1);
            const auto explicitEnd=session.autoGainStage(*f.store,range);
            range.endSample=last;
            const auto containsNextWindow=session.autoGainStage(*f.store,range);
            const auto heard=[](const GainStageResult& result) {
                return result.commit.ok && !result.tracks.empty() && !result.tracks.front().silent;
            };
            check(heard(automatic) && heard(explicitEnd) && heard(containsNextWindow),
                  "all three physical measurement endpoints hear the synthetic stereo track");
            if (!heard(automatic) || !heard(explicitEnd) || !heard(containsNextWindow)) continue;
            const auto& expected=explicitEnd.tracks.front();
            const auto& actual=automatic.tracks.front();
            const auto nextDb=containsNextWindow.tracks.front().measuredDb;
            std::printf("Gain range musical %d, rounds up %d: automatic %.8f, physical %.8f, full window %.8f dBFS\n",
                        musical,roundsUp,actual.measuredDb,expected.measuredDb,nextDb);
            if (!roundsUp) {
                constexpr auto firstWindowMean=(.375*.375+3*.125*.125)/4;
                check(std::abs(expected.measuredDb-10*std::log10(firstWindowMean))<.0001 &&
                          nextDb<expected.measuredDb-1,
                      "one added silent frame changes the number of complete measurement windows");
            }
            check(actual.measuredDb==expected.measuredDb && actual.peakDbTP==expected.peakDbTP,
                  "the automatic range ends on the actual exclusive Arrangement frame");
        }
    }
}
void measureExclusiveEndAfterTempoStep() {
    constexpr std::uint32_t rate=44'100;
    constexpr auto quarter=textproj::kPPQ;
    constexpr std::int64_t after=70'928, last=22'593, begin=last-rate/2;
    static_assert(after*rate*2==(2*last-rate-1)*quarter);
    Fixture f(512,.1,false);
    constexpr std::uint32_t frames=23'000;
    std::vector<float> pcm(frames*2);
    for (std::size_t sample=0;sample<frames;++sample) {
        const auto amplitude=sample<static_cast<std::size_t>(begin)+rate/10 ? .375f : .125f;
        pcm[sample*2]=amplitude;
        pcm[sample*2+1]=-amplitude;
    }
    {
        audio::WavWriter writer(f.dir.path()/"step-window.wav",rate,2,audio::WavFormat::Float32);
        writer.write(pcm.data(),frames);
        writer.close();
    }
    {
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(5765760,60);"
                "UPDATE media_files SET rel_path='step-window.wav'; UPDATE audio_clips SET src_len_frames=23000");
        SQLite::Statement row(db,"UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=0,length_ticks=?");
        row.bind(1,quarter+after);
        row.exec();
    }
    const auto path=f.store->path();
    if (!f.store->close()) throw std::runtime_error("close the saved tempo-step gain project");
    f.store.reset();
    StoreError error{};
    f.store=Store::open(path,error);
    if (!f.store) throw std::runtime_error(toString(error));
    Session session;
    if (!session.load(*f.store,{}, {2,rate,512})) throw std::runtime_error(session.error());
    GainStageOptions range;
    range.beginSample=begin;
    const auto automatic=session.autoGainStage(*f.store,range);
    range.endSample=last;
    const auto complete=session.autoGainStage(*f.store,range);
    --range.endSample;
    const auto shortWindow=session.autoGainStage(*f.store,range);
    const auto level=[](const GainStageResult& result) {
        if (!result.commit.ok || result.tracks.empty() || result.tracks.front().silent)
            throw std::runtime_error("measure the reopened tempo-step gain fixture");
        return result.tracks.front().measuredDb;
    };
    const auto full=level(complete), early=level(shortWindow), actual=level(automatic);
    std::printf("Gain range mixed tempo End: automatic %.8f, exact %.8f, early %.8f dBFS\n",actual,full,early);
    check(early>full+1,"the exact end includes the complete gate window after a real tempo step");
    check(actual==full && automatic.tracks.front().peakDbTP==complete.tracks.front().peakDbTP,
          "automatic gain and the independent exact mixed-step End measure the same signed stereo");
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
void modes() {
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
}
}
int main(int argc, char** argv) {
    std::setvbuf(stdout,nullptr,_IONBF,0);
    if(argc==2 && std::string(argv[1])=="--placement") placement();
    else if(argc==2 && std::string(argv[1])=="--exclusive-end") measureExclusiveArrangementEnd();
    else if(argc==2 && std::string(argv[1])=="--mixed-step-end") measureExclusiveEndAfterTempoStep();
    else { transaction(); modes(); measureOnLateTempoLeadIn(); measureExclusiveArrangementEnd(); measureExclusiveEndAfterTempoStep(); firstBlockMeasurement(); placement(); stale(); }
    std::printf("%s -- %d checks, %d failures\n",failures?"FAIL":"PASS",checks,failures);
    return failures?1:0;
}
