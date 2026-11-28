// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/engine/session.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/media/blake3.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/digest.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <numbers>
namespace {std::atomic<unsigned> allocations{0},frees{0};}
#if defined(__GNUC__) && !defined(__clang__)
#define ADI_TEST_NOINLINE __attribute__((noinline))
#else
#define ADI_TEST_NOINLINE
#endif
ADI_TEST_NOINLINE void* operator new(std::size_t n){if(adi::audio::onAudioThread)++allocations;if(void* p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
ADI_TEST_NOINLINE void* operator new[](std::size_t n){return operator new(n);}
ADI_TEST_NOINLINE void operator delete(void* p)noexcept{if(p && adi::audio::onAudioThread)++frees;std::free(p);}
ADI_TEST_NOINLINE void operator delete[](void* p)noexcept{operator delete(p);}
ADI_TEST_NOINLINE void operator delete(void* p,std::size_t)noexcept{operator delete(p);}
ADI_TEST_NOINLINE void operator delete[](void* p,std::size_t)noexcept{operator delete(p);}
// Nothrow allocations use the same counted malloc/free pair under sanitizers.
ADI_TEST_NOINLINE void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try { return ::operator new(n); } catch (...) { return nullptr; }
}
ADI_TEST_NOINLINE void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    try { return ::operator new[](n); } catch (...) { return nullptr; }
}
ADI_TEST_NOINLINE void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
ADI_TEST_NOINLINE void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete[](p); }
#undef ADI_TEST_NOINLINE
namespace {
using namespace adi;using namespace adi::engine;constexpr auto q=textproj::kPPQ;
int checks=0,failures=0;void check(bool good,const char* label){++checks;if(!good){++failures;std::printf("FAIL: %s\n",label);}}
struct Heard{EventType type{};std::int64_t sample=0;};
struct Recorder final:device::DeviceInstance {
    device::DeviceIdentity id;TransportInfo last{};std::array<Heard,64> heard{};std::size_t count=0;std::int64_t clock=0;
    const device::DeviceIdentity& identity()const noexcept override{return id;}
    bool loaded()const noexcept override{return true;}
    bool processesDouble()const noexcept override{return true;}
    EventFlow eventFlow()const noexcept override{return EventFlow::Consume;}
    std::int64_t tailSamples()const noexcept override{return kInfiniteTail;}
    void process(const NodeIo& io)noexcept override{
        if(io.transport)last=*io.transport;
        for(const auto& event:io.events)if((event.type==EventType::NoteOn || event.type==EventType::NoteOff) && count<heard.size())heard[count++]={event.type,clock+event.frame};
        for(int c=0;c<io.channels;++c)for(int f=0;f<io.frames;++f){const auto at=io.blockOffset+f;if(io.wide())io.out64[c][at]=0;else io.out[c][at]=0;}
    }
};
struct Project {
    test::TempDirectory temp{"external_tempo","project"};std::unique_ptr<Store> store;Recorder* recorder=nullptr;
    Project(){StoreError error{};store=Store::createEmpty(temp.path()/"song.adi",error);if(!store)throw std::runtime_error("project");
        std::vector<float> samples(96000);for(std::size_t i=0;i<48000;++i){samples[i*2]=static_cast<float>(.3*std::sin(2*std::numbers::pi*440*static_cast<double>(i)/48000));samples[i*2+1]=static_cast<float>(.2*std::sin(2*std::numbers::pi*660*static_cast<double>(i)/48000));}
        {audio::WavWriter writer(temp.path()/"source.wav",48000,2,audio::WavFormat::Float32);writer.write(samples.data(),48000);writer.close();}
        auto& db=store->db();db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Warp',0),(2,'midi','Notes',1),(9,'master','Main',2); INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.external-tempo','Recorder','instrument'); INSERT INTO device_chains(id,track_id) VALUES(1,2); INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Recorder'); DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(5765760,240,0); INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(1,'pending-fixture-hash','source.wav','wav',48000,2,48000); INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(7,1,'audio',0,5765760,11531520),(8,2,'midi',0,5765760,11531520); INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode) VALUES(7,1,48000,1,'re-pitch'); INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(7,0,1000000000); INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value,enabled) VALUES(1,'track',1,'volume',0,'real',0,1)");
        {const auto identity=media::blake3File(temp.path()/"source.wav");if(!identity)throw std::runtime_error("source hash");SQLite::Statement hash(db,"UPDATE media_files SET hash_blake3=? WHERE id=1");hash.bind(1,identity.hex);hash.exec();}
        const auto map=audio::writeWarpMap(std::array<WarpMarker,2>{WarpMarker{0,0},WarpMarker{48000,2*q}},48000);{SQLite::Statement put(db,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");put.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));put.exec();}
        NoteRecord note{};note.start_ticks=q/4;note.dur_ticks=q/2;note.note_id=42;note.key=60;note.channel=1;note.vel_on=100;note.vel_off=40;note.probability=10000;
        if(!store->putEventStream(8,"notes",writeStream<NoteRecord>(FourCC::Notes,std::array<NoteRecord,1>{note})))throw std::runtime_error("ANOT");
        std::array<AutomationPoint,2> points{};points[0].point_id=1;points[0].time=0;points[0].value=-18;points[0].curve=1;points[1].point_id=2;points[1].time=4*q;points[1].value=0;points[1].curve=1;
        if(!store->putAutomationData(1,std::nullopt,writeStream<AutomationPoint>(FourCC::Automation,points)))throw std::runtime_error("AAUT");
    }
    DeviceLoader loader(){return [this](const DeviceRequest&,std::string&)->std::unique_ptr<device::DeviceInstance>{auto value=std::make_unique<Recorder>();recorder=value.get();return value;};}
};
void load(Project& project,Session& session,SessionSpec spec){session.graph().setFadeFrames(0);if(!session.load(*project.store,project.loader(),spec))throw std::runtime_error(session.error());if(!session.problems().empty())throw std::runtime_error(session.problems().front());session.transport().play();}
std::vector<double> render(Project& project,Session& session,double rate,Precision width,std::size_t frames) {
    (void)rate;std::vector<double> pcm(frames*2);std::array<float,512> narrow{};std::array<double,512> wide{};float* channels[]{narrow.data(),narrow.data()+256};double* channels64[]{wide.data(),wide.data()+256};
    const auto a=allocations.load(),f=frees.load(),io=audio::callbackFileIo.load();for(std::size_t first=0;first<frames;first+=256){const auto count=static_cast<std::int32_t>(std::min<std::size_t>(256,frames-first));if(!session.clips()->prime(std::chrono::seconds(10)))throw std::runtime_error("prime");project.recorder->clock=static_cast<std::int64_t>(first);AudioIo block;block.frames=count;block.numOut=2;if(width==Precision::Float64)block.out64=channels64;else block.out=channels;{audio::CallbackScope scope;session.process(block);}for(std::size_t i=0;i<static_cast<std::size_t>(count);++i){pcm[(first+i)*2]=width==Precision::Float64?wide[i]:narrow[i];pcm[(first+i)*2+1]=width==Precision::Float64?wide[256+i]:narrow[256+i];}}
    check(a==allocations.load() && f==frees.load() && io==audio::callbackFileIo.load() && session.clips()->readErrors()==0 && session.clips()->underrunSamples()==0,"coherent external/reference Session callbacks have zero allocation/free/file I/O and ready PCM");return pcm;
}
void preservesLateFirstTempo() {
    Project project;
    auto& db = project.store->db();
    db.exec("DELETE FROM tempo_map");
    SQLite::Statement tempo(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(?,90,0)");
    tempo.bind(1, 8*q);
    tempo.exec();

    Session session;
    constexpr double rate = 48000;
    constexpr auto width = Precision::Float32;
    load(project, session, {2,rate,256});
    (void)render(project, session, rate, width, 1);
    session.transport().locate(0);
    check(session.setExternalTempoAt(*project.store, 140, 4*q),
          "perform a new tempo before the first stored tempo point");
    (void)render(project, session, rate, width, 128000);
    const auto& noteOn = project.recorder->heard[0];
    const auto& noteOff = project.recorder->heard[1];
    std::printf("Late first tempo: note on %lld, note off %lld, prefix %.0f BPM\n",
                static_cast<long long>(noteOn.sample), static_cast<long long>(noteOff.sample),
                project.recorder->last.bpm);
    check(project.recorder->count == 2 && noteOn.sample == 40000 && noteOff.sample == 56000 &&
          project.recorder->last.bpm == 90,
          "a performed tempo leaves the 90 BPM authored prefix and both MIDI edges in place");
    (void)render(project, session, rate, width, 1);
    check(project.recorder->last.timelineSample == 128000 && project.recorder->last.bpm == 140,
          "the tempo change is heard at the original 90 BPM bar boundary");
}
// Independent integral of the 90->180 ramp that an authored successor
// gives to the saved curve. The terminal control instead holds 90 BPM.
long double terminalPrefixSeconds(long double into, int curve, bool hasSuccessor) {
    if (!hasSuccessor) return .5L + into * 60 / 90;
    const auto secondsPerQuarter = [curve](long double quarters) {
        const auto x = quarters / 3;
        constexpr long double tension = .65L;
        if (curve == 1) return 60 / (90 + 90 * x);
        // Invert the quadratic Bézier's horizontal curve by bisection.
        long double lo = 0, hi = 1;
        for (int i = 0; i < 56; ++i) {
            const auto s = (lo + hi) * .5L;
            if (s + tension * s * (1 - s) < x) lo = s;
            else hi = s;
        }
        const auto s = (lo + hi) * .5L;
        return 60 / (90 + 90 * (s - tension * s * (1 - s)));
    };
    constexpr int intervals = 128;
    const auto step = into / intervals;
    auto sum = secondsPerQuarter(0) + secondsPerQuarter(into);
    for (int i = 1; i < intervals; ++i)
        sum += (i % 2 == 0 ? 2 : 4) * secondsPerQuarter(i * step);
    return .5L + sum * step / 3;
}

void preservesTerminalTempoCurve() {
    for (const double rate : {44100.,48000.,96000.}) {
        for (const int curve : {1,2}) {
            for (const bool hasSuccessor : {false,true}) {
                Project project;
                auto& db = project.store->db();
                db.exec("DELETE FROM clips WHERE id=7");
                {
                    SQLite::Statement tail(db, "UPDATE tempo_map SET bpm=90,curve=?,tension=.65 WHERE pos_ticks=?");
                    tail.bind(1, curve);
                    tail.bind(2, q);
                    tail.exec();
                    if (hasSuccessor) {
                        SQLite::Statement next(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(?,180,0)");
                        next.bind(1, 4*q);
                        next.exec();
                    }
                }
                if (!project.store->close()) throw std::runtime_error("close saved tempo fixture");
                project.store.reset();
                StoreError openError{};
                project.store = Store::open(project.temp.path()/"song.adi", openError);
                if (!project.store) throw std::runtime_error("reopen saved tempo fixture");
                const auto original = digestProject(*project.store).text;
                const auto changes = sqlite3_total_changes(project.store->db().getHandle());
                Session session;
                constexpr auto width = Precision::Float32;
                load(project,session,{2,rate,256});
                const auto frame = [&](long double quarters) {
                    return static_cast<std::int64_t>(
                        std::llround(terminalPrefixSeconds(quarters,curve,hasSuccessor) * rate));
                };
                const auto on = frame(.25L), off = frame(.75L), cut = frame(1);
                {
                    auto block = session.beginRender();
                    check(block.sampleAtTick(2*q) == cut && block.sampleAtTick(q+q/4) == on,
                          "the reopened authored clock agrees with the independent prefix");
                }
                (void)render(project,session,rate,width,1);
                check(session.setExternalTempoAt(*project.store,140,2*q),
                      "prepare a private performed event across the saved curve");
                std::int64_t projected = 0;
                {
                    auto block = session.beginRender();
                    projected = block.sampleAtTick(2*q);
                    const auto next = std::llround((terminalPrefixSeconds(1,curve,hasSuccessor) + 60.L/140) * rate);
                    check(projected == cut && block.sampleAtTick(3*q) == next &&
                          block.sampleAtTick(q+q/4) == on && block.sampleAtTick(q+3*q/4) == off,
                          "performed tempo preserves the exact prefix and starts at the original cut");
                    check(block.bpmAtTick(2*q) == 140 && hasSuccessor == (block.bpmAtTick(q+q/4) > 90),
                          "the effective map keeps genuine ramps and holds a terminal curve");
                }
                const auto first = std::llround(rate*.5);
                session.transport().locate(first);
                (void)render(project,session,rate,width,static_cast<std::size_t>(cut-first-1));
                (void)render(project,session,rate,width,1);
                const auto& recorder = *project.recorder;
                const auto previous = recorder.last;
                (void)render(project,session,rate,width,1);
                check(previous.timelineSample == cut-1 && previous.bpm < 140 &&
                      recorder.last.timelineSample == cut && recorder.last.bpm == 140,
                      "the native device first hears the performed tempo on the exact cut");
                const auto heardOn = first + recorder.heard[0].sample;
                const auto heardOff = first + recorder.heard[1].sample;
                std::printf("Saved tempo %.0f Hz curve %d successor %d: cut %lld/%lld MIDI %lld/%lld expected %lld/%lld\n",
                            rate,curve,hasSuccessor,static_cast<long long>(projected),static_cast<long long>(cut),
                            static_cast<long long>(heardOn),static_cast<long long>(heardOff),
                            static_cast<long long>(on),static_cast<long long>(off));
                check(recorder.count == 2 && recorder.heard[0].type == EventType::NoteOn &&
                      recorder.heard[1].type == EventType::NoteOff && heardOn == on && heardOff == off,
                      "the native device hears the original note-on and note-off samples");
                check(digestProject(*project.store).text == original &&
                      sqlite3_total_changes(project.store->db().getHandle()) == changes,
                      "private performance keeps the saved curve, successor and journal intact");
            }
        }
    }
}

void coherent() {
    for(double rate:{44100.,48000.})for(auto width:{Precision::Float32,Precision::Float64}){
        Project project,reference;reference.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,0)");const auto original=digestProject(*project.store).text;const auto changes=sqlite3_total_changes(project.store->db().getHandle());
        Session session,expected;SessionSpec spec{2,rate,256};spec.precision=width;spec.externalTempoBpm=60;load(project,session,spec);spec.externalTempoBpm.reset();load(reference,expected,spec);
        check(session.model().tempo.size()==2 && session.model().tempo[0].bpm==120 && session.model().tempo[1].bpm==240,"external performance generation preserves the raw authored model tempo events");
        const auto frames=static_cast<std::size_t>(rate*3.1);const auto heard=render(project,session,rate,width,frames),wanted=render(reference,expected,rate,width,frames);check(heard==wanted && std::any_of(heard.begin(),heard.end(),[](double value){return value!=0;}),"actual Warp PCM and track automation match a native constant-tempo project at both widths/rates");
        const auto begin=static_cast<std::size_t>(rate);check(std::all_of(heard.begin(),heard.begin()+static_cast<std::ptrdiff_t>(begin*2),[](double value){return value==0;}) && std::all_of(heard.begin()+static_cast<std::ptrdiff_t>(static_cast<std::size_t>(rate*3)*2),heard.end(),[](double value){return value==0;}),"external Warp placement begins at one second and its two musical beats end at three seconds");
        const auto& recorder=*project.recorder;check(recorder.count==2 && recorder.heard[0].type==EventType::NoteOn && recorder.heard[0].sample==std::llround(rate*1.25) && recorder.heard[1].type==EventType::NoteOff && recorder.heard[1].sample==std::llround(rate*1.75),"actual native MIDI note boundaries follow the same externally prepared tempo");
        check(recorder.last.bpm==60 && recorder.last.timelineSample>static_cast<std::int64_t>(rate*3),"actual instrument TransportInfo follows external tempo even past the authored tempo change");
        check(digestProject(*project.store).text==original && sqlite3_total_changes(project.store->db().getHandle())==changes && project.store->db().execAndGet("SELECT count(*) FROM ops").getInt()==0,"external preparation and playback change no authored rows or journal entries");
        project.store->db().exec("UPDATE tempo_map SET bpm=333");check(session.refresh(*project.store),"project refresh retains the selected external performance clock");session.prepare(rate,256);session.transport().locate(0);expected.transport().locate(0);project.recorder->count=reference.recorder->count=0;
        check(render(project,session,rate,width,frames)==render(reference,expected,rate,width,frames),"refresh ignores authored tempo automation for every external playback consumer");
        const auto grantedRate=rate==44100?48000.:44100.;session.prepare(grantedRate,256);expected.prepare(grantedRate,256);session.transport().locate(0);expected.transport().locate(0);project.recorder->count=reference.recorder->count=0;
        check(render(project,session,grantedRate,width,static_cast<std::size_t>(grantedRate*3.1))==render(reference,expected,grantedRate,width,static_cast<std::size_t>(grantedRate*3.1)) && project.recorder->last.bpm==60,"actual driver rate re-preparation preserves coherent external audio and clock timing");
        check(project.recorder->count==2 && project.recorder->heard[0].sample==std::llround(grantedRate*1.25) && project.recorder->heard[1].sample==std::llround(grantedRate*1.75),"MIDI re-preparation uses the actual newly granted rate and the retained external tempo");rate=grantedRate;
        OpRequest loop;loop.opType="transport.setLoop";loop.payload={{"on",true},{"start",q},{"end",2*q}};check(OpJournal(*project.store).commit(loop).ok && OpJournal(*reference.store).commit(loop).ok && session.refresh(*project.store) && expected.refresh(*reference.store),"native saved musical loop publishes under the external performance tempo");session.transport().locate(0);expected.transport().locate(0);project.recorder->count=reference.recorder->count=0;const auto loopFrames=static_cast<std::size_t>(rate*2.25);
        check(render(project,session,rate,width,loopFrames)==render(reference,expected,rate,width,loopFrames) && session.transport().position()==std::llround(rate*1.25),"musical loop boundaries and repeated native playback use the coherent external clock");
    }
}
void refusal() {
    Project project;const auto original=digestProject(*project.store).text;const auto nan=std::numeric_limits<double>::quiet_NaN();for(double bpm:std::array<double,5>{0,19,1000,nan,std::numeric_limits<double>::infinity()}){Session candidate;SessionSpec spec;spec.externalTempoBpm=bpm;check(!candidate.load(*project.store,{},spec),"invalid external tempo refuses a native Session generation");spec.externalTempoBpm.reset();check(candidate.load(*project.store,project.loader(),spec),"invalid external choice does not poison later valid native loading");}
    Session offline;SessionSpec invalid;invalid.performanceState=false;invalid.externalTempoBpm=60;check(!offline.load(*project.store,{},invalid),"external performance tempo cannot accidentally alter an offline render generation");const auto prior=offline.error();invalid.performanceState=true;
    unsigned sql=0;sqlite3_trace_v2(project.store->db().getHandle(),SQLITE_TRACE_STMT,[](unsigned,void* context,void*,void*){if(audio::onAudioThread)++*static_cast<unsigned*>(context);return 0;},&sql);const auto a=allocations.load(),f=frees.load(),io=audio::callbackFileIo.load();bool accepted=false;{audio::CallbackScope scope;accepted=offline.load(*project.store,{},invalid);}sqlite3_trace_v2(project.store->db().getHandle(),0,nullptr,nullptr);
    check(!accepted && offline.error()==prior && sql==0 && a==allocations.load() && f==frees.load() && io==audio::callbackFileIo.load(),"native load refuses callback use before SQL/allocation/free/I/O or diagnostic mutation");check(digestProject(*project.store).text==original,"all rejected native generation choices preserve authored project state");
}
void frozen() {
    Project project;render::FreezeCaptureSpec spec;spec.tracks={1};spec.endSample=96000;spec.session={2,48000,256};auto capture=render::captureFreezeAudio(*project.store,spec,project.loader());check(capture.ready(),"actual native freeze capture prepares an absolute-time cache");if(!capture.ready())return;
    auto prepared=freeze::prepareFreeze(*project.store,capture,0,100);const bool committed=prepared.ready() && freeze::commitFreeze(*project.store,prepared,0).ok;check(committed,"actual native freeze installs its fingerprinted audio cache");if(!committed)return;
    const auto original=digestProject(*project.store).text;Session candidate;SessionSpec external;external.externalTempoBpm=60;check(!candidate.load(*project.store,project.loader(),external) && candidate.error().find("unfreeze")!=std::string::npos && digestProject(*project.store).text==original,"external tempo refuses existing absolute-time frozen material without silently changing its timing or source");
}
}
int main(){try{coherent();preservesLateFirstTempo();preservesTerminalTempoCurve();refusal();frozen();}catch(const std::exception& e){++failures;std::printf("EXCEPTION: %s\n",e.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
