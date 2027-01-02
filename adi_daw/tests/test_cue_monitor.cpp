// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/cue_settings.hpp"
#include "adi/dsp/stereo_envelope_meter.hpp"
#include "adi/engine/audio_recording.hpp"
#include "adi/engine/midi_input_capture.hpp"
#include "adi/engine/sample_preview.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "temp_directory.hpp"
#include "session_layer_net.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <algorithm>
#include <cstdio>
#include <chrono>
#include <thread>
#include <atomic>
#include <cstdlib>
#include <new>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
namespace {std::atomic<long> allocations{0};std::atomic<bool> countAllocations{false};}
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(countAllocations.load(std::memory_order_relaxed))allocations.fetch_add(1,std::memory_order_relaxed);
}
namespace adi::engine {
struct GraphPdcTestAccess {
    static void retry(Session& owner) { owner.presentationPending_ = true; }
    static void stallApplied(Graph& g) { g.appliedLatencySequence_.fetch_add(1, std::memory_order_acq_rel); }
    static void finishApplied(Graph& g) { g.appliedLatencySequence_.fetch_add(1, std::memory_order_release); }
    static void setAllSlotLatencies(Graph& g, std::int32_t value) {
        for (auto& cell : g.slotLatency_) cell.store(value, std::memory_order_release);
    }
};
}
namespace {
using namespace adi;using namespace adi::engine;
int checks=0,failures=0;
void check(bool good,const char* name){++checks;if(!good){++failures;std::printf("FAIL: %s\n",name);}}
bool near(double a,double b,double tolerance=1e-6){return std::abs(a-b)<tolerance;}
struct Tone final:Node {
    double value; double leftFactor=1., rightFactor=1.; std::int64_t frames=0;
    explicit Tone(double v):value(v){}
    bool processesDouble() const noexcept override{return true;}
    void process(const NodeIo& io) noexcept override {
        for(int c=0;c<io.channels;++c)for(int i=0;i<io.frames;++i)if(io.wide())io.out64[c][io.blockOffset+i]=value*(c?rightFactor:leftFactor);else io.out[c][io.blockOffset+i]=static_cast<float>(value*(c?rightFactor:leftFactor));
        frames+=io.frames;
    }
};
struct Effect final:device::DeviceInstance {
    device::DeviceIdentity identity_;double gain;int delay;std::int64_t& frames;
    std::atomic<std::uint64_t> latency{0}, shape{0};
    bool failPrepare = false;
    std::array<std::array<double,512>,2> history{};int head=0;
    Effect(double g,int d,std::int64_t& f):gain(g),delay(d),frames(f){}
    const device::DeviceIdentity& identity() const noexcept override{return identity_;}
    bool loaded() const noexcept override{return true;}
    bool processesDouble() const noexcept override{return true;}
    void prepare(double, std::int32_t) override { if (failPrepare) throw std::runtime_error("dynamic prepare refused"); }
    std::int32_t latencySamples() const noexcept override{return delay;}
    std::uint64_t latencyEpoch() const noexcept override{return latency.load(std::memory_order_acquire);}
    std::uint64_t shapeEpoch() const noexcept override{return shape.load(std::memory_order_acquire);}
    void process(const NodeIo& io) noexcept override {
        for(int i=0;i<io.frames;++i){for(int c=0;c<io.channels;++c){
            const int at=io.blockOffset+i;const double x=io.wide()?(io.in64?io.in64[c][at]:0):(io.in?static_cast<double>(io.in[c][at]):0);
            auto& ring=history[static_cast<std::size_t>(c)];
            const double y=delay?ring[static_cast<std::size_t>((head+512-delay)%512)]:x;
            ring[static_cast<std::size_t>(head)]=x;
            if(io.wide())io.out64[c][at]=y*gain;else io.out[c][at]=static_cast<float>(y*gain);
        }head=(head+1)%512;}frames+=io.frames;
    }
};
struct Block {
    std::array<std::array<float,512>,4> narrow{};std::array<std::array<double,512>,4> wide{};
    float* outputs[4];double* doubles[4];AudioIo io;
    explicit Block(int frames=512,int channels=4){for(int c=0;c<4;++c){outputs[c]=narrow[static_cast<std::size_t>(c)].data();doubles[c]=wide[static_cast<std::size_t>(c)].data();}io.out=outputs;io.out64=doubles;io.numOut=channels;io.frames=frames;}
};
struct Fixture {
    test::TempDirectory temp{"cue_monitor","project"};std::unique_ptr<Store> store;
    Tone main{0.25},reference{0.5};std::int64_t refFrames=0,masterFrames=0;
    Session session;
    Fixture(){StoreError error{};store=Store::create(temp.path()/"song.adi",error);if(!store)throw std::runtime_error("fixture store");
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Project'),(2,'audio','Reference'),(9,'master','Main');"
            "INSERT INTO mixer_strip(track_id,volume_db) VALUES(1,0),(2,0),(9,-20);"
            "INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0)");}
    bool op(const char* name,Payload payload,bool refresh=true){OpRequest r;r.opType=name;r.payload=std::move(payload);const auto result=OpJournal(*store).commit(r);if(!result.ok){std::printf("op diagnostic %s: %s\n",name,result.error.c_str());return false;}return !refresh || !session.loaded() || session.refresh(*store);}
    void effects(int delay=0){store->db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(1,'vst3','cue.test','Test');"
        "INSERT INTO device_chains(id,track_id) VALUES(2,2),(9,9);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,2,0,1,'Reference FX'),(9,9,0,1,'Main FX')");masterDelay=delay;}
    int masterDelay=0;
    bool load(Precision precision=Precision::Float32,bool performance=true, bool exporting=false){session.setSourcesFor([this](std::int64_t id){return id==1?std::vector<Node*>{&main}:id==2?std::vector<Node*>{&reference}:std::vector<Node*>{};});
        SessionSpec spec;spec.maxFrames=512;spec.precision=precision;spec.performanceState=performance;spec.exporting=exporting;
        return session.load(*store,[this](const DeviceRequest& request,std::string&){return std::make_unique<Effect>(request.device->id==2?2.0:0.1,request.device->id==9?masterDelay:0,request.device->id==2?refFrames:masterFrames);},spec);}
    void process(Block& b){session.process(b.io);}
};
// ADR-0269 d10. Even with saved controls, neither an edit nor its inverse
// may depend on the monitor state. Exercise the registered handlers alone.
void checkTrackHandler(Fixture& f, const char* op, const Payload& payload) {
    auto& db = f.store->db();
    SQLite::Transaction rollback(db);
    const auto* descriptor = OpRegistry::instance().find(op);
    OpContext context{*f.store, db};
    std::string error;
    Payload inverse;
    test::SessionLayerNet net(*f.store);
    net.arm(op);
    const bool ok = descriptor && descriptor->buildInverse(context, payload, inverse, error) &&
                    descriptor->apply(context, payload, error);
    net.disarm();
    check(ok, "track edit and inverse preparation succeed with saved monitoring");
    auto touches = net.touches(op);
    if (std::string_view(op) == "track.delete") {
        touches.erase("delete session_state");
        touches.erase("read session_state key"); // manual Arm cleanup
    }
    check(touches.empty(), "track handlers leave Cue controls outside the undoable edit");
}
void deletedCueAndReferenceTracks() {
    Fixture f;
    const auto tempId = RowIds(f.store->db()).next("tracks");
    check(tempId == 10 && f.op("track.create", {{"id", tempId}, {"kind", "audio"}, {"name", "Temp"}}),
          "create a track at the highest track id");
    check(f.op("mixer.setMainOutput", {{"first", 2}}) &&
              f.op("cue.setOutput", {{"first", 4}}) &&
              f.op("cue.setVolume", {{"db", -6.0}}) &&
              f.op("mixer.setSoloInPlace", {{"on", false}}) &&
              f.op("cue.setMode", {{"on", true}}) &&
              f.op("cue.setTrack", {{"id", 1}, {"on", true}}) &&
              f.op("cue.setTrack", {{"id", tempId}, {"on", true}}) &&
              f.op("cue.setReference", {{"on", true}, {"id", tempId}}),
          "cue and reference the highest track id alongside custom output settings");
    checkTrackHandler(f, "track.delete", {{"id", tempId}});
    check(f.op("track.delete", {{"id", tempId}}), "delete the cued and referenced track");
    const auto afterDelete = readCueSettings(*f.store);
    check(afterDelete.selectedTracks == std::vector<std::int64_t>{1} &&
              !afterDelete.referenceOn && afterDelete.referenceTrack == 0 &&
              afterDelete.firstMainOutputChannel == 2 && afterDelete.firstOutputChannel == 4 &&
              afterDelete.volumeDb == -6.0 && afterDelete.cueMode && !afterDelete.soloInPlace,
          "deleting a track removes its cue and reference ids while keeping surviving monitor settings");
    check(History(*f.store).undo().ok && readCueSettings(*f.store) == afterDelete,
          "Undo restores the track without arming its old Cue or Reference");
    check(f.op("cue.setTrack", {{"id", tempId}, {"on", true}}) &&
              f.op("cue.setVolume", {{"db", -3.0}}) && History(*f.store).redo().ok,
          "Redo still deletes the track after independent Cue changes");
    const auto afterRedo = readCueSettings(*f.store);
    check(afterRedo.selectedTracks == std::vector<std::int64_t>{1} && afterRedo.volumeDb == -3.0,
          "Redo drops just the deleted monitor target and keeps the newer Cue volume");
    const auto reusedId = RowIds(f.store->db()).next("tracks");
    check(reusedId == tempId && f.op("track.create", {{"id", reusedId}, {"kind", "audio"}, {"name", "Fresh"}}),
          "the next created track reuses the deleted highest track id");
    const auto afterRecreate = readCueSettings(*f.store);
    check(afterRecreate.selectedTracks == std::vector<std::int64_t>{1} &&
              !afterRecreate.referenceOn && afterRecreate.referenceTrack == 0,
          "a newly created track that reuses the deleted id is neither auto-cued nor hijacked as reference");

    const auto groupId = RowIds(f.store->db()).next("tracks");
    check(f.op("track.create", {{"id", groupId}, {"kind", "group"}, {"name", "Bus"}}), "create a group");
    const auto childId = RowIds(f.store->db()).next("tracks");
    check(f.op("track.create", {{"id", childId}, {"kind", "audio"}, {"name", "Child"}, {"parent", groupId}}) &&
              f.op("cue.setTrack", {{"id", childId}, {"on", true}}) &&
              f.op("track.delete", {{"id", groupId}}),
          "delete a group containing a cued child track");
    check(readCueSettings(*f.store).selectedTracks == std::vector<std::int64_t>{1},
          "deleting a group removes cued descendant ids from cue.controls");

    f.store->db().exec(R"(INSERT OR REPLACE INTO session_state(key,value) VALUES('cue.controls',
        '{"cue":true,"sip":false,"first":4,"main_first":2,"db":-6,"reference":999,"reference_on":true,"selected":[1,999]}'))");
    const auto sanitized = readCueSettings(*f.store);
    check(sanitized.selectedTracks == std::vector<std::int64_t>{1} &&
              !sanitized.referenceOn && sanitized.referenceTrack == 0 &&
              sanitized.firstMainOutputChannel == 2 && sanitized.firstOutputChannel == 4 &&
              sanitized.volumeDb == -6.0 && sanitized.cueMode && !sanitized.soloInPlace,
          "reading legacy cue.controls with stale ids preserves output, volume and surviving cue state");

    f.store->db().exec(R"(UPDATE session_state SET value=
        '{"cue":true,"sip":false,"output_ref":"ext:mono:2","main_output_ref":"ext:stereo:4","db":-6,"reference":1,"reference_on":true,"selected":[1,2],"extra":123}'
        WHERE key='cue.controls')");
    check(f.op("track.delete", {{"id", 1}}), "delete the selected reference with mono cue output");
    const auto stored = Payload::parse(f.store->db().execAndGet("SELECT value FROM session_state WHERE key='cue.controls'").getString());
    check(stored.at("selected") == Payload::array({2}) && stored.at("reference") == 0 && !stored.at("reference_on").get<bool>() &&
              stored.at("output_ref") == "ext:mono:2" && stored.at("main_output_ref") == "ext:stereo:4" && stored.at("extra") == 123,
          "clean only deleted track references and keep staged destinations and extra fields");
}
void deletedReferenceRole() {
    Fixture roleFix;
    roleFix.store->db().exec("ALTER TABLE tracks ADD COLUMN role TEXT;");
    check(roleFix.op("track.setRole", {{"id", 2}, {"role", "reference"}}) &&
              roleFix.op("cue.setReference", {{"on", true}}) &&
              readCueSettings(*roleFix.store).referenceOn &&
              readCueSettings(*roleFix.store).referenceTrack == 2,
          "role-based reference track activates cleanly");
    checkTrackHandler(roleFix, "track.setRole", {{"id", 2}, {"role", nullptr}});
    check(roleFix.op("track.setRole", {{"id", 2}, {"role", nullptr}}),
          "clear the reference role through track.setRole");
    const auto afterRoleClear = readCueSettings(*roleFix.store);
    check(!afterRoleClear.referenceOn && afterRoleClear.referenceTrack == 0 &&
              roleFix.op("track.setRole", {{"id", 1}, {"role", "reference"}}) &&
              !readCueSettings(*roleFix.store).referenceOn &&
              readCueSettings(*roleFix.store).referenceTrack == 1,
          "clearing tracks.role clears stored reference_on so a later reference track is not silently enabled");
}
void restoredCheckpointReconcilesCueTargets() {
    Fixture f;
    const auto tempId = RowIds(f.store->db()).next("tracks");
    check(tempId == 10 &&
              f.op("track.rename", {{"id", 1}, {"name", "Kept"}}) &&
              History(*f.store).undo().ok &&
              f.op("track.create", {{"id", tempId}, {"kind", "audio"}, {"name", "Temp"}}),
          "fork after Undo to record a kept Redo checkpoint without the new track");
    std::int64_t keptBranch = 0;
    for (const auto& branch : History(*f.store).branches())
        if (branch.keptRedoStateHash) { keptBranch = branch.id; break; }
    check(keptBranch > 0 &&
              f.op("cue.setTrack", {{"id", 1}, {"on", true}}) &&
              f.op("cue.setTrack", {{"id", tempId}, {"on", true}}) &&
              f.op("cue.setReference", {{"on", true}, {"id", tempId}}),
          "cue and reference the forked track before restoring the kept Redo checkpoint");
    const auto restored = History(*f.store).restoreKeptRedo(keptBranch, History::StoredRestore::SessionReloadPrepared);
    check(restored.ok, "restoring the kept Redo checkpoint succeeds");
    const auto afterRestore = readCueSettings(*f.store);
    check(afterRestore.selectedTracks == std::vector<std::int64_t>{1} &&
              !afterRestore.referenceOn && afterRestore.referenceTrack == 0,
          "restoring a checkpoint removes missing track ids from cue.controls");
    const auto reusedId = RowIds(f.store->db()).next("tracks");
    check(reusedId == tempId && f.op("track.create", {{"id", reusedId}, {"kind", "audio"}, {"name", "Fresh"}}),
          "creating a track after checkpoint restore reuses the removed track id");
    const auto afterReuse = readCueSettings(*f.store);
    check(afterReuse.selectedTracks == std::vector<std::int64_t>{1} &&
              !afterReuse.referenceOn && afterReuse.referenceTrack == 0,
          "a new track reusing a pre-checkpoint id is neither auto-cued nor hijacked as reference");

    Fixture roleFix;
    roleFix.store->db().exec("ALTER TABLE tracks ADD COLUMN role TEXT;");
    check(roleFix.op("track.rename", {{"id", 1}, {"name", "Kept"}}) &&
              History(*roleFix.store).undo().ok &&
              roleFix.op("track.setRole", {{"id", 2}, {"role", "reference"}}) &&
              roleFix.op("cue.setReference", {{"on", true}}) &&
              readCueSettings(*roleFix.store).referenceOn &&
              readCueSettings(*roleFix.store).referenceTrack == 2,
          "role-based reference activates on the forked line");
    std::int64_t roleBranch = 0;
    for (const auto& branch : History(*roleFix.store).branches())
        if (branch.keptRedoStateHash) { roleBranch = branch.id; break; }
    check(roleBranch > 0 &&
              History(*roleFix.store).restoreKeptRedo(roleBranch, History::StoredRestore::SessionReloadPrepared).ok,
          "restore the kept Redo checkpoint where no track has role='reference'");
    const auto afterRoleRestore = readCueSettings(*roleFix.store);
    check(!afterRoleRestore.referenceOn && afterRoleRestore.referenceTrack == 0 &&
              roleFix.op("track.setRole", {{"id", 1}, {"role", "reference"}}) &&
              !readCueSettings(*roleFix.store).referenceOn &&
              readCueSettings(*roleFix.store).referenceTrack == 1,
          "restoring a checkpoint without tracks.role='reference' clears reference_on before another track gets the role");
}
void settings() {
    Fixture f;const auto initial=SnapshotBuilder::fromStore(*f.store);
    check(!initial->cue.cueMode && initial->cue.soloInPlace && initial->cue.volumeDb==0,"Cue defaults match saved Solo/SIP and unity cue volume");
    check(f.op("cue.setMode",{{"on",true}}) && f.op("cue.setOutput",{{"first",2}}) && f.op("cue.setVolume",{{"db",-6.0}}),"Cue mode, output and volume commit");
    check(f.op("mixer.setSoloInPlace",{{"on",false}}) && f.op("cue.setReference",{{"on",false},{"id",2}}),"SIP and reference designation commit");
    const auto next=SnapshotBuilder::fromStore(*f.store,*initial);
    check(next->cue.cueMode && !next->cue.soloInPlace && next->cue.firstOutputChannel==2 && next->cue.volumeDb==-6 && next->cue.referenceTrack==2 && !next->cue.referenceOn,"snapshot exposes every cue field");
    check(next->tracks==initial->tracks,"cue settings preserve unchanged track sharing");
    check(!History(*f.store).canUndo(),"cue session commands never become undo steps");
    const auto saved=readCueSettings(*f.store);OpRequest bad;bad.opType="cue.setOutput";bad.payload={{"first",3}};
    check(!OpJournal(*f.store).commit(bad).ok && readCueSettings(*f.store)==saved,"unrepresentable stereo pair is refused atomically");
    bad.payload={{"first",std::int64_t{4294967296LL}}};check(!OpJournal(*f.store).commit(bad).ok,"large output index cannot truncate to a valid pair");
    bad.opType="cue.setVolume";bad.payload={{"db",99.0}};check(!OpJournal(*f.store).commit(bad).ok,"cue volume outside the fader range is refused");
    bad.opType="cue.setReference";bad.payload={{"on",true},{"id",9}};check(!OpJournal(*f.store).commit(bad).ok,"Main cannot be its own exclusive reference");
    bad.payload={{"on",true},{"id",123}};check(!OpJournal(*f.store).commit(bad).ok,"missing reference target is refused");
    check(f.store->close(),"Cue fixture closes");const auto path=f.store->path();f.store.reset();StoreError error{};f.store=Store::open(path,error,true);
    check(f.store && readCueSettings(*f.store)==saved,"Cue choices survive read-only reopen");
}
void referenceSwap(Precision precision) {
    Fixture f;f.effects();f.store->db().exec("UPDATE tracks SET muted=1 WHERE id=2");f.op("cue.setOutput",{{"first",2}});f.op("cue.setReference",{{"on",false},{"id",2}});
    check(f.load(precision),"reference fixture loads");Block b;f.process(b);
    check(near(b.wide[0][511],0.0025) && b.wide[2][511]==0,"designated reference stays outside Main while off");
    const auto before=f.refFrames;
    check(f.op("cue.setReference",{{"on",true}}),"reference on publishes");f.process(b);
    check(f.refFrames==before+512 && f.masterFrames==f.refFrames,"device DSP runs once per callback with monitoring enabled");
    const double project=0.0025,ref=1;
    check(near(b.wide[0][0],project*(239.0/240)+ref/240),"reference starts with the five-ms complementary swap");
    check(near(b.wide[0][239],ref) && near(b.wide[0][511],ref),"reference fully bypasses Main's FX and fader after five ms");
    check(near(b.wide[2][239],ref) && b.wide[2]==b.wide[3],"exclusive reference reaches the selected Cue Out pair too");
    check(std::equal(b.wide[0].begin(),b.wide[0].end(),b.narrow[0].begin(),[](double x,float y){return near(x,y,2e-7);}),"both output widths carry the same reference swap");
    check(f.op("cue.setVolume",{{"db",-6.020599913279624}}),"Cue Volume updates");f.process(b);
    check(near(b.wide[0][511],0.5) && near(b.wide[2][511],0.5),"Cue Volume scales reference on monitor and Cue Out");
    check(f.op("mixer.setVolume",{{"id",9},{"db",-60.0}}),"Main fader changes behind reference");f.process(b);
    check(near(b.wide[0][511],0.5),"Main fader never changes active reference level");
    check(f.op("cue.setReference",{{"on",false}}),"reference off publishes");f.process(b);
    check(b.wide[0][0]>0.49 && near(b.wide[0][239],0.000025),"five-ms release keeps reference audio until Main returns");
    check(b.wide[2][511]==0 && near(b.wide[0][511],0.000025),"reference off restores the project and clears headphones");
    check(f.session.refresh(*f.store),"unchanged cue rebuild succeeds");f.process(b);
    check(near(b.wide[0][511],0.000025),"unchanged rebuild does not retrigger a reference swap");
    check(f.op("cue.setOutput",{{"first",0}}) && f.op("cue.setReference",{{"on",true}}),"reference can share the monitor stereo pair");f.process(b);
    check(near(b.wide[0][511],0.5) && b.wide[2][511]==0,"shared monitor/Cue Out receives reference once at the right level");
}
void trackExternalOutput(Precision precision, bool mono) {
    {
        Fixture slow;
        std::ifstream schema(ADI_TRACK_ROUTING_SCHEMA);
        slow.store->db().exec(std::string{std::istreambuf_iterator<char>(schema), {}});
        slow.effects(100);
        slow.store->db().exec("UPDATE device_chains SET track_id=1 WHERE id=9;"
                              "INSERT INTO track_outputs VALUES(1,'ext_out','ext:stereo:1')");
        check(slow.load(precision), "SC-628: load a delayed external track sharing Main's pair");
        Block shared;
        slow.process(shared);
        check(near(shared.wide[0][99],0) && near(shared.wide[0][100],.125),
              "SC-628: Main waits for the slower external path and both sum on a shared output");
    }
    Fixture f;
    std::ifstream ddl(ADI_TRACK_ROUTING_SCHEMA);
    f.store->db().exec(std::string{std::istreambuf_iterator<char>(ddl), {}});
    f.main.rightFactor = .5;
    f.effects(100);
    const auto choose = [&](const char* ref) {
        return f.op("routing.setTrackAudioOutputMode", {{"id",1},{"mode","ext_out"},{"ref",ref}});
    };
    // Exercise a saved mono route independently of the op that creates it.
    if (mono) f.store->db().exec("INSERT INTO track_outputs VALUES(1,'ext_out','ext:mono:3')");
    const double left = mono ? .1875 : .25;
    const double right = mono ? 0. : .125;
    check((mono || choose("ext:stereo:3")) && f.load(precision), "SC-628: load Ext. Out and a delayed Main");
    Block b;
    f.process(b);
    check(near(b.wide[0][99],0) && near(b.wide[0][100],.01) && near(b.wide[2][99],0) &&
          near(b.wide[2][100],left) && near(b.wide[3][100],right) &&
          near(b.narrow[2][100],left) && near(b.narrow[3][100],right),
          "SC-615: Ext. Out sends stereo or half the sum to channel 3 alone, aligned with Main");
    b.io.outputChannels.enabled = 0b11011;
    f.process(b);
    check(near(b.wide[0][511],.01) && b.wide[2][511]==0 && b.wide[3][511]==0 && f.session.problems().empty(),
          "SC-628: a missing channel is silent without reassignment or a playback problem");
    check(choose(mono ? "ext:mono:4" : "ext:stereo:4"), "SC-628: change channel without changing mode");
    f.process(b);
    check(near(b.wide[2][511],left) && near(b.wide[3][511],right),
          "SC-628: physical 4/5 packs to the third and fourth callback buffers");
    if (mono) b.io.outputChannels.monoOutputs = 1;
    else b.io.outputChannels.trackStereoPairs = 1;
    f.process(b);
    check(b.wide[2][511]==0 && b.wide[3][511]==0, "SC-628: the other output format cannot reactivate a disabled destination");
    if (mono) b.io.outputChannels.monoOutputs |= 1u << 3;
    else b.io.outputChannels.trackStereoPairs |= 1u << 3;
    f.process(b);
    check(near(b.wide[2][511],left), "SC-628: restoring the channel restores the saved output");
    check(f.op("track.setSolo",{{"id",2},{"soloed",true}}), "solo the other track");
    f.process(b);
    check(b.wide[2][511]==0 && near(b.wide[0][511],.01), "SC-628: solo gates the external output");
    check(f.op("track.setSolo",{{"id",2},{"soloed",false}}) && f.op("track.setSolo",{{"id",1},{"soloed",true}}),
          "solo the external track");
    f.process(b);
    check(near(b.wide[2][511],left) && near(b.wide[0][511],0), "SC-628: soloed Ext. Out stays out of Main");
    check(f.op("track.setMute",{{"id",1},{"muted",true}}), "mute the external track");
    f.process(b);
    check(near(b.wide[2][511],0), "SC-628: mute silences Ext. Out");
    check(f.op("cue.setMode",{{"on",true}}) && f.op("cue.setTrack",{{"id",1},{"on",true}}),
          "SC-628: cue the muted track");
    f.process(b);
    check(near(b.wide[0][511],.26) && near(b.wide[2][511],0), "SC-628: PFL hears the muted track independently");
    check(f.op("track.setMute",{{"id",1},{"muted",false}}), "unmute the external track");
    f.process(b);
    allocations.store(0);
    countAllocations.store(true);
    for (int i=0;i<10;++i) f.process(b);
    countAllocations.store(false);
    check(allocations.load()==0 && near(b.wide[2][511],left), "SC-628: restored output allocates nothing on the callback");
    if (mono) {
        check(choose("ext:mono:64"), "SC-615: the final hardware output is addressable");
        b.io.outputChannels.enabled = (std::uint64_t{1} << 63) | 3u;
        b.io.outputChannels.monoOutputs = b.io.outputChannels.enabled;
        f.process(b);
        check(near(b.wide[2][511],left) && b.wide[3][511] == 0., "SC-615: mono 64 packs to the last open buffer");
        check(choose("ext:mono:1"), "SC-615: share Main's first output");
        f.process(b);
        check(near(b.wide[0][511], .26 + left) && near(b.wide[1][511], .135),
              "SC-615: mono adds to Main and Cue without overwriting either side");
    }
    check(choose(mono ? "ext:mono:999999999999999999999999" : "ext:stereo:999999999999999999999999"), "SC-628: store an out-of-range physical pair");
    f.process(b);
    check(near(b.wide[2][511],0) && near(b.wide[0][511],.26), "SC-628: a large channel number cannot wrap");
}

void soloAndCue() {
    Fixture f;f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(3,'return','Return');INSERT INTO mixer_strip(track_id) VALUES(3);"
        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) VALUES(10,'track',1,'track',3,'send',0)");
    f.op("track.setSolo",{{"id",1},{"soloed",true}});check(f.load(),"solo/send fixture loads");Block b;f.process(b);
    check(near(b.wide[0][511],0.05),"Solo in Place keeps the soloed source's return audible");
    check(f.op("mixer.setSoloInPlace",{{"on",false}}),"Solo in Place off publishes");f.process(b);
    check(near(b.wide[0][511],0.025),"Solo in Place off closes that return");
    check(f.op("cue.setOutput",{{"first",2}}) && f.op("cue.setMode",{{"on",true}}) && f.op("cue.setTrack",{{"id",1},{"on",true}}),"switch from Solo to Cue publishes");f.process(b);
    check(near(b.wide[0][511],0.1) && near(b.wide[2][511],0.25),"Cue selection leaves Main's mix open and hears PFL on headphones");
    f.session.setMainAudition(MainAudition::Side);
    f.process(b);
    check(b.wide[0][511] == 0. && b.wide[1][511] == 0. &&
              near(b.wide[2][511], .25) && near(b.wide[3][511], .25),
          "Main Side affects its speaker pair while an audible separate stereo Cue pair is unchanged");
    f.session.setMainAudition(MainAudition::FilterFlat);
    f.process(b);
    check(near(b.wide[0][511], .045) && near(b.wide[1][511], .045) &&
              near(b.wide[2][511], .25) && near(b.wide[3][511], .25),
          "Main Filter Listen leaves the separately routed Cue pair unchanged");
    f.session.setMainAudition(MainAudition::Stereo);
    check(f.op("track.setMute",{{"id",1},{"muted",true}}) && f.op("mixer.setVolume",{{"id",1},{"db",-60.0}}),"mute/fader change on a cued track");f.process(b);
    check(near(b.wide[0][511],0.05) && near(b.wide[2][511],0.25),"PFL cue remains audible despite track mute and fader");
    check(f.op("cue.setTrack",{{"id",1},{"on",false}}),"Cue button releases");f.process(b);
    check(b.wide[2][0]>0.24 && b.wide[2][239]==0 && b.wide[2][511]==0,"released cue ramps over five ms and clears the destination");
}
void compensatedAndClick() {
    Fixture f;f.effects(100);f.op("cue.setOutput",{{"first",2}});f.op("cue.setMode",{{"on",true}});f.op("cue.setTrack",{{"id",1},{"on",true}});
    check(f.load(),"compensated cue fixture loads");Block b;f.process(b);
    check(std::all_of(b.wide[2].begin(),b.wide[2].begin()+100,[](double v){return v==0;}) && b.wide[2][100]>0 && near(b.wide[2][511],0.25),"Cue PFL is aligned to Main's compensated output clock");
    check(f.session.refresh(*f.store),"cue graph rebuild during playback");f.process(b);
    check(std::all_of(b.wide[2].begin(),b.wide[2].end(),[](double v){return near(v,0.25);}),"cue delay history survives the graph swap");
    Fixture click;click.main.value=click.reference.value=0;click.op("cue.setOutput",{{"first",2}});click.op("transport.setMetronome",{{"on",true}});
    check(click.load(),"Cue metronome fixture loads");click.session.transport().play();click.process(b);
    check(std::all_of(b.wide[0].begin(),b.wide[0].end(),[](double v){return v==0;}) && std::any_of(b.wide[2].begin(),b.wide[2].end(),[](double v){return std::abs(v)>0.01;}),"metronome follows Cue Out and leaves Main untouched");
}
void metronomeLevel() {
    Fixture f;
    f.main.value = f.reference.value = 0.;
    f.store->db().exec("INSERT INTO session_state(key,value) VALUES('transport.metronomeOptions',"
                      "'{\"recordingOnly\":false,\"eighthNotes\":true,\"sound\":0}')");
    const auto legacy = readTransportSettings(*f.store).metronomeOptions;
    check(legacy.rhythm == MetronomeRhythm::Eighth && legacy.levelDb == 0., "a legacy metronome row retains its options and defaults to 0 dB");
    check(f.op("cue.setOutput", {{"first", 2}}) && f.op("transport.setMetronome", {{"on", true}}) &&
              f.load(Precision::Float64), "load a rolling click on a separate Cue pair");
    Block block;
    const auto restart = [&] {
        f.session.transport().play(false);
        f.process(block);
        f.session.transport().locate(0);
        f.session.transport().play();
        f.process(block);
        return block.wide[2];
    };
    const auto saveLevel = [&](double levelDb) {
        return f.op("transport.setMetronomeOptions", {{"levelDb", levelDb}});
    };
    const auto peak = [](std::span<const double> audio) {
        double maximum = 0.;
        for (const auto value : audio)
            maximum = std::max(maximum, std::abs(value));
        return maximum;
    };

    const auto nominal = restart();
    check(peak(nominal) > .75 && peak(nominal) < .8, "the nominal rolling click uses the raised 0.8 envelope");
    check(saveLevel(kMetronomeMinLevelDb), "the level accepts its floor");
    const auto floor = restart();
    check(peak(floor) < 1e-12, "the floor is silence, -inf (ADR-0278 d12), not a click 70 dB down");
    check(saveLevel(kMetronomeMaxLevelDb), "the level accepts its +12 dB maximum");
    const auto loud = restart();
    f.process(block);
    const auto loudTail = block.wide[2];
    check(peak(loud) > .98 && peak(loud) < 1., "the boosted rolling click approaches full scale without hard clipping");
    check(peak(std::span{loud}.last(32)) > 5. * peak(std::span{nominal}.last(32)),
          "at maximum level the click decays more slowly as well as starting louder");

    restart();
    check(saveLevel(-12.25), "a fractional level can change between callbacks inside a click");
    f.process(block);
    check(block.wide[2] == loudTail, "level and decay are latched for the click already in flight");
    f.session.transport().locate(96000);
    f.process(block);
    const auto next = block.wide[2];
    const double attenuation = std::pow(10., -12.25 / 20.);
    check(std::equal(next.begin(), next.end(), nominal.begin(), [&](double actual, double before) {
              return near(actual, before * attenuation, 1e-10);
          }), "the next beat uses the new click-only level");

    const auto saved = readTransportSettings(*f.store).metronomeOptions;
    check(saved.levelDb == -12.25 && saved.rhythm == MetronomeRhythm::Eighth && !saved.recordingOnly &&
              saved.sound == MetronomeSound::Classic && readCueSettings(*f.store).volumeDb == 0.,
          "saving the click level preserves the other metronome options and Cue Volume");
    const auto head = OpJournal(*f.store).headSeq();
    for (const auto invalidLevel : {-70.01, 12.01, std::numeric_limits<double>::infinity(),
                                    std::numeric_limits<double>::quiet_NaN()}) {
        OpRequest invalid;
        invalid.opType = "transport.setMetronomeOptions";
        invalid.payload = {{"levelDb", invalidLevel}, {"recordingOnly", true}};
        check(!OpJournal(*f.store).commit(invalid).ok && OpJournal(*f.store).headSeq() == head &&
                  readTransportSettings(*f.store).metronomeOptions == saved,
              "an invalid level leaves the saved options and journal intact");
    }
}
void samplePreview() {
    SamplePreview preview;
    Fixture f;
    f.main.value = f.reference.value = 0;
    f.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
    f.session.setSamplePreview(&preview);
    check(f.op("cue.setOutput", {{"first", 6}}) && f.op("cue.setVolume", {{"db", -6.020599913279624}}) &&
              f.op("transport.setMetronomeOptions", {{"levelDb", 12.0}}) && f.load(),
          "sample preview uses the song's Cue Out and Cue Volume");
    const auto source = f.temp.path() / "audition.wav";
    std::array<float, 8192> pcm;
    for (std::size_t i = 0; i < pcm.size(); i += 2) {
        pcm[i] = .5f;
        pcm[i + 1] = -.25f;
    }
    audio::WavWriter writer(source, 48000, 2, audio::WavFormat::Float32);
    writer.write(pcm.data(), static_cast<std::uint32_t>(pcm.size() / 2));
    writer.close();

    Block block;
    std::array<float, 512> input;
    input.fill(.125f);
    const float* inputs[]{input.data()};
    block.io.in = inputs;
    block.io.numIn = 1;
    block.io.outputChannels.enabled = 0x3c; // physical 3/4 and 5/6
    auto process = [&] {
        f.process(block);
        block.io.streamTimeSamples += block.io.frames;
    };
    process();
    std::string why;
    AudioRecordingSpec take;
    take.workFolder = f.temp.path();
    take.sampleRate = 48000;
    take.targets = {{1, {0}}};
    check(f.session.startRecording(take, why), "start a concurrent audio take");
    f.session.transport().play();
    preview.play(source);
    process();
    check(preview.status().position == 0. && block.wide[2].back() == 0. && block.wide[3].back() == 0.,
          "SC-431: a song's preview stays silent while its physical Cue Out is missing");
    block.io.outputChannels.enabled = 0xcc; // physical 3/4 and 7/8
    using namespace std::chrono_literals;
    const auto waitUntil = [](auto ready) {
        const auto end = std::chrono::steady_clock::now() + 5s;
        do {
            if (ready())
                return true;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < end);
        return false;
    };
    const auto heard = waitUntil([&] {
        process();
        return near(block.wide[2].back(), .25) && near(block.wide[3].back(), -.125);
    });
    check(heard && block.wide[0].back() == 0 && block.wide[1].back() == 0,
          "SC-431: sample preview plays at half gain on physical Cue 7/8 and leaves Main silent");
    f.session.recording().stop();
    process();
    std::optional<AudioRecordingResult> result;
    check(waitUntil([&] {
        result = f.session.recording().poll();
        return result.has_value();
    }) && result->hasAttachableAudio() && result->tracks.size() == 1,
          "finish and inspect the concurrent take");
    if (result && result->hasAttachableAudio() && result->tracks.size() == 1) {
        audio::WavReader reader(result->tracks.front().file);
        std::vector<float> recorded(static_cast<std::size_t>(reader.frames()));
        check(reader.frames() > 0 && reader.read(recorded.data(), static_cast<std::uint32_t>(recorded.size())) == recorded.size() &&
                  std::all_of(recorded.begin(), recorded.end(), [](float sample) { return sample == .125f; }),
              "the take contains the input samples only while audition is audible");
    }
}
void sparseCueOutput() {
    const auto render = [](int first, std::uint64_t enabled) {
        Fixture fixture;
        fixture.main.value = fixture.reference.value = 0.;
        check(fixture.op("cue.setOutput", {{"first", first}}) &&
                  fixture.op("transport.setMetronome", {{"on", true}}) && fixture.load(),
              "SC-431: load the metronome with a physical Cue Out");
        Block block(512, std::popcount(enabled));
        block.io.outputChannels.enabled = enabled;
        fixture.session.transport().play();
        fixture.process(block);
        std::array<bool, 4> audible{};
        for (std::size_t channel = 0; channel < audible.size(); ++channel)
            audible[channel] = std::ranges::any_of(block.wide[channel], [](double value) { return std::abs(value) > 0.01; });
        return audible;
    };
    constexpr std::uint64_t physical1and2and7and8 = 0xc3;
    constexpr std::uint64_t physical1and2and3and7 = 0x47;
    check(render(2, physical1and2and7and8) == std::array{false, false, false, false},
          "SC-431: a missing Cue Out cannot leak the metronome into the next enabled pair");
    check(render(2, physical1and2and3and7) == std::array{false, false, false, false},
          "SC-431: one connected half of a missing stereo pair stays silent");
    check(render(6, physical1and2and7and8) == std::array{false, false, true, true},
          "SC-431: Cue Out 7/8 reaches its packed buffer positions past holes");
    check(render(6, 0xc1) == std::array{false, true, true, false},
          "SC-431: a single earlier output shifts the packed pair by one channel");
}
void metronomeOptions() {
    Fixture f;
    f.main.value = f.reference.value = 0;
    f.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1;"
                       "INSERT INTO tracks(id,kind,name,record_armed) VALUES(3,'midi','MIDI capture',1);"
                       "INSERT INTO mixer_strip(track_id) VALUES(3)");
    constexpr auto shortBar = 4 * textproj::kPPQ;
    constexpr auto regularBar = shortBar + 3 * textproj::kWhole / 16;
    f.store->db().exec("INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES (" +
                       std::to_string(shortBar) + ",3,16),(" + std::to_string(regularBar) + ",4,4)");
    check(f.op("cue.setOutput", {{"first", 2}}) && f.op("transport.setMetronome", {{"on", true}}) &&
              f.op("transport.setCountIn", {{"bars", 1}}) && f.load(),
          "SC-256: load the metronome and capture fixture with a 3/16 bar");
    Block b(128);
    const auto hasClick = [&] {
        return std::any_of(b.wide[2].begin(), b.wide[2].begin() + b.io.frames,
                           [](double value) { return std::abs(value) > 0.01; });
    };
    const auto at = [&](std::int64_t sample) {
        f.session.transport().locate(sample);
        f.session.transport().play();
        f.process(b);
        b.io.streamTimeSamples += b.io.frames;
    };
    at(12000);
    check(!hasClick(), "Auto in 4/4 leaves the first eighth-note offbeat quiet");
    check(f.op("transport.setMetronomeOptions", {{"eighthNotes", true}}), "save eighth-note clicks");
    at(12000);
    check(hasClick(), "the eighth-note option adds a click on the offbeat");
    const auto attackAt = [&](std::int64_t sample) {
        constexpr int lead = 8;
        f.session.transport().play(false);
        f.process(b);
        b.io.streamTimeSamples += b.io.frames;
        at(sample - lead);
        return std::all_of(b.wide[2].begin(), b.wide[2].begin() + lead + 1,
                           [](double value) { return value == 0.0; }) &&
               std::abs(b.wide[2][lead + 1]) > 0.01;
    };
    check(attackAt(96000 + 6000), "an eighth note does not divide a 3/16 bar, so Auto clicks on the second sixteenth");
    check(attackAt(114000 + 12000) && readTransportSettings(*f.store).metronomeOptions.rhythm == MetronomeRhythm::Eighth,
          "the saved eighth-note rhythm resumes on the first offbeat of the next 4/4 bar");
    at(0);
    const auto classic = b.wide[2];
    check(f.op("transport.setMetronomeOptions", {{"sound", 1}}), "select Wood");
    at(0);
    const auto wood = b.wide[2];
    check(f.op("transport.setMetronomeOptions", {{"sound", 2}}), "select Click");
    at(0);
    check(hasClick() && classic != wood && classic != b.wide[2] && wood != b.wide[2],
          "the three synthesized sounds render distinct PCM");
    check(f.op("transport.setMetronomeOptions", {{"recordingOnly", true}}), "select recording-only playback");
    const auto saved = readTransportSettings(*f.store).metronomeOptions;
    check(saved.recordingOnly && saved.rhythm == MetronomeRhythm::Eighth && saved.sound == MetronomeSound::Click && !History(*f.store).canUndo(),
          "each option persists independently and stays outside undo");
    OpRequest invalid;
    invalid.opType = "transport.setMetronomeOptions";
    invalid.payload = {{"sound", 9}};
    check(!OpJournal(*f.store).commit(invalid).ok && readTransportSettings(*f.store).metronomeOptions == saved,
          "unsupported sounds are refused without changing options");
    at(0);
    check(!hasClick(), "recording-only mode is silent during ordinary playback");

    std::string why;
    AudioRecordingSpec take;
    take.workFolder = f.temp.path();
    take.sampleRate = 48000;
    take.targets = {{1, {0}}};
    const std::array<float, 128> input{};
    const float* channels[]{input.data()};
    b.io.in = channels;
    b.io.numIn = 1;
    check(f.op("transport.setLoop", {{"on", false}, {"start", textproj::kPPQ / 2}, {"end", textproj::kPPQ}}) &&
              f.op("transport.setPunch", {{"in", true}, {"out", false}}),
          "set Punch-In at the first eighth-note offbeat");
    const auto punchSettings = readTransportSettings(*f.store);
    check(punchSettings.punchIn && !punchSettings.loopEnabled && punchSettings.metronomeOptions == saved,
          "loop, punch and metronome settings read back together");
    check(f.session.startRecording(take, why), "start real audio capture");
    at(0);
    check(!hasClick(), "the rolling click stays quiet through the armed punch lead-in");
    at(12000 - b.io.frames / 2);
    check(std::all_of(b.wide[2].begin(), b.wide[2].begin() + b.io.frames / 2,
                      [](double value) { return value == 0.0; }) && hasClick(),
          "a callback spanning Punch-In sounds the eighth-note click only on its captured half");
    f.session.recording().stop(true);
    at(12000);
    check(!hasClick(), "the recording-only click stops when audio capture ends");
    check(f.op("transport.setPunch", {{"in", false}, {"out", false}}), "clear punch before MIDI capture");

    const std::array<std::int64_t, 1> midiTracks{3};
    check(f.session.startMidiInputCapture(midiTracks, why), "start real MIDI capture");
    at(0);
    check(hasClick(), "the rolling click sounds during MIDI-only capture");
    f.session.midiInputCapture().stop();
    at(0);
    check(!hasClick(), "the recording-only click stops when MIDI capture ends");
    f.session.transport().play(false);
    {
        auto block = f.session.beginRender();
        check(block.startPlayback(0, true), "start the meter-based Count-In");
    }
    f.process(b);
    check(hasClick() && f.session.transport().countInRemaining() > 0,
          "Count-In still sounds with the recording-only gate closed");
    for (int elapsed = b.io.frames; elapsed <= 12000; elapsed += b.io.frames)
        f.process(b);
    check(!hasClick(), "eighth-note playback keeps the Count-In on signature beats");
}
void automationOnlyRecordingClick() {
    Fixture f;
    f.main.value = f.reference.value = 0;
    check(f.op("cue.setOutput", {{"first", 2}}) && f.op("transport.setMetronome", {{"on", true}}) &&
              f.op("transport.setMetronomeOptions", {{"recordingOnly", true}}) && f.load(),
          "load a recording-only click with no armed audio or MIDI tracks");
    Block block(64);
    const auto hasClick = [&](bool playing) {
        f.session.transport().locate(0);
        f.session.transport().play(playing);
        auto render = f.session.beginRender();
        check(render.process(block.io, false), "render without audio or MIDI capture");
        block.io.streamTimeSamples += block.io.frames;
        return std::any_of(block.wide[2].begin(), block.wide[2].begin() + block.io.frames,
                           [](double sample) { return std::abs(sample) > .01; });
    };
    f.session.setAutomationWriteState(true, true);
    f.session.setRecordingForDevices(true);
    check(!hasClick(false), "a recording request waits for playback before sounding the click");
    check(hasClick(true), "a rolling automation-only recording sounds the recording-only click");
    f.session.setRecordingForDevices(false);
    f.session.setAutomationWriteState(true, false);
    check(!hasClick(true), "the recording-only click stops when automation recording ends");
}
void compensatedPunchClick() {
    constexpr int latency = 100, punchFrames = 24, callbackFrames = 64;
    constexpr auto punchInTick = textproj::kPPQ / 2;
    constexpr auto punchOutTick = punchInTick + textproj::kPPQ / 1000; // rounds to 24 frames at 48 kHz
    constexpr auto punchInSample = 12000;
    Fixture f;
    f.main.value = f.reference.value = 0;
    f.effects(latency);
    f.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
    check(f.op("cue.setOutput", {{"first", 2}}) &&
          f.op("transport.setMetronome", {{"on", true}}) &&
          f.op("transport.setMetronomeOptions", {{"eighthNotes", true}, {"recordingOnly", true}}) &&
          f.op("transport.setLoop", {{"on", false}, {"start", punchInTick}, {"end", punchOutTick}}) &&
          f.op("transport.setPunch", {{"in", true}, {"out", true}}) && f.load(),
          "load a recording-only click for a punch shorter than graph latency");

    AudioRecordingSpec take;
    take.workFolder = f.temp.path();
    take.sampleRate = 48000;
    take.targets = {{1, {0}}};
    std::string why;
    check(f.session.startRecording(take, why), "arm a real capture for the compensated punch");
    const std::array<float, callbackFrames> input{};
    const float* channels[]{input.data()};
    Block b(callbackFrames);
    b.io.in = channels;
    b.io.numIn = 1;
    const auto step = [&] {
        f.process(b);
        b.io.streamTimeSamples += b.io.frames;
    };
    const auto silent = [&](int first, int end) {
        return std::all_of(b.wide[2].begin() + first, b.wide[2].begin() + end,
                           [](double sample) { return sample == 0.0; });
    };
    f.session.transport().locate(punchInSample - callbackFrames);
    f.session.transport().play();
    step();
    check(silent(0, callbackFrames), "the compensated punch lead-in is silent");
    step(); // Both capture edges pass in this callback, while the heard clock is still behind Punch-In.
    check(silent(0, callbackFrames), "the armed take stays quiet until the punch is heard");
    step();
    constexpr int heardIn = latency - callbackFrames, heardOut = heardIn + punchFrames;
    check(silent(0, heardIn + 1) && std::abs(b.wide[2][heardIn + 1]) > 0.01 &&
          std::abs(b.wide[2][heardOut - 1]) > 0.01 && silent(heardOut, callbackFrames),
          "the delayed click begins at heard Punch-In and closes at heard Punch-Out");
    step();
    check(silent(0, callbackFrames), "the click remains quiet after heard Punch-Out");
}
void locateOutsideMidiPunchSilencesClick() {
    constexpr int frames = 64;
    constexpr auto punchInTick = textproj::kPPQ / 2;
    constexpr int punchInSample = 12000;
    Fixture f;
    f.main.value = f.reference.value = 0;
    f.store->db().exec("INSERT INTO tracks(id,kind,name,record_armed) VALUES(3,'midi','MIDI capture',1);"
                       "INSERT INTO mixer_strip(track_id) VALUES(3)");
    check(f.op("cue.setOutput", {{"first", 2}}) &&
          f.op("transport.setMetronome", {{"on", true}}) &&
          f.op("transport.setMetronomeOptions", {{"eighthNotes", true}, {"recordingOnly", true}}) &&
          f.op("transport.setLoop", {{"on", false}, {"start", punchInTick}, {"end", 2 * punchInTick}}) &&
          f.op("transport.setPunch", {{"in", true}, {"out", true}}) && f.load(),
          "load a recording-only click for a MIDI punch");
    const std::array<std::int64_t, 1> tracks{3};
    std::string why;
    check(f.session.startMidiInputCapture(tracks, why), "arm MIDI capture");
    Block b(frames);
    f.session.transport().locate(punchInSample);
    f.session.transport().play();
    f.process(b);
    check(f.session.midiInputCapture().state() == MidiCaptureState::Recording &&
              b.wide[2][0] == 0.0 && std::abs(b.wide[2][1]) > 0.01,
          "MIDI capture hears the click attack at Punch-In");
    b.io.streamTimeSamples += frames;
    f.session.transport().locate(0);
    f.process(b);
    check(std::all_of(b.wide[2].begin(), b.wide[2].begin() + frames,
                      [](double sample) { return sample == 0.0; }),
          "locating an active MIDI take before Punch-In excludes every frame of the new lead-in");
}
void formatChangeClearsPendingRecordingClick() {
    constexpr int latency = 100, frames = 64;
    Fixture f;
    f.main.value = f.reference.value = 0;
    f.effects(latency);
    f.store->db().exec("INSERT INTO tracks(id,kind,name,record_armed) VALUES(3,'midi','MIDI capture',1);"
                       "INSERT INTO mixer_strip(track_id) VALUES(3)");
    check(f.op("cue.setOutput", {{"first", 2}}) &&
          f.op("transport.setMetronome", {{"on", true}}) &&
          f.op("transport.setMetronomeOptions", {{"recordingOnly", true}}) && f.load(),
          "load a delayed recording-only click");
    const std::array<std::int64_t, 1> tracks{3};
    std::string why;
    check(f.session.startMidiInputCapture(tracks, why), "arm MIDI recording ahead of the format change");
    Block b(frames);
    f.session.transport().play();
    f.process(b);
    const auto silent = [&] {
        return std::all_of(b.wide[2].begin(), b.wide[2].begin() + frames,
                           [](double sample) { return sample == 0.0; });
    };
    check(f.session.midiInputCapture().state() == MidiCaptureState::Recording && silent(),
          "the first beat is queued behind the delay while MIDI is captured");
    b.io.streamTimeSamples += frames;
    f.session.prepare(44100, 256);
    f.process(b);
    check(f.session.transport().playing() && f.session.midiInputCapture().state() != MidiCaptureState::Recording &&
              silent(),
          "a live format change leaves playback running and discards the old recording click");
}
void offline() {
    Fixture f;f.effects();f.store->db().exec("UPDATE tracks SET muted=1 WHERE id=2");f.op("cue.setOutput",{{"first",2}});f.op("cue.setMode",{{"on",true}});f.op("cue.setTrack",{{"id",1},{"on",true}});
    f.op("cue.setReference",{{"on",true},{"id",2}});
    check(f.load(Precision::Float64,false),"offline session loads saved Cue/reference choices");
    f.session.setMainAudition(MainAudition::Side);
    Block b;f.process(b);
    check(near(b.wide[0][511],0.0025) && b.wide[2][511]==0,"offline rendering excludes reference and ignores Cue audition/mode solo gates");
}
void offlineCueModeIgnoresHiddenSolo() {
    Fixture f;
    f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(10,'group','Bus');"
                       "INSERT INTO mixer_strip(track_id,volume_db) VALUES(10,0);"
                       "UPDATE tracks SET parent_id=10 WHERE id IN (1,2)");
    check(f.op("track.setSolo",{{"id",1},{"soloed",true}}),
          "solo track 1 before switching to Cue Switches");
    check(f.op("cue.setOutput",{{"first",2}}) && f.op("cue.setMode",{{"on",true}}) &&
              f.op("cue.setTrack",{{"id",1},{"on",true}}),
          "switch to Cue Switches while leaving hidden solo flag in project");
    check(f.store->db().execAndGet("SELECT soloed FROM tracks WHERE id=1").getInt()==1,
          "hidden track solo bit stays stored behind Cue Switches");
    check(f.load(Precision::Float64,true,false),"live Cue session loads");
    Block liveBlock;f.process(liveBlock);
    check(near(liveBlock.wide[0][511],0.075) && near(liveBlock.wide[2][511],0.25),
          "live Cue mode sums both group members on Main and sends track 1 to Cue Out");
    auto runOffline=[&](Block& block) {
        Session off;
        off.setSourcesFor([&](std::int64_t id){
            return id==1?std::vector<Node*>{&f.main}:id==2?std::vector<Node*>{&f.reference}:std::vector<Node*>{};
        });
        SessionSpec spec;spec.maxFrames=512;spec.precision=Precision::Float64;
        spec.performanceState=false;spec.exporting=true;spec.offline=true;
        if(!off.load(*f.store,{},spec))return false;
        off.process(block.io);
        return true;
    };
    Block exportBlock;
    check(runOffline(exportBlock) && near(exportBlock.wide[0][511],0.075) && exportBlock.wide[2][511]==0,
          "offline export/group render ignores hidden track Solo while Cue Switches is active and keeps Cue Out silent");
    check(f.op("cue.setMode",{{"on",false}}),"switch back to Solo Switches");
    Block soloBlock;
    check(runOffline(soloBlock) && near(soloBlock.wide[0][511],0.025) && soloBlock.wide[2][511]==0,
          "switching back to Solo Switches restores the saved track Solo in offline renders");
}
void selectionAndRole() {
    Fixture f;f.op("cue.setReference",{{"on",false},{"id",2}});check(f.load(),"generic audition fixture loads");Block b;f.process(b);
    check(near(b.wide[0][511],0.075),"performance audition designation alone does not alter the project mix");
    check(f.op("cue.setOutput",{{"first",2}}) && f.op("cue.setMode",{{"on",true}}) && f.op("cue.setTrack",{{"id",1},{"on",true}}),"independent Cue selection commits");
    check(!f.session.model().tracks.front().soloed && readCueSettings(*f.store).selectedTracks==std::vector<std::int64_t>{1},"Cue selection never overwrites a stored solo flag");
    const auto snapshot=SnapshotBuilder::fromStore(*f.store);check(snapshot->cue.selectedTracks==std::vector<std::int64_t>{1},"snapshot carries selected Cue track ids");
    // Read compatibility only: win's N38 owns the real DDL/version/migration.
    f.store->db().exec("ALTER TABLE tracks ADD COLUMN role TEXT;UPDATE tracks SET role='reference' WHERE id=2");
    check(f.session.refresh(*f.store),"optional native role can be read when the format supplies it");f.process(b);
    check(readCueSettings(*f.store).projectReferenceTrack==2 && near(b.wide[0][511],0.025),"native reference role excludes its track from Main");
    check(f.op("cue.setReference",{{"on",true}}),"native reference audition engages");f.process(b);
    check(near(b.wide[0][511],0.5),"native reference auditions past Main");
}
void defaultRole() {
    Fixture f;f.store->db().exec("ALTER TABLE tracks ADD COLUMN role TEXT;UPDATE tracks SET role='reference' WHERE id=2");
    check(readCueSettings(*f.store).referenceTrack==2 && readCueSettings(*f.store).referenceFromRole,"native role supplies the default audition target");
    check(f.op("cue.setVolume",{{"db",-3.0}}),"unrelated Cue control saves with a native role present");
    f.store->db().exec("UPDATE tracks SET role=NULL;UPDATE tracks SET role='reference' WHERE id=1");
    check(readCueSettings(*f.store).referenceTrack==1,"Cue preference save does not pin an old native reference role");
    check(f.op("cue.setReference",{{"on",true}}),"reference enable can use the new native role without an explicit id");
}
void automationLifetime() {
    rows::Model model;rows::Track ref;ref.id=2;ref.kind="audio";model.tracks.push_back(ref);
    rows::Track main;main.id=9;main.kind="master";model.tracks.push_back(main);
    CueSettings settings;settings.referenceTrack=2;Transport transport;CueMonitor monitor;
    auto owner=std::make_shared<StripAutomation>();owner->byTrack[2]={};
    std::weak_ptr<StripAutomation> weak=owner;
    monitor.configure(model,settings,&transport,owner,true);
    GraphHost graph;RealizeOptions options;options.monitors=monitor.points({});
    check(graph.rebuild(model,options,48000,64),"published reference automation fixture builds");
    Block block(64);graph.process(block.io);
    monitor.configure(model,settings,&transport,{},true);owner.reset();monitor.collect();
    check(!weak.expired(),"retired reference lanes stay alive until the audio reader moves");
    graph.process(block.io);monitor.collect();
    check(weak.expired(),"reference lane owners are reclaimed off audio after the new parameters run");
}
void automationPlays() {
    Fixture f;f.effects();f.store->db().exec("UPDATE tracks SET muted=1 WHERE id=2;"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain) VALUES(100,'track',2,'volume',1,'real'),(101,'track',2,'mute',1,'real')");
    auto lane=[&](std::int64_t id,double value){AutomationPoint point{};point.point_id=1;point.value=value;
        const std::array<AutomationPoint,1> points{point};
        const auto bytes=writeStream<AutomationPoint>(FourCC::Automation,points,1,StreamFlags::SortedByTime|StreamFlags::TimeIsNanos);
        if(!f.store->putAutomationData(id,std::nullopt,bytes))throw std::runtime_error("cue automation fixture");};
    lane(100,-6.020599913279624);lane(101,1);
    f.op("cue.setReference",{{"on",true},{"id",2}});check(f.load(Precision::Float64),"reference volume/mute automation fixture loads");Block b;f.process(b);
    check(near(b.wide[0][511],0.5),"reference follows volume automation while PFL ignores Main mute automation");
    lane(100,-12.041199826559248);check(f.session.refresh(*f.store),"changed reference lane publishes");f.process(b);f.session.tick(1000);
    check(near(b.wide[0][511],0.25),"newly published reference automation plays after the graph swap");
}
void referenceSplitPan() {
    Fixture f;
    f.reference.leftFactor = 1.0;
    f.reference.rightFactor = 0.5;
    check(f.op("mixer.setPanMode", {{"id", 2}, {"mode", "split"}}) &&
          f.op("mixer.setPanLeft", {{"id", 2}, {"pan", 1.0}}) &&
          f.op("mixer.setPanRight", {{"id", 2}, {"pan", -1.0}}) &&
          f.op("cue.setReference", {{"on", true}, {"id", 2}}) && f.load(Precision::Float64),
          "split-pan reference track loads");
    Block b;
    f.process(b);
    check(near(b.wide[0][511], 0.25) && near(b.wide[1][511], 0.5),
          "reference track applies Split Stereo Pan on initial configure");
    check(f.op("mixer.setPanRight", {{"id", 2}, {"pan", 1.0}}),
          "live Split Stereo Pan update publishes on reference track");
    f.process(b);
    check(near(b.wide[0][511], 0.0) && near(b.wide[1][511], 0.75),
          "reference track follows live Split Stereo Pan control updates");
}
void coldReferenceSwitchFromActive() {
    Fixture f;
    f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(3,'audio','Reference B');"
                       "INSERT INTO mixer_strip(track_id,volume_db) VALUES(3,0);"
                       "UPDATE tracks SET muted=1 WHERE id IN (2,3);"
                       "UPDATE mixer_strip SET volume_db=0 WHERE track_id=9;");
    f.effects(400);
    Tone referenceB{0.75};
    f.session.setSourcesFor([&](std::int64_t id) {
        if (id == 1) return std::vector<Node*>{&f.main};
        if (id == 2) return std::vector<Node*>{&f.reference};
        if (id == 3) return std::vector<Node*>{&referenceB};
        return std::vector<Node*>{};
    });
    SessionSpec spec;
    spec.maxFrames = 512;
    spec.precision = Precision::Float64;
    check(f.op("cue.setReference", {{"on", true}, {"id", 2}}) &&
              f.session.load(*f.store,
                             [&](const DeviceRequest& request, std::string&) {
                                 return std::make_unique<Effect>(request.device->id == 2 ? 2.0 : 0.1,
                                                                 request.device->id == 9 ? f.masterDelay : 0,
                                                                 request.device->id == 2 ? f.refFrames : f.masterFrames);
                             },
                             spec),
          "active reference A loads ahead of switching to cold reference B");
    Block b;
    f.process(b);
    f.process(b);
    check(near(b.wide[0][511], 1.0), "reference A is active and warm before switching to reference B");

    check(f.op("cue.setReference", {{"on", true}, {"id", 3}}),
          "switch directly from active reference A to cold reference B");
    f.process(b);
    check(near(b.wide[0][239], 0.025) && near(b.wide[0][399], 0.025),
          "switching to a cold reference fades back to Main during warmup instead of dropping to silence");
    f.process(b);
    check(near(b.wide[0][511], 0.75),
          "cold reference B fades in cleanly once its compensation delay has filled");
}
void mainListening(Precision precision, bool exporting) {
    Fixture f;
    f.store->db().exec("UPDATE mixer_strip SET volume_db=0 WHERE track_id=9");
    f.main.rightFactor = -0.5;
    f.reference.value = 0.;
    check(f.load(precision, true, exporting), "Main listening fixture loads");
    const auto tap = f.session.openScope(9, .25, ScopePoint::PostFader);
    check(tap != nullptr, "Main post-fader tap observes the stored mix before the monitor pair");
    f.session.transport().play();
    Block block(128);
    f.process(block);
    const auto sample = [&](int channel, int i) {
        const auto ch = static_cast<std::size_t>(channel), at = static_cast<std::size_t>(i);
        return precision == Precision::Float32 ? static_cast<double>(block.narrow[ch][at]) : block.wide[ch][at];
    };
    const double l = sample(0,127), r = sample(1,127);
    check(l > 0. && r < 0., "left and right contain different signed programme");
    for (const auto mode : {MainAudition::Left, MainAudition::Right, MainAudition::Mid, MainAudition::Side, MainAudition::Stereo}) {
        f.session.setMainAudition(mode);
        allocations.store(0); countAllocations.store(true);
        f.process(block);
        countAllocations.store(false);
        const double solo = mode == MainAudition::Left ? l : mode == MainAudition::Right ? r :
                            mode == MainAudition::Mid ? 0.5*(l+r) : 0.5*(l-r);
        const bool dry = exporting || mode == MainAudition::Stereo;
        bool match = true;
        for (int i=0;i<128;++i)
            match = match && sample(0,i) == (dry?l:solo) && sample(1,i) == (dry?r:solo)
                          && sample(2,i)==0. && sample(3,i)==0.;
        check(match && !allocations.load(), "Main audition matrix is exact, physical pair only, export independent and allocation free");
        std::array<float, 128> storedLeft{}, storedRight{};
        std::int64_t stamp = 0;
        check(tap && tap->read(storedLeft, storedRight, stamp) &&
                  std::all_of(storedLeft.begin(), storedLeft.end(), [&](float x) { return x == static_cast<float>(l); }) &&
                  std::all_of(storedRight.begin(), storedRight.end(), [&](float x) { return x == static_cast<float>(r); }),
              "Main post-fader capture is identical in every monitor mode");
    }
    using Filter = dsp::StereoMeterWeighting;
    using Weighting = Filter::Weighting;
    constexpr std::array modes{MainAudition::FilterFlat, MainAudition::FilterA,
                               MainAudition::FilterC, MainAudition::FilterK};
    constexpr std::array weights{Weighting::Standard, Weighting::A, Weighting::C, Weighting::K};
    for (std::size_t m = 0; m < modes.size(); ++m) {
        f.session.setMainAudition(modes[m]);
        allocations.store(0); countAllocations.store(true);
        f.process(block);
        countAllocations.store(false);
        Filter filter;
        std::array<Filter::History, 2> history{};
        check(filter.prepare(48000., weights[m]), "Main listen reference coefficients prepare at the session rate");
        const auto matches = [&](double actual, double original, Filter::History &state) {
            const auto expected = exporting ? original : .45 * filter.process(original, state);
            return exporting ? actual == original : near(actual, expected, 5e-8);
        };
        bool match = true;
        for (int i = 0; i < 128; ++i)
            match = matches(sample(0,i), l, history[0]) && matches(sample(1,i), r, history[1]) &&
                    sample(2,i) == 0. && sample(3,i) == 0. && match;
        check(match && !allocations.load(), "Main Filter Listen applies its selected profile allocation-free to physical stereo only");
        std::array<float, 128> storedLeft{}, storedRight{};
        std::int64_t stamp = 0;
        check(tap->read(storedLeft, storedRight, stamp) &&
                  std::all_of(storedLeft.begin(), storedLeft.end(), [&](float x) { return x == static_cast<float>(l); }) &&
                  std::all_of(storedRight.begin(), storedRight.end(), [&](float x) { return x == static_cast<float>(r); }),
              "Main Filter Listen has no effect on the post-fader tap");
    }
}
void filterListenLifecycle() {
    CueMonitor monitor;
    const CueSettings settings;
    GraphHost graph;
    Block block(64);
    using Filter = dsp::StereoMeterWeighting;
    Filter reference;
    std::array<Filter::History, 4> referenceHistory{};
    const auto prepare = [&](double rate) {
        check(monitor.publish(settings, rate, 64, 2, true) &&
                  reference.prepare(rate, Filter::Weighting::C),
              "monitor filters prepare before audio");
        referenceHistory = {};
    };
    const auto run = [&](bool enabled, bool exporting = false) {
        constexpr std::array narrow{.91f, -.328f, .125f, -.18f};
        constexpr std::array wide{.1023, .7512, -.001, .375};
        for (std::size_t channel = 0; channel < narrow.size(); ++channel) {
            block.narrow[channel].fill(narrow[channel]);
            block.wide[channel].fill(wide[channel]);
        }
        block.io.exporting = exporting;
        monitor.process(graph, block.io, {});
        bool match = true;
        for (std::size_t channel = 0; channel < narrow.size(); ++channel)
            for (std::size_t i = 0; i < 64; ++i) {
                if (enabled && channel < 2) {
                    match = near(block.narrow[channel][i], .45 * reference.process(narrow[channel], referenceHistory[channel]), 5e-8) &&
                            near(block.wide[channel][i], .45 * reference.process(wide[channel], referenceHistory[channel + 2]), 1e-10) && match;
                } else {
                    match = block.narrow[channel][i] == narrow[channel] && block.wide[channel][i] == wide[channel] && match;
                }
            }
        return match;
    };
    prepare(48000.);
    monitor.setMainAudition(MainAudition::FilterC);
    check(run(true) && run(true), "four independent histories continue across callbacks");
    check(run(false, true) && run(true), "export neither hears nor advances the active monitor filter");
    check(monitor.publish(settings, 48000., 64, 2, true) && run(true),
          "same-format publication preserves the active monitor stream");
    monitor.setMainAudition(MainAudition::Stereo);
    check(run(false), "leaving Filter Listen returns bit-exact direct audio");
    monitor.setMainAudition(MainAudition::FilterC);
    referenceHistory = {};
    check(run(true), "reentering Filter Listen starts with clean state");
    prepare(44100.);
    check(run(true), "rate-only change uses the new coefficients and clean histories");
    monitor.release();
    prepare(44100.);
    check(run(true), "same-format device restart resets monitor histories");
    prepare(96000.);
    check(run(true), "96 kHz monitor follows its prepared weighting");
}
void stageMonitorOutputs(Fixture& fixture) {
    std::ifstream ddl(ADI_TRACK_ROUTING_SCHEMA);
    fixture.store->db().exec(std::string{std::istreambuf_iterator<char>(ddl), {}});
}
void monitorDestinations() {
    Fixture old;
    old.store->db().exec(R"(INSERT OR REPLACE INTO session_state(key,value) VALUES('cue.controls',
        '{"cue":false,"sip":true,"first":2,"main_first":6,"db":0,"reference":0,"reference_on":false}'))");
    const auto legacy = readCueSettings(*old.store);
    check(legacy.firstOutputChannel == 2 && legacy.firstMainOutputChannel == 6,
          "SC-624: old zero-based stereo indices still select 3/4 and 7/8");
    const auto controls = [](const Fixture& f) {
        return Payload::parse(f.store->db().execAndGet("SELECT value FROM session_state WHERE key='cue.controls'").getString());
    };
    OpRequest mono;
    mono.opType = "cue.setOutput";
    mono.payload = {{"output_ref", "ext:mono:1"}};
    check(old.op("cue.setVolume", {{"db", -1.0}}) && controls(old).value("first", -1) == 2 &&
          controls(old).value("main_first", -1) == 6 && !OpJournal(*old.store).commit(mono).ok,
          "SC-624: before 1.31 keep writing legacy pairs and refuse mono");
    stageMonitorOutputs(old);
    check(old.op("cue.setVolume", {{"db", -3.0}}) && controls(old).value("output_ref", "") == "ext:stereo:3" &&
          controls(old).value("main_output_ref", "") == "ext:stereo:7", "SC-624: save the same physical stereo pairs as references");
    check(old.op("cue.setOutput", {{"output_ref", "ext:stereo:4"}}) && readCueSettings(*old.store).firstOutputChannel == 3,
          "SC-624: Output Config may define 4/5 as a pair");
    for (const auto* ref : {"ext:mono:0", "ext:mono:01", "ext:mono:65", "ext:stereo:64", "ext:mono:9999999999999"}) {
        OpRequest bad;
        bad.opType = "cue.setOutput";
        bad.payload = {{"output_ref", ref}};
        check(!OpJournal(*old.store).commit(bad).ok, "SC-624: refuse noncanonical or out-of-range destinations");
    }
    for (const auto precision : {Precision::Float32, Precision::Float64}) {
        Fixture f;
        stageMonitorOutputs(f);
        f.main.rightFactor = -0.5;
        const bool mainOk = f.op("mixer.setMainOutput", {{"output_ref", "ext:mono:8"}});
        const bool cueOk = f.op("cue.setOutput", {{"output_ref", "ext:mono:1"}});
        check(mainOk && cueOk, "SC-629: independent mono Main and Cue selections");
        check(f.op("cue.setMode", {{"on", true}}) && f.op("cue.setTrack", {{"id", 1}, {"on", true}}),
              "cue the asymmetric track");
        const auto path = f.store->path();
        f.store.reset();
        StoreError error{};
        f.store = Store::open(path, error);
        check(f.store && controls(f).value("output_ref", "") == "ext:mono:1" &&
              controls(f).value("main_output_ref", "") == "ext:mono:8", "SC-624: mono destinations survive reopen");
        if (!f.store || !f.load(precision)) { check(false, "load mono routing"); continue; }
        Block block;
        block.io.outputChannels.enabled = 0b11000011;
        f.process(block);
        check(near(block.narrow[3][511], .05625) && near(block.wide[3][511], .05625) &&
              near(block.narrow[0][511], .0625) && near(block.wide[0][511], .0625) &&
              block.wide[1][511] == 0. && block.wide[2][511] == 0.,
              "SC-615: mono Main and Cue each send half the sum to their own packed channel only");
        block.io.outputChannels.monoOutputs = 0;
        f.process(block);
        check(block.wide[0][511] == 0. && block.wide[3][511] == 0., "disabled monos do not use an open pair");
        block.io.outputChannels.monoOutputs = 0x81;
        check(f.op("cue.setOutput", {{"output_ref", "ext:mono:8"}}) &&
              f.op("cue.setReference", {{"on", true}, {"id", 2}}), "share the mono output with reference");
        f.process(block);
        check(near(block.wide[3][511], .5) && block.wide[0][511] == 0., "SC-624: shared mono reference is heard once");
        check(f.op("cue.setOutput", {{"output_ref", "ext:stereo:1"}}) &&
              f.op("mixer.setMainOutput", {{"output_ref", "ext:stereo:7"}}), "return to stereo destinations");
        block.io.outputChannels.trackStereoPairs = 0;
        f.process(block);
        check(block.wide[0][511] == 0. && block.wide[1][511] == 0. && block.wide[2][511] == 0. &&
              block.wide[3][511] == 0., "disabled pairs do not play through their enabled mono channels");
    }
}

void hardwareMainOut() {
    Fixture f;
    f.main.rightFactor = -0.5;
    check(f.op("mixer.setMainOutput", {{"first", 6}}) && f.load(Precision::Float64),
          "SC-261: the physical Main Out pair is saved");
    Block block;
    block.io.outputChannels.enabled = 0b11000011; // physical 1/2 and 7/8, packed into four pointers
    f.process(block);
    check(near(block.narrow[2][511], .075) && near(block.wide[3][511], .0375) &&
          block.wide[0][511] == 0 && block.narrow[1][511] == 0,
          "SC-261: stereo Main follows the selected pair on a device with sparse physical outputs");
    check(f.op("cue.setOutput", {{"first", 6}}) &&
          f.op("cue.setReference", {{"on", true}, {"id", 2}}),
          "SC-261: Cue and reference may share the remapped Main pair");
    f.process(block);
    check(near(block.wide[2][511], 0.5) && near(block.narrow[3][511], 0.5) && block.wide[0][511] == 0,
          "SC-261: shared Main and Cue play the exclusive reference once");
    Fixture offline;
    offline.main.rightFactor = -0.5;
    check(offline.op("mixer.setMainOutput", {{"first", 6}}) &&
          offline.op("cue.setReference", {{"on", true}, {"id", 2}}) &&
          offline.load(Precision::Float64, false, true), "SC-261: the project renders without performance settings");
    offline.process(block);
    check(near(block.wide[0][511], .075) && near(block.wide[1][511], .0375) && block.wide[2][511] == 0,
          "SC-261: physical Main Out and reference never change the exported channels");
    Fixture missing;
    check(missing.op("mixer.setMainOutput", {{"first", 6}}) && missing.op("cue.setOutput", {{"first", 4}}) &&
          missing.load(Precision::Float64),
          "SC-261: a song may name a Main Out pair that the device has not opened");
    Block sparse;
    sparse.io.outputChannels.enabled = 0b00111100; // physical 3/4 and 5/6: Main Out 7/8 is missing
    const auto silent = [&](std::size_t channel) {
        return std::ranges::all_of(sparse.wide[channel], [](double sample) { return sample == 0.; }) &&
               std::ranges::all_of(sparse.narrow[channel], [](float sample) { return sample == 0.f; });
    };
    missing.process(sparse);
    check(silent(0) && silent(1) && silent(2) && silent(3),
          "SC-261: a missing Main Out pair is silent and never plays on the device's first outputs");
    check(missing.op("cue.setReference", {{"on", true}, {"id", 2}}),
          "SC-261: the reference engages while Main Out is missing");
    missing.process(sparse);
    check(silent(0) && silent(1) && near(sparse.wide[2][511], 0.5) && near(sparse.narrow[3][511], 0.5),
          "SC-261: with Main Out missing the reference reaches Cue Out and no other output");
    check(missing.op("cue.setOutput", {{"first", 2}}),
          "SC-261: Cue Out can occupy the first two packed channels when Main Out is missing");
    missing.process(sparse);
    check(near(sparse.wide[0][511], 0.5) && near(sparse.narrow[1][511], 0.5) && silent(2) && silent(3),
          "SC-261: reference reaches the first packed Cue pair exactly once");
    Fixture single;
    check(single.load(Precision::Float64), "SC-261: load Main Out 1/2 for devices that lack output 2");
    Block mono(512, 1);
    mono.io.outputChannels.enabled = 0b1;
    single.process(mono);
    check(near(mono.wide[0][511], .075) && near(mono.narrow[0][511], .075),
          "SC-261: a one-channel device still plays a centred mix at unity on output 1");
    for (const auto precision : {Precision::Float32, Precision::Float64}) {
        Fixture asymmetric;
        asymmetric.main.rightFactor = -0.5; // Main renders .075 left and .0375 right.
        check(asymmetric.load(precision), "SC-615: render an asymmetric stereo mix");
        for (const auto mask : {1u, 2u, 4u}) {
            Block one(512, 1);
            one.io.outputChannels.enabled = mask;
            one.io.outputChannels.trackStereoPairs = 0; // no complete pair to publish on a one-channel device
            asymmetric.process(one);
            const double expected = mask == 4u ? 0. : (.075 + .0375) * .5;
            check(near(one.wide[0][511], expected) && near(one.narrow[0][511], expected),
                  "SC-615: either sole output of Main's pair gets half the sum, an unrelated output stays silent");
        }
    }
    for (const auto precision : {Precision::Float32, Precision::Float64}) {
        Fixture rightOnly;
        rightOnly.reference.leftFactor = 0.;
        rightOnly.reference.rightFactor = 2.;
        check(rightOnly.op("cue.setReference", {{"on", true}, {"id", 2}}) && rightOnly.load(precision),
              "SC-615: a right-only reference on default Main 1/2");
        rightOnly.process(mono);
        check(near(mono.wide[0][511], .5) && near(mono.narrow[0][511], .5),
              "SC-615: one open output receives half the right-only Reference");
    }
    Block half(512, 3);
    half.io.outputChannels.enabled = 0b1101; // physical 1, 3 and 4: the right of Main Out 1/2 is missing
    single.process(half);
    check(near(half.wide[0][511], .075) && half.wide[1][511] == 0. && half.narrow[1][511] == 0.f &&
          half.wide[2][511] == 0.,
          "SC-261: Main's right never plays on another pair's output when only its left is open");
    // SC-615 (ADR-0291 d5): when other outputs are open too, a sole open channel of Main's stereo
    // pair still receives the half-sum (L + R) * 0.5 at both precisions, and Reference folds too.
    for (const auto precision : {Precision::Float32, Precision::Float64}) {
        Fixture asym;
        asym.main.rightFactor = -0.5; // Main renders .075 left and .0375 right; half-sum = .05625.
        check(asym.load(precision), "SC-615: load asymmetric mix for multi-output half-pair checks");
        for (const auto mask : {0b1101u, 0b1110u}) { // physical 1+3+4 (left only) or 2+3+4 (right only)
            Block b(512, 3);
            b.io.outputChannels.enabled = mask;
            b.io.outputChannels.trackStereoPairs = 0b0100; // only 3/4 is a complete stereo pair
            asym.process(b);
            check(near(b.wide[0][511], .05625) && near(b.narrow[0][511], .05625) &&
                  b.wide[1][511] == 0. && b.narrow[1][511] == 0.f && b.wide[2][511] == 0.,
                  "SC-615: sole open channel of Main 1/2 folds (L+R)*0.5 when other outputs are open");
        }
        // Main routed to 7/8 while only ch 7 (or only ch 8) is open alongside 1/2 -> packed channel 2.
        Fixture high;
        high.main.rightFactor = -0.5;
        check(high.op("mixer.setMainOutput", {{"first", 6}}) && high.load(precision),
              "SC-615: load asymmetric mix on Main 7/8");
        for (const auto mask : {0b01000011u, 0b10000011u}) {
            Block b(512, 3);
            b.io.outputChannels.enabled = mask;
            b.io.outputChannels.trackStereoPairs = 0b00000001; // only 1/2 is a complete stereo pair
            high.process(b);
            check(b.wide[0][511] == 0. && b.narrow[0][511] == 0.f && b.wide[1][511] == 0. &&
                  near(b.wide[2][511], .05625) && near(b.narrow[2][511], .05625),
                  "SC-615: sole open channel of non-zero Main pair 7/8 folds (L+R)*0.5 on its packed channel");
        }
        // Right-only Reference track also folds (L+R)*0.5 onto the sole open channel of Main 7/8.
        Fixture refOnly;
        refOnly.reference.leftFactor = 0.;
        refOnly.reference.rightFactor = 2.;
        check(refOnly.op("mixer.setMainOutput", {{"first", 6}}) &&
              refOnly.op("cue.setReference", {{"on", true}, {"id", 2}}) && refOnly.load(precision),
              "SC-615: load right-only Reference on Main 7/8");
        Block rb(512, 3);
        rb.io.outputChannels.enabled = 0b01000011u; // 1/2 + ch 7 only
        rb.io.outputChannels.trackStereoPairs = 0b00000001;
        refOnly.process(rb);
        // Cue Out stays on 1/2 (receiving stereo right-only Reference on ch 2 = 1.0), while Main 7 folds to 0.5.
        check(rb.wide[0][511] == 0. && near(rb.wide[1][511], 1.) &&
              near(rb.wide[2][511], .5) && near(rb.narrow[2][511], .5),
              "SC-615: right-only Reference folds onto sole open channel of Main 7/8 while Cue 1/2 stays stereo");
        // Stereo pair configured in Output Config with mono outputs off still folds when hardware drops one side.
        Block pairOnly(512, 3);
        pairOnly.io.outputChannels.enabled = 0b1101u;
        pairOnly.io.outputChannels.trackStereoPairs = ~std::uint64_t{0};
        pairOnly.io.outputChannels.monoOutputs = 0;
        asym.process(pairOnly);
        check(near(pairOnly.wide[0][511], .05625) && near(pairOnly.narrow[0][511], .05625) &&
              pairOnly.wide[1][511] == 0. && pairOnly.wide[2][511] == 0.,
              "SC-615: configured stereo pair folds (L+R)*0.5 when hardware opens only one side");
        // If Output Config disables BOTH the pair and the sole channel's mono output, stay silent.
        Block muted(512, 3);
        muted.io.outputChannels.enabled = 0b1101u;
        muted.io.outputChannels.trackStereoPairs = 0b0100;
        muted.io.outputChannels.monoOutputs = 0;
        asym.process(muted);
        check(muted.wide[0][511] == 0. && muted.wide[1][511] == 0. && muted.wide[2][511] == 0.,
              "SC-615: disabled pair and disabled mono output stay silent");
    }
}
void inactiveBits() {
    CueMonitor monitor;CueSettings settings;monitor.publish(settings,48000,64,2,true);GraphHost graph;Block b(64);
    for(auto& channel:b.narrow)for(auto& sample:channel)sample=std::bit_cast<float>(std::uint32_t{0x80000000u});
    for(auto& channel:b.wide)for(auto& sample:channel)sample=std::bit_cast<double>(std::uint64_t{0x8000000000000000ull});
    monitor.process(graph,b.io,{});
    check(std::bit_cast<std::uint32_t>(b.narrow[0][0])==0x80000000u && std::bit_cast<std::uint64_t>(b.wide[0][0])==0x8000000000000000ull,
          "inactive monitoring preserves negative-zero output bits");
}
void dynamicRebuildAndRetapSyncCueTapsAndProblems() {
    // 1. In-place latency retap (no rebuild): ScopeTap latency and CueMonitor warmup update once audio applies pinPhysicalPdc.
    {
        Fixture f;
        f.effects(40);
        check(f.op("cue.setReference", {{"on", true}, {"id", 2}}),
              "in-place retap configures cold reference before load");
        check(f.load(), "in-place retap fixture loads");
        auto tap = f.session.openScope(9, 1.0, ScopePoint::PostFader);
        check(tap && tap->latency() == 40, "in-place retap scope starts at 40 latency");
        auto* mainFx = dynamic_cast<Effect*>(f.session.instanceFor(9));
        check(mainFx != nullptr, "in-place retap resolves Main FX");
        if (mainFx && tap) {
            const auto rebuildsBefore = f.session.devices().stats().rebuilds;
            mainFx->delay = 100;
            mainFx->latency.fetch_add(1, std::memory_order_release);
            f.session.tick(0);
            check(f.session.tick(100), "in-place latency change triggers a retap");
            check(f.session.devices().stats().rebuilds == rebuildsBefore,
                  "in-place latency change stays a retap without rebuilding the graph");
            check(tap->latency() == 40, "a requested retap does not change scope timing before audio adoption");
            Block tiny(16);
            f.process(tiny); // audio thread applies pinPhysicalPdc and advances appliedLatencySequence before initial 40-sample warmup ends
            f.session.tick(150);
            check(tap->latency() == 100,
                  "in-place retap updates ScopeTap latency after audio thread applies PDC plan");
            Block after(512);
            f.process(after);
            check(after.wide[0][83] == 0.0 &&
                  near(after.wide[0][84], 0.0125 * (239.0 / 240) + 1.0 / 240) &&
                  near(after.wide[0][323], 1.0),
                  "in-place retap republishes CueMonitor reference warmup delay without rebuilding");
        }
    }

    // 2. Dynamic plug-in rebuild updates ScopeTap latency and CueMonitor warmup, and failed rebuilds surface.
    {
        Fixture f;
        f.effects(0);
        check(f.load(), "dynamic rebuild fixture loads");
        auto tap = f.session.openScope(9, 1.0, ScopePoint::PostFader);
        check(tap && tap->latency() == 0, "Main scope tap starts at 0 latency");
        Block b;
        f.process(b);
        check(f.op("cue.setReference", {{"on", true}, {"id", 2}}), "engage cold reference at 0 initial latency");

        auto* mainFx = dynamic_cast<Effect*>(f.session.instanceFor(9));
        check(mainFx != nullptr, "live Main FX instance resolved");
        if (mainFx && tap) {
            mainFx->delay = 100;
            mainFx->shape.fetch_add(1, std::memory_order_release);
            f.session.tick(0);
            f.session.tick(100);
            check(tap->latency() == 100, "dynamic plug-in rebuild updates ScopeTap latency");
            f.process(b);
            check(std::all_of(b.wide[0].begin(), b.wide[0].begin() + 100, [](double v) { return near(v, 0.0125); }) &&
                  near(b.wide[0][100], 0.0125 * (239.0 / 240) + 1.0 / 240),
                  "dynamic plug-in rebuild republishes CueMonitor reference warmup delay");

            mainFx->failPrepare = true;
            mainFx->shape.fetch_add(1, std::memory_order_release);
            f.session.tick(200);
            f.session.tick(300);
            const auto& probs = f.session.problems();
            check(std::any_of(probs.begin(), probs.end(), [](const std::string& p) {
                      return p.find("graph rebuild failed") != std::string::npos;
                  }),
                  "failed dynamic plug-in rebuild surfaces in Session::problems()");
            mainFx->failPrepare = false;
            mainFx->shape.fetch_add(1, std::memory_order_release);
            f.session.tick(400);
            f.session.tick(500);
            const auto& repaired = f.session.problems();
            check(std::none_of(repaired.begin(), repaired.end(), [](const std::string& p) {
                      return p.find("graph rebuild failed") != std::string::npos;
                  }),
                  "a successful rebuild clears the earlier dynamic plug-in error");
        }
    }

    // 3. Same-tick retap application + failed dynamic rebuild still refreshes Session::problems().
    {
        Fixture sameTick;
        sameTick.effects(0);
        check(sameTick.load(), "same-tick retap+failure fixture loads");
        auto sameTap = sameTick.session.openScope(9, 1.0, ScopePoint::PostFader);
        check(sameTap && sameTap->latency() == 0, "same-tick scope starts at 0 latency");
        Block sb;
        sameTick.process(sb);
        auto* fx = dynamic_cast<Effect*>(sameTick.session.instanceFor(9));
        check(fx != nullptr, "same-tick fixture resolves Main FX");
        if (fx && sameTap) {
            fx->delay = 40;
            fx->latency.fetch_add(1, std::memory_order_release);
            sameTick.session.tick(0);
            check(sameTick.session.tick(100), "same-tick fixture schedules in-place retap");
            fx->failPrepare = true;
            fx->shape.fetch_add(1, std::memory_order_release);
            sameTick.session.tick(200);
            // The old zero-delay dry path had no stored history. One callback
            // primes it and the next adopts the plan, both before the owner tick.
            const auto* graph = sameTick.session.graph().currentGraph();
            sameTick.process(sb);
            check(graph && graph->latencySamples() == 0, "the first callback fills the zero-delay path");
            sameTick.process(sb);
            check(graph && graph->latencySamples() == 40, "audio applies the retap before the failing owner tick");
            sameTick.session.tick(300);
            check(sameTap->latency() == 40,
                  "same-tick retap+failure still syncs ScopeTap latency for the applied retap");
            const auto& sameProbs = sameTick.session.problems();
            check(std::any_of(sameProbs.begin(), sameProbs.end(), [](const std::string& p) {
                      return p.find("graph rebuild failed") != std::string::npos;
                  }),
                  "same-tick retap+failure surfaces failed dynamic rebuild in Session::problems()");
        }
    }

    // 4. An odd appliedLatencySequence must not publish torn ScopeTap latencies before retrying on tick.
    {
        Fixture torn;
        torn.effects(40);
        check(torn.load(), "odd-sequence fixture loads");
        auto tornTap = torn.session.openScope(9, 1.0, ScopePoint::PostFader);
        check(tornTap && tornTap->latency() == 40, "odd-sequence scope starts at 40 latency");
        Graph* tornGraph = torn.session.graph().currentGraph();
        check(tornGraph != nullptr, "odd-sequence fixture has an active graph");
        if (tornTap && tornGraph) {
            GraphPdcTestAccess::stallApplied(*tornGraph);
            GraphPdcTestAccess::setAllSlotLatencies(*tornGraph, 100);
            GraphPdcTestAccess::retry(torn.session);
            torn.session.tick(0);
            check(torn.session.graph().currentGraph() == tornGraph,
                  "presentation retry keeps the graph that is publishing its latency");
            check(tornTap->latency() == 40,
                  "odd appliedLatencySequence does not publish half-written ScopeTap latencies");
            GraphPdcTestAccess::finishApplied(*tornGraph);
            torn.session.tick(100);
            check(tornTap->latency() == 140,
                  "owner tick publishes the synced ScopeTap latency once appliedLatencySequence turns even");
        }
    }
}
void coldReference() {
    Fixture f;f.effects(100);check(f.load(),"cold reference with delayed Main loads");Block b;f.process(b);
    check(f.op("cue.setReference",{{"on",true},{"id",2}}),"select and engage a new reference while the project plays");f.process(b);
    check(std::all_of(b.wide[0].begin(),b.wide[0].begin()+100,[](double v){return near(v,0.0125);}),"cold cue delay fills before Main starts fading");
    check(near(b.wide[0][100],0.0125*(239.0/240)+1.0/240) && near(b.wide[0][339],1),"five-ms swap starts exactly when the new reference's compensated audio is ready");
}
void allocation() {
    Fixture f;f.effects(100);f.op("cue.setMode",{{"on",true}});f.op("cue.setTrack",{{"id",1},{"on",true}});
    f.op("cue.setOutput",{{"first",2}});f.op("cue.setReference",{{"on",true},{"id",2}});f.op("transport.setMetronome",{{"on",true}});
    f.op("transport.setMetronomeOptions", {{"sound", 2}, {"eighthNotes", true}});
    f.op("mixer.setMainOutput", {{"first", 2}});
    check(f.load(Precision::Float64),"allocation fixture loads off-thread");f.session.transport().play();Block b(128);
    allocations.store(0);countAllocations.store(true);for(int i=0;i<50;++i)f.process(b);countAllocations.store(false);
    check(allocations.load()==0,"Cue graph copy, reference ramp, volume and metronome allocate nothing");
    stageMonitorOutputs(f);
    check(f.op("mixer.setMainOutput", {{"output_ref", "ext:mono:2"}}) &&
          f.op("cue.setOutput", {{"output_ref", "ext:mono:3"}}), "switch both outputs to mono");
    allocations.store(0);
    countAllocations.store(true);
    for (int i = 0; i < 50; ++i) f.process(b);
    countAllocations.store(false);
    check(allocations.load() == 0, "mono monitoring allocates nothing");
}

}
int main(){try{settings();deletedCueAndReferenceTracks();deletedReferenceRole();restoredCheckpointReconcilesCueTargets();for (const bool mono : {false,true}) {trackExternalOutput(Precision::Float32, mono);trackExternalOutput(Precision::Float64, mono);}referenceSwap(Precision::Float32);referenceSwap(Precision::Float64);soloAndCue();compensatedAndClick();metronomeLevel();samplePreview();sparseCueOutput();metronomeOptions();automationOnlyRecordingClick();compensatedPunchClick();locateOutsideMidiPunchSilencesClick();formatChangeClearsPendingRecordingClick();offline();offlineCueModeIgnoresHiddenSolo();selectionAndRole();defaultRole();for(auto precision:{Precision::Float32,Precision::Float64}) { mainListening(precision,false); mainListening(precision,true); }filterListenLifecycle();automationLifetime();automationPlays();referenceSplitPan();coldReferenceSwitchFromActive();monitorDestinations();hardwareMainOut();inactiveBits();coldReference();dynamicRebuildAndRetapSyncCueTapsAndProblems();allocation();}
    catch(const std::exception& e){check(false,e.what());}std::printf("%s -- %d checks, %d failure(s)\n",failures?"FAIL":"PASS",checks,failures);return failures?1:0;}
