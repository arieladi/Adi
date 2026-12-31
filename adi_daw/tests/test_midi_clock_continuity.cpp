// SPDX-License-Identifier: AGPL-3.0-or-later
#include "test_groups.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/blob.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/engine/midi_clips.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "chain_mix_fixture.hpp"
#include "adi/textproj.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace {std::atomic<unsigned> allocations{0},frees{0};}
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#define ADI_TEST_COUNT_REPLACED_DELETE
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(adi::audio::onAudioThread)++allocations;
}
void adi::test::countReplacedDelete(void* p) noexcept {
    if(p && adi::audio::onAudioThread)++frees;
}

namespace {
using namespace adi;
using namespace adi::engine;
constexpr auto q=textproj::kPPQ;
int checks=0,failures=0;
void check(bool good,const char* label){++checks;if(!good){++failures;std::printf("FAIL: %s\n",label);}}
struct Heard {Event event;std::int64_t sample=0;};
struct Instrument final:device::DeviceInstance {
    device::DeviceIdentity identity_;
    std::array<Heard,512> heard{};
    std::array<std::uint64_t,128> voices{};
    bool sustainTail=false;
    std::int32_t delaySamples=0;
    std::array<double,256> history{};
    std::size_t head=0;
    std::int32_t latencySamples()const noexcept override{return delaySamples;}
    std::size_t count=0;
    std::int64_t clock=0;
    const device::DeviceIdentity& identity()const noexcept override{return identity_;}
    bool loaded()const noexcept override{return true;}
    bool processesDouble()const noexcept override{return true;}
    EventFlow eventFlow()const noexcept override{return EventFlow::Consume;}
    std::int64_t tailSamples()const noexcept override{return kInfiniteTail;}
    void process(const NodeIo& io)noexcept override {
        for(const auto& event:io.events)if(count<heard.size())heard[count++]={event,clock+event.frame};
        for(std::int32_t i=0;i<io.frames;++i) {
            const auto at=io.blockOffset+i;
            for(const auto& event:io.events)if(event.frame==at) {
                if(event.type==EventType::NoteOn) {
                    for(auto& voice:voices)if(!voice){voice=event.noteId;break;}
                } else if(event.type==EventType::NoteOff) {
                    for(auto& voice:voices)if(voice==event.noteId)voice=0;
                }
            }
            const bool ringing=sustainTail && count!=0;
            auto value=(ringing || std::any_of(voices.begin(),voices.end(),[](auto voice){return voice!=0;}))?0.25:0.;
            if(delaySamples>0){
                std::swap(value,history[head]);
                head=(head+1)%static_cast<std::size_t>(delaySamples);
            }
            for(std::int32_t channel=0;channel<io.channels;++channel) {
                if(io.wide())io.out64[channel][at]=value;
                else io.out[channel][at]=static_cast<float>(value);
            }
        }
    }
    std::size_t events(EventType type)const {
        return static_cast<std::size_t>(std::count_if(heard.begin(),heard.begin()+static_cast<std::ptrdiff_t>(count),
            [=](const auto& value){return value.event.type==type;}));
    }
};
// A wet-only echo exposes the instrument's envelope one block later. Choking
// the chain output instead of its voice would silence the echo as well.
struct DrumEcho final : device::DeviceInstance {
    device::DeviceIdentity identity_;
    std::array<double, 128> history{};
    std::size_t next = 0;
    const device::DeviceIdentity& identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    bool processesDouble() const noexcept override { return true; }
    EventFlow eventFlow() const noexcept override { return EventFlow::Through; }
    std::int64_t tailSamples() const noexcept override { return 128; }
    void process(const NodeIo& io) noexcept override {
        for (std::int32_t i = 0; i < io.frames; ++i) {
            const auto at = io.blockOffset + i;
            const auto delayed = history[next];
            history[next] = io.wide() ? (io.in64 ? io.in64[0][at] : 0.) : (io.in ? io.in[0][at] : 0.f);
            next = (next + 1) % history.size();
            for (std::int32_t c = 0; c < io.channels; ++c) {
                if (io.wide()) io.out64[c][at] = delayed;
                else io.out[c][at] = static_cast<float>(delayed);
            }
        }
    }
};
struct Delay final:device::DeviceInstance {
    device::DeviceIdentity identity_;
    EventFlow flow=EventFlow::Through;
    explicit Delay(EventFlow value=EventFlow::Through):flow(value){}
    const device::DeviceIdentity& identity()const noexcept override{return identity_;}
    bool loaded()const noexcept override{return true;}
    bool processesDouble()const noexcept override{return true;}
    EventFlow eventFlow()const noexcept override{return flow;}
    std::int32_t latencySamples()const noexcept override{return 512;}
    void process(const NodeIo& io)noexcept override {
        for(std::int32_t channel=0;channel<io.channels;++channel) {
            if(io.wide())std::fill_n(io.out64[channel]+io.blockOffset,io.frames,0.);
            else std::fill_n(io.out[channel]+io.blockOffset,io.frames,0.f);
        }
    }
};
struct Project {
    test::TempDirectory temp{"midi_clock_continuity","session"};
    std::unique_ptr<Store> store;
    Project() {
        StoreError error{};store=Store::createEmpty(temp.path()/"session.adi",error);
        if(!store)throw std::runtime_error("create session");
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Keys',0),(9,'master','Main',1); INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','continuity','Test','instrument'); INSERT INTO device_chains(id,track_id) VALUES(1,1); INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Test'); INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(1,1,'midi',0,0,23063040); DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0)");
        write({note(42)});
    }
    static NoteRecord note(std::uint64_t id,std::int64_t start=0,std::int64_t duration=q) {
        NoteRecord n{};n.note_id=id;n.start_ticks=start;n.dur_ticks=duration;n.key=60;n.channel=3;
        n.vel_on=100;n.vel_off=40;n.probability=10000;return n;
    }
    void write(std::initializer_list<NoteRecord> notes) {
        const std::vector<NoteRecord> data(notes);
        if(!store->putEventStream(1,"notes",writeStream<NoteRecord>(FourCC::Notes,data)))throw std::runtime_error("write notes");
    }
};
struct Fixture : Project {
    Session session;
    Instrument* instrument=nullptr;
    std::array<Instrument*,4> instruments{};
    Precision width;
    int blockFrames;
    std::int64_t clock=0;
    unsigned loads=0;
    std::int32_t drumLatency=0;
    std::array<float,1024> narrow{};
    std::array<double,1024> wide{};
    explicit Fixture(Precision precision,int frames=100):width(precision),blockFrames(frames) {}
    void pedal(bool on) {
        const std::array<controllers::Point,1> points{{{0,0,on?1.:0.,0,0,0}}};
        const auto prepared=controllers::prepareWrite(*store,1,3,64,points);
        if(!prepared.ok || !controllers::commitPrepared(*store,prepared).ok)throw std::runtime_error("write sustain");
    }
    void ramp() {
        const std::array<controllers::Point,2> points{{{0,0,0,0,1,0},{0,q,1,0,1,0}}};
        const auto prepared=controllers::prepareWrite(*store,1,3,7,points);
        if(!prepared.ok || !controllers::commitPrepared(*store,prepared).ok)throw std::runtime_error("write ramp");
    }
    void delay(bool twice=false) {
        store->db().exec("UPDATE devices SET ord=1; INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,1,0,1,'Delay')");
        if(twice)store->db().exec("UPDATE devices SET ord=2 WHERE id=1; INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,1,1,1,'Delay 2')");
    }
    void load() {
        SessionSpec spec{2,48000,blockFrames,width};
        if(!session.load(*store,[this](const DeviceRequest& request,std::string&)->std::unique_ptr<device::DeviceInstance>{
            if(request.device->name.starts_with("Delay"))return std::make_unique<Delay>();
            if(request.device->name=="Stop")return std::make_unique<Delay>(EventFlow::Stop);
            if(request.device->name=="Drum Echo")return std::make_unique<DrumEcho>();
            ++loads;auto value=std::make_unique<Instrument>();instrument=value.get();
            instrument->delaySamples=drumLatency;
            if(loads<=instruments.size())instruments[loads-1]=instrument;
            return value;
        },spec))throw std::runtime_error(session.error());
        session.transport().play();
    }
    void refresh(){if(!session.refresh(*store))throw std::runtime_error(session.error());}
    void faster() {
        if(!session.setExternalTempoAt(*store,240.,240240))throw std::runtime_error(session.error());
    }
    bool render(Session::RenderBlock* held=nullptr) {
        float* out[]{narrow.data(),narrow.data()+blockFrames};double* out64[]{wide.data(),wide.data()+blockFrames};
        AudioIo io;io.frames=blockFrames;io.numOut=2;io.streamTimeSamples=clock;
        if(width==Precision::Float64)io.out64=out64;else io.out=out;
        for(auto* instance:instruments)if(instance)instance->clock=clock;
        if(held)(void)held->process(io);else session.process(io);
        clock+=blockFrames;
        return width==Precision::Float64?std::all_of(wide.begin(),wide.begin()+2*blockFrames,[](double value){return value==0.25;}):
            std::all_of(narrow.begin(),narrow.begin()+2*blockFrames,[](float value){return value==0.25f;});
    }
    void start(){load();for(int i=0;i<10;++i)render();}
};
void heldClock(Precision width) {
    Fixture f(width);f.pedal(true);f.start();
    check(f.session.model().notes.size()==1 && f.session.model().notes[0].noteId==42,"Store rows retain the persisted ANOT note identity");
    check(f.instrument->events(EventType::NoteOn)==1,"one native held voice before the clock change");
    const auto identity=f.instrument->heard[0].event.type==EventType::NoteOn?f.instrument->heard[0].event.noteId:f.instrument->heard[1].event.noteId;
    const auto before=f.instrument->count;
    f.faster();
    const auto a=allocations.load(),d=frees.load(),io=audio::callbackFileIo.load();
    const bool audible=f.render();
    check(a==allocations.load() && d==frees.load() && io==audio::callbackFileIo.load(),"native clock adoption allocates/frees/reads no files on the callback");
    check(audible && f.loads==1 && f.instrument->count==before,"clock-only rebuild preserves the actual instrument, held PCM and sustain without retrigger");
    while(f.clock<12600)f.render();
    bool exact=false;
    for(std::size_t i=0;i<f.instrument->count;++i)if(f.instrument->heard[i].event.type==EventType::NoteOff)
        exact=f.instrument->heard[i].sample==12500 && f.instrument->heard[i].event.noteId==identity;
    check(exact && f.instrument->events(EventType::NoteOn)==1 && f.instrument->events(EventType::NoteOff)==1,"the original voice releases once at the new performed-tempo endpoint");
    f.session.transport().play(false);f.render();
    bool zero=false;for(std::size_t i=before;i<f.instrument->count;++i)zero=zero || (f.instrument->heard[i].event.type==EventType::Controller && f.instrument->heard[i].event.paramId==64 && f.instrument->heard[i].event.value==0);
    check(zero,"stop after clock adoption releases the retained sustain owner");
}
void identities(Precision width) {
    Fixture f(width);f.start();
    const auto runtime=f.instrument->heard[0].event.noteId;
    f.write({Fixture::note(99,2*q),Fixture::note(42)});f.faster();f.render();
    check(f.instrument->events(EventType::NoteOn)==1 && f.instrument->events(EventType::NoteOff)==0,"inserting/reordering another stored note cannot steal the held identity");
    f.write({Fixture::note(43)});f.refresh();f.render();
    check(f.instrument->events(EventType::NoteOn)==2 && f.instrument->events(EventType::NoteOff)==1 &&
          f.instrument->heard[1].event.noteId==runtime && f.instrument->heard[2].event.noteId!=runtime,
          "replacing the stored identity releases the old voice and chases a distinct new one");
    auto edited=Fixture::note(43);edited.key=61;f.write({edited});f.refresh();f.render();
    check(f.instrument->events(EventType::NoteOn)==3 && f.instrument->events(EventType::NoteOff)==2 && f.instrument->heard[4].event.dim==61,"same identity with an authored pitch edit is not a clock-only continuation");
    f.store->db().exec("DELETE FROM clips");f.refresh();f.render();
    check(f.instrument->events(EventType::NoteOff)==3,"deleting the final clip releases its adopted voice");
}
void skippedControllers(Precision width) {
    for(const bool collectUnheard:{false,true}) {
    Fixture f(width);f.pedal(true);f.start();const auto before=f.instrument->count;
    // Prepare B and then A without ever rendering B. Version identity must be
    // compared with the source that actually rendered, not the owner's last.
    const auto original=f.session.model().controllers;
    f.store->db().exec("DELETE FROM event_streams WHERE stream_kind='cc'");f.refresh();
    if(collectUnheard) {
        {auto unused=f.session.beginRender();(void)unused;}
        check(f.session.graph().collect()>0,"the previously rendered controller source was actually collected after an unheard acquisition");
    }
    if(original.size()!=1)throw std::runtime_error("controller identity fixture");
    const auto& lane=original.front();
    SQLite::Statement restore(f.store->db(),"INSERT INTO event_streams(id,clip_id,stream_kind,channel,controller,data) VALUES(?,1,'cc',3,64,?)");
    restore.bind(1,lane.id);restore.bind(2,lane.data.data(),static_cast<int>(lane.data.size()));restore.exec();
    f.refresh();f.render();
    check(f.instrument->count==before,"unheard controller deletion/restoration does not release the actual held sustain");
    }
}
void exactBoundary(Precision width) {
    Fixture f(width);f.pedal(true);
    f.store->db().exec("UPDATE clips SET length_ticks=240240");f.start();const auto before=f.instrument->count;
    f.faster();f.render();
    bool zero=false;for(std::size_t i=before;i<f.instrument->count;++i)zero=zero || (f.instrument->heard[i].event.type==EventType::Controller && f.instrument->heard[i].event.paramId==64 && f.instrument->heard[i].event.value==0 && f.instrument->heard[i].sample==1000);
    check(zero,"a clock-only generation at the exact controller clip end still releases sustain");
}
void queuedEvents(Precision width) {
    for(const bool changeBeforeOn:{true,false}) {
        Fixture f(width);f.delay();f.pedal(true);f.write({Fixture::note(42,0,240240)});f.load();
        if(!changeBeforeOn)f.session.graph().setKeepHistory(false);
        Fixture reference(width);reference.delay();reference.pedal(true);reference.write({Fixture::note(42,0,240240)});reference.load();
        while(reference.clock<1700)reference.render();
        const auto boundary=changeBeforeOn?100:1100;
        while(f.clock<boundary)f.render();
        const auto observed=f.instrument->count;f.faster();
        while(f.clock<1700)f.render();
        std::int64_t on=-1,off=-1,pedal=-1;
        for(std::size_t i=0;i<f.instrument->count;++i) {
            const auto& e=f.instrument->heard[i];
            if(e.event.type==EventType::NoteOn)on=e.sample;
            if(e.event.type==EventType::NoteOff)off=e.sample;
            if(e.event.type==EventType::Controller && e.event.paramId==64 && e.event.value==1)pedal=e.sample;
        }
        check(on==512 && off==1512 && pedal==512 && f.instrument->events(EventType::NoteOn)==1 && f.instrument->events(EventType::NoteOff)==1,
              "retained route preserves exact delayed note-on/off and sustain timing across clock publication");
        bool equal=f.instrument->count==reference.instrument->count;
        for(std::size_t i=0;equal && i<f.instrument->count;++i) {
            const auto& a=f.instrument->heard[i];const auto& b=reference.instrument->heard[i];
            equal=a.sample==b.sample && a.event.type==b.event.type && a.event.value==b.event.value;
        }
        check(equal,"actual delayed event stream equals the no-rebuild native reference");
        check(changeBeforeOn?observed==0:observed==2,"queue regression actually swaps while the selected on/off is still deferred");
    }
}
void queuedNoteAtSwap(Precision width) {
    constexpr int block = 512;
    for (const int release : {block-1, block, block+1}) {
        Fixture f(width, block);
        f.delay();
        f.write({Fixture::note(42, 0, static_cast<std::int64_t>(release)*24024/100)});
        f.load();
        f.render();
        check(f.instrument->count == 0, "the delayed onset is still queued when the graph swaps");
        f.refresh();
        f.render();
        f.render();
        const auto& instrument = *f.instrument;
        check(instrument.count == 2 && instrument.heard[0].event.type == EventType::NoteOn &&
              instrument.heard[0].sample == block && instrument.heard[1].event.type == EventType::NoteOff &&
              instrument.heard[1].sample == block+release &&
              instrument.heard[0].event.noteId == instrument.heard[1].event.noteId,
              release == block ? "the queued note-on and exact-boundary release survive the graph swap" :
                                 "the queued onset and adjacent release keep their compensated sample positions");
    }
}
void delayedCurve(Precision width) {
    Fixture f(width),reference(width);
    for(auto* fixture:{&f,&reference}){fixture->delay();fixture->ramp();fixture->load();}
    while(f.clock<300)f.render();
    f.faster();
    while(f.clock<900)f.render();
    while(reference.clock<900)reference.render();
    bool equal=f.instrument->count==reference.instrument->count;
    for(std::size_t i=0;equal && i<f.instrument->count;++i) {
        const auto& a=f.instrument->heard[i];const auto& b=reference.instrument->heard[i];
        equal=a.sample==b.sample && a.event.type==b.event.type && a.event.value==b.event.value;
    }
    check(equal && f.instrument->count>5,"all pending CC ramp samples survive publication, not only the newest serial");
}
void acquiredLocate(Precision width) {
    Fixture f(width);f.delay();f.load();f.render();f.faster();
    {auto held=f.session.beginRender();f.session.transport().locate(48000);f.render(&held);}
    while(f.clock<900)f.render();
    check(f.instrument->events(EventType::NoteOn)==0,"a locate after graph acquisition invalidates retained queued ons before they reach the instrument");
}
void multiHopLocate(Precision width) {
    Fixture f(width);f.delay(true);f.load();f.render();f.faster();
    while(f.clock<600)f.render();
    check(f.instrument->events(EventType::NoteOn)==0,"the transferred on has crossed the first delay but has not reached the second hop's instrument");
    f.session.transport().locate(48000);
    while(f.clock<1400)f.render();
    check(f.instrument->events(EventType::NoteOn)==0,"a later locate cancels a retained on after it was forwarded and deferred through another latency node");
}
void transportAndLegacy(Precision width) {
    for(int change=0;change<4;++change) {
        Fixture f(width);f.start();
        if(change==0)f.session.transport().locate(1200);
        if(change==1){f.session.transport().play(false);f.faster();}
        if(change==2){f.write({Fixture::note(0)});f.refresh();}
        if(change==3){f.write({Fixture::note(42),Fixture::note(42)});f.refresh();}
        f.render();
        check(f.instrument->events(EventType::NoteOff)>=1,"seek, stop, missing identity and duplicate identities never adopt stale ownership");
        f.session.transport().play(false);f.render();
        check(std::all_of(f.instrument->voices.begin(),f.instrument->voices.end(),[](auto voice){return voice==0;}),"transport and ambiguous identity transitions leave no held voices after stop");
    }
}
void pedalEdit(Precision width) {
    Fixture f(width);f.pedal(true);f.start();const auto before=f.instrument->count;
    f.store->db().exec("DELETE FROM event_streams WHERE stream_kind='cc'");f.refresh();f.render();
    bool zero=false;for(std::size_t i=before;i<f.instrument->count;++i)zero=zero || (f.instrument->heard[i].event.type==EventType::Controller && f.instrument->heard[i].event.paramId==64 && f.instrument->heard[i].event.value==0);
    check(zero,"real controller removal releases sustain even while unchanged notes remain held");
    check(f.instrument->events(EventType::NoteOn)==1 && f.instrument->events(EventType::NoteOff)==0,"a controller edit does not replace an unchanged stored note");
}
void destinationIdentity(Precision width) {
    Fixture replaced(width);replaced.pedal(true);replaced.start();
    const auto* previous=replaced.instrument;
    replaced.store->db().exec("DELETE FROM devices WHERE id=1; INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(10,1,0,1,'Replacement')");
    replaced.refresh();
    check(replaced.instrument!=previous && replaced.loads==2 && replaced.render() &&
          replaced.instrument->events(EventType::NoteOn)==1,
          "a new actual instrument receives the held stored note instead of inheriting another instance's sounding state");
    bool pedal=false;
    for(std::size_t i=0;i<replaced.instrument->count;++i) {
        const auto& event=replaced.instrument->heard[i].event;
        pedal=pedal || (event.type==EventType::Controller && event.paramId==64 && event.value==1);
    }
    check(pedal,"a replacement MIDI consumer receives its own current controller state");
    const auto before=replaced.instrument->count;
    replaced.store->db().exec("INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(11,1,1,1,'Delay after instrument')");
    replaced.refresh();replaced.render();
    check(replaced.instrument->count==before && replaced.loads==2,
          "editing an audio effect after the consuming instrument does not retrigger its held notes or sustain");

    Fixture restored(width);restored.pedal(true);restored.start();
    auto* original=restored.instrument;
    restored.session.transport().play(false);restored.render();
    restored.store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'midi','Inactive destination',2); INSERT INTO device_chains(id,track_id) VALUES(2,2); UPDATE devices SET chain_id=2 WHERE id=1");
    restored.refresh();restored.session.transport().play();restored.render();
    const auto priorOn=original->events(EventType::NoteOn);
    restored.store->db().exec("UPDATE devices SET chain_id=1 WHERE id=1");restored.refresh();
    check(restored.instrument==original && restored.loads==1 && restored.render() &&
          original->events(EventType::NoteOn)==priorOn+1,
          "reactivating an existing destination chases the note which sounded only on the intervening event route");
}
void fillDestination(Graph& graph, Node& destination) {
    graph.setEventCapacity(4);
    graph.prepare(48000,100);
    const auto target=graph.find(destination);
    Event filler;filler.type=EventType::ParamValue;
    for(int i=0;i<4;++i)graph.pushInputEvent(target,filler);
}
void fillDestination(Fixture& f) {
    fillDestination(*f.session.graph().currentGraph(), *f.session.nodeFor(1));
}
void rejection(Precision width) {
    Fixture f(width);f.write({Fixture::note(42,0,240240)});f.start();fillDestination(f);f.render();
    check(f.instrument->events(EventType::NoteOff)==0,"full instrument queue rejects the due note-off");
    f.faster();f.render();
    check(f.instrument->events(EventType::NoteOn)==1 && f.instrument->events(EventType::NoteOff)==1,"a rejected release remains owned across a clock generation and is retried without a new voice");
    Fixture pedal(width);pedal.pedal(true);pedal.start();
    pedal.store->db().exec("DELETE FROM event_streams WHERE stream_kind='cc'");pedal.refresh();fillDestination(pedal);pedal.render();
    const auto before=pedal.instrument->count;pedal.faster();pedal.render();
    bool zero=false;for(std::size_t i=before;i<pedal.instrument->count;++i)zero=zero || (pedal.instrument->heard[i].event.type==EventType::Controller && pedal.instrument->heard[i].event.paramId==64 && pedal.instrument->heard[i].event.value==0);
    check(zero && pedal.instrument->events(EventType::NoteOn)==1,"a rejected sustain release survives another clock generation after its lane disappears");
}
bool silent(const Instrument& instrument) {
    return std::all_of(instrument.voices.begin(),instrument.voices.end(),[](auto voice){return voice==0;});
}

// Exercise graph-level MIDI fan-out directly. A project track has one main
// output, while GraphHost still supports multiple internal event consumers.
struct FanoutFixture : Project {
    Instrument direct, delayed;
    Delay delay, stop{EventFlow::Stop};
    device::DeviceNode first{direct}, latency{delay}, second{delayed}, stopped{stop};
    std::array<Instrument*, 2> instruments{&direct, &delayed};
    Transport transport;
    std::shared_ptr<MidiClipState> midiState = makeMidiClipState();
    GraphHost host;
    Precision width;
    Node* latencyNode = &latency;
    Node* secondTarget = &second;
    std::vector<rows::TempoEvent> tempo{{0, 120.}};
    std::int64_t clock = 0;

    explicit FanoutFixture(Precision precision) : width(precision) {
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) "
                         "VALUES(2,'midi','Direct',2),(3,'midi','Delayed',3)");
        host.setPrecision(width);
    }
    void refresh() {
        auto model = rows::readModel(*store);
        model.tempo = tempo;
        std::vector<Node*> branch;
        if (latencyNode) branch.push_back(latencyNode);
        branch.push_back(secondTarget);
        auto midiPath = [&](std::int64_t id) {
            if (id != 1) return std::vector<Node*>{};
            auto path = branch;
            path.insert(path.begin(), &first);
            return path;
        };
        MidiClips midi(model, transport, 48000, midiState, midiPath);
        RealizeOptions options;
        options.sourcesFor = [&](std::int64_t track) { return midi.sourcesFor(track); };
        options.devicesFor = [&](std::int64_t track) {
            if (track == 2) return std::vector<Node*>{&first};
            return track == 3 ? branch : std::vector<Node*>{};
        };
        const auto fanout = [](GraphPlan& plan) {
            const auto source = *plan.indexOf(1);
            std::erase_if(plan.edges, [&](const PlannedEdge& edge) { return edge.from == source; });
            plan.edges.push_back({source, *plan.indexOf(2), Bus::Main, "test fan-out"});
            plan.edges.push_back({source, *plan.indexOf(3), Bus::Main, "test fan-out"});
        };
        if (!host.rebuild(model, options, 48000, 100, fanout)) throw std::runtime_error(host.error());
    }
    void setTempo(std::int64_t boundary) {
        if (boundary == 0) tempo.front().bpm = 240.;
        else tempo.push_back({boundary, 240.});
        refresh();
    }
    void load() {
        refresh();
        transport.play();
    }
    void start() {
        load();
        for (int i = 0; i < 10; ++i) render();
    }
    void render(GraphHost::RenderBlock* held = nullptr) {
        std::array<float, 200> narrow{};
        std::array<double, 200> wide{};
        float* out[]{narrow.data(), narrow.data() + 100};
        double* out64[]{wide.data(), wide.data() + 100};
        AudioIo io;
        io.frames = 100;
        io.numOut = 2;
        io.streamTimeSamples = clock;
        if (width == Precision::Float64) io.out64 = out64;
        else io.out = out;
        direct.clock = delayed.clock = clock;
        const audio::CallbackScope callback;
        if (held) (void)held->process(io);
        else host.process(io);
        transport.advance(100);
        clock += 100;
    }
};

void fanoutReleases(Precision width) {
    for(const std::int64_t duration:{100,1000}) {
        FanoutFixture f(width),reference(width);
        for(auto* fixture:{&f,&reference}) {
            fixture->write({Fixture::note(42,0,duration*24024/100)});fixture->load();
        }
        const auto boundary=duration+100;
        while(f.clock<boundary)f.render();
        check(f.instruments[0]->events(EventType::NoteOff)==1 &&
              f.instruments[1]->events(EventType::NoteOff)==0 &&
              f.instruments[1]->events(EventType::NoteOn)==(duration<512?0u:1u),
              "fan-out swap occurs after direct release while the second off, and a short note's on, remain queued");
        f.setTempo(boundary*24024/100);
        while(f.clock<duration+700)f.render();
        while(reference.clock<duration+700)reference.render();
        bool exact=true,equal=true;
        for(std::size_t branch=0;branch<2;++branch) {
            const auto& actual=*f.instruments[branch];const auto& expected=*reference.instruments[branch];
            exact=exact && actual.events(EventType::NoteOn)==1 && actual.events(EventType::NoteOff)==1 && silent(actual);
            equal=equal && actual.count==expected.count;
            for(std::size_t i=0;i<actual.count;++i) {
                const auto& event=actual.heard[i];
                exact=exact && event.sample==static_cast<std::int64_t>(branch)*512+
                    (event.event.type==EventType::NoteOff?duration:0);
                if(i<expected.count)equal=equal && event.sample==expected.heard[i].sample &&
                    event.event.type==expected.heard[i].event.type && event.event.noteId==expected.heard[i].event.noteId;
            }
        }
        check(exact,"each actual fan-out consumer receives exactly one on and off at its own compensated arrival, including short notes");
        check(equal,"clock publication preserves both native fan-out event streams exactly against the no-rebuild reference");
    }
    FanoutFixture seeking(width);seeking.write({Fixture::note(42,0,24024)});seeking.load();
    seeking.render();seeking.render();seeking.refresh();
    {const audio::CallbackScope callback;auto held=seeking.host.beginRender();seeking.transport.locate(48000);seeking.render(&held);}
    while(seeking.clock<1000)seeking.render();
    check(seeking.instruments[1]->events(EventType::NoteOn)==0 && silent(*seeking.instruments[0]) && silent(*seeking.instruments[1]),
          "seek after adoption cancels a short note's future fan-out on while safely releasing every existing voice");

    FanoutFixture rebased(width);rebased.write({Fixture::note(42,0,24024)});rebased.load();
    rebased.render();rebased.render();
    rebased.setTempo(0);
    while(rebased.clock<1000)rebased.render();
    check(rebased.instruments[1]->events(EventType::NoteOn)==0 && silent(*rebased.instruments[1]),
          "retiming an already released short note cannot retain a future on whose paired old release was discarded");

    FanoutFixture limited(width);limited.write({Fixture::note(42,0,24024)});limited.load();
    limited.render();limited.render();limited.refresh();
    auto* candidate=limited.host.currentGraph();candidate->setEventCapacity(1);candidate->prepare(48000,100);
    while(limited.clock<1000)limited.render();
    check(limited.instruments[1]->events(EventType::NoteOn)==0 && silent(*limited.instruments[0]) && silent(*limited.instruments[1]),
          "a queue which retains the future on but cannot retain its paired off never resurrects the force-stopped voice");

    FanoutFixture held(width);held.write({Fixture::note(42,0,240240)});held.load();held.render();
    held.setTempo(24024);
    while(held.clock<1200)held.render();
    bool moved=true;
    for(std::size_t branch=0;branch<2;++branch) {
        const auto& actual=*held.instruments[branch];
        moved=moved && actual.events(EventType::NoteOn)==1 && actual.events(EventType::NoteOff)==1 && silent(actual);
        for(std::size_t i=0;i<actual.count;++i)
            moved=moved && actual.heard[i].sample==static_cast<std::int64_t>(branch)*512+
                (actual.heard[i].event.type==EventType::NoteOff?550:0);
    }
    check(moved,"a still-held voice retains its queued fan-out onset when a live tempo update moves its not-yet-issued release");

    FanoutFixture refused(width);refused.latencyNode=nullptr;
    refused.write({Fixture::note(42,0,240240)});refused.start();fillDestination(*refused.host.currentGraph(),refused.second);refused.render();
    check(refused.instruments[0]->events(EventType::NoteOff)==1 && refused.instruments[1]->events(EventType::NoteOff)==0 &&
          !silent(*refused.instruments[1]),"one actual fan-out target can reject a release after the other consumes it");
    refused.refresh();refused.render();
    check(refused.instruments[1]->events(EventType::NoteOff)==1 && refused.instruments[1]->events(EventType::NoteOn)==1 &&
          silent(*refused.instruments[1]),"a partial fan-out rejection retains release ownership across publication until retry succeeds");

    FanoutFixture stopped(width);stopped.secondTarget=&stopped.stopped;
    std::vector<NoteRecord> notes;
    for(std::uint64_t id=1;id<=130;++id)notes.push_back(Fixture::note(id,static_cast<std::int64_t>(id-1)*24024,240));
    if(!stopped.store->putEventStream(1,"notes",writeStream<NoteRecord>(FourCC::Notes,notes)))throw std::runtime_error("write fan-out notes");
    stopped.load();while(stopped.clock<13100)stopped.render();
    check(stopped.instruments[0]->events(EventType::NoteOn)==130 && stopped.instruments[0]->events(EventType::NoteOff)==130 &&
          silent(*stopped.instruments[0]),"a delayed dead-end Stop branch cannot retain released ownership and exhaust the bounded voice table");
}

void rackNotesAtSwap(Precision width) {
    Fixture f(width, 128);
    f.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack) VALUES(10,1,1,'Legacy Rack',1);"
        "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,0),(12,10,1);"
        "UPDATE devices SET chain_id=11 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(20,12,0,'Nested',1,'instrument');"
        "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(21,20,0);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,21,0,1,'Delay'),(3,21,1,1,'Slow');"
        "INSERT INTO device_chains(id,track_id) VALUES(9,9);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(4,9,0,1,'Downstream')");
    f.write({Fixture::note(42, 0, 24024)});
    f.load();
    check(f.session.tapFor(1, Tap::PreFx) && f.session.tapFor(1, Tap::PreFx) == f.session.tapFor(1, Tap::PostFx),
          "a legacy kindless instrument rack's Pre FX tap follows its sum");
    const auto instrument = [&](std::int64_t id) {
        return dynamic_cast<Instrument*>(f.session.instanceFor(id));
    };
    const auto* fast = instrument(1);
    const auto* slow = instrument(3);
    const auto* downstream = instrument(4);
    check(fast && slow && downstream, "all rack instruments and the downstream consumer were placed");
    if (!fast || !slow || !downstream) return;
    f.render();
    check(fast->count == 2 && slow->count == 0 && downstream->count == 0,
          "the fast consumer heard both events while the delayed branch still held them");
    f.store->db().exec("UPDATE device_chains SET ord=2 WHERE id=11");
    f.refresh();
    while (f.clock < 768) f.render();
    check(instrument(1) == fast && instrument(3) == slow && instrument(4) == downstream && f.loads == 3,
          "reordering a branch retains all instrument identities");
    const auto pairAt = [](const Instrument& instance, std::int64_t on) {
        return instance.count == 2 && instance.heard[0].event.type == EventType::NoteOn &&
               instance.heard[0].sample == on && instance.heard[1].event.type == EventType::NoteOff &&
               instance.heard[1].sample == on + 100 &&
               instance.heard[1].event.noteId == instance.heard[0].event.noteId && silent(instance);
    };
    check(pairAt(*fast, 0) && pairAt(*slow, 512) && downstream->count == 0,
          "each branch hears its note once and the instrument rack consumes it across the swap");
}

void rackAdmission(Precision width) {
    Fixture f(width, 128);
    f.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Keys',1,'instrument');"
        "INSERT INTO device_chains(id,parent_device_id,ord,key_zone,vel_zone,chain_zone) VALUES"
        "(11,10,0,x'003c003c',x'01640164',NULL),"
        "(12,10,1,x'3d7f3d7f',NULL,NULL),"
        "(13,10,2,NULL,x'657f657f',NULL),"
        "(14,10,3,NULL,NULL,x'017f017f');"
        "UPDATE devices SET chain_id=11 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
        "(2,12,0,1,'Higher keys'),(3,13,0,1,'Higher velocities'),(4,14,0,1,'Other selector')");
    f.write({Fixture::note(42, 0, 240240)});
    f.load();
    f.render();
    const auto* first = f.instruments[0];
    const auto othersSilent = [&] {
        return std::all_of(f.instruments.begin() + 1, f.instruments.end(),
                           [](auto* instrument) { return instrument && instrument->count == 0; });
    };
    const auto heard = f.session.rackActivity(10, 11);
    const auto excluded = f.session.rackActivity(10, 13);
    check(heard && heard->read() > 0 && excluded && excluded->read() == 0 && !f.session.rackActivity(10, 99),
          "SC-305: only a branch that admitted the note reports instrument activity");
    check(first && first->events(EventType::NoteOn) == 1 && othersSilent(),
          "SC-305: only the chain including key 60, velocity 100 and selector 0 receives this note");
    f.store->db().exec("UPDATE device_chains SET key_zone=x'3d7f3d7f' WHERE id=11");
    f.refresh();
    while (f.clock < 1152) f.render();
    check(first && first->count == 2 && first->heard[1].sample == 1000 && silent(*first) && othersSilent(),
          "after a zone moves the originally admitted chain still gets its note-off once");
}

void drumAdmission(Precision width) {
    Fixture f(width, 128);
    if (!test::installDrumChains(*f.store)) throw std::runtime_error("missing 1.44 drum tables");
    f.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Kit',1,'drum');"
        "INSERT INTO device_chains(id,parent_device_id,ord,chain_zone) VALUES"
        "(11,10,0,x'017f017f'),(12,10,1,NULL),(13,10,2,NULL),(14,10,3,NULL);"
        "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note) VALUES"
        "(11,36,60),(12,38,64),(13,NULL,NULL),(14,36,48);"
        "UPDATE devices SET chain_id=11 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
        "(2,12,0,1,'Snare'),(3,13,0,1,'All'),(4,14,0,1,'Layer')");
    auto kick = Fixture::note(42, 0, 240240);
    kick.key = 36;
    auto snare = Fixture::note(43, 48048, 24024);
    snare.key = 38;
    auto other = Fixture::note(44, 96096, 24024);
    other.key = 52;
    f.write({kick, snare, other});
    f.load();
    f.render();
    const auto instrument = [&](std::int64_t id) {
        return dynamic_cast<Instrument*>(f.session.instanceFor(id));
    };
    const auto* first = instrument(1);
    const auto* second = instrument(2);
    const auto* all = instrument(3);
    const auto* layer = instrument(4);
    check(first && second && all && layer, "SC-295: the drum router loads all four branches");
    if (!first || !second || !all || !layer) return;
    const auto matches = [](const Heard& heard, EventType type, int key, std::int64_t frame) {
        return heard.event.type == type && heard.event.dim == key && heard.sample == frame;
    };
    check(first->count == 1 && matches(first->heard[0], EventType::NoteOn, 60, 0) &&
              second->count == 0 && all->count == 1 && matches(all->heard[0], EventType::NoteOn, 36, 0) &&
              layer->count == 1 && matches(layer->heard[0], EventType::NoteOn, 48, 0),
          "SC-295: Receive precedes Play for every layer, independent of the selector zone");
    const auto activity = f.session.rackActivity(10, 11);
    const auto quiet = f.session.rackActivity(10, 12);
    check(activity && activity->read() > 0 && quiet && quiet->read() == 0,
          "SC-295: only hit pads signal activity for Auto Select");
    f.store->db().exec("UPDATE rack_drum_chains SET receive_note=37,play_note=61 WHERE chain_id=11");
    f.refresh();
    while (f.clock < 1152) f.render();
    check(first == instrument(1) && first->count == 2 && matches(first->heard[1], EventType::NoteOff, 60, 1000) &&
              first->heard[1].event.noteId == first->heard[0].event.noteId && silent(*first) &&
              layer->count == 2 && matches(layer->heard[1], EventType::NoteOff, 48, 1000) && silent(*layer),
          "SC-295: releases keep the admitted Play key and note identity across a mapping edit");
    check(second->count == 2 && matches(second->heard[0], EventType::NoteOn, 64, 200) &&
              matches(second->heard[1], EventType::NoteOff, 64, 300) && silent(*second),
          "SC-295: the other pad plays only its own note at its original sample offsets");
    check(all->count == 6 && matches(all->heard[1], EventType::NoteOn, 38, 200) &&
              matches(all->heard[2], EventType::NoteOff, 38, 300) &&
              matches(all->heard[3], EventType::NoteOn, 52, 400) && matches(all->heard[4], EventType::NoteOff, 52, 500) &&
              matches(all->heard[5], EventType::NoteOff, 36, 1000) && silent(*all),
          "SC-295: All Notes preserves pitches including unmapped keys");
}

void drumChoke(Precision width) {
    Fixture f(width, 128);
    if (!test::installDrumChains(*f.store)) throw std::runtime_error("missing drum storage");
    f.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Kit',1,'drum');"
        "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,0),(12,10,1),(13,10,2);"
        "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,choke_group) VALUES"
        "(11,46,61,1),(12,42,62,1),(13,38,63,2);"
        "UPDATE devices SET chain_id=11 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
        "(2,12,0,1,'Closed'),(3,13,0,1,'Other group')");
    const auto hit = [](std::uint64_t id, std::uint8_t key, std::int64_t frame, std::int64_t duration) {
        auto n = Fixture::note(id, frame * 24024 / 100, duration * 24024 / 100);
        n.key = key;
        return n;
    };
    f.write({hit(1, 46, 0, 1000), hit(2, 38, 100, 300), hit(3, 42, 200, 100),
             hit(4, 42, 800, 500), hit(5, 46, 900, 200)});
    f.load();
    auto* open = dynamic_cast<Instrument*>(f.session.instanceFor(1));
    const auto* closed = dynamic_cast<Instrument*>(f.session.instanceFor(2));
    const auto* other = dynamic_cast<Instrument*>(f.session.instanceFor(3));
    if (!open || !closed || !other) throw std::runtime_error("load drum choke kit");
    open->sustainTail = true; // Simulate a one-shot or a long reverb that ignores note-off.
    while (f.clock < 640) f.render();
    check(open->count == 2 && open->heard[1].event.type == EventType::NoteOff &&
              open->heard[1].event.dim == 61 && open->heard[1].event.noteId == open->heard[0].event.noteId &&
              open->heard[1].sample == 200 && silent(*open),
          "SC-295: a different pad in the group releases the translated voice exactly at its hit");
    check(other->count == 2 && other->heard[1].sample == 400 && silent(*other),
          "SC-295: a choke leaves other groups alone");
    const auto quiet = [&](const auto& buffer) {
        return std::all_of(buffer.begin(), buffer.begin()+2*f.blockFrames, [](auto sample) { return sample == 0; });
    };
    check(width == Precision::Float64 ? quiet(f.wide) : quiet(f.narrow),
          "SC-295: the choked chain fades to silence even if its device keeps ringing");
    while (f.clock < 1408) f.render();
    check(closed->count == 4 && closed->heard[3].sample == 900 && closed->heard[3].event.dim == 62 &&
              closed->heard[3].event.type == EventType::NoteOff && silent(*closed) &&
              open->count == 4 && open->heard[3].sample == 1100 && silent(*open),
          "SC-295: choke is symmetric and a later source release never cuts the new note");
    check(f.render(), "SC-295: the next attack reopens the ringing branch");
}

void drumChokeTail(Precision width, bool held, int delay, bool echo) {
    Fixture f(width, 128);
    if (!test::installDrumChains(*f.store)) throw std::runtime_error("missing drum storage");
    f.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Kit',1,'drum');"
        "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,0),(12,10,1);"
        "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,choke_group) VALUES"
        "(11,46,61,1),(12,42,62,1);"
        "UPDATE devices SET chain_id=11 WHERE id=1;"
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(2,'vst3','echo','Echo','effect');"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,12,0,1,'Closed'),(3,11,1,2,'Drum Echo')");
    auto open = Fixture::note(1, 0, held ? 240240 : 24024);
    open.key = 46;
    // Frame 225 splits the 48-sample fade across blocks. Frame 200 keeps it in one.
    const bool split = held && echo;
    auto hit = Fixture::note(2, split ? 54054 : 48048, 2402);
    hit.key = 42;
    f.drumLatency = delay;
    if (!echo) {
        // Isolate the instrument delay from the separate effect-tail case.
        f.store->db().exec("DELETE FROM devices WHERE id=3");
        auto again=Fixture::note(3,96096,24024); // Frame 400, after the first fade.
        again.key=46;
        f.write({open,hit,again});
    } else {
        f.write({open, hit});
    }
    f.load();
    auto* voice = dynamic_cast<Instrument*>(f.session.instanceFor(1));
    if (!voice) throw std::runtime_error("missing open drum");
    voice->sustainTail = true;
    if (!echo) {
        std::array<double,768> result{};
        for(std::size_t block=0;block<result.size();block+=128){
            f.render();
            for(std::size_t i=0;i<128;++i)
                result[block+i]=width==Precision::Float64?f.wide[i]:f.narrow[i];
        }
        const auto start=static_cast<std::size_t>(delay);
        const auto at=start+200u;
        check(result[start-1]==0. && result[start]==.25 && result[at-1]==.25,
              "SC-295: a delayed voice sounds until the second audible hit");
        check(result[at]>.49 && result[at]<.5 && std::abs(result[at+23]-.125)<.00001 &&
              std::abs(result[at+47])<.00001, "SC-295: choke follows the instrument latency across blocks");
        check(result[start+399]==0. && result[start+400]==.25,
              "SC-295: reopen on the delayed attack, never on its incoming note");
        return;
    }
    while (f.clock < 384 + delay) f.render();
    // The second hit is over. The echo still contains the first voice as it
    // sounded one block earlier, including the start of the choke.
    const auto sample = [&](std::size_t i) { return width == Precision::Float64 ? f.wide[i] : f.narrow[i]; };
    const std::size_t at = held ? 97 : 72;
    check(sample(at - 1) == .25 && sample(at) < .25 && sample(at) > .23,
          "SC-295: an effect keeps its tail and hears the choke start on the hit sample");
    const auto middle = sample(at + 23);
    if (held) f.render();
    check(std::abs(middle - .125) < .01 && std::abs(sample((at + 48) % 128)) < .00001 && sample(127) == 0.,
          "SC-295: both a held voice and a long release fade out in one millisecond before the effect");
}

void simultaneousDrums(Precision width, bool reverse, bool swapped) {
    Fixture f(width, 128);
    if (!test::installDrumChains(*f.store)) throw std::runtime_error("missing drum storage");
    f.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Kit',1,'drum');"
        "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,0),(12,10,1);"
        "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,choke_group) VALUES"
        "(11,46,61,16),(12,42,62,16);"
        "UPDATE devices SET chain_id=11 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,12,0,1,'Closed')");
    if (swapped)
        f.store->db().exec("UPDATE rack_drum_chains SET receive_note=CASE chain_id WHEN 11 THEN 42 ELSE 46 END");
    auto old = Fixture::note(1, 0, 240240);
    old.key = 46;
    auto open = Fixture::note(reverse ? 3u : 2u, 48048, 48048);
    open.key = 46;
    auto closed = Fixture::note(reverse ? 2u : 3u, 48048, 24024);
    closed.key = 42;
    if (reverse) {
        f.store->db().exec("UPDATE device_chains SET ord=2 WHERE id=11");
        f.write({old, closed, open});
    } else f.write({old, open, closed});
    f.load();
    const auto* a = dynamic_cast<Instrument*>(f.session.instanceFor(swapped ? 2 : 1));
    const auto* b = dynamic_cast<Instrument*>(f.session.instanceFor(swapped ? 1 : 2));
    if (!a || !b) throw std::runtime_error("load simultaneous drum kit");
    while (f.clock < 1152) f.render();
    check(a->count == 4 && a->heard[1].event.type == EventType::NoteOff && a->heard[1].sample == 200 &&
              a->heard[1].event.noteId == a->heard[0].event.noteId &&
              a->heard[2].event.type == EventType::NoteOn && a->heard[2].sample == 200 &&
              a->heard[3].sample == 400 && a->heard[3].event.noteId == a->heard[2].event.noteId &&
              b->count == 0 && silent(*a) && silent(*b),
          "SC-295: only the highest simultaneous Receive key attacks, regardless of Play, chain or event order");
}

void drumReturns(Precision width) {
    const auto render = [&](const char* change) {
        Fixture f(width, 128);
        test::installChainMix(*f.store);
        if (!test::installDrumChains(*f.store)) throw std::runtime_error("missing drum sends");
        auto& db = f.store->db();
        db.exec(
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Kit',1,'drum');"
            "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,1),(12,10,0);"
            "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,is_return) VALUES"
            "(11,60,60,0),(12,NULL,NULL,1);"
            "UPDATE devices SET chain_id=11 WHERE id=1;"
            "INSERT INTO rack_chain_mix(chain_id,volume_db) VALUES(11,-6.020599913279624),(12,-6.020599913279624);"
            "INSERT INTO rack_chain_sends(id,chain_id,return_chain_id,gain_db) VALUES(20,11,12,-6.020599913279624);");
        db.exec(change);
        f.load();
        for (int i=0; i<4; ++i) f.render();
        return width == Precision::Float64 ? f.wide[64] : static_cast<double>(f.narrow[64]);
    };
    // Instrument 1/4, pad 1/2, send 1/2, return 1/2. The return is ordered
    // before its source to keep graph order independent of Chain List order.
    const auto close = [](double a, double b) { return std::abs(a-b) < 1e-6; };
    check(close(render("DELETE FROM rack_chain_sends"), .125),
          "SC-295: a drum return has no independent dry feed from the rack");
    check(close(render("UPDATE device_chains SET ord=2 WHERE id=11"), .15625),
          "SC-295: a post-fader send adds the wet branch to the dry pad exactly once");
    check(close(render("UPDATE rack_chain_mix SET volume_db=0 WHERE chain_id=11"), .3125),
          "SC-295: moving the pad fader changes its dry and sent levels together");
    check(close(render("UPDATE device_chains SET muted=1 WHERE id=11"), 0.0) &&
              close(render("UPDATE device_chains SET muted=1 WHERE id=12"), .125),
          "SC-295: muting a pad removes its send, muting a return keeps the dry pad");
    check(close(render("UPDATE device_chains SET soloed=1 WHERE id=11"), .15625),
          "SC-295: a soloed drum still feeds its return");
    check(close(render("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(8,'return','Room',1);"
                       "INSERT INTO mixer_strip(track_id,volume_db) VALUES(8,-6.020599913279624);"
                       "INSERT INTO rack_chain_sends(id,chain_id,return_track_id) VALUES(21,12,8);"), .140625),
          "SC-295: a drum return routed to a song return leaves the rack sum and crosses its fader once");
    check(close(render("INSERT INTO rack_chain_sends(id,chain_id,return_track_id) VALUES(21,12,1);"), .15625),
          "SC-295: an invalid song destination keeps the return in the rack");
    check(close(render("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(8,'return','Room',1);"
                       "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(81,'track',8,'track',1,'main');"
                       "INSERT INTO rack_chain_sends(id,chain_id,return_track_id) VALUES(21,12,8);"), .15625),
          "SC-295: an output back into the kit cannot create a cycle through its return");
}

void rackVelocity(Precision width) {
    Fixture f(width, 128);
    f.store->db().exec(
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Keys',1,'instrument');"
        "INSERT INTO device_chains(id,parent_device_id,ord,key_zone,vel_zone) VALUES"
        "(11,10,0,x'387f407f',x'607f687f');"
        "UPDATE devices SET chain_id=11 WHERE id=1");
    f.write({Fixture::note(42, 0, 24024)});
    f.load();
    f.render();
    const auto* first = f.instruments[0];
    check(first && first->count == 2 && first->heard[0].event.type == EventType::NoteOn &&
              std::abs(first->heard[0].event.value - (100.0 / 127.0) * (5.0 / 9.0) * (5.0 / 9.0)) < 1e-6 &&
              first->heard[1].event.type == EventType::NoteOff && silent(*first),
          "SC-305: key 60 and velocity 100 each pass five of nine steps, with one matching release");
}

void rackInput(Precision width) {
    Fixture f(width, 128);
    f.store->db().exec(
        "UPDATE tracks SET monitor_mode=1 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,1,'Keys',1,'instrument');"
        "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,0),(12,10,1);"
        "UPDATE devices SET chain_id=11 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,12,0,1,'Second')");
    f.write({Fixture::note(42, q * 2, q)});
    f.load();
    f.render();
    const auto both = [&](EventType type, std::size_t count) {
        return f.instruments[0] && f.instruments[1] &&
               f.instruments[0]->events(type) == count && f.instruments[1]->events(type) == count;
    };
    check(f.session.previewMidiNote(1, 65, 96, true), "start an instrument rack audition");
    f.render();
    check(both(EventType::NoteOn, 1), "one audition reaches both instrument branches once");
    check((f.session.midiKeysSounding(1)[1] & 2u) != 0, "the track shows a held rack audition key");
    f.session.stopMidiPreview();
    // The preview driver's minimum audible duration is 20 ms (960 samples).
    while (f.clock < 128 + 960) f.render();
    check(both(EventType::NoteOff, 1) && f.instruments[0]->heard[1].sample == 128 + 960 &&
              f.instruments[1]->heard[1].sample == 128 + 960,
          "both instruments release the short audition at the same minimum duration");
    check((f.session.midiKeysSounding(1)[1] & 2u) == 0, "the audition key clears with its release");
    check(f.session.enqueueMidiInput(f.clock, {0, EventType::NoteOn, 1, 61, 7, 0, 96./127.}) &&
          f.session.enqueueMidiInput(f.clock + 32, {0, EventType::NoteOff, 1, 61, 7, 0, 0.}),
          "queue a monitored note");
    f.render();
    check(both(EventType::NoteOn, 2) && both(EventType::NoteOff, 2),
          "each instrument receives the monitored pair once");

    // Live keyboard notes held inside an Instrument Rack must survive transport Stop, Locate, and Loop wrap.
    check(f.session.enqueueMidiInput(f.clock, {0, EventType::NoteOn, 1, 64, 9, 0, 1.}),
          "start live chord note in Instrument Rack");
    f.render();
    check(both(EventType::NoteOn, 3) && both(EventType::NoteOff, 2),
          "live note sounds in both rack chains before Stop");
    f.session.transport().locate(4096);
    f.render();
    check(both(EventType::NoteOff, 2), "Locate while playing keeps the live note held");
    f.session.transport().play(false);
    f.render();
    check(both(EventType::NoteOff, 2), "Stop does not cut off a live keyboard note held in an Instrument Rack");
    f.session.transport().locate(0);
    f.session.transport().loop(0, 256);
    f.session.transport().play(true);
    for (int i = 0; i < 4; ++i) f.render();
    check(both(EventType::NoteOff, 2), "Locate and Loop wrap do not cut off a live note held in an Instrument Rack");
    check(f.session.enqueueMidiInput(f.clock, {0, EventType::NoteOff, 1, 64, 9, 0, 0.}),
          "release live note");
    f.render();
    check(both(EventType::NoteOff, 3), "live note releases only on actual key-up");

    // Leave Monitor In so the clip can play. Its notes still end on Stop.
    f.store->db().exec("UPDATE tracks SET monitor_mode=0 WHERE id=1");
    f.refresh();
    f.session.transport().loop(0, 256, false);
    f.session.transport().locate(48000);
    f.render();
    check(both(EventType::NoteOn, 4) && both(EventType::NoteOff, 3),
          "the authored clip note enters both rack chains");
    f.session.transport().play(false);
    f.render();
    check(both(EventType::NoteOff, 4), "Stop still releases a clip note through each rack gate");
}

void audioRackNotes(Precision width) {
    Fixture f(width, 128);
    f.store->db().exec(
        "UPDATE devices SET ord=2 WHERE id=1;"
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(10,1,0,'Parallel',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,0),(12,10,1);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,11,0,1,'Delay')");
    f.write({Fixture::note(42, 0, 24024)});
    f.load();
    const auto* instrument = dynamic_cast<Instrument*>(f.session.instanceFor(1));
    while (f.clock < 768) f.render();
    check(instrument && instrument->count == 2 && instrument->heard[0].sample == 512 &&
              instrument->heard[1].sample == 612 && silent(*instrument),
          "an audio effect rack passes a single compensated note pair");
}
}
int main(int argc, char **argv) {
    try {
        test::Groups groups(argc, argv, checks);
        for (auto width : {Precision::Float32, Precision::Float64}) {
            const std::string part = width == Precision::Float32 ? "f32" : "f64";
            if (groups.begin(part, "heldClock-" + part)) heldClock(width);
            if (groups.begin(part, "identities-" + part)) identities(width);
            if (groups.begin(part, "transportAndLegacy-" + part)) transportAndLegacy(width);
            if (groups.begin(part, "pedalEdit-" + part)) pedalEdit(width);
            if (groups.begin(part, "rejection-" + part)) rejection(width);
            if (groups.begin(part, "skippedControllers-" + part)) skippedControllers(width);
            if (groups.begin(part, "exactBoundary-" + part)) exactBoundary(width);
            if (groups.begin(part, "queuedEvents-" + part)) queuedEvents(width);
            if (groups.begin(part, "queuedNoteAtSwap-" + part)) queuedNoteAtSwap(width);
            if (groups.begin(part, "delayedCurve-" + part)) delayedCurve(width);
            if (groups.begin(part, "acquiredLocate-" + part)) acquiredLocate(width);
            if (groups.begin(part, "multiHopLocate-" + part)) multiHopLocate(width);
            if (groups.begin(part, "destinationIdentity-" + part)) destinationIdentity(width);
            if (groups.begin(part, "fanoutReleases-" + part)) fanoutReleases(width);
            if (groups.begin(part, "rackNotesAtSwap-" + part)) rackNotesAtSwap(width);
            if (groups.begin(part, "audioRackNotes-" + part)) audioRackNotes(width);
            if (groups.begin(part, "rackInput-" + part)) rackInput(width);
            if (groups.begin(part, "rackAdmission-" + part)) rackAdmission(width);
            if (groups.begin(part, "drumAdmission-" + part)) drumAdmission(width);
            if (groups.begin(part, "drumChoke-" + part)) drumChoke(width);
            if (groups.begin(part, "choke-and-simultaneous-" + part)) {
                for (bool reverse : {false, true}) {
                    for (int delay : {0, 128}) drumChokeTail(width, reverse, delay, true);
                    for (int delay : {37, 128, 256}) drumChokeTail(width, reverse, delay, false);
                    simultaneousDrums(width, reverse, false);
                    simultaneousDrums(width, reverse, true);
                }
            }
            if (groups.begin(part, "drumReturns-" + part)) drumReturns(width);
            if (groups.begin(part, "rackVelocity-" + part)) rackVelocity(width);
        }
        if (!groups.complete()) return 2;
        check(allocations.load() == 0 && frees.load() == 0 && audio::callbackFileIo.load() == 0,
              "every tested callback, queued handover, retry and acquired transport edit has zero allocation/free/file I/O");
    } catch (const std::exception &e) {
        ++failures;
        std::printf("EXCEPTION: %s\n", e.what());
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
