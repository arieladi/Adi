// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_groups.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/clip_commands.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/engine/launch_gestures.hpp"
#include "adi/engine/project_view.hpp"
#include "adi/engine/session.hpp"
#include "adi/engine/midi_input_capture.hpp"
#include "adi/engine/midi_hardware.hpp"
#include "adi/engine/mpe_output.hpp"
#include "adi/store.hpp"
#include "adi/ui/midi_output_feed.hpp"
#include "adi/ui/note_edits.hpp"
#include "adi/ui/loop_edits.hpp"
#include "adi/transport_settings.hpp"
#include "adi/note_diff.hpp"
#include "adi/ops.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/edit_plan.hpp"
#include "adi/textproj.hpp"
#include "adi/engine/clip_details.hpp"
#include "session_schema_fixture.hpp"
#include "groove_fixture.hpp"
#include "adi/groove.hpp"
#include "adi/groove_edit.hpp"
#include "adi/store_rows.hpp"
#include "temp_directory.hpp"
#include "midi_destinations_fixture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <string_view>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#include <initializer_list>
#include <new>
#include <limits>
#include <span>
#include <thread>
#include <vector>
using namespace adi;
using namespace adi::engine;
namespace { std::atomic<unsigned> allocations{0}; }
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(audio::onAudioThread)++allocations;
}
namespace {
int checks=0,failures=0;
void check(bool ok,const char* label){++checks;if(!ok){++failures;std::printf("FAIL %s\n",label);}}
struct Heard { Event e;std::int64_t clock; };
struct Instrument final:device::DeviceInstance {
    device::DeviceIdentity id;
    std::array<Heard,8192> heard{};std::size_t count=0;std::int64_t clock=0;
    std::int64_t tail=kInfiniteTail;int calls=0; // ADR-0158: most plugins report no tail
    EventFlow flow = EventFlow::Consume;
    bool audible=false;int voices=0;
    const device::DeviceIdentity& identity()const noexcept override{return id;}
    bool loaded()const noexcept override{return true;}
    bool processesDouble()const noexcept override{return true;}
    EventFlow eventFlow()const noexcept override{return flow;}
    bool producesNotes()const noexcept override{return flow == EventFlow::Through;}
    std::int64_t tailSamples()const noexcept override{return tail;}
    void process(const NodeIo& io)noexcept override{
        ++calls;
        for(const auto& e:io.events)if(count<heard.size())heard[count++]={e,clock+e.frame};
        if (io.noteOutput)
            for (const auto& e : io.events)
                if (e.type == EventType::NoteOn || e.type == EventType::NoteOff)
                    io.noteOutput->note(e.frame - io.blockOffset, e.type == EventType::NoteOn, e.channel,
                                        e.dim + 12, -1, e.value);
        if(audible) {
            auto event=io.events.begin();
            for(int frame=io.blockOffset;frame<io.blockOffset+io.frames;++frame) {
                while(event!=io.events.end() && event->frame<=frame) {
                    if(event->type==EventType::NoteOn)++voices;
                    if(event->type==EventType::NoteOff)--voices;
                    ++event;
                }
                for(int c=0;c<io.channels;++c) {
                    if(io.wide())io.out64[c][frame]=voices>0?0.5:0.0;
                    else io.out[c][frame]=voices>0?0.5f:0.0f;
                }
            }
            return;
        }
        for(int c=0;c<io.channels;++c) {
            if(io.wide())std::fill_n(io.out64[c]+io.blockOffset,io.frames,0.0);
            else std::fill_n(io.out[c]+io.blockOffset,io.frames,0.0f);
        }
    }
    int balance()const{int n=0;for(std::size_t i=0;i<count;++i){if(heard[i].e.type==EventType::NoteOn)++n;if(heard[i].e.type==EventType::NoteOff)--n;}return n;}
};
struct LatencyEffect final:device::DeviceInstance {
    device::DeviceIdentity id;
    const device::DeviceIdentity& identity()const noexcept override{return id;}
    bool loaded()const noexcept override{return true;}
    std::int32_t latencySamples()const noexcept override{return 512;}
    void process(const NodeIo& io)noexcept override{for(int c=0;c<io.channels;++c)std::fill_n(io.out[c]+io.blockOffset,io.frames,0.0f);}
};
struct Fixture {
    test::TempDirectory dir{"midi_clips","session"};
    std::unique_ptr<Store> store;Session session;Instrument* instrument=nullptr;Instrument* otherInstrument=nullptr;
    double rate;int block;Precision width;std::int64_t clock=0;
    EventFlow firstDeviceFlow = EventFlow::Consume;
    explicit Fixture(double r=48000,int b=512,Precision w=Precision::Float32):rate(r),block(b),width(w){
        StoreError e{};store=Store::createEmpty(dir.path()/"session.adi",e);if(!store)throw std::runtime_error("create");
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'midi','Keys',0),(9,'master','Master',1); INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.midi','Recorder','instrument'); INSERT INTO device_chains(id,track_id) VALUES(1,1); INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Recorder')");
    }
    void clip(int id=1,std::int64_t on=24024,std::int64_t duration=480480,std::int64_t length=5765760,
              std::uint8_t key=60){
        SQLite::Statement q(store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(?,1,'midi',0,0,?)");q.bind(1,id);q.bind(2,length);q.exec();
        NoteRecord note{};note.start_ticks=on;note.dur_ticks=duration;note.note_id=42;note.key=key;note.channel=3;note.vel_on=93;note.vel_off=37;note.probability=10000;note.tuning_cents=31.25f;
        auto bytes=writeStream<NoteRecord>(FourCC::Notes,std::vector<NoteRecord>{note});
        if(!store->putEventStream(id,"notes",bytes))throw std::runtime_error("ANOT write");
    }
    void load() {
        session.graph().setFadeFrames(0);
        const auto loader = [this](const DeviceRequest& request, std::string&) -> std::unique_ptr<device::DeviceInstance> {
            if (request.device->id == 2) return std::make_unique<LatencyEffect>();
            auto instance = std::make_unique<Instrument>();
            if (request.device->id == 1) instance->flow = firstDeviceFlow;
            (request.device->id == 3 ? otherInstrument : instrument) = instance.get();
            return instance;
        };
        if (!session.load(*store, loader, {2, rate, block, width})) throw std::runtime_error(session.error());
        session.transport().play();
    }
    void render(int n=0, std::span<double> capture={}, const MidiHardwareSink* hardware=nullptr,
                bool exporting=false){
        if(!n)n=block;
        std::array<float,8192> out{};std::array<double,8192> out64{};
        float* channels[]={out.data(),out.data()+4096};double* wide[]={out64.data(),out64.data()+4096};
        AudioIo io;io.frames=n;io.numOut=2;io.streamTimeSamples=clock;
        io.midiHardware=hardware;io.exporting=exporting;
        if(width==Precision::Float64)io.out64=wide;else io.out=channels;
        if(otherInstrument)otherInstrument->clock=clock;
        instrument->clock=clock;
        { const audio::CallbackScope callback; session.process(io); }
        if(width==Precision::Float64)std::copy_n(out64.data(),capture.size(),capture.data());
        else std::copy_n(out.data(),capture.size(),capture.data());
        clock+=n;
    }
    void refresh(){if(!session.refresh(*store))throw std::runtime_error(session.error());}
};
void grooveExtract() {
    Fixture f;
    f.clip();
    const auto grid = textproj::kPPQ / 4;
    auto source = *engine::readClipDetails(*f.store,1).clip;
    source.contentOffsetTicks = grid;
    auto hit = source.notes.front();
    hit.startTicks = grid + grid/8;
    source.notes.push_back(hit);
    hit.startTicks = 3*grid;
    source.notes.push_back(hit);
    hit.startTicks = 2*grid;
    hit.active = false;
    source.notes.push_back(hit);
    const auto extracted = clip_edit::extractGroove(source,2*grid);
    check(extracted.length == 2*grid && extracted.notes.size()==1 && extracted.notes.front().start_ticks==grid/8 &&
          extracted.notes.front().vel_on==127,"SC-240: only sounding hits inside the playing portion become a groove");
    OpRequest create;
    create.opType = "clip.create";
    create.payload = {{"id",2},{"track",1},{"kind","midi"},{"pos",4*grid},{"length",2*grid}};
    const std::array requests{create,clip_edit::grooveNotes(*f.store,2,20,extracted)};
    check(OpJournal(*f.store).commit(requests).ok,"SC-240: drop the groove as a new editable MIDI clip");
    constexpr auto beat = textproj::kPPQ;
    source.contentOffsetTicks = 0;
    source.notes.clear();
    constexpr std::array levels{100,60,90,50,110,70,80,40};
    constexpr std::array expected{115,69,104,58,127,81,92,46};
    hit.active = true;
    for (std::size_t i=0; i<16; ++i) {
        hit.startTicks = i==5 ? 26*beat/10 : static_cast<std::int64_t>(i)*beat/2;
        hit.velocity = static_cast<std::uint8_t>(levels[i%8]);
        source.notes.push_back(hit);
    }
    const auto pattern = clip_edit::extractGroove(source,8*beat);
    bool matches = pattern.length==8*beat && pattern.base==grid && pattern.timing==100 &&
                   pattern.quantize==0 && pattern.random==0 && pattern.velocity==0 && pattern.notes.size()==16;
    for (std::size_t i=0; matches && i<pattern.notes.size(); ++i) {
        const auto& n = pattern.notes[i];
        matches = n.start_ticks==source.notes[i].startTicks && n.key==36 &&
                  n.dur_ticks==beat/16 && n.vel_on==expected[i%8];
    }
    check(matches,"SC-240: two bars retain the late eighth and normalize C1 hits to 127 at 1/64 length");
    source.contentOffsetTicks = grid;
    source.kind = "audio";
    source.loopEnabled = true;
    source.loopLengthTicks = 2*grid;
    source.loopStartTicks = 0;
    const std::array<clip_edit::GrooveHit,3> hits{{{0,92},{grid,74},{2*grid,110}}};
    const auto audioPattern = clip_edit::extractGroove(source,5*grid,hits);
    check(audioPattern.length==2*grid && audioPattern.notes.size()==2 &&
          audioPattern.notes[0].start_ticks==0 && audioPattern.notes[0].vel_on==74 &&
          audioPattern.notes[1].start_ticks==grid && audioPattern.notes[1].vel_on==92,
          "SC-240: rotate a loop to its audible start, omitting the transient beyond the loop");
    const auto copy = engine::readClipDetails(*f.store,2);
    check(copy.clip && copy.clip->notes.size()==1 && copy.clip->notes.front().velocity==127 &&
          copy.clip->notes.front().startTicks==grid/8 && History(*f.store).undo().ok &&
          !engine::readClipDetails(*f.store,2).clip,"SC-240: the new notes and clip undo together");
}
void grooveCommit() {
    Fixture f;
    f.clip(1,textproj::kPPQ/4);
    auto& db = f.store->db();
    test::applyGrooves(db);
    const auto before = f.store->getEventStream(1,"notes");
    OpRequest add;
    add.opType = "groove.set";
    add.payload = groove::edit(1,groove::swings().at(-5));
    check(OpJournal(*f.store).commit(add).ok,"SC-240: add swing for Commit");
    db.exec("INSERT INTO clip_grooves VALUES(1,1)");
    const auto edit = clip_edit::prepareCommitGroove(*f.store,1,48000);
    check(edit.ok && edit.requests.size()==2 && edit.requests.front().opType=="note.applyDiff" &&
          clip_edit::commitPrepared(*f.store,edit).ok,"SC-240: Commit writes one note diff and clears Groove");
    const auto after = f.store->getEventStream(1,"notes");
    const auto notes = rows::readModel(*f.store).notes;
    check(notes.size()==1 && notes.front().startTicks==groove::swings().at(-5).notes.back().start_ticks &&
          notes.front().noteId==42 && notes.front().tuningCents==31.25 && notes.front().velOff==37 &&
          after!=before && groove::read(db).assignments.empty(),"SC-240: preserve identity and articulation");
    History history(*f.store);
    check(history.undo().ok && f.store->getEventStream(1,"notes")==before && groove::read(db).forClip(1) &&
          history.redo().ok && f.store->getEventStream(1,"notes")==after && groove::read(db).assignments.empty(),
          "SC-240: one Undo and Redo restore the exact stream and assignment");
}
void assignRandomGroove(Fixture& f) {
    auto& db = f.store->db();
    test::applyGrooves(db);
    auto p = groove::swings().at(-5);
    p.timing = 0;
    p.random = 100;
    OpRequest add;
    add.opType = "groove.set";
    add.payload = groove::edit(1,p);
    if (!OpJournal(*f.store).commit(add).ok) throw std::runtime_error("create random groove");
    db.exec("INSERT INTO clip_grooves VALUES(1,1)");
}
void grooveRandomCommit() {
    constexpr auto step = textproj::kPPQ/4;
    constexpr auto duration = step*4/5;
    Fixture f;
    f.clip(1,step,duration,514*step);
    std::vector<NoteRecord> stream;
    for (std::uint64_t i=1; i<=512; ++i)
        stream.push_back({static_cast<std::int64_t>(i)*step,duration,i,60,91,64,0,0,10000,0,0});
    if (!f.store->putEventStream(1,"notes",writeStream<NoteRecord>(FourCC::Notes,stream)))
        throw std::runtime_error("write groove notes");
    assignRandomGroove(f);
    const auto commit = [&] {
        const auto edit = clip_edit::prepareCommitGroove(*f.store,1,48000);
        if (!edit.ok || !clip_edit::commitPrepared(*f.store,edit).ok)
            throw std::runtime_error("commit random groove");
        return f.store->getEventStream(1,"notes");
    };
    const auto first = commit();
    const auto notes = rows::readModel(*f.store).notes;
    bool within = notes.size()==stream.size();
    std::int64_t earliest=0,latest=0;
    int changedLengths=0;
    for (const auto& n : notes) {
        const auto on = n.startTicks-static_cast<std::int64_t>(n.noteId)*step;
        const auto off = on+n.durTicks-duration;
        earliest = std::min({earliest,on,off});
        latest = std::max({latest,on,off});
        within = within && n.velOn==91 && n.durTicks>0;
        if (on!=off) ++changedLengths;
    }
    check(within && earliest>=-step*214/1000 && latest<=step*214/1000 &&
          earliest<-step/5 && latest>step/5,"SC-240: Random spans about 51 ticks either way at 960 PPQ");
    check(changedLengths>500,"SC-240: Random moves note ends independently");
    History history(*f.store);
    check(history.undo().ok && history.redo().ok && f.store->getEventStream(1,"notes")==first &&
          history.undo().ok && commit()!=first,"SC-240: Redo replays the draw, another Commit draws again");
}
void grooveRandomShortNotes() {
    constexpr auto beat = textproj::kPPQ;
    constexpr auto step = beat/4;
    constexpr std::size_t count = 64;
    Fixture f;
    // Leave space for either edge to move without crossing a clip boundary.
    f.clip(1,step,beat/50,17*beat);
    std::vector<NoteRecord> stream;
    for (std::uint64_t i=1; i<=count; ++i)
        stream.push_back({static_cast<std::int64_t>(i)*step,i%2==0 ? beat/50 : beat/16,i,60,91,64,0,0,10000,0,0});
    if (!f.store->putEventStream(1,"notes",writeStream<NoteRecord>(FourCC::Notes,stream)))
        throw std::runtime_error("write short groove notes");
    assignRandomGroove(f);
    const auto heard = [&] {
        while (f.clock<17*24000) f.render();
        std::size_t starts=0;
        for (std::size_t i=0; i<f.instrument->count; ++i)
            if (f.instrument->heard[i].e.type==EventType::NoteOn) ++starts;
        return starts==count && f.instrument->balance()==0;
    };
    f.load();
    check(heard(),"SC-240: Random plays every short note and release");
    const auto edit = clip_edit::prepareCommitGroove(*f.store,1,48000);
    if (!edit.ok || !clip_edit::commitPrepared(*f.store,edit).ok)
        throw std::runtime_error("commit short groove notes");
    const auto notes = rows::readModel(*f.store).notes;
    check(notes.size()==count && std::ranges::all_of(notes,[](const auto& n) {
        return n.durTicks>=textproj::kPPQ/480;
    }),"SC-240: Commit Groove keeps short notes at least one sample long even at 8 kHz and 999 BPM");
    f.refresh();
    f.session.transport().locate(0);
    f.clock=0;
    f.instrument->count=0;
    check(heard(),"SC-240: every short note still plays after Commit Groove");
}
void grooveRandomLoop() {
    const auto render = [](bool automated = false) {
        Fixture f;
        constexpr auto beat = textproj::kPPQ;
        f.clip(1,beat/4,beat/5,4*beat);
        f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760");
        assignRandomGroove(f);
        if (automated) {
            f.store->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
                               "VALUES(1,'track',9,'grooveAmount','real','%',0,130); INSERT OR REPLACE INTO groove_global VALUES(1,0)");
            const std::array<AutomationPoint,1> points{{{0,100.,0,1,0,0,1}}};
            const auto data = writeStream<AutomationPoint>(FourCC::Automation,points,1,StreamFlags::SortedByTime);
            if (!f.store->putAutomationData(1,std::nullopt,data)) throw std::runtime_error("random amount lane");
        }
        f.load();
        while (f.clock<96000) f.render(512,{},nullptr,true);
        std::vector<std::int64_t> edges;
        for (std::size_t i=0; i<f.instrument->count; ++i) {
            const auto& h = f.instrument->heard[i];
            if (h.e.type==EventType::NoteOn || h.e.type==EventType::NoteOff)
                edges.push_back(h.clock%24000);
        }
        return edges;
    };
    const auto pass = render();
    check(pass.size()==8 && (pass[0]!=pass[2] || pass[1]!=pass[3]) &&
          std::equal(pass.begin()+2,pass.begin()+6,pass.begin()+4),
          "SC-240: first pass differs, all later passes repeat both edges");
    check(pass!=render(),"SC-240: another isolated render draws a new performance");
    const auto automated = render(true);
    check(automated.size()==8 && (automated[0]!=automated[2] || automated[1]!=automated[3]) &&
          std::equal(automated.begin()+2,automated.begin()+6,automated.begin()+4),
          "DF-W83: automated Random keeps distinct first and repeat draws and the later laps agree");
}
void grooveHistory() {
    const auto& swings = groove::swings();
    check(swings.size() == 10 && swings.at(-10).base == textproj::kPPQ/2 &&
          swings.at(-1).base == textproj::kPPQ/4 &&
          std::abs(static_cast<double>(swings.at(-1).notes.back().start_ticks) -
                   .71 * static_cast<double>(swings.at(-1).length)) < 1.,
          "SC-228: generated eighth and sixteenth pairs span 54 to 71 percent");
    Fixture f;
    f.clip();
    auto& store = *f.store;
    auto& db = store.db();
    test::applyGrooves(db);
    check(!store.essentialExtensionProblem(1035).empty() && store.essentialExtensionProblem(1036).empty(),
          "SC-228: an older reader must not silently drop swing");
    groove::Pattern pattern;
    pattern.name = "Offbeat";
    pattern.notes.push_back({pattern.base + pattern.base / 4, pattern.base / 2, 1, 36, 90, 64, 0, 0, 10000, 0, 0});
    auto commit = [&](const char* name, Payload body) {
        OpRequest request;
        request.opType = name;
        request.payload = std::move(body);
        return OpJournal(store).commit(request).ok;
    };
    check(commit("groove.set", groove::edit(1,pattern)) && commit("clip.setGroove",{{"id",1},{"groove",1}}),
          "SC-228: add and assign a project groove");
    const auto pool = [&] { return groove::read(db); };
    if (!pool().forClip(1)) return;
    History history(store);
    check(commit("groove.setAmount",{{"amount",130.}}) && pool().amount == 130 &&
          !commit("groove.setAmount",{{"amount",131.}}) && history.undo().ok &&
          db.execAndGet("SELECT count(*) FROM groove_global").getInt()==0 && history.redo().ok && pool().amount==130,
          "SC-228: global range, Undo to the absent default, Redo");
    const auto copy = clip_edit::prepareDuplicate(store,1,2,1,{0,2*textproj::kPPQ},48000);
    check(copy.ok && clip_edit::commitPrepared(store,copy).ok && pool().assignments.size()==2 &&
          pool().assignments.at(2)==1 && history.undo().ok && pool().assignments.size()==1,
          "SC-228: a duplicate shares the groove and owns its assignment");
    groove::Tick straight = pattern.length + pattern.base;
    groove::Tick velocity = 60;
    pattern.velocity = -100;
    pattern.apply(1,1,straight,velocity,100);
    check(straight == pattern.length + pattern.base + pattern.base / 4 && velocity == 38,
          "SC-228: repeat the source cycle and reverse the velocity contour");
    pattern.random = 20;
    groove::Tick a = 0, b = 0, again = 0;
    pattern.apply(1,1,a,velocity,100);
    pattern.apply(1,2,b,velocity,100);
    pattern.apply(1,1,again,velocity,100);
    check(a != b && a == again, "SC-228: chord voices get independent offsets stable across rebuilds");
    pattern.random = pattern.velocity = 0;
    pattern.timing = 75;
    check(commit("groove.set",groove::edit(1,pattern)) && pool().forClip(1) && pool().forClip(1)->timing==75 &&
          history.undo().ok && pool().forClip(1)->timing==100, "SC-228: swapping keeps the assignment");
    auto bad = groove::edit(1,pattern);
    bad["pattern"]["data"] = Payload::binary(std::vector<std::uint8_t>{1,2});
    check(!commit("groove.set",bad) && pool().forClip(1)->notes.size()==1,
          "SC-228: reject a malformed stream without replacing the groove");
    check(commit("groove.set",{{"id",1},{"pattern",Payload::object()}}) && pool().assignments.empty() &&
          history.undo().ok && pool().forClip(1) && history.redo().ok && pool().patterns.empty(),
          "SC-228: removing a groove clears its assignment and Undo restores both");
}
void sessionGrooveAmount(bool benchmark = false, bool moving = true) {
    constexpr auto beat = textproj::kPPQ;
    constexpr auto grid = beat / 4;
    Fixture f(48000, 64);
    auto& db = f.store->db();
    test::applyGrooves(db);
    test::seedSessionMarker(db);
    db.exec("INSERT INTO scenes(id,ord,name) VALUES(100,0,'Groove');"
            "INSERT INTO groove_global VALUES(1,0)");
    NoteRecord hit{};
    hit.start_ticks = grid + grid / 4;
    hit.dur_ticks = grid / 2;
    hit.note_id = 1;
    hit.vel_on = 47;
    hit.key = 36;
    hit.probability = 10000;
    const auto data = writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>{hit});
    SQLite::Statement grooveRow(db, "INSERT INTO groove_pool(id,name,length_ticks,base_ticks,quantize,velocity,data)"
                                    " VALUES(1,'Late',?,?,100,100,?)");
    grooveRow.bind(1, static_cast<std::int64_t>(2 * grid));
    grooveRow.bind(2, static_cast<std::int64_t>(grid));
    grooveRow.bind(3, data.data(), static_cast<int>(data.size()));
    grooveRow.exec();
    const int tracks = benchmark ? 24 : 1;
    std::vector<LaunchRequest> requests;
    for (int i = 0; i < tracks; ++i) {
        const auto id = i ? 100 + i : 1;
        const auto key = std::to_string(id);
        if (i)
            db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES("+key+",'midi','Slot',"+key+");"
                    "INSERT INTO device_chains(id,track_id) VALUES("+key+","+key+");"
                    "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES("+key+","+key+",0,1,'Recorder')");
        f.clip(id, grid + 24024, 480480, beat);
        db.exec("UPDATE clips SET track_id="+key+",loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760 WHERE id="+key+";"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES("+key+",100,"+key+");"
                "INSERT INTO clip_launch(clip_id,launch_quant) VALUES("+key+",8);"
                "INSERT INTO clip_grooves VALUES("+key+",1)");
        LaunchRequest request;
        request.track = request.clip = id;
        request.scene = 100;
        requests.push_back(request);
    }
    if (!benchmark) {
        f.clip(2,grid+24024,480480,beat,61);
        db.exec("UPDATE groove_global SET amount=50;"
                "INSERT INTO scenes(id,ord,name) VALUES(101,1,'Legato');"
                "UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760 WHERE id=2;"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,101,2);"
                "INSERT INTO clip_launch(clip_id,launch_quant,legato) VALUES(2,1,1);"
                "INSERT INTO clip_grooves VALUES(2,1)");
    }
    if (moving) {
        db.exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
                "VALUES(1,'track',9,'grooveAmount','real','%',0,130)");
        std::vector<AutomationPoint> points;
        for (int i = 1; i <= 32; ++i) {
            const auto attack = i * beat + grid + 24024;
            for (const auto delta : {-24024,0,24024})
                points.push_back({attack + delta, delta == 0 && i % 2 ? 130. : 0.,0,1,0,0,points.size()+1});
        }
        const auto lane = writeStream<AutomationPoint>(FourCC::Automation, points, 1, StreamFlags::SortedByTime);
        if (!f.store->putAutomationData(1, std::nullopt, lane)) throw std::runtime_error("slot groove automation");
    }
    f.load();
    f.clock = 23888;
    f.session.transport().locate(f.clock);
    f.render();
    for (auto& request : requests) request.incarnation = f.session.launchIncarnation();
    check(f.session.postLaunchGesture(requests), "DF-W83: launch grooved slots");
    const auto before = allocations.load();
    if (benchmark) {
        for (int i=0; i<512; ++i) f.render();
        std::array<double, 4096> times{};
        for (auto& t : times) {
            const auto start = std::chrono::steady_clock::now();
            f.render();
            t = std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
        }
        std::ranges::sort(times);
        std::printf("Session %d tracks, moving=%d p50 %.3f us p99 %.3f us max %.3f us, events %zu\n",
                    tracks, moving, times[times.size()/2], times[times.size()*99/100], times.back(), f.instrument->count);
        check(f.instrument->count > 20, "Session benchmark plays launched notes");
    } else {
        while (f.clock < 119900) f.render();
        const auto& heard = f.instrument->heard;
        check(f.instrument->count == 12 && f.instrument->balance() == 0,
              "DF-W83: four Session laps each own one tuned attack and release");
        for (std::size_t i = 0; i < 4; ++i) {
            const auto& on = heard[3*i];
            const auto& off = heard[3*i+2];
            const auto expected = static_cast<std::int64_t>(i+1)*24000 + (i%2 ? 6000 : 7950);
            check(on.e.type == EventType::NoteOn && on.clock == expected &&
                  on.e.value == (i%2 ? 93. : 33.)/127 && off.e.type == EventType::NoteOff &&
                  off.e.noteId == on.e.noteId && off.clock == expected+2000,
                  "DF-W83: Session follows Main at each original attack, including the launch offset");
        }
    }
    check(allocations.load()==before,"DF-W83: Session groove playback does not allocate");
    if (benchmark) return;
    const auto through = [&](std::int64_t frame) {
        while (f.clock<frame) f.render(static_cast<int>(std::min<std::int64_t>(64,frame-f.clock)));
    };
    auto& heard = f.instrument->heard;
    check(f.session.postLaunchGesture(requests),"relaunch on the next beat");
    through(128500);
    check(f.instrument->count==14 && heard[12].clock==127950,"relaunch follows the fifth beat");
    requests[0].scene=101;
    requests[0].clip=2;
    check(f.session.postLaunchGesture(requests),"pass a sounding note into a Legato slot");
    through(175980);
    check(f.instrument->count==23 && heard[14].clock==128500 && heard[14].e.type==EventType::NoteOff &&
          heard[15].clock==128500 && heard[15].e.type==EventType::NoteOn &&
          heard[17].clock==129950 && heard[17].e.noteId==heard[15].e.noteId &&
          heard[18].clock==150000 && heard[21].clock==175950 && f.instrument->balance()==1,
          "Legato chases a shifted attack once, then follows the song across the seam");
    check(f.session.overrideAutomationLane(1),"override while a shifted note is held");
    through(207000);
    check(f.instrument->count==27 && heard[23].e.noteId==heard[21].e.noteId &&
          heard[23].clock==177950 && heard[24].clock==198750 && f.instrument->balance()==0,
          "an override keeps the sounding duration without retriggering, then takes the manual amount");
    check(f.session.reenableAutomation(1),"restore Main groove while the Legato run continues");
    through(228000);
    check(f.instrument->count==30 && heard[27].clock==223950 && f.instrument->balance()==0,
          "the next lap returns to Main groove with no extra notes");
}
void groovePlayback() {
    constexpr auto grid = textproj::kPPQ / 4;
    Fixture f;
    f.clip(1, grid + 24024);
    const auto original = f.store->getEventStream(1, "notes");
    auto& db = f.store->db();
    test::applyGrooves(db);
    NoteRecord beat{};
    beat.start_ticks = grid + grid / 4;
    beat.dur_ticks = grid / 2;
    beat.note_id = 1;
    beat.vel_on = 47;
    beat.key = 36;
    beat.probability = 10000;
    const auto data = writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>{beat});
    SQLite::Statement insert(db, "INSERT INTO groove_pool(id,name,length_ticks,base_ticks,quantize,velocity,data)"
                                 " VALUES(1,'Late',?,?,100,100,?)");
    insert.bind(1, static_cast<std::int64_t>(2 * grid));
    insert.bind(2, static_cast<std::int64_t>(grid));
    insert.bind(3, data.data(), static_cast<int>(data.size()));
    insert.exec();
    db.exec("INSERT INTO clip_grooves VALUES(1,1)");
    f.load();
    const auto hear = [&](std::int64_t on, int velocity, const char* label) {
        f.session.transport().locate(0);
        auto& inst = *f.instrument;
        inst.count = 0;
        const auto start = f.clock;
        while (f.clock < start + 10800) f.render();
        check(inst.count == 3 && inst.heard[0].clock == start + on &&
              inst.heard[0].e.value == static_cast<double>(velocity) / 127 &&
              inst.heard[2].clock == start + on + 2000 && inst.heard[2].e.value == 37. / 127, label);
    };
    hear(7500, 47, "SC-228: quantize before swing, play groove velocity and preserve duration and release");
    db.exec("INSERT INTO groove_global VALUES(1,50)");
    f.refresh();
    hear(6750, 70, "SC-228: Global Amount scales swing and velocity, leaving straight quantize intact");
    db.exec("UPDATE groove_global SET amount=0");
    f.refresh();
    hear(6000, 93, "SC-228: global zero leaves only straight quantize");
    // The original attack is at frame 6200, not at the clip-local 6100, the
    // quantized 6100, or the delayed 8050. The next loop falls outside the peak.
    db.exec("UPDATE clips SET pos_ticks=48048,content_offset_ticks=24024 WHERE id=1;"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
            "VALUES(1,'track',9,'grooveAmount','real','%',0,130)");
    std::array<AutomationPoint, 3> amounts{};
    for (std::size_t i = 0; i < amounts.size(); ++i) {
        amounts[i].time = grid + static_cast<std::int64_t>(i + 1) * 24024;
        amounts[i].value = i == 1 ? 130. : 0.;
        amounts[i].point_id = i + 1;
    }
    const auto lane = writeStream<AutomationPoint>(FourCC::Automation, amounts, 1, StreamFlags::SortedByTime);
    if (!f.store->putAutomationData(1, std::nullopt, lane)) throw std::runtime_error("groove automation fixture");
    f.refresh();
    hear(8050, 33, "DF-W83: Main samples 130 percent at the original song tick, including clip position and offset");
    f.session.prepare(96000, f.block);
    f.session.transport().locate(0);
    f.instrument->count = 0;
    const auto at96 = f.clock;
    while (f.clock < at96 + 21600) f.render();
    check(f.instrument->count == 3 && f.instrument->heard[0].clock == at96 + 16100 &&
          f.instrument->heard[0].e.value == 33. / 127,
          "DF-W83: changing the device rate keeps groove automation at the same musical tick");
    f.session.prepare(48000, f.block);
    hear(8050, 33, "DF-W83: returning to the first rate preserves Main's envelope");
    db.exec("UPDATE groove_global SET amount=50");
    f.refresh();
    check(f.session.overriddenLanes().contains(1), "DF-W83: moving Amount lights Re-Enable Automation");
    hear(6850, 70, "DF-W83: moving the pool slider overrides Main for played notes");
    check(f.session.reenableAutomation(1) && !f.session.automationOverridden(),
          "DF-W83: the groove lane can be re-enabled");
    hear(8050, 33, "DF-W83: re-enabling returns to the envelope without a song edit");
    db.exec("UPDATE clips SET loop_enabled=1,loop_len_ticks=2882880 WHERE id=1");
    f.refresh();
    f.session.transport().locate(0);
    f.instrument->count = 0;
    const auto begin = f.clock;
    while (f.clock < begin + 21300) f.render();
    const auto& events = f.instrument->heard;
    check(f.instrument->count == 6 && events[0].clock == begin + 8050 && events[0].e.value == 33. / 127 &&
          events[3].clock == begin + 18100 && events[3].e.value == 93. / 127,
          "DF-W83: a repeated note reads Main again at its own unshifted song tick");
    db.exec("UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL WHERE id=1;"
            "UPDATE automation_lanes SET enabled=0 WHERE id=1;UPDATE groove_global SET amount=50");
    f.refresh();
    hear(6850, 70, "DF-W83: disabling the lane returns to the current Groove Pool amount");
    db.exec("UPDATE clips SET pos_ticks=0,content_offset_ticks=0 WHERE id=1");
    db.exec("DELETE FROM clip_grooves");
    f.refresh();
    hear(6100, 93, "SC-228: None restores the original performance");
    check(f.store->getEventStream(1, "notes") == original, "SC-228: audition never rewrites the MIDI clip");
}
// SC-242. A keyboard follows the tuning at the attack. Its release still
// belongs to the mapped note when the next key change has already passed.
void loadThreeDegrees(SQLite::Database& db) {
    db.exec("UPDATE tracks SET monitor_mode=1 WHERE id=1;"
            "INSERT INTO tuning_systems(id,name,source,period_cents,description) VALUES(4,'Three','scala',1200,'');"
            "INSERT INTO tuning_degrees(tuning_id,degree,cents,name) VALUES(4,0,0,'C'),(4,1,350,'D'),(4,2,700,'G');"
            "INSERT INTO key_map(id,pos_ticks,root,scale_id,scale_mask) VALUES(20,0,0,'three',4095),(21,24024,0,'major',2741);"
            "INSERT INTO key_map_tunings VALUES(20,4);"
            "INSERT INTO key_map_degrees VALUES(20,0),(20,1),(20,2)");
}

void liveTuning() {
    Fixture f(48000, 64);
    loadThreeDegrees(f.store->db());
    f.load();
    check(f.session.enqueueMidiInput(17, {0, EventType::NoteOn, 1, 61, 7, 0, .7}) &&
          f.session.enqueueMidiInput(40, {0, EventType::NoteExpression, 1, static_cast<std::uint16_t>(ExpressionDim::Pitch), 7, 0, 1.25}) &&
          f.session.enqueueMidiInput(102, {0, EventType::NoteOff, 1, 61, 7, 0, .4}) &&
          f.session.enqueueMidiInput(120, {0, EventType::NoteOn, 1, 61, 8, 0, .5}), "queue tuned and untuned keys");
    const auto before = allocations.load();
    f.render();
    f.render();
    check(allocations.load() == before, "live tuning allocates nothing on the audio thread");
    const auto& heard = f.instrument->heard;
    check(f.instrument->count == 5 && heard[0].clock == 17 && heard[0].e.type == EventType::NoteOn &&
          heard[0].e.dim == 64 && heard[1].clock == 17 && heard[1].e.type == EventType::NoteExpression &&
          heard[1].e.dim == static_cast<std::uint16_t>(ExpressionDim::Pitch) && heard[1].e.value == -.5 &&
          heard[1].e.noteId == heard[0].e.noteId, "SC-242 All Keys plays the second tuning degree at 350 cents");
    check(f.instrument->count == 5 && heard[2].clock == 40 && heard[2].e.value == .75 &&
          heard[2].e.noteId == heard[0].e.noteId, "live per-note bend adds to the held tuning");
    check(f.instrument->count == 5 && heard[3].clock == 102 && heard[3].e.type == EventType::NoteOff &&
          heard[3].e.dim == 64 && heard[3].e.noteId == heard[0].e.noteId &&
          heard[4].clock == 120 && heard[4].e.dim == 61, "the old key releases in tune and the new attack follows 12-TET");
}

void stageVariations(Store& store) {
    std::ifstream file(ADI_NOTE_VARIATION_SCHEMA);
    if (!file) throw std::runtime_error("SC-230: missing staged variation schema");
    store.db().exec(std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()});
}

void variationPlayback(bool slot, bool outside = false, bool chase = false, bool prefix = false) {
    Fixture f(48000, 64);
    auto& db = f.store->db();
    f.clip(1, 0, 6006, 64 * 24024);
    stageVariations(*f.store);
    std::vector<NoteRecord> notes;
    for (int i = 0; i < 5; ++i) {
        NoteRecord n{};
        n.start_ticks = (i % 2) * 12012;
        n.dur_ticks = 6006;
        n.note_id = static_cast<std::uint64_t>(10 + i);
        n.key = static_cast<std::uint8_t>(60 + i);
        n.vel_on = 70;
        n.vel_off = 37;
        n.probability = i < 2 ? 10000 : i < 4 ? 5000 : 0;
        notes.push_back(n);
    }
    std::swap(notes[1], notes[2]);
    std::swap(notes[2], notes[4]);
    if (chase) {
        for (auto& note : notes) note.start_ticks += 24024;
        notes.front().start_ticks -= 3003; // Still sounding at the loop start.
        auto earlier = notes.front();
        earlier.start_ticks = 24024 - earlier.dur_ticks; // Ends exactly at the start.
        earlier.note_id = 15;
        earlier.key = 65;
        notes.insert(notes.begin(), earlier);
    }
    if (outside) {
        auto extra = notes.front();
        extra.note_id = 15;
        extra.start_ticks = 24024; // At the exclusive end of every pass.
        extra.key = 65;
        notes.push_back(extra);
    }
    check(f.store->putEventStream(1,"notes",writeStream<NoteRecord>(FourCC::Notes, notes)), "SC-230: write grouped notes");
    db.exec("UPDATE clips SET loop_enabled=1,loop_len_ticks=24024;"
            "INSERT INTO note_variations VALUES (1,1,10,20,8,'one'),(2,1,11,-20,8,'one'),"
            "(3,1,12,0,9,'all'),(4,1,13,0,9,'all')");
    if (chase) db.exec("UPDATE clips SET loop_start_ticks=24024,content_offset_ticks=24024");
    if (prefix) db.exec("UPDATE clips SET content_offset_ticks=12012");
    if (outside || chase) db.exec("INSERT INTO note_variations VALUES (5,1,15,0,8,'one')");
    if (slot) {
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(100,0,'One');"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,100,1);"
                "INSERT INTO clip_launch(clip_id,launch_quant) VALUES(1,8)");
        test::seedSessionMarker(db);
    }
    f.load();
    const int start = slot ? 24000 : 0;
    if (slot) {
        f.clock = start - 112;
        f.session.transport().locate(f.clock);
        f.render();
        LaunchRequest launch;
        launch.kind = LaunchRequestKind::SlotPress;
        launch.track = 1;
        launch.scene = 100;
        launch.clip = 1;
        launch.incarnation = f.session.launchIncarnation();
        check(f.session.postLaunchGesture(std::array{launch}), "SC-230: launch variation slot");
    }
    const auto before = allocations.load();
    const auto loopOrigin = start + (prefix ? 50 : 0);
    while (f.clock < loopOrigin + 6400)
        f.render(static_cast<int>(std::min<std::int64_t>(64, loopOrigin + 6400 - f.clock)));
    check(allocations.load() == before && f.instrument->balance() == 0, "SC-230: balanced playback without allocation");
    std::array<std::array<int, 5>, 64> loops{};
    bool up = false, down = false, range = true;
    for (const auto& h : std::span(f.instrument->heard).first(f.instrument->count)) {
        if (h.e.type != EventType::NoteOn) continue;
        const auto k = h.e.dim - 60;
        if (prefix && k == 5 && h.clock >= start && h.clock < loopOrigin) {
            ++loops[0][0]; // The prefix note competes only on the initial pass.
            continue;
        }
        if (k < 0 || k > 4 || h.clock < start || h.clock >= loopOrigin + 6400) { range = false; continue; }
        const auto pass = h.clock < loopOrigin ? 0u : static_cast<std::size_t>((h.clock - loopOrigin) / 100);
        ++loops[pass][static_cast<std::size_t>(k)];
        const auto vel = std::lround(h.e.value * 127);
        if (k == 0) { up |= vel > 70; range &= vel >= 70 && vel <= 90; }
        if (k == 1) { down |= vel < 70; range &= vel >= 50 && vel <= 70; }
    }
    bool one = true, together = true, silent = true;
    int all = 0;
    for (const auto& loop : loops) {
        one &= loop[0] + loop[1] == 1;
        together &= loop[2] == loop[3] && loop[2] <= 1;
        all += loop[2];
        silent &= loop[4] == 0;
    }
    check(silent, slot ? "SC-230: Session zero Chance" : "SC-230: Arrangement zero Chance");
    if (prefix)
        check(one, "SC-230: Session drops the prefix from later Play One draws");
    else if (chase)
        check(one, slot ? "SC-230: Session counts chased members but excludes earlier releases"
                        : "SC-230: Arrangement counts chased members but excludes earlier releases");
    else if (outside)
        check(one, slot ? "SC-230: Session Play One excludes members at the loop end"
                        : "SC-230: Arrangement Play One excludes members at the loop end");
    else
        check(one, slot ? "SC-230: Session Play One each loop" : "SC-230: Arrangement Play One each loop");
    check(together && all > 0 && all < 64, slot ? "SC-230: Session Play All" : "SC-230: Arrangement Play All");
    check(up && down && range, slot ? "SC-230: Session signed velocity" : "SC-230: Arrangement signed velocity");
}

void variationCopies() {
    Fixture f, plain;
    stageVariations(*f.store);
    f.clip();
    auto& db = f.store->db();
    db.exec("INSERT INTO note_variations VALUES(1,1,42,-17,4,'one')");
    OpRequest chance;
    chance.opType = "note.setVariation";
    chance.payload = {{"clip",1},{"notes",Payload::array({{{"note",42},{"prob",3700}}})}};
    check(OpJournal(*f.store).commit(chance).ok, "SC-230: set a non-default Chance before clip copy");
    const auto notes = engine::readClipDetails(*f.store,1);
    const auto copied = ui::copyNotes(*notes.clip,{42},textproj::kPPQ / 2,0,"Duplicate Note");
    check(!copied.ops.empty() && OpJournal(*f.store).commit(copied.ops).ok &&
          db.execAndGet("SELECT count(DISTINCT group_id) FROM note_variations WHERE deviation=-17").getInt() == 2,
          "SC-230: duplicate a note with its own velocity range and independent group");
    if (engine::readClipDetails(*f.store,1).clip->notes.size() == 2)
        check(History(*f.store).undo().ok, "SC-230: undo the duplicate and its variation as one edit");
    const auto source = clip_edit::copyClip(*f.store,1,48000);
    const auto local = clip_edit::preparePaste(*f.store,source,2,1,{0,textproj::kPPQ},48000);
    const auto count = [&] { return db.execAndGet("SELECT count(*) FROM note_variations WHERE deviation=-17").getInt(); };
    check(local.ok && clip_edit::commitPrepared(*f.store,local).ok && count() == 2,
          "SC-230: duplicate retains the variation under its own clip");
    const std::array<std::int64_t,2> ids{1,2};
    const auto joined = clip_edit::prepareMidiConsolidation(*f.store,{{1},{0,0},{0,2 * textproj::kPPQ}},ids,{48000,{}});
    History history(*f.store);
    check(joined.edit.ok && clip_edit::commitPrepared(*f.store,joined.edit).ok && count() == 2 &&
          db.execAndGet("SELECT count(DISTINCT note_id) FROM note_variations").getInt() == 2 &&
          db.execAndGet("SELECT count(DISTINCT group_id) FROM note_variations").getInt() == 2 &&
          db.execAndGet("SELECT count(DISTINCT clip_id) FROM note_variations").getInt() == 1 &&
          history.undo().ok && count() == 2 && history.redo().ok && count() == 2,
          "SC-230: Consolidate remaps colliding note IDs and keeps probability groups separate across Undo and Redo");
    const auto intoPlain = clip_edit::preparePaste(*plain.store,source,7,1,{0,0},48000);
    check(intoPlain.ok && !intoPlain.notice.empty() && clip_edit::commitPrepared(*plain.store,intoPlain).ok &&
          !plain.store->db().tableExists("note_variations") &&
          engine::readClipDetails(*plain.store,7).clip->notes.at(0).probability == 3700,
          "SC-230: paste into plain format warns and retains ANOT without creating a table");
    const auto back = clip_edit::copyClip(*plain.store,7,48000);
    const auto intoStaged = clip_edit::preparePaste(*f.store,back,8,1,{0,2 * textproj::kPPQ},48000);
    check(intoStaged.ok && clip_edit::commitPrepared(*f.store,intoStaged).ok && count() == 2 &&
          engine::readClipDetails(*f.store,8).clip->notes.at(0).probability == 3700 &&
          history.undo().ok && history.redo().ok && count() == 2,
          "SC-230: paste back into staged format does not inherit a colliding note's variation");
}

void velocityDeviationEdits() {
    Fixture f;
    f.clip(1,0,24024);
    stageVariations(*f.store);
    const auto reopen = [&] {
        const auto path = f.store->path();
        f.store.reset();
        StoreError error{};
        f.store = Store::open(path,error);
        if (!f.store) throw std::runtime_error("reopen velocity edit: " + std::string(toString(error)));
    };
    const auto read = [&] { return engine::readClipDetails(*f.store,1); };
    const auto matches = [&](std::size_t count, int velocity, int deviation) {
        const auto current = read();
        return current.clip && current.clip->notes.size() == count &&
               std::all_of(current.clip->notes.begin(),current.clip->notes.end(),[&](const ClipNote& n) {
                   return n.velocity == velocity && n.variation.deviation == deviation && n.releaseVelocity == 37;
               });
    };
    OpRequest request;
    request.opType = "note.setVariation";
    request.payload = {{"clip",1},{"note",42},{"deviation",34}};
    check(OpJournal(*f.store).commit(request).ok && matches(1,93,34), "SC-230: start at 93 to 127");
    const auto rowId = [&] {
        return f.store->db().execAndGet("SELECT coalesce(max(id),0) FROM note_variations").getInt64();
    };
    const auto original = rowId();
    const auto top = ui::drawVelocities(*read().clip,{{42,127}});
    check(OpJournal(*f.store).commit(top.ops).ok && matches(1,127,0) && rowId() == 0,
          "SC-230: raising the base to 127 removes the ungrouped range");
    reopen();
    check(History(*f.store).undo().ok && matches(1,93,34) && rowId() == original,
          "SC-230: one Undo restores the removed range with its original row identity");
    const auto raise = ui::drawVelocities(*read().clip,{{42,120}});
    check(OpJournal(*f.store).commit(raise.ops).ok && matches(1,120,7),
          "SC-230: raising velocity clips the stored positive deviation");
    reopen();
    check(History(*f.store).undo().ok && matches(1,93,34),
          "SC-230: one Undo restores velocity and the original deviation after reopen");
    check(History(*f.store).redo().ok && matches(1,120,7), "SC-230: Redo restores the shortened range");
    const auto copy = ui::copyNotes(*read().clip,{42},textproj::kPPQ / 2,0,"Duplicate Note");
    check(!copy.ops.empty() && OpJournal(*f.store).commit(copy.ops).ok && matches(2,120,7),
          "SC-230: Duplicate after reopen preserves the edited range");
    reopen();
    check(matches(2,120,7), "SC-230: both ranges survive reopening the duplicate");
    check(History(*f.store).undo().ok && matches(1,120,7), "SC-230: undoing Duplicate keeps the shortened source");
    check(History(*f.store).redo().ok && matches(2,120,7),
          "SC-230: source and duplicate agree through reopen, Undo and Redo");
    const auto both = [&](int velocity) {
        const auto current = read();
        if (!current.clip || current.clip->notes.size() != 2) return false;
        const auto& ns = current.clip->notes;
        const auto edit = ui::drawVelocities(*current.clip,{{ns[0].id,velocity},{ns[1].id,velocity}});
        const auto result = notes::commitScalarGesture(*f.store,edit.ops);
        return result && result->ok;
    };
    check(both(93) && matches(2,93,7), "SC-230: returning both to 93 keeps both ranges at 93 to 100");
    if (read().clip->notes.size() != 2) return;
    const auto second = read().clip->notes.back().id;
    request.payload = {{"clip",1},{"notes",Payload::array({{{"note",42},{"deviation",-34},{"group",3},{"mode","one"}},
                                                        {{"note",second},{"deviation",-34}}})}};
    check(OpJournal(*f.store).commit(request).ok && matches(2,93,-34),
          "SC-230: negative ranges with and without a group");
    check(both(8) && matches(2,8,-7), "SC-230: one stroke clamps both negative endpoints at 1");
    reopen();
    check(History(*f.store).undo().ok && matches(2,93,-34) && History(*f.store).redo().ok && matches(2,8,-7),
          "SC-230: undo and redo the stroke with both deviations after reopen");
    check(both(1) && matches(2,1,0) &&
          f.store->db().execAndGet("SELECT count(*) FROM note_variations").getInt() == 1 &&
          read().clip->notes.front().variation.group == 3 && read().clip->notes.front().variation.playOne,
          "SC-230: a zero range keeps group membership and removes the ungrouped side row");
    check(History(*f.store).undo().ok && matches(2,8,-7) && History(*f.store).redo().ok && matches(2,1,0),
          "SC-230: the collapsed range and its side row round trip");
}

void noteVariationHistory() {
    Fixture f;
    f.clip(1, 0, 24024);
    auto& db = f.store->db();
    auto edit = [&](Payload payload, const char* type = "note.setVariation") {
        OpRequest op;
        op.opType = type;
        op.payload = std::move(payload);
        return OpJournal(*f.store).commit(std::vector<OpRequest>{op}).ok;
    };
    const auto probability = [&] {
        return engine::readClipDetails(*f.store, 1).clip->notes.at(0).probability;
    };
    check(edit({{"clip", 1}, {"note", 42}, {"prob", 0}}) && probability() == 0,
          "SC-230: Chance uses native ANOT in a plain project");
    if (probability() == 0) {
        f.load();
        f.render();
        check(f.instrument->count == 0, "SC-230: zero chance plays no attack, pitch or release in Arrangement");
        check(History(*f.store).undo().ok && probability() == 10000 && History(*f.store).redo().ok &&
              probability() == 0, "SC-230: Chance has one exact undo step");
    }
    const Payload varied{{"clip", 1}, {"note", 42}, {"prob", 7000}, {"deviation", -20}, {"group", 3}, {"mode", "one"}};
    check(!edit(varied) && !db.tableExists("note_variations"), "SC-230: plain files do not acquire staged variation rows");
    stageVariations(*f.store);
    const auto count = [&] { return db.execAndGet("SELECT count(*) FROM note_variations").getInt(); };
    const auto saved = [&] {
        return db.execAndGet("SELECT count(*) FROM note_variations WHERE clip_id=1 AND note_id=42 "
                             "AND deviation=-20 AND group_id=3 AND mode='one'").getInt() == 1;
    };
    check(edit(varied) && probability() == 7000 && saved(), "SC-230: signed deviation, Chance and group are one edit");
    check(!edit({{"clip", 1}, {"note", 42}, {"prob", 10001}}) &&
              !edit({{"clip", 1}, {"note", 42}, {"deviation", 35}}) &&
              !edit({{"clip", 1}, {"note", 42}, {"group", 4}}) &&
              !edit({{"clip", 1}, {"note", 99}, {"prob", 0}}) && probability() == 7000 && saved(),
          "SC-230: invalid probability, velocity endpoint, incomplete group and absent note leave the edit intact");
    check(edit({{"clip", 1}, {"note", 42}}, "note.delete") && count() == 0 &&
              History(*f.store).undo().ok && saved() && probability() == 7000,
          "SC-230: deleting and restoring a note also removes and restores its variation");
    check(History(*f.store).undo().ok && count() == 0 && probability() == 0 &&
              History(*f.store).redo().ok && saved() && probability() == 7000,
          "SC-230: the ANOT bytes and the side row travel through history together");
    check(edit({{"clip",1},{"note",63},{"start",48048},{"dur",12012},{"key",69}}, "note.insert"),
          "SC-230: add another note to edit");
    const auto group = Payload::array({{{"note",42},{"prob",3300},{"group",5},{"mode","all"}},
                                       {{"note",63},{"prob",3300},{"group",5},{"mode","all"}}});
    check(edit({{"clip",1},{"notes",group}}) && count() == 2 && probability() == 3300 &&
          History(*f.store).undo().ok && count() == 1 && saved() && probability() == 7000 &&
          History(*f.store).redo().ok && count() == 2 && probability() == 3300,
          "SC-230: one group edit captures the stream once and restores both variations");
    auto repeated = group;
    repeated.push_back(group.front());
    check(!edit({{"clip",1},{"notes",repeated}}) && count() == 2, "SC-230: reject duplicate batch identities");
}

void controllerLayouts() {
    const auto set = [](Store& store, int id, const char* layout) {
        OpRequest op;
        op.opType = "track.setControllerLayout";
        op.payload = {{"id", id}, {"layout", layout}};
        return OpJournal(store).commit(std::vector<OpRequest>{op}).ok;
    };
    const auto stage = [](Store& store) {
        std::ifstream ddl(ADI_CONTROLLER_LAYOUT_SCHEMA);
        if (!ddl) throw std::runtime_error("missing controller layout DDL");
        store.db().exec(std::string{std::istreambuf_iterator<char>(ddl), std::istreambuf_iterator<char>()});
    };
    Fixture f;
    auto& db = f.store->db();
    loadThreeDegrees(db);
    check(!set(*f.store, 1, "black") && !db.tableExists("track_controller_layouts"),
          "SC-242 a released project does not acquire the staged table");
    stage(*f.store);
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'instrument','Other',2),(3,'audio','Mic',3)");
    check(!set(*f.store, 3, "white") && !set(*f.store, 9, "white") && !set(*f.store, 1, "custom"),
          "only fixed layouts on MIDI tracks");
    check(set(*f.store, 1, "black") && set(*f.store, 2, "closest") && set(*f.store, 1, "all"),
          "the choice belongs to each track");
    const auto count = [&] { return db.execAndGet("SELECT count(*) FROM track_controller_layouts").getInt(); };
    check(count() == 1 && History(*f.store).undo().ok && count() == 2 &&
          db.execAndGet("SELECT layout FROM track_controller_layouts WHERE track_id=1").getString() == "black" &&
          History(*f.store).redo().ok && count() == 1 &&
          db.execAndGet("SELECT layout FROM track_controller_layouts WHERE track_id=2").getString() == "closest",
          "All Keys omits the row and undo and redo leave the other track alone");

    const auto audition = [&](const char* layout, std::uint16_t excluded, std::uint16_t lower,
                               std::uint16_t middle, std::uint16_t upper) {
        Fixture live(48000, 64);
        loadThreeDegrees(live.store->db());
        stage(*live.store);
        check(set(*live.store, 1, layout), "save a fixed layout");
        live.load();
        const std::array keys{excluded, lower, middle, upper};
        std::int64_t sample = 0;
        for (const auto key : keys) {
            const auto id = static_cast<std::uint64_t>(key) + 1;
            check(live.session.enqueueMidiInput(sample, {0, EventType::NoteOn, 1, key, id, 0, .7}) &&
                  live.session.enqueueMidiInput(sample + 2, {0, EventType::NoteOff, 1, key, id, 0, .3}), "queue keyboard pair");
            sample += 4;
        }
        live.render();
        const auto& notes = live.instrument->heard;
        const bool closest = std::string_view(layout) == "closest";
        const auto start = closest ? 2u : 0u;
        check(live.instrument->count == start + 7 && notes[start].e.dim == 55 && notes[start + 1].e.dim == 55 &&
              notes[start + 2].e.dim == 60 && notes[start + 3].e.dim == 60 &&
              notes[start + 4].e.dim == 64 && notes[start + 5].e.value == -.5 &&
              notes[start + 6].e.dim == 64 && live.instrument->balance() == 0 &&
              (!closest || notes[0].e.dim == 60), layout);
    };
    audition("white", 61, 59, 60, 62);
    audition("black", 60, 58, 61, 63);
    audition("closest", 61, 55, 60, 63);

    const auto custom = [&](int id, const Payload& values) {
        OpRequest op;
        op.opType = "track.setControllerLayout";
        op.payload = {{"id", id}, {"layout", "custom"}, {"custom", values}};
        return OpJournal(*f.store).commit(std::vector<OpRequest>{op}).ok;
    };
    const Payload saved{{"key", 64}, {"octave", 2}, {"pitchClass", 5}, {"mapTo", "white"},
                        {"skipEvery", 3}, {"octaveEvery", 17}, {"unfilled", "following"}};
    check(!custom(1, saved) && !db.tableExists("track_custom_controller_layouts"),
          "SC-242: fixed layouts do not enable custom storage before 1.51");
    std::ifstream customDdl(ADI_CUSTOM_CONTROLLER_LAYOUT_SCHEMA);
    if (!customDdl) throw std::runtime_error("missing custom layout DDL");
    db.exec(std::string{std::istreambuf_iterator<char>(customDdl), std::istreambuf_iterator<char>()});
    const auto hasSaved = [&] {
        return db.execAndGet("SELECT count(*) FROM track_custom_controller_layouts WHERE track_id=1 AND pinned_key=64 "
                             "AND play_octave=2 AND pitch_class=5 AND map_to='white' AND skip_every=3 "
                             "AND octave_every=17 AND unfilled='following'").getInt() == 1;
    };
    check(custom(1, saved) && hasSaved() && count() == 1,
          "SC-242: save all seven custom values on one track and keep the fixed layout on the other");
    auto bad = saved;
    bad["skipEvery"] = 0;
    check(!custom(1, bad) && !custom(3, saved) && !set(*f.store, 1, "custom") && hasSaved(),
          "SC-242: incomplete or invalid layouts and non-MIDI tracks leave the saved choice alone");
    check(set(*f.store, 1, "black") && !hasSaved() && count() == 2 &&
              History(*f.store).undo().ok && hasSaved() && count() == 1 &&
              History(*f.store).redo().ok && !hasSaved() && count() == 2,
          "SC-242: undo and redo restore the layout choice together with the seven values");

    check(History(*f.store).undo().ok && hasSaved(), "SC-242: return to Custom before closing");
    const auto path = f.store->path();
    f.store.reset();
    StoreError error{};
    f.store = Store::open(path, error);
    if (!f.store) throw std::runtime_error("reopen custom MIDI layout: " + std::string(toString(error)));
    const auto reopened = rows::readCustomControllerLayouts(*f.store);
    const auto fixed = rows::readControllerLayouts(*f.store);
    const CustomControllerLayout example{64, 2, 5, ControllerLayout::White, 3, 17, true};
    check(reopened.size() == 1 && reopened.at(1) == example && fixed.size() == 1 &&
              fixed.at(2) == ControllerLayout::Closest,
          "SC-242: closing and reopening restores Custom and the separate fixed layout on the other track");
    auto belowZero = saved;
    belowZero["octave"] = -7;
    belowZero["octaveEvery"] = 7;
    check(custom(1, belowZero) && rows::readCustomControllerLayouts(*f.store).at(1).octave == -7 &&
              History(*f.store).undo().ok && rows::readCustomControllerLayouts(*f.store).at(1) == example,
          "SC-242: signed 7-EDO octave round trip and Undo");
}

void armedMidiMeter() {
    Fixture f;
    f.store->db().exec("UPDATE tracks SET record_armed=1, monitor_mode=0 WHERE id=1");
    f.load();
    check(f.session.enqueueMidiInput(17, {0, EventType::NoteOn, 1, 60, 7, 0, 96./127.}), "queue an armed note");
    f.render();
    const auto reading = f.session.midiClips()->noteActivity(1);
    check(reading.onsets == 1 && reading.held && reading.velocity == 96,
          "SC-645: the armed meter sees live notes even with monitoring off");
    f.render();
    check(f.session.midiClips()->noteActivity(1).held, "the peak survives silent blocks");
    check(f.session.enqueueMidiInput(f.clock, {0, EventType::NoteOff, 1, 60, 7, 0, 0.}) &&
          f.session.enqueueMidiInput(f.clock + 1, {0, EventType::Controller, 1, 0, 0, 1, .5}), "release and send CC");
    f.render();
    const auto released = f.session.midiClips()->noteActivity(1);
    check(!released.held && released.onsets == 1 && released.data == 1, "release clears the peak and CC lights data");
    f.clip();
    f.refresh();
    f.session.transport().locate(0);
    f.render();
    const auto played = f.session.midiClips()->noteActivity(1);
    check(played.onsets == 2 && played.held && played.velocity == 93, "playback shares the live meter");
}
void monitoredNoteEffect() {
    Fixture f(48000, 128);
    f.firstDeviceFlow = EventFlow::Through;
    f.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1;"
                       "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,1,1,1,'Synth')");
    f.load();
    check(f.session.enqueueMidiInput(17, {0, EventType::NoteOn, 1, 60, 7, 0, .5}) &&
          f.session.enqueueMidiInput(95, {0, EventType::NoteOff, 1, 60, 7, 0, 0.}), "queue a monitored note");
    f.render();
    const auto& synth = *f.otherInstrument;
    check(f.instrument->count == 2 && synth.count == 2 && synth.heard[0].clock == 17 &&
          synth.heard[0].e.dim == 72 && synth.heard[1].clock == 95 && synth.heard[1].e.dim == 72 &&
          synth.heard[0].e.noteId == synth.heard[1].e.noteId && synth.balance() == 0,
          "SC-316: live notes reach the effect before the instrument, with matching unnumbered offs");
}
void unavailableClip() {
    Fixture f;
    f.clip(1);
    f.clip(2);
    f.store->db().exec("UPDATE clips SET alias_of=1 WHERE id=2");
    f.load();
    check(f.session.clipPlaybackUnavailable(2) && !f.session.clipPlaybackUnavailable(1),
          "only the MIDI clip dropped during preparation is tagged unavailable");
    check(std::any_of(f.session.problems().begin(), f.session.problems().end(), [](const auto& problem) {
        return problem == "clips#2: MIDI alias unsupported; silent";
    }), "the dropped MIDI clip's reason is in the session's playback problems");
    f.store->db().exec("UPDATE clips SET alias_of=NULL WHERE id=2");
    f.refresh();
    check(!f.session.clipPlaybackUnavailable(2) && f.session.problems().empty(),
          "a fresh playback generation clears the recovered MIDI clip's diagnostic");
}

void connectMidiHardware(Store& store) {
    OpRequest route;
    route.opType = "routing.connect";
    route.payload = {{"id", 1}, {"srcKind", "track"}, {"src", 1}, {"dstKind", "hw_out"},
                     {"dst", 0}, {"kind", "main"}, {"midiPort", "out:hardware"}, {"midiChannel", 7}};
    if (!OpJournal(store).commit(route).ok) throw std::runtime_error("hardware MIDI route fixture");
}

struct HardwareTrace {
    struct Word { std::int64_t sample = 0; std::uint32_t value = 0; };
    std::array<Word, 64> words{};
    std::size_t size = 0;
    int resets = 0;
    MidiHardwareSink sink{this,
        [](void* context, std::uint64_t port, std::int64_t track, std::int64_t sample, std::uint32_t word) noexcept {
            auto& out = *static_cast<HardwareTrace*>(context);
            if (port == midiPortKey("out:hardware") && track == 1 && out.size < out.words.size())
                out.words[out.size++] = {sample, word};
        },
        [](void* context) noexcept { ++static_cast<HardwareTrace*>(context)->resets; }};

    bool has(std::int64_t sample, std::uint32_t word) const {
        const auto written = std::span(words).first(size);
        return std::any_of(written.begin(), written.end(), [&](const Word& item) {
            return item.sample == sample && item.value == word;
        });
    }
};

void connectMidiTracks(Fixture& f) {
    test::installMidiTrackOutputs(*f.store);
    f.store->db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'midi','Synth',2),(4,'midi','Bass',3);"
        "INSERT INTO device_chains(id,track_id) VALUES(3,2);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,3,0,1,'Synth');"
        "INSERT INTO midi_track_outputs VALUES(1,2,7),(4,2,16);");
}

void midiTrackDestinations() {
    Fixture f(48000, 64);
    connectMidiTracks(f);
    f.clip(1, 0, 24024);
    f.clip(2, 0, 24024, 5765760, 61);
    f.store->db().exec("UPDATE clips SET track_id=4 WHERE id=2");
    f.load();
    f.render();
    f.render();
    const auto& synth = *f.otherInstrument;
    const auto heard = [&](int key, int channel, EventType type, std::int64_t time) {
        for (std::size_t n = 0; n < synth.count; ++n) {
            const auto& hit = synth.heard[n];
            if (hit.clock == time && hit.e.type == type && hit.e.dim == key && hit.e.channel == channel)
                return true;
        }
        return false;
    };
    check(heard(60, 6, EventType::NoteOn, 0) && heard(61, 15, EventType::NoteOn, 0) &&
          heard(60, 6, EventType::NoteOff, 100) && heard(61, 15, EventType::NoteOff, 100) &&
          synth.balance() == 0 && f.instrument->count == 0,
          "SC-277: two MIDI To tracks feed one instrument on separate channels, with timed releases and no local copy");
    check(synth.heard[0].e.noteId != 0 && std::ranges::any_of(
              std::span(synth.heard).first(synth.count), [&](const Heard& hit) {
                  return hit.e.type == EventType::NoteOn && hit.e.noteId != synth.heard[0].e.noteId;
              }), "SC-277: identical authored note IDs on the sources have distinct playback identities");

    f.session.transport().locate(0);
    f.render(64, {}, nullptr, true);
    check(synth.balance() == 2, "SC-277: both MIDI sends reach the instrument during export");
    OpRequest mute;
    mute.opType = "track.setMute";
    mute.payload = {{"id", 1}, {"muted", true}};
    if (!OpJournal(*f.store).commit(mute).ok) throw std::runtime_error("mute a MIDI sender");
    f.refresh();
    const auto boundary = f.clock;
    f.render();
    check(heard(60, 6, EventType::NoteOff, boundary) && heard(61, 15, EventType::NoteOff, boundary + 36) &&
          synth.balance() == 0, "SC-277: muting one source releases only its own voice");
}

void liveMidiTrackDestinations() {
    Fixture f(48000, 64, Precision::Float64);
    f.firstDeviceFlow = EventFlow::Through;
    connectMidiTracks(f);
    f.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1");
    f.load();
    f.session.transport().play(false);
    check(f.session.enqueueMidiInput(5, {0, EventType::NoteOn, 2, 60, 7, 0, .5}) &&
          f.session.enqueueMidiInput(8, {0, EventType::Controller, 2, 0, 0, 1, .25}) &&
          f.session.enqueueMidiInput(33, {0, EventType::NoteOff, 2, 60, 7, 0, 0.}),
          "SC-277: monitor MIDI through a note processor");
    f.render();
    const auto& synth = *f.otherInstrument;
    check(synth.count == 3 && synth.heard[0].clock == 5 && synth.heard[0].e.channel == 6 &&
          synth.heard[0].e.dim == 72 && synth.heard[1].clock == 8 && synth.heard[1].e.type == EventType::Controller &&
          synth.heard[1].e.channel == 6 && synth.heard[1].e.paramId == 1 && synth.heard[2].clock == 33 &&
          synth.heard[2].e.dim == 72 && synth.balance() == 0,
          "SC-277: live MIDI follows the source effect, with controllers, channel and timing preserved");
    check(f.session.enqueueMidiInput(70, {0, EventType::NoteOn, 2, 63, 8, 0, .5}),
          "SC-277: queue a held live note");
    f.render();
    check(synth.balance() == 1, "SC-277: the receiver owns the live voice");
    f.store->db().exec("DELETE FROM midi_track_outputs WHERE track_id=1");
    f.refresh();
    f.render();
    check(synth.balance() == 0, "SC-277: disconnecting a live source retires the held voice");
}
void hardwareMidiOutput(EventFlow localFlow) {
    Fixture f(48000, 64);
    f.firstDeviceFlow = localFlow;
    // A local probe can consume or stop MIDI, but a new hardware sender
    // cannot already host an instrument (SC-404).
    f.store->db().exec("UPDATE plugin_refs SET subtype='effect' WHERE id=1");
    f.clip(1, 0, 24024);
    const std::array<controllers::Point, 1> values{{{0, 0, 0.5, 0, 0, 0}}};
    const auto prepared = controllers::prepareWrite(*f.store, 1, 3, 1, values);
    if (!prepared.ok || !controllers::commitPrepared(*f.store, prepared).ok)
        throw std::runtime_error("hardware MIDI controller fixture");
    connectMidiHardware(*f.store);
    f.load();
    HardwareTrace received;
    const auto& sink = received.sink;
    f.render(64, {}, &sink);
    f.render(64, {}, &sink);
    const auto has = [&](std::int64_t sample, std::uint32_t word) { return received.has(sample, word); };
    check(has(0, 0x20963c5du) && has(0, 0x20b60140u) && has(100, 0x20863c25u),
          localFlow == EventFlow::Stop
              ? "MIDI To sends arranged notes and controllers before a local effect that stops MIDI"
              : "MIDI To sends arranged notes, releases and controller values on the selected hardware channel");
    check(f.instrument->count == 0, "hardware routing takes MIDI before the first local device that stops it");
    const auto before = received.size;
    f.session.transport().locate(0);
    f.render(64, {}, &sink, true);
    check(received.size == before, "export callbacks emit no hardware MIDI");
    const auto selectInput = [&](int channel) {
        SQLite::Statement update(f.store->db(), "UPDATE tracks SET monitor_mode=1,input_ref=? WHERE id=1");
        update.bind(1, midiInputRef({"in:keyboard", channel}));
        update.exec();
    };
    selectInput(2);
    f.refresh();
    f.session.transport().play(false);
    const auto liveAt = f.clock + 5;
    const auto inputKey = midiInputKey("in:keyboard");
    check(f.session.enqueueMidiInput(liveAt, Event{0, EventType::NoteOn, 1, 63, 7, 0, 1}, -1, inputKey) &&
          f.session.enqueueMidiInput(liveAt, Event{0, EventType::NoteOn, 1, 64, 8, 0, 1}, -1,
                                     midiInputKey("in:pads")) &&
          f.session.enqueueMidiInput(liveAt, Event{0, EventType::NoteOn, 2, 65, 9, 0, 1}, -1, inputKey),
          "the hardware MIDI fixture accepts three tagged live notes");
    f.render(64, {}, &sink);
    check(has(liveAt, 0x20963f7fu) && !has(liveAt, 0x2096407fu) && !has(liveAt, 0x2096417fu),
          "MIDI To sends only monitored events from the MIDI From port and channel");
    selectInput(3);
    f.refresh();
    const auto changedAt = f.clock;
    f.render(64, {}, &sink);
    check(has(changedAt, 0x20863f00u), "changing MIDI From releases the note held on hardware");
    check(History(*f.store).undo().ok, "MIDI To can undo the hardware route");
    f.refresh();
    const auto resets = received.resets;
    f.render(64, {}, &sink);
    check(received.resets == resets + 1, "removing the hardware route releases the former output");

    check(History(*f.store).redo().ok, "restore the hardware route for Play-Q");
    OpRequest quantize;
    quantize.opType = "track.setPlayQuantize";
    quantize.payload = {{"id", 1}, {"on", true}, {"grid", "1/32"}, {"forgivenessMs", 1.0}};
    check(OpJournal(*f.store).commit(quantize).ok, "enable Play-Q on the hardware-routed track");
    f.refresh();
    f.session.transport().locate(0);
    f.session.transport().play();
    const auto quantizeStart = f.clock;
    check(f.session.enqueueMidiInput(quantizeStart + 120, Event{0, EventType::NoteOn, 2, 67, 10, 0, 1}, -1, inputKey) &&
          f.session.enqueueMidiInput(quantizeStart + 133, Event{0, EventType::NoteOff, 2, 67, 10, 0, 0}, -1, inputKey) &&
          f.session.enqueueMidiInput(quantizeStart + 140, Event{0, EventType::NoteOn, 1, 68, 11, 0, 1}, -1, inputKey),
          "queue hardware notes on the selected and a rejected MIDI input channel");
    while (f.clock < quantizeStart + 3072)
        f.render(64, {}, &sink);
    check(!has(quantizeStart + 120, 0x2096437fu) && has(quantizeStart + 3000, 0x2096437fu) &&
              has(quantizeStart + 3013, 0x20864300u) &&
              !has(quantizeStart + 140, 0x2096447fu) && !has(quantizeStart + 3000, 0x2096447fu),
          "Play-Q delays hardware notes and their release while keeping the input channel filter");
}

void hardwareMidiMuteAutomation() {
    Fixture f(48000, 64);
    f.store->db().exec("UPDATE plugin_refs SET subtype='effect' WHERE id=1");
    f.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1;"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain) "
        "VALUES(1,'track',1,'mute',1,'real')");
    std::array<AutomationPoint, 5> points{};
    const std::array<std::int64_t, 5> frames{0, 16, 32, 80, 112};
    for (std::size_t i = 0; i < points.size(); ++i) {
        points[i].time = frames[i] * 1'000'000'000 / 48000;
        points[i].value = i % 2 == 0 ? 0.0 : 1.0;
        points[i].point_id = i + 1;
    }
    const auto bytes = writeStream<AutomationPoint>(FourCC::Automation, points, 1,
        StreamFlags::SortedByTime | StreamFlags::TimeIsNanos);
    if (!f.store->putAutomationData(1, std::nullopt, bytes)) throw std::runtime_error("MIDI mute automation fixture");
    connectMidiHardware(*f.store);
    f.load();
    HardwareTrace received;
    const auto note = [&](std::int64_t at, EventType type, std::uint16_t key, std::uint64_t identity) {
        return f.session.enqueueMidiInput(at, {0, type, 0, key, identity, 0, type == EventType::NoteOn ? 1.0 : 0.0});
    };
    check(note(5, EventType::NoteOn, 60, 1) && note(16, EventType::NoteOn, 61, 2) &&
              note(20, EventType::NoteOff, 60, 1) && note(24, EventType::NoteOff, 61, 2) &&
              note(32, EventType::NoteOn, 62, 3) && note(40, EventType::NoteOff, 62, 3) &&
              f.session.enqueueMidiInput(50, {0, EventType::Controller, 0, 0, 0, 64, 1.0}),
          "queue hardware notes around exact mute boundaries and sustain before an idle block");
    f.render(64, {}, &received.sink);
    check(received.has(5, 0x20963c7fu) && received.has(16, kMidiHardwareRelease) &&
              !received.has(16, 0x20963d7fu) && !received.has(20, 0x20863c00u) &&
              received.has(32, 0x20963e7fu) && received.has(40, 0x20863e00u) && received.has(50, 0x20b6407fu),
          "hardware MIDI releases on mute and resumes on unmute within the same block");
    f.render(64, {}, &received.sink);
    check(received.has(80, kMidiHardwareRelease),
          "a mute and unmute inside an event-free block releases the previous hardware sustain exactly");

    f.session.transport().loop(16, 64);
    f.session.transport().locate(60);
    const auto wrapStart = f.clock;
    check(note(wrapStart + 1, EventType::NoteOn, 63, 4) && note(wrapStart + 4, EventType::NoteOn, 64, 5) &&
              note(wrapStart + 20, EventType::NoteOn, 65, 6),
          "queue hardware notes before and at a wrap onto a muted loop start");
    f.render(64, {}, &received.sink);
    check(received.has(wrapStart + 1, 0x20963f7fu) && received.has(wrapStart + 4, kMidiHardwareRelease) &&
              !received.has(wrapStart + 4, 0x2096407fu) && received.has(wrapStart + 20, 0x2096417fu),
          "hardware mute follows the loop wrap and releases before the muted events");
}

void hardwareMpeOutput() {
    Fixture f(48000, 64);
    f.store->db().exec("UPDATE plugin_refs SET subtype='effect' WHERE id=1");
    f.clip(1, 0, 24024);
    const std::array<controllers::Point, 1> values{{{0, 0, 0.5, 0, 0, 0}}};
    const auto controller = controllers::prepareWrite(*f.store, 1, 3, 1, values);
    if (!controller.ok || !controllers::commitPrepared(*f.store, controller).ok)
        throw std::runtime_error("stage the hardware track controller");

    constexpr std::string_view port = "out:hardware-mpe";
    const auto route = [&](std::int64_t id, std::int64_t track, int channel) {
        OpRequest request;
        request.opType = "routing.connect";
        request.payload = {{"id", id}, {"srcKind", "track"}, {"src", track}, {"dstKind", "hw_out"},
                           {"dst", 0}, {"kind", "main"}, {"midiPort", port}, {"midiChannel", channel}};
        return request;
    };
    auto zoned = route(1, 1, 7);
    zoned.payload["mpeZone"] = "upper";
    zoned.payload["mpeMembers"] = 2;
    // Below 1.28 the route keeps its conventional channel. Since 1.28 every
    // writable song is at least 1.28, so the older number is stamped here.
    f.store->db().exec("PRAGMA user_version = " + std::to_string(kSessionSchemaUserVersion));
    check(!OpJournal(*f.store).commit(zoned).ok, "a 1.25 song refuses new MPE zone writes");
    f.store->db().exec("PRAGMA user_version = " + std::to_string(kUserVersion));
    check(kUserVersion >= kMidiMpeSchemaUserVersion && rows::midiMpeRoutingAvailable(*f.store),
          "the production minor takes MPE zones on hardware routes");
    auto incomplete = zoned;
    incomplete.payload.erase("mpeMembers");
    check(!OpJournal(*f.store).commit(incomplete).ok, "the production minor refuses an incomplete zone");
    check(OpJournal(*f.store).commit(zoned).ok, "the production minor writes MPE on the existing hardware route");
    const auto staged = encodePayload({{"midiPort", port}, {"midiChannel", 7},
                                       {"mpeZone", "upper"}, {"mpeMembers", 2}});
    const auto decoded = rows::decodeMidiOutput(staged);
    check(decoded && decoded->mpeZone == MpeOutputZone{true, 2} &&
              !rows::decodeMidiOutput(encodePayload({{"midiPort", port}, {"midiChannel", 7}, {"mpeZone", "upper"}})),
          "the reader recognises complete MPE settings and rejects an incomplete pair");

    f.load();
    ui::MidiOutputFeed feed;
    using Packet = ui::MidiOutputFeed::Packet;
    const auto render = [&](bool exporting = false) {
        {
            ui::MidiOutputFeed::Block driver(feed, f.clock, static_cast<double>(f.clock), 1000);
            f.render(64, {}, &driver.sink, exporting);
        }
        std::vector<Packet> packets;
        for (Packet packet; feed.pop(packet);)
            if (packet.epoch == feed.revision())
                packets.push_back(packet);
        return packets;
    };
    const auto hasWord = [](const auto& packets, std::uint32_t word) {
        return std::ranges::find(packets, word, &Packet::word) != packets.end();
    };
    const auto verifyAttack = [&](const auto& packets, std::int64_t at) {
        const auto note = std::ranges::find(packets, 0x209e3c5du, &Packet::word);
        const auto bendWord = semitonesToBendWord(0.3125, kMpeOutBendSemitones);
        const auto initialBend = 0x20ee0000u | ((bendWord & 0x7fu) << 8) | (bendWord >> 7);
        const auto pitch = std::ranges::find(packets, initialBend, &Packet::word);
        return !packets.empty() && packets.front().zone == ui::MidiOutputFeed::ZoneConfiguration{true, 2} &&
               packets.front().dueMs == static_cast<double>(at) &&
               packets.front().port == midiPortKey(port) && packets.front().track == 1 &&
               note != packets.end() && pitch != packets.end() && pitch < note && pitch->dueMs == note->dueMs &&
               hasWord(packets, 0x20bf0140u) && !hasWord(packets, 0x20bf6500u);
    };
    check(verifyAttack(render(), 0) && f.instrument && f.instrument->count == 0,
          "a typed Upper setup precedes the member attack and its same-frame bend; controller goes to the manager");
    auto packets = render();
    check(hasWord(packets, 0x208e3c25u) && std::ranges::none_of(packets, [](const Packet& p) { return p.zone.has_value(); }),
          "a later block releases the member voice without repeating zone setup");

    feed.reset();
    f.session.transport().locate(0);
    const auto reopenedAt = f.clock;
    check(verifyAttack(render(), reopenedAt), "a new feed epoch resets member state and reissues zone setup");
    const auto setMute = [&](bool muted) {
        OpRequest request;
        request.opType = "track.setMute";
        request.payload = {{"id", 1}, {"muted", muted}};
        if (!OpJournal(*f.store).commit(request).ok)
            throw std::runtime_error("toggle the hardware MPE track mute");
        f.refresh();
    };
    const auto beforeMute = feed.revision();
    setMute(true);
    packets = render();
    check((hasWord(packets, kMidiHardwareRelease) || beforeMute != feed.revision()) &&
              std::ranges::none_of(packets, [](const Packet& p) { return p.zone.has_value(); }),
          "muting a configured MPE track releases it without sending another setup");
    setMute(false);
    f.session.transport().locate(0);
    const auto resumedAt = f.clock;
    check(verifyAttack(render(), resumedAt), "the unmuted track configures its zone before fresh attacks");
    f.session.transport().locate(0);
    check(render(true).empty(), "export renders emit no MPE hardware packets");

    f.store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'midi','Plain Output',2)");
    check(OpJournal(*f.store).commit(route(2, 2, 16)).ok, "an ordinary route keeps its own channel");
    f.refresh();
    f.session.transport().locate(0);
    packets = render();
    check(std::ranges::none_of(packets, [](const Packet& p) { return p.track == 1; }) &&
              f.instrument->count == 0,
          "a staged conflicting MPE range is silent without taking the ordinary track's channel or playing locally");
}

void liveInput() {
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Fixture f(48000, 64, width);
        f.store->db().exec("UPDATE tracks SET record_armed=1,monitor_mode=2 WHERE id=1;"
            "INSERT INTO tracks(id,kind,name,index_in_parent,monitor_mode) VALUES(3,'midi','Other',2,2);"
            "INSERT INTO device_chains(id,track_id) VALUES(3,3);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,3,0,1,'Other')");
        f.load();
        f.instrument->audible = true;
        f.session.transport().play(false);
        f.session.transport().locate(24000);
        auto send = [&](std::int64_t sample, EventType type, std::uint64_t id, std::uint16_t dim, double value) {
            return f.session.enqueueMidiInput(sample, Event{0,type,3,dim,id,0,value});
        };
        check(send(31, EventType::NoteOn, 42, 60, 0.72) &&
              send(63, EventType::NoteExpression, 42, static_cast<std::uint16_t>(ExpressionDim::Pitch), 0.314159) &&
              send(64, EventType::NoteOff, 42, 60, 0.43), "Track input accepts typed, timestamped notes");
        std::array<double,64> pcm{};
        f.render(64, pcm);
        auto& i = *f.instrument;
        check(i.count == 2 && i.heard[0].clock == 31 && i.heard[1].clock == 63 &&
              i.heard[1].e.value == 0.314159 && i.heard[0].e.noteId == i.heard[1].e.noteId &&
              i.heard[0].e.channel == 3, "live note/expression use physical frames and one voice identity while stopped");
        check(pcm[30] == 0 && pcm[31] > 0.2 && pcm[63] > 0.2,
              "a live instrument reaches the main output at its exact onset");
        f.render(17, std::span(pcm).first(17));
        check(i.count == 3 && i.heard[2].clock == 64 && i.heard[2].e.noteId == i.heard[0].e.noteId &&
              i.heard[2].e.value == 0.43 && i.balance() == 0 && f.otherInstrument->count == 0 && pcm[0] == 0,
              "boundary note-off lands in the next short block on the armed instrument only");
        check(send(80, EventType::NoteOn, 43, 62, 0.8), "late event enters the queue");
        f.render();
        check(i.count == 4 && i.heard[3].clock == 81 && i.balance() == 1,
              "late input is played once at the earliest available sample");
        OpRequest arm;
        arm.opType = "track.setArm";
        arm.payload = {{"id",1},{"armed",false}};
        if (!OpJournal(*f.store).commit(arm).ok) throw std::runtime_error("track disarm failed");
        arm.payload = {{"id",3},{"armed",true}};
        if (!OpJournal(*f.store).commit(arm).ok) throw std::runtime_error("track arm failed");
        f.refresh();
        check(send(150, EventType::NoteOff, 43, 62, 0.1) &&
              send(151, EventType::NoteOn, 44, 64, 0.82) &&
              send(152, EventType::NoteOff, 44, 64, 0), "old release and new key both reach the changed graph");
        f.render();
        check(i.count == 5 && i.heard[4].clock == 145 && i.heard[4].e.noteId == i.heard[3].e.noteId &&
              i.balance() == 0, "disarming releases a held voice even after a graph publication");
        check(f.otherInstrument->count == 2 && f.otherInstrument->heard[0].clock == 151 &&
              f.otherInstrument->heard[1].clock == 152 && f.otherInstrument->balance() == 0,
              "arming the other instrument routes new keys without old note-offs");
        const auto beforeReset = f.clock;
        check(send(beforeReset, EventType::NoteOn, 45, 65, 0.8) &&
              f.session.enqueueMidiInput(beforeReset + 1, {0,EventType::Controller,3,0,0,64,1}),
              "new target accepts a held note and sustain");
        f.render();
        const auto resetAt = f.clock;
        check(send(resetAt + 600, EventType::NoteOn, 46, 66, 0.8), "queue a future event from old input");
        f.session.resetMidiInput();
        check(send(resetAt + 4, EventType::NoteOn, 47, 67, 0.8) &&
              send(resetAt + 7, EventType::NoteOff, 47, 67, 0.1),
              "rebound producer can submit beneath the old timestamps");
        f.render();
        auto& other = *f.otherInstrument;
        check(other.count == 8 && other.heard[4].clock == resetAt &&
              other.heard[4].e.noteId == other.heard[2].e.noteId &&
              other.heard[5].clock == resetAt && other.heard[5].e.type == EventType::Controller &&
              other.heard[5].e.paramId == 64 && other.heard[5].e.value == 0 &&
              other.heard[6].clock == resetAt + 4 && other.heard[7].clock == resetAt + 7 && other.balance() == 0,
              "port reset releases notes and sustain and discards obsolete future input");
        check(send(f.clock, EventType::NoteOn, 48, 68, 0.8), "sound another held voice before overflow");
        f.render();
        bool overflow = false;
        for (int queued = 0; queued < 2048; ++queued) {
            if (f.session.enqueueMidiInput(f.clock + 900, {0,EventType::Controller,3,0,0,7,1})) continue;
            overflow = true;
            break;
        }
        f.render();
        check(overflow && other.count == 10 && other.balance() == 0 &&
              other.heard[8].e.noteId == other.heard[9].e.noteId,
              "a full queue refuses and releases held notes safely even if the lost packet was its release");
        check(!send(f.clock, EventType::NoteOn, 0, 68, 0.5) &&
              !send(f.clock, EventType::ParamValue, 20, 68, 0.5),
              "one MIDI input cannot forge addressed parameter events or anonymous notes");
        const auto topChannel = f.clock;
        check(f.session.enqueueMidiInput(topChannel, {0,EventType::NoteOn,15,70,49,0,0.75}) &&
              f.session.enqueueMidiInput(topChannel + 1, {0,EventType::NoteExpression,15,
                  static_cast<std::uint16_t>(ExpressionDim::Pitch),0,0,0.25}) &&
              f.session.enqueueMidiInput(topChannel + 2, {0,EventType::NoteOff,15,70,49,0,0}),
              "the sixteenth channel accepts notes and a channel-wide expression");
        f.render();
        check(other.count == 13 && other.heard[10].e.channel == 15 && other.heard[11].clock == topChannel + 1 &&
              other.heard[11].e.noteId == 0 && other.heard[11].e.value == 0.25 &&
              other.heard[12].e.noteId == other.heard[10].e.noteId && other.balance() == 0,
              "channel-wide expression reaches the instrument with its unaddressed identity");
    }
}
void midiMonitoring() {
    const auto played = [](const Instrument& instrument, EventType type, std::int64_t frame,
                           std::uint16_t key) {
        return std::any_of(instrument.heard.begin(), instrument.heard.begin() + instrument.count,
                           [=](const Heard& event) {
                               return event.clock == frame && event.e.type == type && event.e.dim == key;
                           });
    };
    const auto controller = [](const Instrument& instrument, std::int64_t frame, std::uint32_t cc,
                               double value) {
        return std::any_of(instrument.heard.begin(), instrument.heard.begin() + instrument.count,
                           [=](const Heard& event) {
                               return event.clock == frame && event.e.type == EventType::Controller &&
                                      event.e.paramId == cc && event.e.value == value;
                           });
    };
    const auto key = [](Fixture& f, std::int64_t frame, EventType type, std::uint64_t id, std::uint16_t pitch) {
        return f.session.enqueueMidiInput(frame, {0, type, 3, pitch, id, 0, 0.5});
    };
    const auto cc = [](Fixture& f, std::int64_t frame, std::uint32_t number, double value) {
        return f.session.enqueueMidiInput(frame, {0, EventType::Controller, 3, 0, 0, number, value});
    };
    struct Mode {
        int value;
        bool armed, live, arrange;
        const char* checkLabel;
    };
    constexpr std::array modes{
        Mode{0, true, false, true, "Off keeps Arrangement notes and controllers, with no input even armed"},
        Mode{1, false, true, false, "In hears input unarmed and suppresses Arrangement notes and controllers"},
        Mode{2, false, false, true, "Auto unarmed plays the Arrangement and ignores input"},
    };
    for (const auto& mode : modes) {
        Fixture f;
        f.clip();
        const std::array<controllers::Point, 1> values{{{0, 0, 0.25, 0, 0, 0}}};
        const auto prepared = controllers::prepareWrite(*f.store, 1, 3, 1, values);
        if (!prepared.ok || !controllers::commitPrepared(*f.store, prepared).ok)
            throw std::runtime_error("controller prepare/commit");
        SQLite::Statement set(f.store->db(), "UPDATE tracks SET monitor_mode=?,record_armed=? WHERE id=1");
        set.bind(1, mode.value);
        set.bind(2, static_cast<int>(mode.armed));
        set.exec();
        f.load();
        check(key(f, 50, EventType::NoteOn, 90, 61) && cc(f, 51, 7, 0.75) &&
              key(f, 70, EventType::NoteOff, 90, 61), "enqueue typed input during a playing clip");
        f.render();
        const auto& instrument = *f.instrument;
        check(played(instrument, EventType::NoteOn, 50, 61) == mode.live &&
              played(instrument, EventType::NoteOff, 70, 61) == mode.live &&
              controller(instrument, 51, 7, 0.75) == mode.live &&
              played(instrument, EventType::NoteOn, 100, 60) == mode.arrange &&
              controller(instrument, 0, 1, 0.25) == mode.arrange, mode.checkLabel);
    }

    {
        Fixture overdub;
        overdub.clip();
        overdub.store->db().exec("UPDATE tracks SET record_armed=1,monitor_mode=2 WHERE id=1");
        overdub.load();
        const std::array<std::int64_t, 1> targets{1};
        std::string error;
        check(overdub.session.startMidiInputCapture(targets, error, true) &&
                  key(overdub, 50, EventType::NoteOn, 98, 66) && key(overdub, 150, EventType::NoteOff, 98, 66),
              "start an Auto-monitored overdub while an Arrangement clip plays");
        overdub.render();
        check(played(*overdub.instrument, EventType::NoteOn, 50, 66) &&
                  played(*overdub.instrument, EventType::NoteOn, 100, 60) &&
                  played(*overdub.instrument, EventType::NoteOff, 150, 66),
              "an Auto-monitored overdub hears new input and the Arrangement together");
        overdub.session.midiInputCapture().stop();
        check(key(overdub, 550, EventType::NoteOn, 99, 67), "send live MIDI after the overdub stops");
        overdub.render();
        check(!played(*overdub.instrument, EventType::NoteOn, 550, 67),
              "ending overdub restores Auto suppression over the playing Arrangement clip");
    }

    Fixture f(48000, 64);
    f.clip(1, 0, 12012, 24024);
    f.store->db().exec("UPDATE tracks SET record_armed=1,monitor_mode=2 WHERE id=1;"
                       "UPDATE clips SET pos_ticks=24024 WHERE id=1"); // occupies samples [100,200)
    f.load();
    const auto& instrument = *f.instrument;
    check(key(f, 30, EventType::NoteOn, 91, 61) && cc(f, 31, 64, 1), "hold a live note and sustain before the clip");
    f.render();
    f.render(); // the next block has no live input but the clip starts inside it
    check(played(instrument, EventType::NoteOn, 30, 61) && controller(instrument, 31, 64, 1) &&
          played(instrument, EventType::NoteOff, 100, 61) && controller(instrument, 100, 64, 0) &&
          played(instrument, EventType::NoteOn, 100, 60),
          "Auto releases the live voice and pedal precisely when the Arrangement clip starts");
    check(key(f, 131, EventType::NoteOn, 92, 62) && cc(f, 132, 7, 0.25) &&
          key(f, 133, EventType::NoteOff, 92, 62) && key(f, 199, EventType::NoteOn, 93, 63) &&
          key(f, 200, EventType::NoteOn, 94, 64) && key(f, 215, EventType::NoteOff, 94, 64),
          "queue input inside the clip and at its outgoing boundary");
    f.render();
    f.render();
    check(!played(instrument, EventType::NoteOn, 131, 62) && !controller(instrument, 132, 7, 0.25) &&
          !played(instrument, EventType::NoteOn, 199, 63) && played(instrument, EventType::NoteOn, 200, 64) &&
          played(instrument, EventType::NoteOff, 215, 64) && instrument.balance() == 0,
          "Auto suppresses input throughout the clip, including silence, and reopens at the exact end");

    f.session.transport().loop(80, 205);
    f.session.transport().locate(195);
    const auto loopStart = f.clock;
    check(key(f, loopStart + 4, EventType::NoteOn, 95, 65) &&
          key(f, loopStart + 5, EventType::NoteOn, 96, 66) &&
          key(f, loopStart + 12, EventType::NoteOn, 97, 67), "queue input on either side of a loop wrap");
    f.render();
    check(!played(instrument, EventType::NoteOn, loopStart + 4, 65) &&
          played(instrument, EventType::NoteOn, loopStart + 5, 66) &&
          played(instrument, EventType::NoteOn, loopStart + 12, 67) &&
          played(instrument, EventType::NoteOff, loopStart + 30, 66) &&
          played(instrument, EventType::NoteOff, loopStart + 30, 67),
          "Auto follows the wrapped playhead and closes again where the clip restarts");

    for (const bool followsSelection : {false, true}) {
        Fixture moved(48000, 64);
        moved.clip(1, 0, 12012, 24024);
        moved.store->db().exec("UPDATE tracks SET monitor_mode=2 WHERE id=1;"
                               "UPDATE clips SET pos_ticks=24024 WHERE id=1");
        if (!followsSelection) moved.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
        moved.load();
        if (followsSelection)
            check(moved.session.setSelectionArmedTrack(1), "selecting the Auto track arms it for MIDI monitoring");
        ProjectView view;
        view.refresh(*moved.store);
        OpRequest request;
        request.opType = "clip.move";
        request.payload = {{"id", 1}, {"to", 72072}, {"track", 1}}; // move [100,200) to [300,400)
        const auto edit = view.prepareLocalEdit(*moved.store, request);
        if (!edit || !OpJournal(*moved.store).commit(request).ok || !view.applyLocalEdit(*moved.store, *edit))
            throw std::runtime_error("move was not admitted by the scoped Arrangement view");
        const auto scoped = moved.session.refreshLocalEdit(*moved.store, view);
        check(!scoped, followsSelection ? "moving a clip on a selection-armed Auto track refreshes monitoring ranges"
                                        : "moving a clip on an armed Auto track refreshes its monitoring ranges");
        if (!scoped) moved.refresh();
        check(key(moved, 131, EventType::NoteOn, 98, 61) && key(moved, 135, EventType::NoteOff, 98, 61) &&
              key(moved, 311, EventType::NoteOn, 99, 62), "queue notes inside the old and new clip ranges");
        for (int block = 0; block < 5; ++block) moved.render();
        check(played(*moved.instrument, EventType::NoteOn, 131, 61) &&
              played(*moved.instrument, EventType::NoteOff, 135, 61) &&
              played(*moved.instrument, EventType::NoteOn, 300, 60) &&
              !played(*moved.instrument, EventType::NoteOn, 311, 62),
              "the moved clip allows MIDI input at its old range and blocks it at its new range");
    }
}

void livePlayQuantize() {
    const auto configure = [](Fixture& fixture, bool enabled) {
        OpRequest setting;
        setting.opType = "track.setPlayQuantize";
        setting.payload = {{"id", 1}, {"on", enabled}, {"grid", "1/32"}, {"forgivenessMs", 1.0}};
        return OpJournal(*fixture.store).commit(setting).ok;
    };
    const auto input = [](Fixture& fixture, std::int64_t sample, EventType type, std::uint64_t id, std::uint16_t key) {
        return fixture.session.enqueueMidiInput(sample, {0, type, 0, key, id, 0, .75});
    };
    const auto heard = [](const Instrument& instrument, std::int64_t at, EventType type, std::uint16_t key) {
        const auto end = instrument.heard.begin() + static_cast<std::ptrdiff_t>(instrument.count);
        const auto found = std::find_if(instrument.heard.begin(), end, [&](const Heard& hit) {
            return hit.clock == at && hit.e.type == type && hit.e.dim == key;
        });
        return found == end ? std::uint64_t{0} : found->e.noteId;
    };
    for (const bool savedOff : {false, true}) {
        Fixture exact(48000, 64);
        exact.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1");
        if (savedOff)
            check(configure(exact, false), "persist Play-Q Off");
        exact.load();
        check(input(exact, 11, EventType::NoteOn, 1, 65) && input(exact, 57, EventType::NoteOff, 1, 65),
              "send live input with Play-Q off or absent");
        exact.render();
        const auto id = heard(*exact.instrument, 11, EventType::NoteOn, 65);
        check(id != 0 && heard(*exact.instrument, 57, EventType::NoteOff, 65) == id && exact.instrument->count == 2,
              "saved Off and projects without a Play-Q row keep the exact original live timing");
    }

    Fixture f(48000, 64);
    f.clip();
    f.store->db().exec("UPDATE tracks SET record_armed=1,monitor_mode=2 WHERE id=1;"
                       "UPDATE clips SET pos_ticks=960960 WHERE id=1"); // starts at sample 4000
    check(configure(f, true), "enable persisted Play-Q 1/32 and a one-millisecond forgiveness window");
    f.load();
    f.instrument->audible = true;
    const std::array<std::int64_t, 1> tracks{1};
    std::string error;
    check(f.session.startMidiInputCapture(tracks, error), "start raw Arrangement capture");
    check(f.session.enqueueMidiInput(100, {0, EventType::NoteOn, 0, 66, 91, 0, .75}, 80) &&
              f.session.enqueueMidiInput(120, {0, EventType::NoteExpression, 0, 1, 91, 0, .2}, 100) &&
              f.session.enqueueMidiInput(148, {0, EventType::NoteOff, 0, 66, 91, 0, .4}, 128) &&
              input(f, 3032, EventType::NoteOn, 92, 69) && input(f, 3096, EventType::NoteOff, 92, 69),
          "queue a short expressive note and a second note within late forgiveness");

    while (f.clock < 192)
        f.render();
    check(f.instrument->count == 0, "the unquantized note and its release have arrived without any early sound");
    f.session.midiInputCapture().stop();
    f.render();
    std::array<MidiCapturePacket, 32> captured{};
    const auto capturedCount = f.session.midiInputCapture().drain(captured);
    std::array<std::int64_t, 3> accepted{}, original{};
    std::size_t saved = 0;
    for (const auto& packet : std::span(captured).first(capturedCount)) {
        if (packet.kind == MidiCapturePacket::Kind::Event && saved < accepted.size()) {
            accepted[saved] = packet.timelineSample;
            original[saved++] = packet.inputSample;
        }
    }
    check(saved == 3 && accepted == std::array<std::int64_t, 3>{100, 120, 148} &&
              original == std::array<std::int64_t, 3>{80, 100, 128},
          "Play-Q leaves both Arrangement capture clocks unquantized");

    while (f.clock < 2944)
        f.render();
    check(f.instrument->count == 0, "no delayed note sounds before its grid");
    std::array<double, 64> audio{};
    f.render(64, audio);
    check(audio[55] == 0.0 && audio[56] > .1, "the note becomes audible at sample 3000, the next grid line");
    while (f.clock < 6208)
        f.render();
    const auto id = heard(*f.instrument, 3000, EventType::NoteOn, 66);
    const auto forgiven = heard(*f.instrument, 3032, EventType::NoteOn, 69);
    check(id != 0 && heard(*f.instrument, 3020, EventType::NoteExpression, 1) == id &&
              heard(*f.instrument, 3048, EventType::NoteOff, 66) == id &&
              forgiven != 0 && heard(*f.instrument, 3096, EventType::NoteOff, 69) == forgiven,
          "the delayed note keeps its duration and expression while late forgiveness is immediate");
    const auto clip = heard(*f.instrument, 4100, EventType::NoteOn, 60);
    check(clip != 0 && heard(*f.instrument, 6100, EventType::NoteOff, 60) == clip &&
              f.instrument->voices == 0 && f.instrument->balance() == 0,
          "authored clip notes play at their original samples and physical notes leave no voices held");

    for (const bool turnOff : {false, true}) {
        Fixture cancel(48000, 64);
        cancel.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1");
        check(configure(cancel, true), "enable Play-Q before a pending note");
        cancel.load();
        check(input(cancel, 75, EventType::NoteOn, 1, 67) && input(cancel, 85, EventType::NoteOff, 1, 67),
              "send a complete short note while waiting for a grid line");
        cancel.render();
        cancel.render();
        check(cancel.instrument->count == 0, "both events remain queued beyond the forgiveness window");
        if (turnOff) {
            check(configure(cancel, false), "turn off Play-Q with an attack and release pending");
            cancel.refresh();
            check(input(cancel, 139, EventType::NoteOn, 2, 68) && input(cancel, 149, EventType::NoteOff, 2, 68),
                  "new input is available after the setting changes");
        } else {
            cancel.session.transport().locate(2000);
        }
        while (cancel.clock < 3136)
            cancel.render();
        check(cancel.instrument->count == (turnOff ? 2u : 0u) &&
                  cancel.instrument->balance() == 0 &&
                  (!turnOff || (heard(*cancel.instrument, 139, EventType::NoteOn, 68) != 0 &&
                                heard(*cancel.instrument, 149, EventType::NoteOff, 68) != 0)),
              "disabling Play-Q or seeking clears pending input without replaying a stale note");
    }

    Fixture wrap(48000, 64);
    wrap.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1");
    check(configure(wrap, true), "enable Play-Q for a short Arrangement loop");
    wrap.load();
    wrap.render();
    wrap.session.transport().loop(1000, 2000);
    wrap.session.transport().locate(1980);
    const auto beforeWrap = wrap.clock;
    check(input(wrap, beforeWrap + 5, EventType::NoteOn, 1, 62) &&
              input(wrap, beforeWrap + 11, EventType::NoteOff, 1, 62),
          "send a note just before the wrap and beyond late forgiveness");
    wrap.render();
    const auto wrapped = heard(*wrap.instrument, beforeWrap + 20, EventType::NoteOn, 62);
    check(wrapped != 0 && heard(*wrap.instrument, beforeWrap + 26, EventType::NoteOff, 62) == wrapped,
          "a note due beyond this loop pass plays at the wrap and keeps its release");
    wrap.session.transport().play(false);
    const auto stopped = wrap.clock;
    check(input(wrap, stopped + 11, EventType::NoteOn, 2, 75) && input(wrap, stopped + 26, EventType::NoteOff, 2, 75),
          "live input remains playable with the musical clock stopped");
    wrap.render();
    check(heard(*wrap.instrument, stopped + 11, EventType::NoteOn, 75) != 0 &&
              heard(*wrap.instrument, stopped + 26, EventType::NoteOff, 75) != 0 && wrap.instrument->balance() == 0,
          "a stationary grid leaves stopped monitoring immediate");
}

void noteEditorAudition() {
    Fixture fixture(48000, 64);
    auto& db = fixture.store->db();
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent,record_armed,monitor_mode) "
            "VALUES(3,'midi','Other',2,1,2),(4,'midi','No instrument',3,0,0);"
            "INSERT INTO device_chains(id,track_id) VALUES(3,3);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,3,0,1,'Other')");
    fixture.clip();
    fixture.load();
    auto& session = fixture.session;
    auto& player = *fixture.instrument;
    player.audible = true;
    session.transport().play(false);
    const auto keyOn = [&](std::int64_t track, unsigned key) {
        return (session.midiKeysSounding(track)[key / 64] & (std::uint64_t{1} << (key % 64))) != 0;
    };
    check(!session.previewMidiNote(4, 65, 96, false) && !session.previewMidiNote(1, 128, 96, false) &&
              !session.previewMidiNote(1, 65, 0, false) && !keyOn(4, 65),
          "an audition needs an instrument, a valid key and a nonzero velocity");
    check(session.previewMidiNote(1, 65, 96, true), "audition reaches the unarmed track with monitoring Off");
    session.stopMidiPreview();
    std::array<double,64> output{};
    fixture.render(64, output);
    check(player.count == 1 && player.heard[0].e.type == EventType::NoteOn &&
              player.heard[0].e.value == 96.0 / 127 && output.front() > 0.2 &&
              keyOn(1, 65) && !keyOn(3, 65),
          "press and release in one callback still sounds and lights the requested key on that track");
    for (int i = 0; i < 32 && player.balance() != 0; ++i)
        fixture.render();
    check(player.count == 2 && player.heard[1].e.noteId == player.heard[0].e.noteId &&
              player.heard[1].clock >= 960 && player.balance() == 0 && !keyOn(1, 65),
          "a quick release waits for the driver's minimum duration and clears the key");

    check(session.previewMidiNote(1, 66, 81, false), "a drawn note starts a finite tap without a key-up");
    fixture.render();
    check(player.balance() == 1 && keyOn(1, 66), "a finite tap sounds before its deadline");
    for (int i = 0; i < 128 && player.balance() != 0; ++i)
        fixture.render();
    check(player.balance() == 0 && !keyOn(1, 66), "the finite tap releases itself");

    constexpr std::array<std::int64_t, 1> armed{3};
    std::string error;
    session.transport().locate(0);
    session.transport().play();
    check(session.startMidiInputCapture(armed, error), "start input capture on the other track");
    const auto start = fixture.clock;
    check(session.previewMidiNote(1, 72, 80, true) &&
              session.enqueueMidiInput(start + 3, {0, EventType::NoteOn, 0, 72, 400, 0, .8}) &&
              session.enqueueMidiInput(start + 8, {0, EventType::NoteOff, 0, 72, 400, 0, 0}),
          "an audition can coincide with the same note from Track input");
    fixture.render();
    fixture.render();
    auto& other = *fixture.otherInstrument;
    check(keyOn(1, 60) && keyOn(1, 72) && !keyOn(3, 72) && player.count >= 5 && other.count == 2 &&
              pluginNoteId(player.heard[4].e.noteId) != pluginNoteId(other.heard[0].e.noteId),
          "the mask carries playback and the held audition, with distinct runtime IDs from Track input");
    std::array<MidiCapturePacket, 16> packets{};
    const auto count = session.midiInputCapture().drain(packets);
    int captured = 0;
    bool fromTrack = true;
    for (const auto& packet : std::span(packets).first(count)) {
        if (packet.kind == MidiCapturePacket::Kind::Event) {
            ++captured;
            fromTrack = fromTrack && packet.event.noteId == 400;
        }
    }
    check(captured == 2 && fromTrack, "only the Track input's note and release enter the recording");
    session.midiInputCapture().stop();
    session.stopMidiPreview();
    while (fixture.clock <= start + 960)
        fixture.render();
    check(keyOn(1, 60) && !keyOn(1, 72), "stopping audition leaves the Arrangement note audible and lit");

    check(session.previewMidiNote(3, 76, 90, true), "hold an audition on an instrument about to leave the graph");
    fixture.render();
    check(keyOn(3, 76) && other.balance() == 1, "the other instrument owns its held audition");
    db.exec("DELETE FROM devices WHERE id=3");
    fixture.refresh();
    fixture.render();
    check(!keyOn(3, 76) && !session.previewMidiNote(3, 76, 90, true), "a removed instrument is no longer an audition target");
    db.exec("INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,3,0,1,'Other')");
    fixture.refresh();
    fixture.render();
    check(fixture.otherInstrument == &other && other.balance() == 0 && !keyOn(3, 76),
          "reviving the retained instrument first delivers any pending audition release");
}

void driverMidiCapture() {
    Fixture f(48000, 64);
    f.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1;"
        "INSERT INTO tracks(id,kind,name,index_in_parent,record_armed)"
        " VALUES(3,'midi','Armed without instrument',2,1),(4,'midi','Unarmed',3,0)");
    f.load();
    auto& capture = f.session.midiInputCapture();
    auto& transport = f.session.transport();
    using Kind = MidiCapturePacket::Kind;
    const std::array<std::int64_t,2> tracks{3,1};
    std::string error;
    const auto start = [&] { return f.session.startMidiInputCapture(tracks, error); };
    const auto send = [&](std::int64_t sample, EventType type, std::uint64_t id, std::uint16_t dim = 60) {
        return f.session.enqueueMidiInput(sample, {0,type,3,dim,id,0,0.5});
    };
    check(!f.session.startMidiInputCapture(std::array<std::int64_t,1>{4}, error) &&
          !f.session.startMidiInputCapture(std::array<std::int64_t,2>{3,3}, error),
          "capture rejects an unarmed or duplicate destination");
    transport.play(false);
    transport.loop(6,42,true);
    transport.locate(36);
    check(start() && capture.epoch() != 0 && capture.tracks().size() == 2 &&
          capture.tracks()[0] == 3 && capture.tracks()[1] == 1 && capture.sampleRate() == 48000,
          "capture freezes its epoch, rate and destination list including a track with no instrument");
    const auto epoch = capture.epoch();
    std::array<MidiCapturePacket,16> packets{};
    f.render(16);
    check(capture.state() == MidiCaptureState::Waiting && capture.drain(packets) == 0,
          "stopped rendering does not start a recording span");
    transport.play();
    check(send(15, EventType::NoteOn, 500) && send(15, EventType::NoteOff, 500) && send(18, EventType::NoteOn, 501) &&
          send(22, EventType::NoteExpression, 501, static_cast<std::uint16_t>(ExpressionDim::Pitch)) &&
          send(59, EventType::NoteOff, 501), "queued input crosses two loop boundaries and includes a pre-epoch key");
    f.render();
    check(capture.state() == MidiCaptureState::Recording, "the first playable slice starts the epoch");
    check(send(79, EventType::NoteOn, 502) && send(80, EventType::NoteOff, 502),
          "a late packet and an on-time packet share the next driver's first frame");
    f.render(16);
    capture.stop();
    f.render();
    check(capture.state() == MidiCaptureState::Complete && !start(),
          "stop leaves the completed epoch available until the consumer drains it");
    const auto count = capture.drain(packets);
    const auto span = [&](std::size_t i, std::uint64_t pass, std::int64_t stream,
                          std::int64_t timeline, std::int32_t frames) {
        const auto& p = packets[i];
        return p.kind == Kind::Span && p.epoch == epoch && p.pass == pass &&
               p.streamSample == stream && p.timelineSample == timeline && p.frames == frames;
    };
    const auto event = [&](std::size_t i, std::uint64_t pass, std::int64_t stream,
                           std::int64_t timeline, std::int64_t input, std::int32_t frame,
                           EventType type, std::uint64_t id) {
        const auto& p = packets[i];
        return p.kind == Kind::Event && p.epoch == epoch && p.pass == pass &&
               p.streamSample == stream && p.timelineSample == timeline && p.inputSample == input &&
               p.event.type == type && p.event.frame == frame && p.event.noteId == id && p.event.channel == 3;
    };
    check(count == 10 && span(0,0,16,36,6) && span(2,1,22,6,36) && span(4,2,58,6,22) &&
          span(6,2,80,28,14) && span(9,3,94,6,2),
          "capture emits exact loop spans including the silent final pass and a pass split across callbacks");
    check(event(1,0,18,38,18,2,EventType::NoteOn,501) &&
          event(3,1,22,6,22,0,EventType::NoteExpression,501) &&
          event(5,2,59,7,59,1,EventType::NoteOff,501),
          "input IDs carry held-note ownership across multiple wraps independently of the audible voice");
    check(event(7,2,80,28,79,0,EventType::NoteOn,502) &&
          event(8,2,80,28,80,0,EventType::NoteOff,502) &&
          f.instrument->count == 0,
          "capture preserves the raw stamp and order of late input while Monitor Off silences the instrument");
    transport.locate(12);
    check(start() && capture.epoch() == epoch + 1, "draining permits a new independent recording epoch");
    f.render(12);
    f.session.resetMidiInput();
    capture.stop();
    f.render(12);
    check(capture.state() == MidiCaptureState::InputReset && capture.drain(packets) == 1,
          "losing the source terminates the epoch without a partial next slice");
    check(start(), "start a capture for the seek test");
    f.render(8);
    transport.locate(17);
    f.render(8);
    check(capture.state() == MidiCaptureState::Discontinuity && capture.drain(packets) > 0,
          "a seek finishes the epoch with an explicit discontinuity");
    check(start(), "start a capture for the physical stream gap");
    f.render(8);
    ++f.clock;
    f.render(8);
    check(capture.state() == MidiCaptureState::Discontinuity && capture.drain(packets) > 0,
          "a missing driver frame cannot be joined onto the recording");
    check(start(), "start and wait through count-in");
    transport.locate(10);
    transport.countIn(5);
    const auto beforeLead = f.clock;
    check(send(beforeLead+4,EventType::NoteOn,503) && send(beforeLead+5,EventType::NoteOn,504),
          "count-in and first downbeat receive separate input stamps");
    f.render(8);
    // SC-563: the key pressed in the count-in and held at the downbeat starts the take with the downbeat's key.
    check(capture.drain(packets) == 3 && packets[0].streamSample == beforeLead+5 &&
          packets[0].timelineSample == 10 && packets[0].frames == 3 &&
          packets[1].event.noteId == 503 && packets[1].event.frame == 0 && packets[1].streamSample == beforeLead+5 &&
          packets[2].event.noteId == 504 && packets[2].event.frame == 0,
          "count-in emits no packets and the first downbeat records the event at its exact sample");
    check(send(f.clock,EventType::NoteOff,503) && send(f.clock,EventType::NoteOff,504), "release the count-in keys");
    capture.stop();
    f.render(2);
    check(capture.state() == MidiCaptureState::Complete, "stop the count-in epoch");
    transport.loop(0,1,true);
    transport.locate(0);
    check(start(), "start shortest-loop overflow test");
    for (int block = 0; block < 63; ++block) f.render();
    f.render(63);
    f.render(2);
    std::vector<MidiCapturePacket> ring(4096);
    check(capture.state() == MidiCaptureState::Overflow && capture.drain(ring) == 4095 &&
          ring[4094].pass == 4094, "overflow publishes no partial slice and preserves the complete prefix");
    check(start(), "restart after draining the failed capture");
    f.session.release();
    check(capture.state() == MidiCaptureState::DeviceStopped && capture.drain(packets) == 0,
          "closing the audio device terminates even a capture waiting for its first slice");
}
// Only the owner's timer drains the MIDI capture. A window that stalls for a few seconds (a slow
// save, a plug-in opening) must not end the take: at 64-frame blocks the ring held 4096 slices,
// about five and a half seconds, and the take stopped with "the MIDI recording buffer filled".
// Here the owner drains nothing for eight seconds while notes are played; the take goes on and
// holds every frame and every note.
void midiCaptureOutlastsAStalledOwner() {
    Fixture f(48000, 64);
    f.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
    f.load();
    auto& capture = f.session.midiInputCapture();
    std::string error;
    check(f.session.startMidiInputCapture(std::array<std::int64_t,1>{1}, error), "start a MIDI take");
    const auto startClock = f.clock;
    constexpr int blocks = 6000;
    constexpr int noteOnBlock = 1100, noteOffBlock = 5500;
    const auto noteOn = startClock + noteOnBlock * 64 + 5, noteOff = startClock + noteOffBlock * 64 + 9;
    bool sent = true;
    for (int block = 0; block < blocks; ++block) {
        if (block == noteOnBlock) sent = sent && f.session.enqueueMidiInput(noteOn, {0, EventType::NoteOn, 3, 60, 700, 0, 0.5});
        if (block == noteOffBlock) sent = sent && f.session.enqueueMidiInput(noteOff, {0, EventType::NoteOff, 3, 60, 700, 0, 0.5});
        f.render();
    }
    check(sent && capture.state() == MidiCaptureState::Recording,
          "eight seconds without a drain do not end a MIDI take");
    capture.stop();
    f.render();
    check(capture.state() == MidiCaptureState::Complete, "the stalled take completes when it is stopped");
    std::vector<MidiCapturePacket> packets;
    std::array<MidiCapturePacket, 256> batch{};
    while (const auto count = capture.drain(batch))
        packets.insert(packets.end(), batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(count));
    std::int64_t stream = startClock, timeline = -1, frames = 0, spanStart = -1;
    bool contiguous = !packets.empty(), relativeFrames = true;
    std::vector<std::pair<EventType, std::int64_t>> events;
    for (const auto& packet : packets) {
        if (packet.kind == MidiCapturePacket::Kind::Event) {
            events.emplace_back(packet.event.type, packet.streamSample);
            const auto offset = packet.streamSample - spanStart;
            relativeFrames = relativeFrames && spanStart >= 0 && offset >= 64 &&
                packet.streamSample < stream && packet.event.frame == offset;
            continue;
        }
        spanStart = packet.streamSample;
        if (timeline < 0) timeline = packet.timelineSample;
        contiguous = contiguous && packet.streamSample == stream && packet.timelineSample == timeline && packet.frames > 0;
        stream += packet.frames;
        timeline += packet.frames;
        frames += packet.frames;
    }
    check(contiguous && frames == std::int64_t{blocks} * 64,
          "the stalled take's spans cover every frame it recorded, in order, with no gap");
    check(events.size() == 2 && events[0] == std::pair{EventType::NoteOn, noteOn} &&
              events[1] == std::pair{EventType::NoteOff, noteOff},
          "the notes played while the owner stalled are in the take at their samples");
    check(relativeFrames && events.size() == 2,
          "both events use the held span's start as their frame origin");
}
// SC-563. Live 12 keeps a note already held when recording starts: it begins the new clip and lasts
// until its release. A note released before the start is not recorded.
void midiCaptureKeepsANoteHeldAtTheStart() {
    Fixture f(48000, 64);
    f.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
    f.load();
    auto& capture = f.session.midiInputCapture();
    const auto heldOn = f.clock + 5;
    bool sent = f.session.enqueueMidiInput(heldOn, {0, EventType::NoteOn, 3, 60, 700, 0, 0.75}, -1, 4);
    f.render();
    sent = sent && f.session.enqueueMidiInput(f.clock + 10, {0, EventType::NoteOn, 3, 62, 701, 0, 0.5}) &&
           f.session.enqueueMidiInput(f.clock + 20, {0, EventType::NoteOff, 3, 62, 701, 0, 0.5});
    f.render();
    std::string error;
    check(sent && f.session.startMidiInputCapture(std::array<std::int64_t,1>{1}, error),
          "start a MIDI take with one note held and one released before it");
    const auto startClock = f.clock;
    f.render();
    const auto heldOff = f.clock + 9;
    sent = f.session.enqueueMidiInput(heldOff, {0, EventType::NoteOff, 3, 60, 700, 0, 0.25}, -1, 4);
    f.render();
    f.render();
    capture.stop();
    f.render();
    std::vector<MidiCapturePacket> packets;
    std::array<MidiCapturePacket, 256> batch{};
    while (const auto count = capture.drain(batch))
        packets.insert(packets.end(), batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(count));
    const MidiCapturePacket* span = nullptr;
    std::vector<MidiCapturePacket> events;
    for (const auto& packet : packets) {
        if (packet.kind == MidiCapturePacket::Kind::Span && !span) span = &packet;
        if (packet.kind == MidiCapturePacket::Kind::Event) events.push_back(packet);
    }
    check(sent && span && span->streamSample == startClock && capture.state() == MidiCaptureState::Complete,
          "the held take starts at the first recorded block");
    const bool onset = events.size() == 2 && span && events[0].event.type == EventType::NoteOn &&
        events[0].event.noteId == 700 && events[0].event.dim == 60 && events[0].event.value == 0.75 &&
        events[0].event.frame == 0 && events[0].port == 4 && events[0].streamSample == startClock &&
        events[0].inputSample == startClock && events[0].timelineSample == span->timelineSample;
    check(onset, "the note held when recording starts begins at the take's first sample");
    check(events.size() == 2 && events[1].event.type == EventType::NoteOff && events[1].event.noteId == 700 &&
              events[1].streamSample == heldOff,
          "the held note's release is recorded where it was played, and the note released before is not");
}
// The second reading of the reviews (N7): with a controller moving in every block, each held
// block took a span and an event, so a stalled owner still ended the take after about 2.7 s at
// 64 frames. A block's span now grows the last held span across the events after it.
void midiControllerStreamOutlastsAStalledOwner() {
    Fixture f(48000, 64);
    f.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
    f.load();
    auto& capture = f.session.midiInputCapture();
    std::string error;
    check(f.session.startMidiInputCapture(std::array<std::int64_t,1>{1}, error), "start a MIDI take with a controller stream");
    const auto startClock = f.clock;
    constexpr int blocks = 3000;
    bool sent = true;
    std::vector<std::int64_t> played;
    for (int block = 0; block < blocks; ++block) {
        const auto at = startClock + std::int64_t{block} * 64 + 3;
        const auto value = static_cast<double>(block % 128) / 127.0;
        sent = sent && f.session.enqueueMidiInput(at, {0, EventType::Controller, 3, 0, 0, 1, value});
        played.push_back(at);
        f.render();
    }
    check(sent && capture.state() == MidiCaptureState::Recording,
          "a controller in every block for four seconds without a drain does not end a MIDI take");
    capture.stop();
    f.render();
    check(capture.state() == MidiCaptureState::Complete, "the stalled controller take completes when it is stopped");
    std::vector<MidiCapturePacket> packets;
    std::array<MidiCapturePacket, 256> batch{};
    while (const auto count = capture.drain(batch))
        packets.insert(packets.end(), batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(count));
    std::int64_t stream = startClock, timeline = -1, frames = 0, spanStart = -1;
    bool contiguous = !packets.empty(), covered = true;
    std::vector<std::int64_t> heard;
    for (const auto& packet : packets) {
        if (packet.kind == MidiCapturePacket::Kind::Event) {
            heard.push_back(packet.streamSample);
            // The owner places an event inside the span read before it.
            covered = covered && spanStart >= 0 && packet.streamSample >= spanStart &&
                packet.streamSample < stream && packet.event.frame == packet.streamSample - spanStart;
            continue;
        }
        spanStart = packet.streamSample;
        if (timeline < 0) timeline = packet.timelineSample;
        contiguous = contiguous && packet.streamSample == stream && packet.timelineSample == timeline && packet.frames > 0;
        stream += packet.frames;
        timeline += packet.frames;
        frames += packet.frames;
    }
    check(contiguous && frames == std::int64_t{blocks} * 64,
          "the controller take's spans cover every frame it recorded, in order, with no gap");
    check(heard == played && covered,
          "every controller message keeps its sample and its frame relative to the preceding span");
}
void placement(){
    for(double rate:{44100.,48000.,88200.,96000.,176400.,192000.})for(int block:{64,128,256,512,1024,2048,4096}){
        Fixture f(rate,block);f.clip();f.load();
        const auto on=std::llround(100*rate/48000),off=std::llround(2100*rate/48000);
        while(f.clock<off+block)f.render();
        auto& i=*f.instrument;
        if(i.count!=3 || i.heard[0].clock!=on || i.heard[2].clock!=off)std::printf("rate %.0f block %d got %lld/%lld want %lld/%lld count %zu\n",rate,block,static_cast<long long>(i.heard[0].clock),static_cast<long long>(i.heard[2].clock),on,off,i.count);
        check(i.count==3 && i.heard[0].clock==on && i.heard[2].clock==off,"exact note frames across rates and block sizes");
        check(i.count>=3 && i.heard[0].e.channel==3 && i.heard[0].e.dim==60 && i.heard[0].e.value==93.0/127 && i.heard[2].e.value==37.0/127,"key channel velocity and release velocity survive ANOT");
        check(i.count>=2 && i.heard[1].e.type==EventType::NoteExpression && i.heard[1].e.value==0.3125 && i.heard[1].e.noteId==i.heard[0].e.noteId,"tuning cents reaches instrument as per-note semitones");
    }
}
void takeLanePlayback() {
    Fixture f;
    f.clip(1, 24024);
    f.clip(2, 12012);
    f.store->db().exec("INSERT INTO lanes(id,track_id,name) VALUES(7,1,'Lane');"
                       "UPDATE clips SET lane_id=7 WHERE id=2");
    f.load();
    f.render();
    const auto& instrument = *f.instrument;
    check(f.session.model().clips.size() == 2 && instrument.balance() == 1 &&
          instrument.count == 2 && instrument.heard[0].clock == 100,
          "main lane sends its note and expression while an overlapping take stays silent");
    f.store->db().exec("DELETE FROM clips WHERE id=1");
    f.refresh();
    f.render();
    check(f.session.model().clips.size() == 1 && f.instrument->balance() == 0,
          "refresh releases the main note without activating a stored take");
}
void cleanup(){
    for(int transition=0;transition<6;++transition){
        Fixture f;f.clip(1,0,5765760);f.load();f.render();check(f.instrument->balance()==1,"note sounding before transition");
        const auto before=f.instrument->count;
        if(transition==0)f.session.transport().locate(1000);
        if(transition==1)f.session.transport().play(false);
        if(transition==2)f.session.transport().loop(0,700);
        if(transition==3){f.store->db().exec("UPDATE clips SET muted=1");f.refresh();}
        if(transition==4)f.session.transport().locate(23999);
        if(transition==5){f.store->db().exec("DELETE FROM clips");f.refresh();}
        f.render();
        bool off=false;for(std::size_t n=before;n<f.instrument->count;++n)off=off||f.instrument->heard[n].e.type==EventType::NoteOff;
        if(transition==2) {
            bool atWrap=false;for(std::size_t n=before;n<f.instrument->count;++n)
                atWrap=atWrap || (f.instrument->heard[n].e.type==EventType::NoteOff && f.instrument->heard[n].clock==700);
            check(atWrap,"loop wrap releases note at exact interior frame");
        }
        check(off,transition==0?"locate releases owned note":transition==2?"loop wrap releases owned note":"stop mute end or deletion releases owned note");
        if(transition==0||transition==2){f.session.transport().play(false);f.render();}
        check(f.instrument->balance()==0,"transition leaves no hanging notes");
    }
    Fixture f;f.clip(1,0,5765760);f.load();f.render();f.session.transport().loop(0,1024);f.render();
    const auto before=f.instrument->count;f.render();bool off=false;
    for(std::size_t n=before;n<f.instrument->count;++n)off=off||f.instrument->heard[n].e.type==EventType::NoteOff;
    check(off,"loop wrap exactly at callback boundary releases note");
}
void pendingRelease(){
    Fixture f(48000,1024);f.clip(1,0,240240);
    f.store->db().exec("UPDATE devices SET ord=1;INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,1,0,1,'Delay')");
    f.load();f.render();check(f.instrument->balance()==1,"compensated off is pending before refresh");
    f.store->db().exec("DELETE FROM clips");f.refresh();f.render();f.render();
    check(f.instrument->balance()==0,"refresh cannot discard ownership of a deferred note-off");
    Fixture stopped(48000,1024);stopped.clip(1,0,240240);
    stopped.store->db().exec("UPDATE devices SET ord=1;INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,1,0,1,'Delay')");
    stopped.load();stopped.render();stopped.session.transport().play(false);
    stopped.store->db().exec("DELETE FROM clips");stopped.refresh();stopped.render();stopped.render();
    check(stopped.instrument->balance()==0,"stopped refresh retains deferred off ownership");
}
void concurrentPublication(){
    Fixture f(48000,64);f.clip(1,0,57657600,57657600);f.load();
    std::jthread driver([&](std::stop_token stop){while(!stop.stop_requested()){f.render();std::this_thread::sleep_for(std::chrono::microseconds(100));}});
    for(int i=0;i<8;++i){f.store->db().exec(i%2?"UPDATE clips SET muted=0":"UPDATE clips SET muted=1");f.refresh();}
    driver.request_stop();driver.join();
    f.session.transport().play(false);f.render();
    check(f.instrument->balance()==0,"concurrent publication and stop leave no owned notes");
    check(f.instrument->count<f.instrument->heard.size(),"concurrent recorder capacity covers all events");
}
void capacity(){
    Fixture f;f.clip(1,0,5765760);
    std::vector<NoteRecord> notes(200);
    for(std::size_t i=0;i<notes.size();++i){auto& n=notes[i];n.dur_ticks=5765760;n.note_id=i+1;n.key=60;n.vel_on=100;n.probability=10000;}
    f.store->putEventStream(1,"notes",writeStream<NoteRecord>(FourCC::Notes,notes));f.load();f.render();
    check(f.instrument->balance()==128 && f.session.midiClips()->droppedNotes()==72,"polyphony refuses and counts excess ons");
    f.session.transport().play(false);f.render();
    check(f.instrument->balance()==0,"capacity pressure still releases every admitted note");
}
void overflowRelease(){
    Fixture f;f.clip(1,0,240240);f.load();
    auto* graph=f.session.graph().currentGraph();graph->setEventCapacity(4);graph->prepare(48000,512);
    f.render();
    const auto target=graph->find(*f.session.nodeFor(1)); // the instrument itself: outputFor is the strip (ADR-0163)
    Event filler;filler.type=EventType::ParamValue;
    for(int i=0;i<4;++i)graph->pushInputEvent(target,filler);
    f.render();check(f.instrument->balance()==1,"full destination refused the scheduled off");
    f.render();check(f.instrument->balance()==0,"a dropped forwarded off is retried without hanging");
}
void trimSourcePrefix(){
    Fixture f(48000,4096);f.clip(1,0,5765760,5765760);
    f.store->db().exec("UPDATE clips SET pos_ticks=11531520");
    const std::array<std::int64_t,1> tracks{1};
    edit_plan::Options options;options.policy.automationFollowsClips=false;
    const auto prepared=edit_plan::prepareTrim(*f.store,
        edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,4*5765760}),
        {1,{0,5765760}},options);
    check(prepared.ok && clip_edit::commitPrepared(*f.store,prepared).ok,
          "MIDI left extension commits a signed source prefix through the material planner");
    const auto details=readClipDetails(*f.store,1);
    check(details.clip && details.clip->contentOffsetTicks==-5765760 &&
              details.clip->endMarkerTicks==5765760 && details.clip->propertiesProblem.empty(),
          "Clip View derives the original End from a signed Start and extended visible span");
    f.load();while(f.clock<76000)f.render();
    bool on=false,off=false;
    for(std::size_t i=0;i<f.instrument->count;++i) {
        const auto& heard=f.instrument->heard[i];
        if(heard.e.type==EventType::NoteOn)on=on || heard.clock==48000;
        if(heard.e.type==EventType::NoteOff)off=off || heard.clock==72000;
    }
    check(on && off && f.instrument->balance()==0,
          "MIDI signed source prefix preserves anchored note-on/off and releases at the original end");
    OpRequest marker;marker.opType="clip.setStartMarker";marker.payload={{"id",1},{"ticks",0}};
    check(OpJournal(*f.store).commit(marker).ok &&
              f.store->db().execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=1").getInt64()==5765760,
          "moving Start after a signed trim pins the original derived End");
    check(History(*f.store).undo().ok &&
              f.store->db().execAndGet("SELECT content_offset_ticks FROM clips WHERE id=1").getInt64()==-5765760,
          "marker undo restores the signed trimmed source prefix");
    for(const int begin:{0,5}) {
        Fixture tie(44100,2048);tie.clip(1,0,5765760,5765760);
        SQLite::Statement row(tie.store->db(),"UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=?,length_ns=?");
        row.bind(1,begin);row.bind(2,35000000-begin);row.exec();tie.load();tie.render();
        bool end=false;
        for(std::size_t i=0;i<tie.instrument->count;++i)
            if(tie.instrument->heard[i].e.type==EventType::NoteOff)end=end || tie.instrument->heard[i].clock==1544;
        check(end && tie.instrument->balance()==0,"linear MIDI retains the native end sample when its left edge changes");
    }
}
void nanosecondEnd(){
    Fixture f;f.clip(1,0,5765760);
    f.store->db().exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=2093751");
    f.load();f.render();
    check(f.instrument->count==3 && f.instrument->heard[2].clock==101,"nanosecond clip end rounds the absolute endpoint once");
}
void maximumLocate(){
    Fixture f;f.clip(1,0,5765760);f.load();f.render();
    f.session.transport().locate(std::numeric_limits<std::int64_t>::max());f.render();
    check(f.instrument->balance()==0,"maximum sample locate releases notes without overflow");
}
// SC-232: Options > Chase MIDI Notes. On (Live's default), a note already sounding where playback
// starts, where a Locate lands and where the loop wraps to is played from there. Off, it is not;
// a note that starts at that very point still plays. The default clip's note sounds from sample 100
// to 2100 (Fixture::clip, 120 BPM at 48 kHz).
void chaseControlsPitchProgramSwitch() {
    constexpr std::int64_t quarter = textproj::kPPQ; // 24,000 samples at 120 BPM, 48 kHz
    const auto findCtrl = [](const Fixture &f, std::size_t from, std::uint32_t param, int ch, double expected) {
        for (std::size_t i = from; i < f.instrument->count; ++i) {
            const auto &e = f.instrument->heard[i].e;
            if (e.type == EventType::Controller && e.paramId == param && e.channel == ch &&
                std::abs(e.value - expected) < 1e-6)
                return static_cast<std::int64_t>(f.instrument->heard[i].clock);
        }
        return std::int64_t{-1};
    };
    const auto countCtrl = [](const Fixture &f, std::size_t from, std::uint32_t param, int ch) {
        int n = 0;
        for (std::size_t i = from; i < f.instrument->count; ++i) {
            const auto &e = f.instrument->heard[i].e;
            if (e.type == EventType::Controller && e.paramId == param && e.channel == ch)
                ++n;
        }
        return n;
    };
    const auto addLane = [](Store &store, std::int64_t clipId, int ch, int ctrl,
                            std::span<const controllers::Point> pts) {
        auto prep = controllers::prepareWrite(store, clipId, ch, ctrl, pts);
        if (!prep.ok || !controllers::commitPrepared(store, prep).ok)
            throw std::runtime_error("SC-08 controller prepare/commit: " + prep.error);
    };

    // Part 1: midi.chaseControllers and midi.chasePitchBend
    {
        Fixture f(48000, 64);
        // Clip 1: [0, 48000), CC 7 = 0.8 at 0 (Hold) then 0.2 at 24000; Pitch Bend = 0.75 at 0 (Hold) then 0.25 at 24000.
        f.clip(1, 0, 2 * quarter, 2 * quarter);
        const std::array<controllers::Point, 2> cc1{{{0, 0, 0.8, 0, 0, 0}, {0, quarter, 0.2, 0, 0, 0}}};
        const std::array<controllers::Point, 2> pb1{{{0, 0, 0.75, 0, 0, 0}, {0, quarter, 0.25, 0, 0, 0}}};
        addLane(*f.store, 1, 3, 7, cc1);
        addLane(*f.store, 1, 3, kCtrlPitchBend, pb1);
        f.load();
        check(f.session.chaseMidiControllers() && f.session.chaseMidiPitchBend() && f.session.chaseMidiProgramChange(),
              "SC-08: chase controllers, pitch bend, and program change default to on");

        // Default on: starting mid-clip chases both CC 7 and Pitch Bend.
        f.session.transport().play(false);
        f.session.transport().locate(1000);
        f.session.transport().play();
        f.clock = 1000;
        f.render();
        check(findCtrl(f, 0, 7, 3, 0.8) == 1000 && findCtrl(f, 0, kCtrlPitchBend, 3, 0.75) == 1000,
              "SC-08: with chase on, starting mid-clip chases both CC and pitch bend");

        // Chase controllers OFF, pitch bend ON: CC 7 is not chased at 1000, pitch bend still is,
        // and CC 7's later authored point at 24000 still fires.
        f.session.setChaseMidiControllers(false);
        check(!f.session.chaseMidiControllers(), "SC-08: chaseMidiControllers reads off");
        f.session.transport().play(false);
        f.render();
        auto mark = f.instrument->count;
        f.session.transport().locate(1000);
        f.session.transport().play();
        f.clock = 1000;
        while (f.clock < 23936)
            f.render();
        check(countCtrl(f, mark, 7, 3) == 0 && findCtrl(f, mark, kCtrlPitchBend, 3, 0.75) == 1000,
              "SC-08: chaseControllers off suppresses mid-clip CC chase while keeping pitch bend chase");
        while (f.clock < 24128)
            f.render();
        check(findCtrl(f, mark, 7, 3, 0.2) == 24000,
              "SC-08: chaseControllers off still fires subsequent authored CC points");

        // Starting right AT a clip's start (0) or authored CC point (24000) still sends it even with chase off.
        f.session.transport().play(false);
        f.render();
        mark = f.instrument->count;
        f.session.transport().locate(0);
        f.session.transport().play();
        f.clock = 0;
        f.render();
        check(findCtrl(f, mark, 7, 3, 0.8) == 0,
              "SC-08: chaseControllers off still sends CC when playback lands on the clip start");
        f.session.transport().play(false);
        f.render();
        mark = f.instrument->count;
        f.session.transport().locate(24000);
        f.session.transport().play();
        f.clock = 24000;
        f.render();
        check(findCtrl(f, mark, 7, 3, 0.2) == 24000,
              "SC-08: chaseControllers off still sends an authored CC point located on directly");

        // Suppressing Clip 1's 0.8 must NOT prevent Clip 2 from sending 0.8 at its own start (48000).
        {
            Fixture sameVal(48000, 64);
            sameVal.clip(1, 0, quarter, quarter);
            sameVal.clip(2, 0, quarter, quarter);
            sameVal.store->db().exec("UPDATE clips SET pos_ticks=" + std::to_string(2 * quarter) + " WHERE id=2");
            const std::array<controllers::Point, 1> hold{{{0, 0, 0.8, 0, 0, 0}}};
            addLane(*sameVal.store, 1, 3, 7, hold);
            addLane(*sameVal.store, 2, 3, 7, hold);
            sameVal.load();
            sameVal.session.setChaseMidiControllers(false);
            sameVal.session.transport().play(false);
            sameVal.session.transport().locate(1000);
            sameVal.session.transport().play();
            sameVal.clock = 1000;
            while (sameVal.clock < 47936)
                sameVal.render();
            check(countCtrl(sameVal, 0, 7, 3) == 0,
                  "SC-08: suppressed Clip 1 CC stays silent through Clip 1 and the gap");
            while (sameVal.clock < 48128)
                sameVal.render();
            check(findCtrl(sameVal, 0, 7, 3, 0.8) == 48000,
                  "SC-08: Clip 2 starting with the same CC value still emits at Clip 2 start");
        }

        // Loop wrap inside Clip 1 with chaseControllers off does not chase CC 7.
        f.session.transport().play(false);
        f.render();
        f.session.transport().loop(1000, 1200);
        f.session.transport().locate(1000);
        mark = f.instrument->count;
        f.session.transport().play();
        f.clock = 1000;
        for (int b = 0; b < 8; ++b)
            f.render();
        check(countCtrl(f, mark, 7, 3) == 0,
              "SC-08: chaseControllers off does not chase CC across loop wraps");
        f.session.transport().loop(0, 0);

        // Switching chaseControllers back on takes effect on the next Locate.
        f.session.setChaseMidiControllers(true);
        mark = f.instrument->count;
        f.session.transport().locate(1500);
        f.clock = 1500;
        f.render();
        check(findCtrl(f, mark, 7, 3, 0.8) == 1500,
              "SC-08: re-enabling chaseControllers chases CC on the next Locate");

        // Chase pitch bend OFF, controllers ON: pitch bend suppressed at 1000, CC 7 still chased,
        // and pitch bend's authored point at 24000 still fires.
        f.session.setChaseMidiPitchBend(false);
        check(!f.session.chaseMidiPitchBend(), "SC-08: chaseMidiPitchBend reads off");
        f.session.transport().play(false);
        f.render();
        mark = f.instrument->count;
        f.session.transport().locate(1000);
        f.session.transport().play();
        f.clock = 1000;
        while (f.clock < 23936)
            f.render();
        check(findCtrl(f, mark, 7, 3, 0.8) == 1000 && countCtrl(f, mark, kCtrlPitchBend, 3) == 0,
              "SC-08: chasePitchBend off suppresses mid-clip pitch bend while keeping CC chase");
        while (f.clock < 24128)
            f.render();
        check(findCtrl(f, mark, kCtrlPitchBend, 3, 0.25) == 24000,
              "SC-08: chasePitchBend off still fires subsequent authored pitch bend points");

        // Re-enabling chasePitchBend takes effect on the next Locate.
        f.session.setChaseMidiPitchBend(true);
        mark = f.instrument->count;
        f.session.transport().locate(1500);
        f.clock = 1500;
        f.render();
        check(findCtrl(f, mark, kCtrlPitchBend, 3, 0.75) == 1500,
              "SC-08: re-enabling chasePitchBend chases pitch bend on the next Locate");
    }

    // Part 2: midi.chaseProgramChange
    {
        const auto ddl = std::filesystem::path(__FILE__).parent_path().parent_path() /
                         "docs/format/pending/midi-clip-program-1.33.sql";
        std::ifstream sql(ddl);
        const std::string migration{std::istreambuf_iterator<char>{sql}, {}};
        if (migration.empty())
            throw std::runtime_error("missing clip program migration");
        Fixture f(48000, 64);
        // Clip 1: [100, 24100) with Bank 1, Sub-Bank 17, Program 128; Clip 2: [48000, 72000) with Program 5.
        f.clip(1, 0, quarter, quarter);
        f.clip(2, 0, quarter, quarter);
        f.store->db().exec("UPDATE clips SET pos_ticks=24024 WHERE id=1");
        f.store->db().exec("UPDATE clips SET pos_ticks=" + std::to_string(2 * quarter) + " WHERE id=2");
        f.store->db().exec(migration);
        f.store->db().exec(
            "INSERT INTO midi_clip_programs(clip_id,bank,sub_bank,program) VALUES(1,1,17,128),(2,NULL,NULL,5)");
        f.load();

        const auto countProg = [&](std::size_t from) {
            int n = 0;
            for (std::size_t i = from; i < f.instrument->count; ++i)
                if (f.instrument->heard[i].e.type == EventType::ProgramChange)
                    ++n;
            return n;
        };
        const auto findProg = [&](std::size_t from, double expected) {
            for (std::size_t i = from; i < f.instrument->count; ++i)
                if (f.instrument->heard[i].e.type == EventType::ProgramChange &&
                    std::abs(f.instrument->heard[i].e.value - expected) < 1e-6)
                    return static_cast<std::int64_t>(f.instrument->heard[i].clock);
            return std::int64_t{-1};
        };

        // Default on: starting mid-Clip 1 (sample 1000) chases Bank MSB, Bank LSB, Program 128 before chased note.
        const auto allocBefore = allocations.load();
        f.session.transport().play(false);
        f.session.transport().locate(1000);
        f.session.transport().play();
        f.clock = 1000;
        f.render();
        check(allocations.load() == allocBefore, "SC-08: chasing program change allocates nothing in the callback");
        const auto &heard = f.instrument->heard;
        check(f.instrument->count >= 4 &&
                  heard[0].clock == 1000 && heard[0].e.type == EventType::Controller &&
                  heard[0].e.paramId == 0 && heard[0].e.value == 0.0 &&
                  heard[1].clock == 1000 && heard[1].e.paramId == 32 &&
                  std::abs(heard[1].e.value - 16.0 / 127.0) < 1e-6 &&
                  heard[2].clock == 1000 && heard[2].e.type == EventType::ProgramChange &&
                  heard[2].e.value == 1.0 &&
                  heard[3].clock == 1000 && heard[3].e.type == EventType::NoteOn,
              "SC-08: chaseProgramChange on chases bank MSB, LSB, and program before the chased note");

        // Starting between Clip 1 and Clip 2 (sample 30000) chases Clip 1's active program.
        auto mark = f.instrument->count;
        f.session.transport().locate(30000);
        f.clock = 30000;
        f.render();
        check(countProg(mark) == 1 && findProg(mark, 1.0) == 30000,
              "SC-08: starting after Clip 1 and before Clip 2 chases Clip 1's program");

        // Landing exactly on Clip 1's start (100) sends Program once (no chase duplicate).
        f.session.transport().play(false);
        f.render();
        mark = f.instrument->count;
        f.session.transport().locate(100);
        f.session.transport().play();
        f.clock = 100;
        f.render();
        check(countProg(mark) == 1,
              "SC-08: landing on Clip 1's exact start sends its program once without duplicating");

        // Landing exactly on Clip 2's start (48000) sends only Clip 2's Program 5 (not Clip 1's 128).
        f.session.transport().play(false);
        f.render();
        mark = f.instrument->count;
        f.session.transport().locate(48000);
        f.session.transport().play();
        f.clock = 48000;
        f.render();
        check(countProg(mark) == 1 && heard[mark].e.type == EventType::ProgramChange &&
                  std::abs(heard[mark].e.value - 4.0 / 127.0) < 1e-6,
              "SC-08: landing on Clip 2's exact start sends Clip 2's program without chasing Clip 1");

        // With chaseProgramChange OFF: mid-Clip 1 and between clips send no program;
        // reaching Clip 2's start at 48000 still sends Clip 2's Program 5.
        f.session.setChaseMidiProgramChange(false);
        check(!f.session.chaseMidiProgramChange(), "SC-08: chaseMidiProgramChange reads off");
        f.session.transport().play(false);
        f.render();
        mark = f.instrument->count;
        f.session.transport().locate(1000);
        f.session.transport().play();
        f.clock = 1000;
        f.render();
        check(countProg(mark) == 0,
              "SC-08: chaseProgramChange off sends no program when starting mid-clip");
        mark = f.instrument->count;
        f.session.transport().locate(47968);
        f.clock = 47968;
        f.render();
        check(countProg(mark) == 1 && findProg(mark, 4.0 / 127.0) == 48000,
              "SC-08: chaseProgramChange off still sends a subsequent clip's program at its start");

        // Re-enabling chaseProgramChange chases Clip 1's program on the next Locate.
        f.session.setChaseMidiProgramChange(true);
        mark = f.instrument->count;
        f.session.transport().locate(1000);
        f.clock = 1000;
        f.render();
        check(countProg(mark) == 1,
              "SC-08: re-enabling chaseProgramChange chases program on the next Locate");
    }
}
void chaseNotesSwitch(){
    for (const bool chase : {false, true}) {
        Fixture slot(48000, 64);
        slot.clip(11, 0, 36036);
        auto& db = slot.store->db();
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(100,0,'One');"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,100,11);"
                "INSERT INTO clip_launch(clip_id,launch_quant) VALUES(11,8);"
                "UPDATE clips SET loop_enabled=1,loop_start_ticks=12012,loop_len_ticks=48048,"
                "content_offset_ticks=24024 WHERE id=11");
        test::seedSessionMarker(db);
        slot.load();
        slot.session.setChaseMidiNotes(chase);
        slot.clock = 23888;
        slot.session.transport().locate(slot.clock);
        slot.render();
        LaunchRequest launch;
        launch.kind = LaunchRequestKind::SlotPress;
        launch.track = 1;
        launch.scene = 100;
        launch.clip = 11;
        launch.incarnation = slot.session.launchIncarnation();
        check(slot.session.postLaunchGesture(std::array{launch}), "SC-232: launch a slot inside a held note");
        const auto before = allocations.load();
        while (slot.clock < 24280)
            slot.render();
        int launches = 0, wraps = 0;
        for (const auto& heard : std::span(slot.instrument->heard).first(slot.instrument->count)) {
            if (heard.e.type != EventType::NoteOn)
                continue;
            if (heard.clock == 24000)
                ++launches;
            if (heard.clock == 24150)
                ++wraps;
        }
        check(launches == (chase ? 1 : 0) && wraps == (chase ? 1 : 0) &&
                  slot.instrument->balance() == 0 && allocations.load() == before,
              chase ? "SC-232: Session chases a held note at launch and loop entry without allocating"
                    : "SC-232: Session leaves a held note silent at launch and loop entry with Chase off");
    }
    const auto ons=[](const Fixture& f,std::size_t from){
        int n=0;
        for(std::size_t i=from;i<f.instrument->count;++i)if(f.instrument->heard[i].e.type==EventType::NoteOn)++n;
        return n;
    };
    {
        Fixture f;f.clip();f.load();
        check(f.session.chaseMidiNotes(),"SC-232: Chase MIDI Notes is on by default");
        f.session.transport().play(false);f.session.transport().locate(1000);f.session.transport().play();
        f.render();
        check(ons(f,0)==1 && f.instrument->balance()==1,"SC-232: on, starting inside a note plays it");
        const auto before=f.instrument->count;
        f.session.transport().locate(1500);f.render();
        check(ons(f,before)==1 && f.instrument->balance()==1,"SC-232: on, a Locate inside the note plays it again from there");
    }
    {
        Fixture f;f.clip();f.load();
        f.session.setChaseMidiNotes(false);
        check(!f.session.chaseMidiNotes(),"SC-232: the switch reads off");
        f.session.transport().play(false);f.session.transport().locate(1000);f.session.transport().play();
        while(f.clock<2600)f.render();
        check(ons(f,0)==0 && f.instrument->count==0,"SC-232: off, starting inside a note leaves it silent to its end");
        f.session.transport().locate(100);f.render();
        check(ons(f,0)==1 && f.instrument->balance()==1,"SC-232: off, a note starting where playback lands still plays");
        const auto before=f.instrument->count;
        f.session.transport().locate(1500);f.render();
        check(ons(f,before)==0 && f.instrument->balance()==0,"SC-232: off, a Locate inside it releases it and does not play it again");
        f.session.setChaseMidiNotes(true);
        f.session.transport().locate(1500);f.render();
        check(f.instrument->balance()==1,"SC-232: switched back on, the next Locate plays it");
    }
    for (const bool chase : {true, false}) {
        // Exercise both an interior wrap and one exactly between callbacks.
        for (const int blockSize : {512, 500}) {
            Fixture f(48000, blockSize);
            f.clip();
            f.load();
            f.session.setChaseMidiNotes(chase);
            f.session.transport().loop(1000, 1500);
            f.session.transport().locate(0);
            while (f.clock <= 2000) f.render();
            check(ons(f, 0) == 1 && f.instrument->balance() == 1,
                  "SC-595: the note sounding across both loop boundaries stays on one voice");
            const auto stopAt = f.clock;
            const auto before = f.instrument->count;
            f.session.transport().play(false);
            f.render();
            f.render();
            const auto &heard = f.instrument->heard;
            check(f.instrument->count == before + 2 && heard[before].clock == stopAt &&
                      heard[before].e.type == EventType::NoteOff && heard[before].e.noteId == heard[0].e.noteId &&
                      heard[before + 1].clock == stopAt && heard[before + 1].e.type == EventType::Controller &&
                      heard[before + 1].e.paramId == 123 && heard[before + 1].e.channel == heard[0].e.channel &&
                      heard[before + 1].e.value == 0,
                  "SC-595: Stop releases the sustained voice and sends all-notes-off once on its channel");
        }
    }
}
// SC-685: the window's Loop switch and brace (ui::setLoop, committed and synchronised as the
// document does) while a note is held. The playing position does not move, so nothing is heard:
// no note-off and no new note-on, with Chase MIDI Notes on or off. Live 12 plays on.
void loopEditKeepsHeldNotes(){
    constexpr auto quarter=textproj::kPPQ; // 24,000 samples at 120 BPM and 48 kHz
    enum class Change{On,OffAfterWrap,Moved,MovedAfterWrap};
    const auto setLoop=[](Fixture& f,bool on,ui::LoopRange range){
        const auto edit=ui::setLoop(readTransportSettings(*f.store),on,range);
        if(!edit.refusal.empty() || edit.ops.empty() || !OpJournal(*f.store).commit(edit.ops).ok)
            throw std::runtime_error("commit the loop edit");
    };
    for(const bool chase:{true,false})for(const auto change:{Change::On,Change::OffAfterWrap,Change::Moved,Change::MovedAfterWrap}) {
        Fixture f;f.clip(1,0,8*quarter,8*quarter);
        const bool wraps=change==Change::OffAfterWrap || change==Change::MovedAfterWrap;
        if(change!=Change::On)setLoop(f,true,{0,wraps?quarter:2*quarter});
        f.load();f.session.setChaseMidiNotes(chase);
        const std::int64_t editAt=wraps?24000+512:10240;
        while(f.clock<editAt)f.render();
        check(f.instrument->balance()==1,"SC-685: the long note sounds before the loop edit");
        const auto before=f.instrument->count;
        switch(change){
        case Change::On:setLoop(f,true,{0,4*quarter});break;
        case Change::OffAfterWrap:setLoop(f,false,{0,quarter});break;
        case Change::Moved:setLoop(f,true,{quarter/4,3*quarter});break;
        case Change::MovedAfterWrap:setLoop(f,true,{0,2*quarter});break;
        }
        f.refresh();
        while(f.clock<editAt+8192)f.render();
        const char* name[]={"Loop switched on","Loop switched off just after a wrap","the brace moved","the brace moved after a wrap"};
        const auto label=std::string("SC-685: ")+name[static_cast<int>(change)]+(chase?" (Chase on)":" (Chase off)")+
                         " neither releases nor strikes the held note again";
        check(f.instrument->count==before && f.instrument->balance()==1,label.c_str());
    }
}
void loopEntry(){
    Fixture f;f.clip(1,0,240240,240240);
    f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048,content_offset_ticks=12012");
    f.load();while(f.clock<1100)f.render();
    int ons=0,offs=0;std::int64_t firstOff=-1;
    for(std::size_t i=0;i<f.instrument->count;++i){const auto& h=f.instrument->heard[i];
        if(h.e.type==EventType::NoteOn)++ons;
        if(h.e.type==EventType::NoteOff){++offs;if(firstOff<0)firstOff=h.clock;}}
    check(ons==5 && offs==5 && firstOff==250,"entering a clip loop does not retrigger before its first wrap");
}
void heldNote(){
    Fixture f;f.clip(1,0,5765760);f.load();f.instrument->tail=0;
    for(int i=0;i<20;++i)f.render();
    check(f.instrument->balance()==1 && f.instrument->calls>=20,"a zero-tail instrument keeps running a held clip note (ADR-0158)");
    while(f.clock<26000)f.render();
    const auto released=f.instrument->calls;f.render();f.render();
    check(f.instrument->balance()==0 && f.instrument->calls==released,"and sleeps once the clip releases it");
}
void musical(){
    Fixture f;f.clip(1,0,240240,720720);f.clip(2,0,240240,720720);
    f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=240240,content_offset_ticks=120120");f.load();
    while(f.clock<3200)f.render();
    check(f.instrument->balance()==0,"overlapping looping clips both finish");
    int ons=0,offs=0;bool origin=false;
    for(std::size_t n=0;n<f.instrument->count;++n){const auto& e=f.instrument->heard[n];if(e.e.type==EventType::NoteOn)++ons;if(e.e.type==EventType::NoteOff)++offs;if(e.e.type==EventType::NoteOff && e.clock==500)origin=true;}
    check(ons==8 && offs==8 && origin,"clip loop and content offset repeat independent overlapping notes");
    Fixture tempo;tempo.clip(1,2882880,5765760,11531520);
    tempo.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(5765760,60,0)");tempo.load();while(tempo.clock<49000)tempo.render();
    check(tempo.instrument->count==3 && tempo.instrument->heard[0].clock==12000 && tempo.instrument->heard[2].clock==48000,"note duration integrates a tempo change");
}
void musicalRamp() {
    constexpr auto quarter = textproj::kPPQ;
    constexpr std::array rates{44100.0, 48000.0, 96000.0};
    constexpr std::array<std::int64_t, 3> starts{56877, 61907, 123813};
    for (std::size_t n = 0; n < rates.size(); ++n) {
        Fixture f(rates[n], 512);
        f.clip(1, 2 * quarter, quarter / 2, 4 * quarter);
        f.store->db().exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,90,2,1),(23063040,210,0,0)");
        f.load();
        const auto sample = f.session.beginRender().sampleAtTick(2 * quarter);
        while (f.clock <= starts[n]) f.render();
        check(sample == starts[n] && f.instrument->count >= 1 &&
              f.instrument->heard[0].e.type == EventType::NoteOn && f.instrument->heard[0].clock == starts[n],
              "the transport and real MIDI playback agree at the independent Bezier midpoint sample");
    }
}
void livePlayQuantizeRamp() {
    struct Reading {
        double rate;
        std::int64_t linear, bezier, step;
    };
    // Independent integral of 60 / BPM over two quarters, rounded up for Play-Q.
    constexpr std::array readings{
        Reading{44100, 45055, 56877, 58800},
        Reading{48000, 49040, 61907, 64000},
        Reading{96000, 98079, 123814, 128000},
    };
    for (const auto& reading : readings) {
        for (const bool bezier : {false, true}) {
            Fixture f(reading.rate, 64);
            f.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1; DELETE FROM tempo_map");
            f.store->db().exec(bezier
                ? "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,90,2,1),(23063040,210,0,0)"
                : "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,90,1,0),(23063040,210,0,0)");
            OpRequest setting;
            setting.opType = "track.setPlayQuantize";
            setting.payload = {{"id", 1}, {"on", true}, {"grid", "1/4"}, {"forgivenessMs", 0.0}};
            if (!OpJournal(*f.store).commit(setting).ok)
                throw std::runtime_error("enable Play-Q for the live tempo ramp");
            f.load();
            const auto expected = bezier ? reading.bezier : reading.linear;
            f.clock = expected - 64;
            f.session.transport().locate(f.clock);
            check(f.session.enqueueMidiInput(expected - 8, {0, EventType::NoteOn, 0, 66, 1, 0, .75}) &&
                  f.session.enqueueMidiInput(expected + 5, {0, EventType::NoteOff, 0, 66, 1, 0, 0}),
                  "queue a monitored note and release across the integrated grid line");
            while (f.clock < reading.step + 64) f.render();
            const auto& on = f.instrument->heard[0];
            const auto& off = f.instrument->heard[1];
            std::printf("Play-Q %s %.0f Hz: attack %lld, release %lld, expected %lld/%lld\n",
                        bezier ? "Bezier" : "linear", reading.rate,
                        static_cast<long long>(on.clock), static_cast<long long>(off.clock),
                        static_cast<long long>(expected), static_cast<long long>(expected + 13));
            check(f.instrument->count == 2 && on.e.type == EventType::NoteOn &&
                  off.e.type == EventType::NoteOff && on.e.dim == 66 && off.e.dim == 66 &&
                  on.e.noteId == off.e.noteId && on.clock == expected && off.clock == expected + 13,
                  "monitored MIDI follows the integrated Play-Q grid and retains note duration");
        }
    }
}
void activeFlag() {
    Fixture f(48000,128);f.clip(1,0,240240,5765760);
    auto mute = [&] {
        OpRequest op;op.opType="note.setMute";op.payload={{"clip",1},{"note",42},{"muted",true}};
        if(!OpJournal(*f.store).commit(op).ok)throw std::runtime_error("note mute failed");
    };
    mute();f.load();f.render();
    check(f.instrument->count==0,"a note deactivated through the op emits no playback event");
    if(!History(*f.store).undo().ok)throw std::runtime_error("note mute undo failed");
    f.refresh();f.session.transport().locate(0);f.clock=0;f.render();
    check(f.instrument->balance()==1,"undo and refresh reactivate the note with its original event");
    mute();f.refresh();f.render();
    check(f.instrument->balance()==0 && f.instrument->count>0 && f.instrument->heard[f.instrument->count-1].e.type==EventType::NoteOff,
          "deactivating a held note releases it on the next callback without a stuck voice");
}

// The source records stay whole. Each independent clip clips/chases them at
// its visible boundaries; stored IDs need not equal runtime voice IDs.
struct SplitVoice {
    std::int64_t on=0,off=0;
    std::uint16_t key=0;
    std::uint8_t velocity=0,release=0;
    bool tuned=false;
};
bool splitSchedule(const Instrument& instrument,std::span<const SplitVoice> expected) {
    std::array<std::uint64_t,10> ids{};
    if(expected.size()>ids.size() || instrument.count>=instrument.heard.size())return false;
    std::size_t expressions=0;
    for(std::size_t voice=0;voice<expected.size();++voice) {
        const auto& wanted=expected[voice];
        std::size_t ons=0,offs=0,tuning=0;
        for(std::size_t i=0;i<instrument.count;++i) {
            const auto& heard=instrument.heard[i];const auto& event=heard.e;
            if(event.type==EventType::NoteOn && heard.clock==wanted.on && event.channel==3 &&
               event.dim==wanted.key && event.value==static_cast<double>(wanted.velocity)/127) {
                ++ons;ids[voice]=event.noteId;
            }
        }
        if(ons!=1 || ids[voice]==0)return false;
        for(std::size_t earlier=0;earlier<voice;++earlier)
            if(ids[earlier]==ids[voice])return false;
        for(std::size_t i=0;i<instrument.count;++i) {
            const auto& heard=instrument.heard[i];const auto& event=heard.e;
            if(event.noteId!=ids[voice])continue;
            if(event.type==EventType::NoteOff && heard.clock==wanted.off && event.channel==3 &&
               event.dim==wanted.key && event.value==static_cast<double>(wanted.release)/127)++offs;
            if(event.type==EventType::NoteExpression && heard.clock==wanted.on &&
               event.dim==static_cast<std::uint16_t>(ExpressionDim::Pitch) && event.value==0.3125)++tuning;
        }
        if(offs!=1 || tuning!=(wanted.tuned?1u:0u))return false;
        expressions+=tuning;
    }
    if(instrument.count!=2*expected.size()+expressions || instrument.balance()!=0)return false;
    for(const std::int64_t boundary:{4000,6000}) {
        bool started=false;
        for(std::size_t i=0;i<instrument.count;++i) {
            const auto& heard=instrument.heard[i];
            if(heard.clock!=boundary)continue;
            if(heard.e.type==EventType::NoteOn)started=true;
            if(heard.e.type==EventType::NoteOff && started)return false;
        }
    }
    return true;
}
bool renderSplitSchedule(Fixture& fixture,bool irregular,std::span<const SplitVoice> expected) {
    fixture.session.transport().play(false);fixture.render(1);
    fixture.session.transport().locate(0);fixture.clock=0;fixture.instrument->count=0;
    fixture.session.transport().play();
    constexpr std::array<int,6> parts{17,61,5,101,73,29};
    std::size_t part=0;
    while(fixture.clock<9000) {
        const auto next=irregular?parts[part++%parts.size()]:128;
        const auto frames=static_cast<int>(std::min<std::int64_t>(next,9000-fixture.clock));
        fixture.render(frames);
    }
    const bool good=splitSchedule(*fixture.instrument,expected);
    fixture.session.transport().play(false);fixture.render(1);
    return good;
}
bool splitNoteBytes(Store& store,std::span<const std::int64_t> clips,const std::vector<std::byte>& original) {
    for(const auto clip:clips) {
        const auto copied=store.getEventStream(clip,"notes");
        if(!copied || *copied!=original)return false;
        StreamReader<NoteRecord> reader(*copied,FourCC::Notes);
        bool maximum=false,highBit=false;
        for(std::uint32_t i=0;i<reader.count();++i) {
            const auto note=reader.at(i);
            if(!note)return false;
            maximum=maximum || note->note_id==std::numeric_limits<std::uint64_t>::max();
            highBit=highBit || note->note_id==(std::uint64_t{1}<<63)+7;
        }
        if(!reader.ok() || !maximum || !highBit)return false;
    }
    return true;
}
void twoPointSplits() {
    constexpr std::int64_t k=240240; // 1000 samples at 120 BPM / 48 kHz
    constexpr std::array<SplitVoice,7> originalVoices{{
        {2000,4000,60,91,31,false},{4000,5000,61,92,32,false},
        {3000,7000,62,93,33,true}, {6000,8000,63,94,34,false},
        {5000,6000,64,95,35,false},{4000,7000,62,96,36,false},
        {2000,3000,66,98,38,false}}};
    constexpr std::array<SplitVoice,10> splitVoices{{
        {2000,4000,60,91,31,false},{4000,5000,61,92,32,false},
        {3000,4000,62,93,33,true}, {4000,6000,62,93,33,true},
        {6000,7000,62,93,33,true}, {6000,8000,63,94,34,false},
        {5000,6000,64,95,35,false},{4000,6000,62,96,36,false},
        {6000,7000,62,96,36,false},{2000,3000,66,98,38,false}}};
    constexpr std::array<std::int64_t,3> pieces{1,2,3};
    for(const auto width:{Precision::Float32,Precision::Float64})for(const bool irregular:{false,true}) {
        Fixture fixture(48000,128,width);
        fixture.store->db().exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks,content_offset_ticks) VALUES(1,1,'midi',0,480480,1441440,240240); DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0)");
        auto make=[](std::uint64_t id,std::int64_t start,std::int64_t end,std::uint8_t key,
                     std::uint8_t velocity,std::uint8_t release,float tuning=0) {
            NoteRecord note{};note.note_id=id;note.start_ticks=start*k;note.dur_ticks=(end-start)*k;
            note.key=key;note.channel=3;note.vel_on=velocity;note.vel_off=release;
            note.probability=10000;note.tuning_cents=tuning;return note;
        };
        std::array<NoteRecord,8> records{{
            make(std::numeric_limits<std::uint64_t>::max(),1,3,60,91,31),
            make((std::uint64_t{1}<<63)+7,3,4,61,92,32),make(3,2,6,62,93,33,31.25f),
            make(4,5,7,63,94,34),make(5,4,5,64,95,35),make(6,3,6,62,96,36),
            make(7,7,8,65,97,37),make(8,0,2,66,98,38)}};
        std::stable_sort(records.begin(),records.end(),[](const auto& a,const auto& b){return a.start_ticks<b.start_ticks;});
        const auto original=writeStream<NoteRecord>(FourCC::Notes,records);
        if(!fixture.store->putEventStream(1,"notes",original))throw std::runtime_error("split ANOT write");
        fixture.load();
        check(renderSplitSchedule(fixture,irregular,originalVoices),"native unsplit reference honors source offset, overlap and exclusive end in both widths and callback partitions");
        const auto head=OpJournal(*fixture.store).headSeq();
        const auto prepared=clip_edit::prepareSplit(*fixture.store,1,2,3,{0,4*k},{0,6*k},48000);
        check(prepared.ok && prepared.requests.size()==1 && prepared.requests[0].opType=="clip.split",
              "two-point MIDI split is prepared as one captured native operation");
        if(!prepared.ok)continue;
        const auto committed=clip_edit::commitPrepared(*fixture.store,prepared);
        check(committed.ok && committed.seqs.size()==1,"both MIDI cuts commit as one journal operation");
        if(!committed.ok || committed.seqs.size()!=1)continue;
        check(splitNoteBytes(*fixture.store,pieces,original),"both cuts retain complete ANOT bytes and full-width stored note identities on all pieces");
        fixture.refresh();
        check(renderSplitSchedule(fixture,irregular,splitVoices),"native two-cut boundaries release before chase, retain tuning and keep overlapping same-key voices independent");
        const auto undone=History(*fixture.store).undo();
        check(undone.ok && undone.opsApplied==1 && undone.txnId==committed.txnId &&
              OpJournal(*fixture.store).headSeq()==head,"one undo rejoins both cuts through the original single operation");
        if(!undone.ok)continue;
        fixture.refresh();
        check(renderSplitSchedule(fixture,irregular,originalVoices),"one undo restores the original native MIDI schedule");
        const auto redone=History(*fixture.store).redo();
        check(redone.ok && redone.opsApplied==1 && redone.txnId==committed.txnId &&
              OpJournal(*fixture.store).headSeq()==committed.seqs[0],"one redo replays both captured cuts in the same transaction");
        if(!redone.ok)continue;
        fixture.refresh();
        const bool restoredBytes=splitNoteBytes(*fixture.store,pieces,original);
        const bool restoredPlayback=renderSplitSchedule(fixture,irregular,splitVoices);
        check(restoredBytes && restoredPlayback,"redo restores full-width stored identities and the exact native two-cut schedule");
    }
}

void sourceMarkers() {
    constexpr std::int64_t quarter=5765760;
    auto set = [](Store& store,const char* name,Payload payload) {
        OpRequest op;op.opType=name;op.payload=std::move(payload);
        if(!OpJournal(store).commit(op).ok)throw std::runtime_error("clip property op failed");
    };
    Fixture plain;plain.clip(1,0,2*quarter,4*quarter);
    set(*plain.store,"clip.setStartMarker",{{"id",1},{"ticks",quarter/2}});
    set(*plain.store,"clip.setEndMarker",{{"id",1},{"ticks",quarter}});
    plain.load();while(plain.clock<13000)plain.render();
    check(plain.instrument->count==3 && plain.instrument->heard[0].clock==0 &&
              plain.instrument->heard[2].e.type==EventType::NoteOff && plain.instrument->heard[2].clock==12000,
          "Start chases a held note and End releases it at the exact source marker");
    Fixture loop;loop.clip(1,0,2*quarter,4*quarter);
    set(*loop.store,"clip.setStartMarker",{{"id",1},{"ticks",quarter/2}});
    set(*loop.store,"clip.setEndMarker",{{"id",1},{"ticks",quarter}});
    set(*loop.store,"clip.setLoop",{{"id",1},{"on",true},{"start",0},{"length",2*quarter}});
    loop.load();while(loop.clock<38000)loop.render();
    std::int64_t firstOff=-1;
    for(std::size_t i=0;i<loop.instrument->count;++i)
        if(loop.instrument->heard[i].e.type==EventType::NoteOff){firstOff=loop.instrument->heard[i].clock;break;}
    check(firstOff==36000,"MIDI Loop ignores End and releases at its own repeat boundary");
}

// MI-01: signed ANOT origins must survive rows -> Session -> native events.
// Keep this recorder independent of the older float-only test instrument so
// both graph widths are observed at the actual consuming device boundary.
struct SignedOriginRecorder final : device::DeviceInstance {
    device::DeviceIdentity id;
    std::array<Heard, 64> heard{};
    std::size_t count = 0;
    std::int64_t clock = 0;
    Precision expected = Precision::Float32;
    bool overflow = false, wrongWidth = false, wrongFrame = false;
    unsigned calls = 0;
    const device::DeviceIdentity& identity() const noexcept override { return id; }
    bool loaded() const noexcept override { return true; }
    bool processesDouble() const noexcept override { return true; }
    EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
    std::int64_t tailSamples() const noexcept override { return kInfiniteTail; }
    void process(const NodeIo& io) noexcept override {
        ++calls;
        wrongWidth = wrongWidth || io.wide() != (expected == Precision::Float64);
        for (const auto& event : io.events) {
            wrongFrame = wrongFrame || event.frame < io.blockOffset ||
                         event.frame >= io.blockOffset + io.frames;
            if (count < heard.size()) heard[count++] = {event, clock + event.frame};
            else overflow = true;
        }
        for (int channel = 0; channel < io.channels; ++channel) {
            if (io.wide()) std::fill_n(io.out64[channel] + io.blockOffset, io.frames, 0.0);
            else std::fill_n(io.out[channel] + io.blockOffset, io.frames, 0.0f);
        }
    }
};

struct ExpectedSignedVoice {
    std::int64_t on, off;
    std::uint16_t key;
};

void signedOriginCase(Precision precision, bool irregular, const char* label,
                      const char* properties, std::initializer_list<ExpectedSignedVoice> expected,
                      int invalidBound = 0) {
    constexpr std::int64_t hundredFrames = 24024; // 120 BPM, PPQ 5765760, 48 kHz
    constexpr std::int64_t tickLimit = std::int64_t{1} << 50;
    Fixture f(48000, 256);
    f.clip(1, 0, hundredFrames, 10 * hundredFrames);
    f.store->db().exec("UPDATE clips SET pos_ticks=24024"); // clip starts at frame 100
    f.store->db().exec(properties);
    auto note = [](std::uint64_t id, std::int64_t start, std::int64_t duration,
                   std::uint8_t key) {
        NoteRecord n{};
        n.note_id = id; n.start_ticks = start; n.dur_ticks = duration;
        n.key = key; n.channel = 3; n.vel_on = 93; n.vel_off = 37;
        n.probability = 10000;
        return n;
    };
    // The two inclusive arithmetic-domain endpoints are valid but inaudible.
    // Finished negative notes and one ending exactly at zero must not cause
    // the crossing note or the later positive note to be discarded.
    const std::array<NoteRecord, 7> notes{{
        note(1, -tickLimit - (invalidBound < 0 ? 1 : 0), hundredFrames, 46),
        note(2, -3 * hundredFrames, hundredFrames, 48),
        note(3, -hundredFrames, hundredFrames, 49),
        note(4, -hundredFrames, 4 * hundredFrames, 60),
        note(5, 0, hundredFrames, 62),
        note(6, 3 * hundredFrames, hundredFrames, 64),
        note(7, tickLimit + (invalidBound > 0 ? 1 : 0), hundredFrames, 66)
    }};
    const auto bytes = writeStream<NoteRecord>(FourCC::Notes, notes);
    if (!f.store->putEventStream(1, "notes", bytes))
        throw std::runtime_error("signed-origin ANOT write");
    SignedOriginRecorder* recorder = nullptr;
    f.session.graph().setFadeFrames(0);
    SessionSpec spec;
    spec.channels = 2; spec.sampleRate = 48000; spec.maxFrames = 256;
    spec.precision = precision;
    if (!f.session.load(*f.store, [&](const DeviceRequest&, std::string&)
                        -> std::unique_ptr<device::DeviceInstance> {
            auto p = std::make_unique<SignedOriginRecorder>();
            p->expected = precision; recorder = p.get(); return p;
        }, spec)) throw std::runtime_error(f.session.error());
    if (!recorder || !f.session.midiClips())
        throw std::runtime_error("signed-origin native recorder/source missing");
    const auto beforeFailures = failures;
    check(invalidBound ? !f.session.midiClips()->problems().empty()
                       : f.session.midiClips()->problems().empty(),
          "signed note time bounds admit endpoints and refuse beyond the retained cap");
    f.session.transport().play();
    std::array<float, 512> floats{};
    std::array<double, 512> doubles{};
    float* out[] = {floats.data(), floats.data() + 256};
    double* out64[] = {doubles.data(), doubles.data() + 256};
    constexpr std::array<int, 7> partitions{{1, 73, 26, 211, 5, 128, 13}};
    std::size_t partition = 0;
    const auto beforeAllocations = allocations.load();
    const auto beforeIo = audio::callbackFileIo.load();
    while (f.clock < 1400) {
        const auto frames = irregular ? partitions[partition++ % partitions.size()] : 256;
        recorder->clock = f.clock;
        AudioIo io;
        io.out = out; io.numOut = 2; io.frames = frames; io.streamTimeSamples = f.clock;
        if (precision == Precision::Float64) io.out64 = out64;
        f.session.process(io);
        f.clock += frames;
    }
    check(allocations.load() == beforeAllocations && audio::callbackFileIo.load() == beforeIo,
          "signed-origin callbacks allocate nothing and perform no file I/O");
    check(recorder->calls > 0 && !recorder->wrongWidth && !recorder->wrongFrame && !recorder->overflow,
          "signed-origin events reach the requested native width inside their callback segment");
    check(recorder->count == 2 * expected.size(),
          "signed-origin playback emits exactly the expected on/off pairs and no earlier notes");
    std::array<bool, 64> matched{};
    bool voicesMatch = true;
    for (const auto& voice : expected) {
        const Heard* on = nullptr;
        const Heard* off = nullptr;
        for (std::size_t i = 0; i < recorder->count; ++i) {
            const auto& h = recorder->heard[i];
            if (matched[i] || h.e.dim != voice.key) continue;
            if (!on && h.e.type == EventType::NoteOn && h.clock == voice.on) {
                on = &h; matched[i] = true;
            } else if (!off && h.e.type == EventType::NoteOff && h.clock == voice.off) {
                off = &h; matched[i] = true;
            }
        }
        voicesMatch = voicesMatch && on && off;
        if (on && off) {
            voicesMatch = voicesMatch && on->e.noteId != 0 && on->e.noteId == off->e.noteId &&
                          on->e.channel == 3 && off->e.channel == 3 &&
                          on->e.value == 93.0 / 127 && off->e.value == 37.0 / 127;
        }
    }
    for (std::size_t i = 0; i < recorder->count; ++i) voicesMatch = voicesMatch && matched[i];
    check(voicesMatch, "signed-origin onsets, original ends, identity and velocities match the source oracle");
    check(f.session.midiClips()->droppedNotes() == 0,
          "signed-origin chase and loop repeats leave no refused notes");
    if (failures != beforeFailures) {
        std::printf("signed-origin case %s, %s, %s partition\n", label,
                    precision == Precision::Float64 ? "Float64" : "Float32",
                    irregular ? "irregular" : "regular");
        for (std::size_t i = 0; i < recorder->count; ++i) {
            const auto& h = recorder->heard[i];
            std::printf("  %s key %u at %lld\n", h.e.type == EventType::NoteOn ? "on" : "off",
                        static_cast<unsigned>(h.e.dim), static_cast<long long>(h.clock));
        }
    }
}

void signedOrigins() {
    for (auto precision : {Precision::Float32, Precision::Float64}) {
        for (bool irregular : {false, true}) {
            signedOriginCase(precision, irregular, "nonloop source zero",
                             "UPDATE clips SET content_offset_ticks=0",
                             {{100, 400, 60}, {100, 200, 62}, {400, 500, 64}});
            signedOriginCase(precision, irregular, "nonloop source offset equals early note end",
                             "UPDATE clips SET content_offset_ticks=24024",
                             {{100, 300, 60}, {300, 400, 64}});
            signedOriginCase(precision, irregular, "nonloop source offset equals crossing end and later onset",
                             "UPDATE clips SET content_offset_ticks=72072", {{100, 200, 64}});
            signedOriginCase(precision, irregular, "nonloop End clips negative-origin note",
                             "UPDATE clips SET content_offset_ticks=24024;"
                             "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,48048)",
                             {{100, 200, 60}});
            signedOriginCase(precision, irregular, "loop prefix once then repeats",
                             "UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=72072",
                             {{100, 400, 60}, {100, 200, 62}, {400, 500, 64},
                              {500, 700, 60}, {700, 800, 64}, {800, 1000, 60}, {1000, 1100, 64}});
            signedOriginCase(precision, irregular, "loop starts exactly at repeat origin",
                             "UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=72072,content_offset_ticks=24024",
                             {{100, 300, 60}, {300, 400, 64}, {400, 600, 60}, {600, 700, 64},
                              {700, 900, 60}, {900, 1000, 64}, {1000, 1100, 60}});
            signedOriginCase(precision, irregular, "loop starts inside repeat",
                             "UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=72072,content_offset_ticks=48048",
                             {{100, 200, 60}, {200, 300, 64}, {300, 500, 60}, {500, 600, 64},
                              {600, 800, 60}, {800, 900, 64}, {900, 1100, 60}});
            signedOriginCase(precision, irregular, "loop source End wraps exactly to origin",
                             "UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=72072,content_offset_ticks=96096",
                             {{100, 300, 60}, {300, 400, 64}, {400, 600, 60}, {600, 700, 64},
                              {700, 900, 60}, {900, 1000, 64}, {1000, 1100, 60}});
            signedOriginCase(precision, irregular, "below signed arithmetic cap",
                             "UPDATE clips SET content_offset_ticks=0", {}, -1);
            signedOriginCase(precision, irregular, "above original arithmetic cap",
                             "UPDATE clips SET content_offset_ticks=0", {}, 1);
        }
    }
}

}
namespace {
bool sustainedExpressionBlock(Precision width, int capacity = 0) {
    constexpr int block = 4096;
    constexpr int end = 2 * block;
    constexpr int grid = 96; // 500 Hz at 48 kHz
    constexpr int begin = grid - 1; // chase, then a full set of updates in block one
    constexpr int firstGrid = 1;
    constexpr auto ticksPer100Samples = 24024;
    constexpr auto startTicks = static_cast<std::int64_t>(begin) * ticksPer100Samples / 100;
    constexpr auto duration = static_cast<std::int64_t>(end) * ticksPer100Samples / 100;
    constexpr std::size_t voices = 16;
    constexpr std::array<std::array<float, 2>, 5> values{{
        {0, 8}, {0, 1}, {0, 1}, {-12, 0}, {-.5f, .5f},
    }};
    constexpr std::size_t updates = 2 + (end - 1 - firstGrid) / grid;
    constexpr std::size_t expected = updates * voices * values.size();

    Fixture f(48000, block, width);
    f.clip();
    std::array<NoteRecord, voices> notes{};
    for (std::size_t voice = 0; voice < notes.size(); ++voice) {
        auto& note = notes[voice];
        note.note_id = voice + 1;
        note.start_ticks = startTicks;
        note.dur_ticks = duration;
        note.key = static_cast<std::uint8_t>(48 + voice);
        note.channel = 3;
        note.vel_on = note.vel_off = 64;
        note.probability = 10000;
        for (std::size_t dimension = 0; dimension < values.size(); ++dimension) {
            std::array<ExpressionPoint, 2> points{};
            points[0].value = values[dimension][0];
            points[0].curve = static_cast<std::uint8_t>(Curve::Linear);
            points[1].time_ticks = duration;
            points[1].value = values[dimension][1];
            const auto blob = writeStream<ExpressionPoint>(FourCC::Expression, points);
            SQLite::Statement row(f.store->db(),
                "INSERT INTO note_expression(clip_id,note_id,dimension,data) VALUES(1,?,?,?)");
            row.bind(1, static_cast<std::int64_t>(note.note_id));
            row.bind(2, static_cast<int>(dimension));
            row.bind(3, blob.data(), static_cast<int>(blob.size()));
            row.exec();
        }
    }
    if (!f.store->putEventStream(1, "notes", writeStream<NoteRecord>(FourCC::Notes, notes)))
        throw std::runtime_error("write sustained expression's notes");

    f.load();
    if (capacity > 0) {
        auto* graph = f.session.graph().currentGraph();
        graph->setEventCapacity(capacity);
        graph->prepare(48000, block);
    }
    f.session.transport().locate(begin);
    f.render();
    f.render();
    f.render(1);

    std::array<std::uint64_t, voices> liveIds{};
    std::array<bool, voices> released{};
    std::array<bool, expected> seen{};
    std::size_t received = 0;
    bool exact = true;
    const auto& instrument = *f.instrument;
    for (std::size_t i = 0; i < instrument.count; ++i) {
        const auto& [event, clock] = instrument.heard[i];
        if (event.type == EventType::NoteOn || event.type == EventType::NoteOff) {
            if (event.dim < 48 || event.dim >= 48 + voices) {
                exact = false;
                continue;
            }
            const auto voice = static_cast<std::size_t>(event.dim - 48);
            if (event.type == EventType::NoteOn) {
                exact = exact && clock == 0 && event.noteId != 0 && liveIds[voice] == 0;
                liveIds[voice] = event.noteId;
            } else {
                exact = exact && clock == end && event.noteId == liveIds[voice] && !released[voice];
                released[voice] = true;
            }
            continue;
        }
        if (event.type != EventType::NoteExpression) continue;
        const auto voice = std::find(liveIds.begin(), liveIds.end(), event.noteId);
        if (event.noteId == 0 || voice == liveIds.end() ||
            (event.dim >= values.size() || clock < 0 || clock >= end) ||
            (clock > 0 && (clock - firstGrid) % grid != 0)) {
            exact = false;
            continue;
        }
        const auto voiceIndex = static_cast<std::size_t>(voice - liveIds.begin());
        const auto update = clock == 0 ? 0 : 1 + (clock - firstGrid) / grid;
        const auto index = (static_cast<std::size_t>(update) * voices + voiceIndex) *
            values.size() + event.dim;
        const auto ticks = clock > 0 ? (static_cast<double>(clock + begin) * ticksPer100Samples / 100.0
                                       - startTicks) : 0.0;
        const auto fraction = ticks / duration;
        const auto& endpoints = values[event.dim];
        const auto value = endpoints[0] + (endpoints[1] - endpoints[0]) * fraction;
        exact = exact && !seen[index] && event.paramId == kNativeNoteExpressionUnits &&
            std::abs(event.value - value) < 1e-7;
        seen[index] = true;
        ++received;
    }
    if (capacity > 0 || received != expected)
        std::printf("stored expression grid %zu/%zu updates delivered\n", received, expected);
    check(std::all_of(released.begin(), released.end(), [](bool done) { return done; }) &&
              instrument.balance() == 0,
          "16 sustained voices receive all note-offs at the block boundary");
    return exact && received == expected;
}

void sessionExpressionCapacity() {
    for (auto width : {Precision::Float32, Precision::Float64})
        check(sustainedExpressionBlock(width),
              "all five saved curves reach all 16 voices on each 500 Hz update");
    check(!sustainedExpressionBlock(Precision::Float32, 2144),
          "the former three-dimension event capacity loses the stored expression grid");
    check(!sustainedExpressionBlock(Precision::Float32, 3536),
          "a five-dimension grid without room for chased values still loses expression");
}

void coherentSessionExpression() {
    for (const bool refreshing : {false, true}) for (const bool borrow : {false, true}) {
        Fixture f;
        f.clip();
        if (refreshing) f.load();
        ExpressionPoint initial{};
        initial.value = 0.25f;
        const auto initialCurve = writeStream<ExpressionPoint>(FourCC::Expression, std::vector{initial});
        {
            SQLite::Statement create(f.store->db(),
                "INSERT INTO note_expression(clip_id,note_id,dimension,data) VALUES(1,42,2,?)");
            create.bind(1, initialCurve.data(), static_cast<int>(initialCurve.size()));
            create.exec();
        }
        auto updated = initial;
        updated.value = 0.75f;
        const auto changedCurve = writeStream<ExpressionPoint>(FourCC::Expression, std::vector{updated});
        NoteRecord note{};
        note.start_ticks = 48048;
        note.dur_ticks = 480480;
        note.note_id = 42;
        note.key = 60;
        note.channel = 3;
        note.vel_on = 93;
        note.vel_off = 37;
        note.probability = 10000;
        note.tuning_cents = 31.25f;
        const auto changedNotes = writeStream<NoteRecord>(FourCC::Notes, std::vector{note});
        SQLite::Database writer(media::pathUtf8(f.store->path()), SQLite::OPEN_READWRITE);
        struct Race {
            SQLite::Database& writer;
            const std::vector<std::byte>& notes;
            const std::vector<std::byte>& curve;
            bool fired = false;
            bool committed = false;
        } race{writer, changedNotes, changedCurve};
        auto* reader = f.store->db().getHandle();
        std::optional<SQLite::Transaction> outer;
        if (borrow) outer.emplace(f.store->db(), SQLite::TransactionBehavior::DEFERRED);
        sqlite3_trace_v2(reader, SQLITE_TRACE_STMT, [](unsigned, void* context, void* statement, void*) {
            auto& state = *static_cast<Race*>(context);
            const auto* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
            if (state.fired || !sql ||
                !std::string_view(sql).starts_with("SELECT id,clip_id,note_id,dimension,data FROM note_expression"))
                return 0;
            state.fired = true;
            try {
                SQLite::Transaction edit(state.writer);
                SQLite::Statement notes(state.writer,
                    "UPDATE event_streams SET data=? WHERE clip_id=1 AND stream_kind='notes'");
                notes.bind(1, state.notes.data(), static_cast<int>(state.notes.size()));
                SQLite::Statement expression(state.writer,
                    "UPDATE note_expression SET data=? WHERE clip_id=1 AND note_id=42 AND dimension=2");
                expression.bind(1, state.curve.data(), static_cast<int>(state.curve.size()));
                const auto noteCount = notes.exec();
                const auto expressionCount = expression.exec();
                edit.commit();
                state.committed = noteCount == 1 && expressionCount == 1;
            } catch (const std::exception& error) {
                std::printf("coherence writer: %s\n", error.what());
            }
            return 0;
        }, &race);
        if (refreshing) f.refresh();
        else f.load();
        sqlite3_trace_v2(reader, 0, nullptr, nullptr);
        f.render();
        const auto timbreAt = [&](std::int64_t sample) {
            for (std::size_t i = 0; i < f.instrument->count; ++i) {
                const auto& received = f.instrument->heard[i];
                if (received.clock == sample && received.e.type == EventType::NoteExpression &&
                    received.e.dim == static_cast<std::uint16_t>(ExpressionDim::Timbre))
                    return received.e.value;
            }
            return -1.0;
        };
        std::printf("coherence %s%s: writer committed=%d, timbre at sample 100 %.2f, at 200 %.2f\n",
                    refreshing ? "refresh" : "load", borrow ? " borrowed" : "",
                    race.committed ? 1 : 0, timbreAt(100), timbreAt(200));
        check(race.fired && race.committed, "a second connection committed both streams inside the read");
        check(timbreAt(100) == 0.25 && timbreAt(200) < 0,
              refreshing ? "refresh hears old ANOT and AEXP from their shared read"
                         : "load hears old ANOT and AEXP from their shared read");
        check((sqlite3_get_autocommit(reader) == 0) == borrow,
              "only the caller owns the surrounding read transaction");
        if (outer) outer->commit();
        f.refresh();
        f.session.transport().locate(0);
        f.clock = 0;
        f.instrument->count = 0;
        f.render();
        check(timbreAt(200) == 0.75 && timbreAt(100) < 0,
              "a subsequent refresh hears both streams from the new revision");
    }
}

void sessionExpression() {
    for(const auto width:{Precision::Float32,Precision::Float64})for(int block:{64,257}) {
        Fixture f(48000,block,width);
        f.clip();
        auto& db=f.store->db();
        const auto put=[&](int dimension,const std::vector<ExpressionPoint>& points) {
            const auto bytes=writeStream<ExpressionPoint>(FourCC::Expression,points);
            SQLite::Statement row(db,"INSERT INTO note_expression(clip_id,note_id,dimension,data) VALUES(1,42,?,?)");
            row.bind(1,dimension);row.bind(2,bytes.data(),static_cast<int>(bytes.size()));row.exec();
        };
        ExpressionPoint a{},b{};
        a.curve=1;b.time_ticks=24024;b.value=12.0f;
        put(0,{a,b});
        a.value=-12.0f;put(3,{a});
        a.value=-0.5f;put(4,{a});
        if(width==Precision::Float32 && block==64) {
            Transport transport;
            transport.play();
            MidiClips midi(rows::readModel(*f.store),transport,48000,makeMidiClipState(),{},readNoteExpressions(*f.store));
            const auto source=midi.sourcesFor(1).at(0);
            std::array<Event,3> shortBuffer{};
            EventList crowded(shortBuffer.data(),3);
            source->sourceEvents(crowded,256);
            check(crowded.size()==2 && shortBuffer[0].type==EventType::NoteOn,
                  "expression preserves space for the owned note release under pressure");
            transport.advance(256);
            std::array<Event,8> availableBuffer{};
            EventList available(availableBuffer.data(),8);
            source->sourceEvents(available,256);
            bool recoveredGain=false;
            for(std::int32_t i=0;i<available.size();++i) {
                const auto& event=availableBuffer[static_cast<std::size_t>(i)];
                if(event.type==EventType::NoteExpression && event.dim==3 && event.frame==0 &&
                   event.noteId==shortBuffer[0].noteId && event.value==-12)recoveredGain=true;
            }
            check(recoveredGain,"the next block delivers the latest expression after a full event buffer");
        }
        f.load();
        while(f.clock<400)f.render();
        const auto& heard=f.instrument->heard;
        const auto count=f.instrument->count;
        const auto pitchOnsets=std::count_if(heard.data(),heard.data()+count,[](const auto& event) {
            return event.e.type==EventType::NoteExpression && event.e.dim==0 && event.clock==100;
        });
        const auto find=[&](std::int64_t sample,ExpressionDim dimension,double value) {
            for(std::size_t i=0;i<count;++i) {
                const auto& event=heard[i];
                if(event.e.type==EventType::NoteExpression && event.e.dim==static_cast<std::uint16_t>(dimension) &&
                   event.clock==sample && std::abs(event.e.value-value)<1e-7 &&
                   event.e.noteId==heard[0].e.noteId && event.e.paramId==kNativeNoteExpressionUnits)return true;
            }
            return false;
        };
        check(count>=6 && heard[0].e.type==EventType::NoteOn && heard[0].clock==100 && pitchOnsets==1 &&
              find(100,ExpressionDim::Pitch,0.3125) && find(100,ExpressionDim::Gain,-12) && find(100,ExpressionDim::Pan,-.5),
              "saved AEXP reaches the instrument after Note On with native gain and pan and combined tuning");
        check(find(192,ExpressionDim::Pitch,11.3525) && find(200,ExpressionDim::Pitch,12.3125),
              "the 500 Hz grid and off-grid curve knot reach the same note at exact samples");
        f.session.transport().locate(250);
        const auto before=f.instrument->count;
        const auto at=f.clock;
        f.render();
        bool chased=false;
        std::uint64_t voice=0;
        for(std::size_t i=before;i<f.instrument->count;++i) {
            const auto& event=heard[i];
            if(event.e.type==EventType::NoteOn)voice=event.e.noteId;
            if(event.e.type==EventType::NoteExpression && event.e.dim==0 && event.e.noteId==voice &&
               event.e.noteId!=heard[0].e.noteId && event.clock==at && event.e.value==12.3125)chased=true;
        }
        check(chased,"Locate restores the held expression on the new chased note ID");
        f.refresh();
        const auto previousCount=f.instrument->count;
        f.render();
        const bool retained=std::none_of(heard.data()+previousCount,heard.data()+f.instrument->count,[](const auto& event) {
            return event.e.type==EventType::NoteOn || event.e.type==EventType::NoteOff;
        });
        check(retained && f.instrument->balance()==1,"unchanged expression keeps the sounding note across a graph refresh");

        db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=36036,loop_len_ticks=48048 WHERE id=1");
        f.refresh();
        f.session.transport().locate(0);
        f.clock=0;
        f.instrument->count=0;
        while(f.clock<460)f.render();
        std::uint64_t repeatedVoice=0;
        bool repeated=false;
        for(std::size_t i=0;i<f.instrument->count;++i) {
            const auto& event=heard[i];
            if(event.clock!=350)continue;
            if(event.e.type==EventType::NoteOn) repeatedVoice=event.e.noteId;
            if(event.e.type==EventType::NoteExpression && event.e.dim==0 && repeatedVoice &&
               event.e.noteId==repeatedVoice && event.e.value==6.3125)repeated=true;
        }
        check(repeated,"a clip loop chases a spanning note's expression from the cycle's source offset");
    }
}
void sessionControllers() {
    Fixture f;
    f.clip(1, 0, 5765760);
    const std::array<controllers::Point, 1> points{{{0, 0, 0.123456789012345, 0, 0, 0}}};
    auto prepared = controllers::prepareWrite(*f.store, 1, 3, 7, points);
    if (!prepared.ok || !controllers::commitPrepared(*f.store, prepared).ok)
        throw std::runtime_error("controller prepare/commit");
    f.load();
    f.render();
    check(f.instrument->count >= 2 && f.instrument->heard[0].e.type == EventType::Controller &&
              f.instrument->heard[0].e.value == points[0].value && f.instrument->heard[0].e.channel == 3 &&
              f.instrument->heard[1].e.type == EventType::NoteOn,
          "committed controller bytes pass through Session rows and graph before their note");
    const std::array<controllers::Point, 1> pedal{{{0, 0, 1, 0, 0, 0}}};
    auto sustain = controllers::prepareWrite(*f.store, 1, 3, 64, pedal);
    if (!sustain.ok || !controllers::commitPrepared(*f.store, sustain).ok)
        throw std::runtime_error("sustain prepare/commit");
    f.refresh();
    f.render();
    const auto before = f.instrument->count;
    f.store->db().exec("DELETE FROM clips");
    f.refresh();
    f.render();
    bool zero = false, off = false;
    for (std::size_t i = before; i < f.instrument->count; ++i) {
        const auto &e = f.instrument->heard[i].e;
        if (e.type == EventType::Controller && e.paramId == 64 && e.value == 0)
            zero = true;
        if (e.type == EventType::NoteOff && zero)
            off = true;
    }
    check(zero && off, "Session refresh retains pedal ownership after cascade-deleting the stream");
}

void sessionPitchBend() {
    Fixture f(48000, 64);
    constexpr auto ppq = 5765760;
    f.clip(1, 0, ppq / 512, ppq / 256);
    const std::array bend{controllers::Point{0, 0, .75}};
    const auto prepared = controllers::prepareWrite(*f.store, 1, 15, kCtrlPitchBend, bend);
    if (!prepared.ok || !controllers::commitPrepared(*f.store, prepared).ok)
        throw std::runtime_error("create channel pitch bend envelope");
    f.load();
    f.render();
    f.render();

    const auto heard = std::span(f.instrument->heard).first(f.instrument->count);
    const auto wheel = [](const Heard &item) {
        return item.e.type == EventType::Controller && item.e.paramId == kCtrlPitchBend && item.e.channel == 15;
    };
    const auto first = std::find_if(heard.begin(), heard.end(), wheel);
    check(first != heard.end() && first->clock == 0 && first->e.value == .75,
          "a channel 16 pitch wheel is chased from stored ACTL at clip start");
    if (first == heard.end())
        return;
    const auto neutral = std::find_if(first + 1, heard.end(), wheel);
    check(neutral != heard.end() && neutral->clock == 94 && neutral->e.value == .5,
          "losing the pitch envelope owner at clip end resets the channel wheel to center");
    if (neutral == heard.end())
        return;

    auto caps = ExpressionCaps{};
    caps.bendParam[15] = 4321;
    MpeRouter router;
    router.configure(ExpressionRoute::NoteExpression, caps);
    const std::array input{first->e, neutral->e};
    std::array<MpeOut, 2> storage{};
    MpeOutList output(storage.data(), 2);
    router.route(input.data(), 2, 0, output);
    check(output.size() == 2 && output.at(0).kind == MpeOut::Kind::Control &&
              output.at(0).channel == 15 && output.at(0).noteId == 0 &&
              output.at(0).ctrl == kCtrlPitchBend && output.at(0).word == 12288 &&
              output.at(0).paramId == 4321 && output.at(1).word == 8192,
          "host translation preserves the 14-bit channel wheel even on a note-expression route");
    MpeOut native{};
    check(noteExpressionOut(neutral->e, caps, native) && native.kind == MpeOut::Kind::Control &&
              native.channel == 15 && native.noteId == 0 && native.ctrl == kCtrlPitchBend && native.word == 8192,
          "direct host translation also delivers a channel wheel with no note identity");
}

void livePitchBendOwnership() {
    constexpr auto pitch = static_cast<std::uint16_t>(ExpressionDim::Pitch);
    const auto rawBend = [](Fixture& fixture, std::int64_t sample, std::uint8_t channel, double value) {
        return fixture.session.enqueueMidiInput(sample, {0, EventType::Controller, channel, 0, 0, kCtrlPitchBend, value});
    };
    const auto expressionBend = [](Fixture& fixture, std::int64_t sample, std::uint8_t channel, double value) {
        return fixture.session.enqueueMidiInput(sample, {0, EventType::NoteExpression, channel, pitch, 0, 0, value});
    };
    const auto bendsAt = [](const Instrument& instrument, std::int64_t at, std::uint8_t channel) {
        std::vector<double> values;
        for (const auto& [event, clock] : std::span(instrument.heard).first(instrument.count)) {
            if (clock == at && event.channel == channel &&
                ((event.type == EventType::Controller && event.paramId == kCtrlPitchBend) ||
                 (event.type == EventType::NoteExpression && event.noteId == 0 && event.dim == pitch)))
                values.push_back(event.value);
        }
        return values;
    };

    {
        Fixture f(48000, 64);
        f.store->db().exec("UPDATE tracks SET monitor_mode=1 WHERE id=1");
        f.load();
        check(rawBend(f, 10, 3, .75) && expressionBend(f, 11, 4, 1.) &&
                  rawBend(f, 12, 5, .25) && rawBend(f, 13, 5, .5),
              "accept both channel wheel representations, including a physical return to center");
        f.render();
        check(bendsAt(*f.instrument, 10, 3) == std::vector{.75} && bendsAt(*f.instrument, 11, 4) == std::vector{1.},
              "live wheels reach the instrument at their input clocks");
        f.session.resetMidiInput();
        f.render();
        check(bendsAt(*f.instrument, 64, 3) == std::vector{.5} && bendsAt(*f.instrument, 64, 4) == std::vector{0.} &&
                  bendsAt(*f.instrument, 64, 5).empty(),
              "a quiet reset centers only still-deflected live channels in their own representation");
        f.render();
        check(bendsAt(*f.instrument, 128, 3).empty() && bendsAt(*f.instrument, 128, 4).empty(),
              "centering clears live wheel ownership after delivery");
    }

    {
        Fixture f(48000, 64);
        f.clip(1, 0, 12012, 24024);
        f.clip(2, 0, 12012, 24024);
        f.store->db().exec("UPDATE tracks SET record_armed=1,monitor_mode=2 WHERE id=1;"
                           "UPDATE clips SET pos_ticks=24024 WHERE id=1;"
                           "UPDATE clips SET pos_ticks=30030 WHERE id=2;"); // [100,200) and [125,225)
        const auto setBend = [&](int clip, double value) {
            const std::array points{controllers::Point{0, 0, value}};
            const auto prepared = controllers::prepareWrite(*f.store, clip, 3, kCtrlPitchBend, points);
            return prepared.ok && controllers::commitPrepared(*f.store, prepared).ok;
        };
        check(setBend(1, .25) && setBend(2, .625), "write two overlapping authored wheels");
        f.load();
        check(rawBend(f, 17, 3, .75) && expressionBend(f, 19, 4, 1.), "deflect two wheels before Auto blocks input");
        f.render();
        f.render();
        check(bendsAt(*f.instrument, 100, 3) == std::vector{.5, .25} &&
                  bendsAt(*f.instrument, 100, 4) == std::vector{0.},
              "Auto centers live wheels at the clip boundary and the authored chase wins there");
        check(bendsAt(*f.instrument, 125, 3) == std::vector{.5, .625} &&
                  bendsAt(*f.instrument, 125, 4).empty(),
              "a second native clip takes over the authored wheel without a repeated live reset");
    }

    for (const auto latency : {0, 512}) {
        Fixture f(48000, 64);
        f.clip(1, 0, 12012);
        f.store->db().exec("UPDATE tracks SET record_armed=1,monitor_mode=2 WHERE id=1");
        if (latency != 0)
            f.store->db().exec("UPDATE devices SET ord=1;"
                               "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,1,0,1,'Delay')");
        const std::array points{controllers::Point{0, 0, .25}};
        const auto prepared = controllers::prepareWrite(*f.store, 1, 3, kCtrlPitchBend, points);
        if (!prepared.ok || !controllers::commitPrepared(*f.store, prepared).ok)
            throw std::runtime_error("commit the overdub's constant authored wheel");
        f.load();
        while (f.clock <= latency)
            f.render();
        check(bendsAt(*f.instrument, latency, 3) == std::vector{.25},
              "the clip has already sent its constant wheel through the device chain");

        const std::array<std::int64_t, 1> tracks{1};
        std::string error;
        const auto liveAt = f.clock + 9;
        check(f.session.startMidiInputCapture(tracks, error, true) && rawBend(f, liveAt, 3, .75),
              "an Auto overdub lets a live wheel temporarily override the constant clip value");
        f.render(13);
        check(bendsAt(*f.instrument, liveAt, 3) == std::vector{.75}, "the live wheel sounds immediately");

        if (latency == 0) {
            ProjectView view;
            view.refresh(*f.store);
            OpRequest insert;
            insert.opType = "note.insert";
            insert.payload = {{"clip", 1}, {"note", 43}, {"start", 576576}, {"dur", 24024},
                              {"key", 65}, {"vel", 90}};
            const auto edit = view.prepareLocalEdit(*f.store, insert);
            if (!edit || !OpJournal(*f.store).commit(insert).ok || !view.applyLocalEdit(*f.store, *edit))
                throw std::runtime_error("note insert was not admitted by the scoped clip view");
            const auto scoped = f.session.refreshLocalEdit(*f.store, view);
            check(!scoped, "a MIDI note edit keeps the Auto timing view and its pitch chase on the same source generation");
            if (!scoped)
                f.refresh();
        }
        const auto stop = f.clock; // deliberately between the normal 64-sample controller ticks
        f.session.midiInputCapture().stop();
        while (f.clock <= stop + latency)
            f.render();
        const auto handoff = bendsAt(*f.instrument, stop, 3);
        if (latency == 0)
            check(handoff == std::vector{.5, .25}, "ending Auto overdub chases the stored wheel on the handoff sample");
        else
            check(handoff == std::vector{.5} && bendsAt(*f.instrument, stop + latency, 3) == std::vector{.25},
                  "the live reset is immediate and the authored re-chase follows the native MIDI/PDC path");
    }
}

const ClipNode& projected(const Snapshot& frame, std::int64_t track, std::int64_t clip) {
    const auto* node = frame.findTrack(track);
    if (node) {
        for (const auto& candidate : node->clips) {
            if (candidate->id == clip) return *candidate;
        }
    }
    throw std::runtime_error("missing projected split clip");
}
void storedSplitClock() {
    {
        Fixture f(48000,64);
        f.clip(1,1622,1000);
        f.store->db().exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(1201,60);"
            "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4),(1201,7,8);"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=2000000;");
        const auto cut=clip_edit::prepareSplit(*f.store,1,2,{0,1201},48000);
        if (!cut.ok) throw std::runtime_error(cut.error);
        const auto committed=clip_edit::commitPrepared(*f.store,cut);
        if (!committed.ok) throw std::runtime_error(committed.error);
        const auto snapshot=SnapshotBuilder::fromStore(*f.store);
        const auto& right=projected(*snapshot,1,2);
        check(right.posNs==104149 && right.posTicks==1201, "native MIDI split rounds its nanosecond origin down");
        const auto details=readClipDetails(*f.store,2);
        check(details.clip && details.clip->startMarkerTicks==right.posTicks &&
              details.clip->signature.numerator==7 && details.clip->signature.denominator==8,
              "Clip Details uses the split origin for inherited meter");
        f.load();
        f.render();
        const auto heardEnd=f.instrument->heard.begin()+static_cast<std::ptrdiff_t>(f.instrument->count);
        auto firstAttack=std::find_if(f.instrument->heard.begin(),heardEnd,
                                     [](const auto& event){return event.e.type==EventType::NoteOn;});
        if (firstAttack==heardEnd)
            throw std::runtime_error("missing origin fixture note");
        check(firstAttack->clock==9 && f.instrument->balance()==0,
              "audible split MIDI attack follows the recovered tick across the tempo step");
    }
    {
        Fixture f(48000,64);
        f.clip(1,1321,20);
        f.store->db().exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=114642;");
        const auto cut=clip_edit::prepareSplit(*f.store,1,2,{0,1321},48000);
        if (!cut.ok) throw std::runtime_error(cut.error);
        const auto committed=clip_edit::commitPrepared(*f.store,cut);
        if (!committed.ok) throw std::runtime_error(committed.error);
        const auto snapshot=SnapshotBuilder::fromStore(*f.store);
        const auto& right=projected(*snapshot,1,2);
        check(right.posNs==114556 && right.lengthNs==86 && right.lengthTicks==1,
              "native MIDI split has exactly one projected tick left");
        f.load();
        f.render();
        bool attack=false,release=false;
        for(std::size_t i=0;i<f.instrument->count;++i) {
            const auto& event=f.instrument->heard[i];
            if(event.e.type==EventType::NoteOn)attack=event.clock==5;
            else if(event.e.type==EventType::NoteOff)release=event.clock==6;
        }
        check(attack && release && f.instrument->balance()==0,
              "one-tick linear MIDI tail is heard across its absolute sample boundary");
    }
    {
        Fixture f;
        f.store->db().exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(1201,60);"
            "INSERT INTO tracks(id,kind,name) VALUES(2,'audio','Faded');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'test','audio.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,fade_in_ticks) VALUES(10,2,'audio',1,0,2000000,500);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(10,1,0,2000);");
        const auto cut=clip_edit::prepareSplit(*f.store,10,11,{0,1201},48000);
        if (!cut.ok) throw std::runtime_error(cut.error);
        const auto committed=clip_edit::commitPrepared(*f.store,cut);
        if (!committed.ok) throw std::runtime_error(committed.error);
        const auto snapshot=SnapshotBuilder::fromStore(*f.store);
        const auto& left=projected(*snapshot,2,10);
        check(left.lengthNs==104149 && left.lengthTicks==1201 && left.fadeInTicks==500,
              "native faded audio split keeps the original authored fade on a recovered span");
        const auto details=readClipDetails(*f.store,10);
        check(details.clip && details.clip->endMarkerTicks==left.lengthTicks,
              "Clip Details End matches the faded split audio span");
        OpRequest fade;
        fade.opType="clip.setFades";
        fade.payload={{"id",10},{"in",{{"ticks",left.lengthTicks}}}};
        check(OpJournal(*f.store).commit(fade).ok, "the full projected faded split span is accepted");
    }
}
void expressionKnotFollowsNoteClock() {
    Fixture f;
    f.clip(1, 0);
    auto& db = f.store->db();
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,"
            "pos_ns=500000000,length_ns=750000000 WHERE id=1");
    constexpr std::int64_t knotTicks = 69069;
    constexpr std::int64_t knotSample = 24287;
    NoteRecord sustained{};
    sustained.dur_ticks = 480480;
    sustained.note_id = 42;
    sustained.key = 60;
    sustained.vel_on = 100;
    sustained.vel_off = 64;
    sustained.probability = 10000;
    auto cue = sustained;
    cue.note_id = 43;
    cue.key = 65;
    cue.start_ticks = knotTicks;
    const auto notes = writeStream<NoteRecord>(FourCC::Notes, std::vector{sustained,cue});
    if (!f.store->putEventStream(1,"notes",notes))
        throw std::runtime_error("write native half-sample note stream");

    ExpressionPoint initial{};
    initial.value = 0.25f;
    auto knot = initial;
    knot.time_ticks = knotTicks;
    knot.value = 0.75f;
    const auto expression = writeStream<ExpressionPoint>(FourCC::Expression, std::vector{initial,knot});
    {
        SQLite::Statement row(db, "INSERT INTO note_expression(clip_id,note_id,dimension,data) VALUES(1,42,2,?)");
        row.bind(1,expression.data(),static_cast<int>(expression.size()));
        row.exec();
    }
    f.load();
    const auto when = [&](EventType type,std::uint16_t dim,std::optional<double> value = std::nullopt) {
        for (std::size_t i=0;i<f.instrument->count;++i) {
            const auto& heard=f.instrument->heard[i];
            if (heard.e.type==type && heard.e.dim==dim && (!value || heard.e.value==*value))
                return heard.clock;
        }
        return std::int64_t{-1};
    };
    constexpr auto timbre = static_cast<std::uint16_t>(ExpressionDim::Timbre);
    f.clock=23936;
    f.session.transport().locate(f.clock);
    f.render();
    const auto attack=when(EventType::NoteOn,65);
    const auto transition=when(EventType::NoteExpression,timbre,0.75);
    check(attack==knotSample,"native linear note still lands on its original half-sample boundary");
    check(transition==attack,
          "an off-grid AEXP knot shares the sample of the same-tick note attack");

    f.instrument->count=0;
    f.clock=knotSample;
    f.session.transport().locate(knotSample);
    f.render(64);
    const auto chased=when(EventType::NoteExpression,timbre);
    const auto chasedValue=when(EventType::NoteExpression,timbre,0.75);
    check(chased==knotSample && chasedValue==knotSample,
          "locating onto the shared boundary chases the new expression immediately");
    if (transition!=attack || chasedValue!=knotSample)
        std::printf("half-sample clock: note %lld, knot %lld, first chased %lld, new chased %lld\n",
                    static_cast<long long>(attack),static_cast<long long>(transition),
                    static_cast<long long>(chased),static_cast<long long>(chasedValue));
}

// SC-56. The migration is staged; exercise the same DDL without changing today's format.
void consolidatePrograms(const std::string& migration) {
    Fixture f;
    auto& db = f.store->db();
    db.exec(migration);
    f.clip(1);
    f.clip(2);
    db.exec("UPDATE clips SET pos_ticks=length_ticks WHERE id=2");
    const std::array<std::int64_t, 2> ids{1, 2};
    const auto prepare = [&] {
        return clip_edit::prepareMidiConsolidation(*f.store, {{1}, {0, 0}, {0, 2 * textproj::kPPQ}}, ids, {48000, {}});
    };
    const auto set = [&](int clip, int bank, int subBank, int program) {
        OpRequest op;
        op.opType = "clip.setProgram";
        op.payload = {{"id", clip}, {"bank", bank}, {"subBank", subBank}, {"program", program}};
        if (!OpJournal(*f.store).commit(op).ok) throw std::runtime_error("set consolidation program");
    };
    const auto count = [&] { return db.execAndGet("SELECT count(*) FROM midi_clip_programs").getInt(); };
    const auto matches = [&] {
        return db.execAndGet("SELECT count(*) FROM midi_clip_programs WHERE bank=2 AND sub_bank=5 AND program=42").getInt();
    };
    History history(*f.store);
    const auto unset = prepare();
    check(unset.edit.ok && clip_edit::commitPrepared(*f.store, unset.edit).ok && count() == 0 && history.undo().ok,
          "SC-56 consolidating two unset clips creates no program row");
    set(1, 2, 5, 42);
    const auto refused = [&] {
        const auto before = history.head();
        const auto result = prepare();
        return !result.edit.ok && result.edit.error.find("Program") != std::string::npos && before == history.head();
    };
    check(refused() && count() == 1 && matches() == 1, "SC-56 refuses a program alongside an unset clip");
    set(2, 1, 5, 42);
    check(refused(), "different banks prevent consolidation");
    set(2, 2, 6, 42);
    check(refused(), "different sub-banks prevent consolidation");
    set(2, 2, 5, 43);
    check(refused(), "different programs prevent consolidation");
    set(2, 2, 5, 42);
    const auto same = prepare();
    check(same.edit.ok && clip_edit::commitPrepared(*f.store, same.edit).ok && count() == 1 && matches() == 1 &&
          db.execAndGet("SELECT clip_id FROM midi_clip_programs").getInt64() == same.clip,
          "SC-56 consolidation preserves all three matching selectors on the new clip");
    check(history.undo().ok && count() == 2 && matches() == 2 && history.redo().ok && count() == 1 && matches() == 1,
          "undo restores both source programs and redo restores the consolidated one");
}

void clipPrograms() {
    const auto ddl = std::filesystem::path(__FILE__).parent_path().parent_path() /
                     "docs/format/pending/midi-clip-program-1.33.sql";
    std::ifstream sql(ddl);
    const std::string migration{std::istreambuf_iterator<char>{sql}, {}};
    if (migration.empty()) throw std::runtime_error("missing clip program migration");
    consolidatePrograms(migration);
    Fixture f(48000, 64);
    f.clip(1, 0, 24024);
    auto& db = f.store->db();
    const auto set = [&](Payload fields) {
        OpRequest op;
        op.opType = "clip.setProgram";
        op.payload = std::move(fields);
        return OpJournal(*f.store).commit(op).ok;
    };
    const Payload full{{"id", 1}, {"bank", 1}, {"subBank", 17}, {"program", 128}};
    check(!set(full), "current format cannot save staged program changes");
    db.exec(migration);
    check(!set({{"id", 1}, {"bank", 0}}) && !set({{"id", 1}, {"subBank", 129}}) &&
          !set({{"id", 1}, {"program", -1}}) && !set({{"id", 2}, {"program", 1}}),
          "clip program fields require a MIDI clip and 1 through 128");
    check(set(full), "SC-56 set Bank, Sub-Bank and Program on a MIDI clip");
    check(set({{"id", 1}, {"program", 2}}) &&
          db.execAndGet("SELECT count(*) FROM midi_clip_programs WHERE bank IS NULL AND sub_bank IS NULL AND program=2").getInt() == 1,
          "omitted selectors are unset independently");
    check(set({{"id", 1}}) && db.execAndGet("SELECT count(*) FROM midi_clip_programs").getInt() == 0,
          "unsetting every selector removes the row");
    History history(*f.store);
    check(history.undo().ok && history.redo().ok && history.undo().ok && history.undo().ok,
          "undo and redo restore the exact optional selectors");
    OpRequest remove;
    remove.opType = "clip.delete";
    remove.payload = {{"id", 1}};
    check(OpJournal(*f.store).commit(remove).ok && db.execAndGet("SELECT count(*) FROM midi_clip_programs").getInt() == 0 &&
          history.undo().ok && db.execAndGet("SELECT program FROM midi_clip_programs WHERE clip_id=1").getInt() == 128,
          "deleting a clip and undoing restores its selectors");
    db.exec("UPDATE clips SET pos_ticks=24024 WHERE id=1");
    f.load();
    const auto before = allocations.load();
    f.render();
    f.render();
    f.render();
    check(allocations.load() == before, "clip program playback allocates nothing in the callback");
    const auto& heard = f.instrument->heard;
    check(f.instrument->count >= 4 &&
          heard[0].clock == 100 && heard[0].e.type == EventType::Controller &&
          heard[0].e.paramId == 0 && heard[0].e.value == 0.0 &&
          heard[1].clock == 100 && heard[1].e.paramId == 32 && std::abs(heard[1].e.value - 16.0 / 127.0) < 1e-6 &&
          heard[2].clock == 100 && heard[2].e.type == EventType::ProgramChange && heard[2].e.value == 1.0 &&
          heard[3].clock == 100 && heard[3].e.type == EventType::NoteOn,
          "SC-56 sends bank MSB, LSB, then program before the first note at the clip frame");
    HardwareTrace trace;
    OpRequest removeInstrument;
    removeInstrument.opType = "device.remove";
    removeInstrument.payload = {{"id", 1}};
    check(OpJournal(*f.store).commit(removeInstrument).ok, "remove the local instrument before selecting hardware MIDI To");
    connectMidiHardware(*f.store);
    f.refresh();
    f.session.transport().locate(0);
    const auto at = f.clock + 100;
    f.render(64, {}, &trace.sink);
    f.render(64, {}, &trace.sink);
    check(trace.has(at, 0x20b60000u) && trace.has(at, 0x20b62010u) && trace.has(at, 0x20c67f00u),
          "MIDI To sends zero-based selectors on the chosen channel");
    // No Arrangement take or bank controls. A loop seam is not another launch.
    Fixture slots(48000, 64);
    auto& sd = slots.store->db();
    slots.clip(11, 0, 12012);
    sd.exec(migration);
    sd.exec("INSERT INTO scenes(id,ord,name) VALUES(100,0,'One');"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,100,11);"
            "INSERT INTO clip_launch(clip_id,launch_quant) VALUES(11,8);"
            "INSERT INTO midi_clip_programs(clip_id,program) VALUES(11,1);"
            "UPDATE clips SET loop_enabled=1,loop_len_ticks=24024 WHERE id=11");
    test::seedSessionMarker(sd);
    slots.load();
    slots.clock = 23888;
    slots.session.transport().locate(slots.clock);
    slots.render();
    LaunchRequest launch;
    launch.kind = LaunchRequestKind::SlotPress;
    launch.track = 1;
    launch.scene = 100;
    launch.clip = 11;
    launch.incarnation = slots.session.launchIncarnation();
    check(slots.session.postLaunchGesture(std::array{launch}), "launch the program-only slot");
    slots.render();
    const auto& slot = slots.instrument->heard;
    check(slots.instrument->count >= 2 && slot[0].clock == 24000 && slot[0].e.type == EventType::ProgramChange &&
          slot[0].e.value == 0 && slot[1].e.type == EventType::NoteOn,
          "the quantized launch sends Program 1 before its onset and no bank messages");
    for (int i = 0; i < 5; ++i) slots.render();
    const auto programs = [&] {
        return std::ranges::count_if(std::span(slot).first(slots.instrument->count), [](const Heard& item) {
            return item.e.type == EventType::ProgramChange;
        });
    };
    check(programs() == 1 && slots.instrument->count > 4, "the slot loops without resending Program");
    check(slots.session.postLaunchGesture(std::array{launch}), "relaunch the same slot");
    while (slots.clock < 48064) slots.render();
    check(programs() == 2, "a new run of the same clip sends Program once more");
}

void storedSessionSlots() {
    constexpr std::int64_t quarterTicks = 5765760;
    Fixture f(48000, 64);
    f.clip(1, 0, 2 * quarterTicks, 4 * quarterTicks, 60);
    f.clip(11, 0, 480480, quarterTicks, 64);
    f.clip(12, 0, 480480, quarterTicks, 67);
    f.store->db().exec("INSERT INTO scenes(id,ord,name) VALUES(100,0,'One'),(200,1,'Two');"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,100,11),(1,200,12);"
        "INSERT INTO clip_launch(clip_id,launch_quant) VALUES(11,8),(12,1);");
    test::seedSessionMarker(f.store->db());
    f.load();
    auto noteEvents = [&] {
        std::vector<Heard> events;
        for (std::size_t i = 0; i < f.instrument->count; ++i) {
            const auto& heard = f.instrument->heard[i];
            if (heard.e.type == EventType::NoteOn || heard.e.type == EventType::NoteOff)
                events.push_back(heard);
        }
        return events;
    };
    auto command = [&](LaunchRequestKind kind, std::optional<std::int64_t> scene = {},
                       std::optional<std::int64_t> clip = {}) {
        LaunchRequest request;
        request.kind = kind;
        request.track = 1;
        request.scene = scene;
        request.clip = clip;
        request.incarnation = f.session.launchIncarnation();
        return f.session.postLaunchGesture(std::array{request});
    };
    check(f.session.launchIncarnation() != 0, "normal Session load installs stored MIDI slots");
    f.clock = 23888;
    f.session.transport().locate(f.clock);
    f.render();
    auto heard = noteEvents();
    check(heard.size() == 1 && heard[0].e.dim == 60 && heard[0].clock == 23888,
          "loaded slot clips stay silent while the Arrangement plays");
    if (heard.size() != 1)
        return;

    const auto arrangementVoice = heard[0].e.noteId;
    check(command(LaunchRequestKind::SlotPress, 100, 11), "launch first MIDI slot");
    f.render();
    heard = noteEvents();
    check(heard.size() == 3 && heard[1].clock == 24000 && heard[2].clock == 24000 &&
          heard[1].e.type == EventType::NoteOff && heard[1].e.noteId == arrangementVoice &&
          heard[2].e.type == EventType::NoteOn && heard[2].e.dim == 64 &&
          heard[2].e.noteId != arrangementVoice,
          "48 frames into the callback the Arrangement releases before the first slot onset");
    if (heard.size() != 3)
        return;
    const auto firstSlotVoice = heard[2].e.noteId;

    f.store->db().exec("UPDATE clips SET name='Equivalent MIDI program' WHERE id=11");
    f.refresh();
    f.render();
    check(noteEvents().size() == 3 && f.session.midiClips()->noteActivity(1).held,
          "a replacement graph retains the first slot's held note");

    check(command(LaunchRequestKind::SlotPress, 200, 12), "launch second MIDI slot");
    f.render();
    heard = noteEvents();
    check(heard.size() == 5 && heard[3].clock == 24080 && heard[4].clock == 24080 &&
          heard[3].e.type == EventType::NoteOff && heard[3].e.noteId == firstSlotVoice &&
          heard[4].e.type == EventType::NoteOn && heard[4].e.dim == 67 &&
          heard[4].e.noteId != firstSlotVoice,
          "at sample 24080 the first slot releases before the second slot onset");
    if (heard.size() != 5)
        return;
    const auto secondSlotVoice = heard[4].e.noteId;

    check(command(LaunchRequestKind::BackToArrangement), "return to Arrangement while a slot is held");
    f.render();
    heard = noteEvents();
    check(heard.size() == 7 && heard[5].clock == 24144 && heard[6].clock == 24144 &&
          heard[5].e.type == EventType::NoteOff && heard[5].e.noteId == secondSlotVoice &&
          heard[6].e.type == EventType::NoteOn && heard[6].e.dim == 60 &&
          heard[6].e.noteId != arrangementVoice,
          "at sample 24144 the second slot releases and a fresh Arrangement voice is chased");
    f.session.transport().play(false);
    f.render();
    heard = noteEvents();
    check(heard.size() == 8 && heard.back().clock == 24208 && heard.back().e.type == EventType::NoteOff &&
          f.instrument->balance() == 0, "stopping at sample 24208 clears all source ownership");

    // Stopping while a Session slot voice is sounding sends NoteOff and CC 123 (All Notes Off) once.
    {
        Fixture s(48000, 64);
        s.clip(11, 0, quarterTicks, quarterTicks, 64);
        s.store->db().exec("INSERT INTO scenes(id,ord,name) VALUES(100,0,'One');"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,100,11);"
            "INSERT INTO clip_launch(clip_id,launch_quant) VALUES(11,8);");
        test::seedSessionMarker(s.store->db());
        s.load();
        s.clock = 23888;
        s.session.transport().locate(s.clock);
        s.render();
        LaunchRequest press;
        press.kind = LaunchRequestKind::SlotPress;
        press.track = 1;
        press.scene = 100;
        press.clip = 11;
        press.incarnation = s.session.launchIncarnation();
        check(s.session.postLaunchGesture(std::array{press}), "launch Session MIDI slot before Stop");
        s.render();
        check(s.instrument->balance() == 1, "Session MIDI slot holds one sounding voice before Stop");
        const auto stopAt = s.clock;
        const auto before = s.instrument->count;
        std::uint64_t slotVoice = 0;
        std::uint8_t slotChannel = 0;
        for (std::size_t i = 0; i < before; ++i) {
            if (s.instrument->heard[i].e.type == EventType::NoteOn) {
                slotVoice = s.instrument->heard[i].e.noteId;
                slotChannel = s.instrument->heard[i].e.channel;
            }
        }
        s.session.transport().play(false);
        s.render();
        s.render();
        const auto& log = s.instrument->heard;
        check(s.instrument->count == before + 2 && s.instrument->balance() == 0 &&
              log[before].clock == stopAt && log[before].e.type == EventType::NoteOff &&
              log[before].e.noteId == slotVoice &&
              log[before + 1].clock == stopAt && log[before + 1].e.type == EventType::Controller &&
              log[before + 1].e.paramId == 123 && log[before + 1].e.channel == slotChannel &&
              log[before + 1].e.value == 0.,
              "Stop releases a sounding Session voice and sends CC 123 All Notes Off once on its channel");
    }
}

void storedSessionMidiCurves() {
    constexpr std::int64_t quarter = 5765760, knotTicks = 48048, knotSample = 200;
    const std::array<controllers::Point,2> volume{{{0,0,0.25,0,1,0},{0,knotTicks,0.75,0,0,0}}};
    const std::array<controllers::Point,1> pedal{{{0,0,1,0,0,0}}};
    const std::array<ExpressionPoint,2> points{{{0,1.0f,0,1,0,{}},{knotTicks,3.0f,0,0,0,{}}}};
    for (const auto width : {257,4096}) {
        Fixture f(48000,width);
        f.clip(11,0,2*quarter,4*quarter,64);
        auto& db = f.store->db();
        db.exec("INSERT INTO scenes(id,ord,name) VALUES(100,0,'Native data');"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,100,11);"
                "INSERT INTO clip_launch(clip_id,launch_quant) VALUES(11,1);");
        test::seedSessionMarker(db);
        for (const auto number : {7,64}) {
            const auto values = number == 7 ? std::span<const controllers::Point>(volume)
                                            : std::span<const controllers::Point>(pedal);
            const auto prepared = controllers::prepareWrite(*f.store,11,3,number,values);
            if (!prepared.ok || !controllers::commitPrepared(*f.store,prepared).ok)
                throw std::runtime_error("write ACTL for stored Session clip");
        }
        const auto bytes = writeStream<ExpressionPoint>(FourCC::Expression,points);
        {
            SQLite::Statement curve(db,"INSERT INTO note_expression(clip_id,note_id,dimension,data) VALUES(11,42,0,?)");
            curve.bind(1,bytes.data(),static_cast<int>(bytes.size()));
            curve.exec();
        }
        f.load();
        check(f.session.problems().empty(),"loaded Session accepts native ACTL and AEXP programs");
        LaunchRequest press;
        press.track = 1;
        press.scene = 100;
        press.clip = 11;
        press.incarnation = f.session.launchIncarnation();
        check(f.session.postLaunchGesture(std::array{press}),"post literal stored MIDI curve slot press");
        f.render();
        auto& heard = f.instrument->heard;
        const auto find = [&](std::size_t from, EventType type, std::int64_t sample,
                              std::uint32_t param, double value) {
            for (auto i = from; i < f.instrument->count; ++i) {
                const auto& item = heard[i];
                if (item.clock == sample && item.e.type == type && item.e.paramId == param &&
                    std::abs(item.e.value-value) < 1e-10)
                    return i;
            }
            return f.instrument->count;
        };
        const auto note = find(0,EventType::NoteOn,0,0,93.0/127.0);
        const auto firstCC = find(0,EventType::Controller,0,7,0.25);
        const auto firstPedal = find(0,EventType::Controller,0,64,1);
        const auto initialPitch = find(0,EventType::NoteExpression,0,kNativeNoteExpressionUnits,1.3125);
        check(note < f.instrument->count && firstCC < note && firstPedal < note &&
              initialPitch > note && initialPitch < f.instrument->count &&
              heard[initialPitch].e.noteId == heard[note].e.noteId,
              "native CC precedes note, and AEXP pitch follows it with tuning and the same runtime ID");
        check(find(0,EventType::Controller,64,7,0.41) < f.instrument->count &&
              find(0,EventType::Controller,knotSample,7,0.75) < f.instrument->count,
              "CC interpolation grid and off-grid knot are exact in the rendered Session");
        check(find(0,EventType::NoteExpression,96,kNativeNoteExpressionUnits,2.2725) < f.instrument->count &&
              find(0,EventType::NoteExpression,knotSample,kNativeNoteExpressionUnits,3.3125) < f.instrument->count,
              "AEXP grid and off-grid knot are exact in the rendered Session");
        if (note >= f.instrument->count) continue;
        const auto voice = heard[note].e.noteId;
        const auto beforeRefresh = f.instrument->count;
        db.exec("UPDATE clips SET name='Same controller and note image' WHERE id=11");
        f.refresh();
        f.render();
        check(f.instrument->count == beforeRefresh && f.instrument->balance() == 1,
              "refresh keeps the held voice, completed expression, and sustain without sending another onset");
        LaunchRequest back;
        back.kind = LaunchRequestKind::BackToArrangement;
        back.track = 1;
        back.incarnation = f.session.launchIncarnation();
        check(f.session.postLaunchGesture(std::array{back}),"give the track back to Arrangement");
        const auto boundary = f.clock;
        f.render();
        const auto release = find(beforeRefresh,EventType::NoteOff,boundary,0,37.0/127.0);
        check(release < f.instrument->count && heard[release].e.noteId == voice &&
              find(beforeRefresh,EventType::Controller,boundary,64,0) < f.instrument->count &&
              f.instrument->balance() == 0,"handover releases both the original voice and its pedal at the exact boundary");
    }
}

void storedSessionMidiPitchBend() {
    Fixture f(48000,257);
    f.clip(11,0,2*textproj::kPPQ,4*textproj::kPPQ,64);
    const std::array bends{controllers::Point{0,0,.75,0,1,0}, controllers::Point{0,48048,.25}};
    const auto pitch = controllers::prepareWrite(*f.store,11,15,kCtrlPitchBend,bends);
    if (!pitch.ok || !controllers::commitPrepared(*f.store,pitch).ok)
        throw std::runtime_error("write native channel pitch before moving the clip into Session");
    const auto commit = [&](std::string type,Payload payload) {
        OpRequest request;
        request.opType = std::move(type);
        request.payload = std::move(payload);
        const auto result = OpJournal(*f.store).commit(request);
        if (!result.ok) throw std::runtime_error("commit Session slot operation: "+result.error);
    };
    commit("scene.create",{{"id",100},{"ord",0}});
    commit("session.setSlotClip",{{"track",1},{"scene",100},{"clip",11}});
    commit("session.setLaunchQuant",{{"clip",11},{"quant",1}});
    const auto path = f.store->path();
    f.store.reset();
    StoreError error{};
    f.store = Store::open(path,error);
    if (!f.store) throw std::runtime_error("reopen stored pitch-bend slot: "+std::string(toString(error)));
    const auto rows = controllers::readLanes(*f.store,11);
    check(rows.ok && rows.lanes.size()==1 && rows.lanes[0].controller==kCtrlPitchBend,
          "moving a clip through session.setSlotClip and reopening preserves its native pitch lane");
    f.load();
    for (const auto& problem : f.session.problems()) std::printf("Slot diagnostic: %s\n",problem.c_str());
    check(f.session.problems().empty(),"a persisted pitch lane prepares as a native Session controller");
    LaunchRequest launch;
    launch.track = 1;
    launch.scene = 100;
    launch.clip = 11;
    launch.incarnation = f.session.launchIncarnation();
    check(f.session.postLaunchGesture(std::array{launch}),"launch the slot through the persisted Session graph");
    f.render();
    const auto events = std::span(f.instrument->heard);
    auto findBend = [&](std::int64_t sample,double value) {
        const auto end = events.begin()+static_cast<std::ptrdiff_t>(f.instrument->count);
        const auto found = std::find_if(events.begin(),end,[&](const Heard& item) {
            return item.clock==sample && item.e.type==EventType::Controller &&
                item.e.channel==15 && item.e.paramId==kCtrlPitchBend && item.e.value==value;
        });
        return found==end ? events.end() : found;
    };
    auto findNote = [&] {
        const auto end = events.begin()+static_cast<std::ptrdiff_t>(f.instrument->count);
        const auto found = std::find_if(events.begin(),end,[](const Heard& item) {
            return item.clock==0 && item.e.type==EventType::NoteOn;
        });
        return found==end ? events.end() : found;
    };
    const auto first = findBend(0,.75);
    const auto note = findNote();
    const auto knot = findBend(200,.25);
    check(first!=events.end() && note!=events.end() && first<note && knot!=events.end(),
          "channel 16 bend reaches the instrument before the note and at the exact 200-frame knot");
    LaunchRequest back;
    back.kind = LaunchRequestKind::BackToArrangement;
    back.track = 1;
    back.incarnation = f.session.launchIncarnation();
    check(f.session.postLaunchGesture(std::array{back}),"release slot ownership with Back to Arrangement");
    f.render();
    const auto reset = findBend(257,.5);
    check(reset!=events.end(),"the channel 16 wheel returns to center at the exact slot handover");
    std::printf("Slot channel 16 bend: onset=%lld, knot=%lld, neutral=%lld samples\n",
          static_cast<long long>(first==events.end()?-1:first->clock),
          static_cast<long long>(knot==events.end()?-1:knot->clock),
          static_cast<long long>(reset==events.end()?-1:reset->clock));
}

} // namespace

int main(int argc,char** argv){
    std::setvbuf(stdout,nullptr,_IONBF,0);const std::string only=argc>1?argv[1]:"all";
    test::Groups groups(argc, argv, checks, only);
    try { if (groups.begin("notes", "variation")) {
        noteVariationHistory();
        velocityDeviationEdits();
        variationPlayback(false);
        variationPlayback(true);
        variationPlayback(false,true);
        variationPlayback(true,true);
        variationPlayback(false,false,true);
        variationPlayback(true,false,true);
        variationPlayback(true,false,true,true);
        variationCopies();
    } }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "tuning")) { liveTuning(); controllerLayouts(); } }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "program")) clipPrograms(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (only == "session-cost") { sessionGrooveAmount(true,false); sessionGrooveAmount(true,true); }
          if (groups.begin("notes", "groove")) { sessionGrooveAmount(); groovePlayback(); grooveHistory(); grooveCommit(); grooveExtract(); grooveRandomCommit(); grooveRandomShortNotes(); grooveRandomLoop(); } }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "meter")) armedMidiMeter();
          if (groups.begin("notes", "effect")) monitoredNoteEffect(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "unavailable")) unavailableClip(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "signed")) signedOrigins(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "take-lanes")) takeLanePlayback(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "expression-capacity")) sessionExpressionCapacity(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "coherence")) coherentSessionExpression(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("notes", "expression")) sessionExpression(); }
    catch(const std::exception& e) {check(false,e.what());}
    try { if (groups.begin("inputs", "live-input")) liveInput(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try {
        if (groups.begin("inputs", "hardware")) {
            hardwareMidiOutput(EventFlow::Consume);
            hardwareMidiOutput(EventFlow::Stop);
        }
    }
    catch (const std::exception& error) { check(false, error.what()); }
    try { if (groups.begin("inputs", "destinations")) { midiTrackDestinations(); liveMidiTrackDestinations(); } }
    catch (const std::exception& error) { check(false, error.what()); }
    try { if (groups.begin("inputs", "hardware-mute")) hardwareMidiMuteAutomation(); }
    catch (const std::exception& error) { check(false, error.what()); }
    try { if (groups.begin("inputs", "hardware-mpe") || only == "hardware") hardwareMpeOutput(); }
    catch (const std::exception& error) { check(false, error.what()); }
    try { if (groups.begin("inputs", "monitor")) midiMonitoring(); }
    catch (const std::exception& e) { check(false,e.what()); }
    try { if (groups.begin("inputs", "play-quantize")) livePlayQuantize(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("inputs", "play-quantize-ramp")) livePlayQuantizeRamp(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("inputs", "note-preview")) noteEditorAudition(); }
    catch (const std::exception& e) { check(false, e.what()); }
    const bool driverCaptureSelected = groups.begin("inputs", "driver-capture");
    try { if (driverCaptureSelected) driverMidiCapture(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (driverCaptureSelected) midiCaptureOutlastsAStalledOwner(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (driverCaptureSelected) midiCaptureKeepsANoteHeldAtTheStart(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (driverCaptureSelected) midiControllerStreamOutlastsAStalledOwner(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("engine", "tempo-ramp")) musicalRamp(); }
    catch (const std::exception& e) { check(false, e.what()); }
    const bool pitchBendSelected = groups.begin("engine", "pitch-bend");
    try { if (pitchBendSelected) sessionPitchBend(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (pitchBendSelected) livePitchBendOwnership(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try {
        if (groups.begin("engine", "split")) twoPointSplits();
        if (groups.begin("engine", "controllers")) sessionControllers();
        if (groups.begin("engine", "active")) activeFlag();
        if (groups.begin("engine", "markers")) sourceMarkers();
        if (groups.begin("engine", "placement")) placement();
        if (groups.begin("engine", "cleanup")) cleanup();
        if (groups.begin("engine", "musical")) musical();
        if (groups.begin("engine", "pending")) pendingRelease();
        if (groups.begin("engine", "concurrent")) concurrentPublication();
        if (groups.begin("engine", "capacity")) capacity();
        if (groups.begin("engine", "overflow")) overflowRelease();
        if (groups.begin("engine", "ns")) {nanosecondEnd();trimSourcePrefix();}
        if (groups.begin("engine", "maximum")) maximumLocate();
        if (groups.begin("engine", "entry")) loopEntry();
        if (groups.begin("engine", "chase-notes")) chaseNotesSwitch();
        if (groups.begin("engine", "chase-controls")) chaseControlsPitchProgramSwitch();
        if (groups.begin("engine", "loop-edit")) loopEditKeepsHeldNotes();
        if (groups.begin("engine", "held")) heldNote();
    } catch(const std::exception& e){check(false,e.what());}
    try { if (groups.begin("session", "knot-clock")) expressionKnotFollowsNoteClock(); }
    catch (const std::exception& e) { check(false,e.what()); }
    try { if (groups.begin("session", "session-slots")) storedSessionSlots(); }
    catch (const std::exception& e) { check(false,e.what()); }
    try { if (groups.begin("session", "session-slot-pitch")) storedSessionMidiPitchBend(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("session", "session-curves")) storedSessionMidiCurves(); }
    catch (const std::exception& e) { check(false, e.what()); }
    try { if (groups.begin("session", "stored")) storedSplitClock(); }
    catch(const std::exception& e) { check(false,e.what()); }
    if (!groups.complete()) return 2;
    check(allocations.load()==0,"MIDI callback allocates nothing");check(audio::callbackFileIo.load()==0,"MIDI callback performs no file I/O");
    std::printf("%s -- %d checks, %d failure(s)\n",failures?"FAIL":"PASS",checks,failures);return failures?1:0;
}
