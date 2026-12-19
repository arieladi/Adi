// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/sample_slots.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "juce/builtin_host.hpp"
#include "juce/builtin_samples.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <cstdlib>
#include <new>
namespace {thread_local bool countAllocations=false;int callbackAllocations=0;}
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(countAllocations)++callbackAllocations;
}
namespace {
using namespace adi;using namespace adi::device;using namespace adi::engine;
int checks=0,failures=0;
void check(bool ok,const char* text){++checks;if(!ok){++failures;std::printf("FAIL %s\n",text);}}
#if ADI_WITH_PD
void writeSample(const std::filesystem::path& path) {
    std::vector<float> silence(256);audio::WavWriter writer(path,48000,1,audio::WavFormat::Float32);writer.write(silence.data(),256);writer.close();
}
std::unique_ptr<DeviceInstance> load() {
    rows::PluginRef ref;ref.format="internal";ref.uid="org.adidaw.builtin.color-cab";
    DeviceRequest request;request.ref=&ref;std::string error;auto result=makeBuiltinDevice(request,error);
    if(!result)throw std::runtime_error(error);
    return result;
}
float render(DeviceInstance& instance) {
    std::array<std::array<float,64>,2> input{},output{};for(auto& plane:input)plane.fill(0.25f);
    float* in[]={input[0].data(),input[1].data()};float* out[]={output[0].data(),output[1].data()};
    NodeIo io;io.in=in;io.out=out;io.channels=2;io.frames=64;
    audio::CallbackScope callback;
    countAllocations=true;
    for(int block=0;block<40;++block)instance.process(io);
    countAllocations=false;
    return output[0][63];
}
void oneShotLoadDefaults() {
    test::TempDirectory directory{"sample_slots", "oneshot"};
    StoreError error{};
    auto store = Store::create(directory.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    auto& db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(2,'midi','Keys'),(9,'master','Main')");
    auto sample = [&](const char* name, std::uint32_t frames) {
        const auto path = directory.path() / name;
        std::vector<float> wave(frames, .25f);
        audio::WavWriter writer(path, 8000, 1, audio::WavFormat::Float32);
        writer.write(wave.data(), frames);
        writer.close();
        return path;
    };
    const auto hit = sample("hit.wav", 256);
    const auto insert = prepareSampleInstrument(*store, 2, hit, 48000, 1);
    if (!insert.ok) throw std::runtime_error(insert.error);
    check(commitSampleAssignment(*store, insert).ok, "SC-609: drop a drum hit onto a MIDI track");
    const auto id = insert.deviceId;
    auto value = [&](const char* param, double fallback) {
        SQLite::Statement read(db, "SELECT normalized_value FROM plugin_params WHERE device_id=? AND param_id=?");
        read.bind(1, id);
        read.bind(2, param);
        return read.executeStep() ? read.getColumn(0).getDouble() : fallback;
    };
    auto trigger = [&] { return value("1", 0.) == .5 && value("5", 1.) == 0. && value("11", 0.) == 0.; };
    auto loop = [&] { return value("1", 0.) == 0. && value("5", 1.) == 1.; };
    auto assign = [&](const std::filesystem::path& path) {
        const auto prepared = prepareSampleAssignment(*store, id, 1, path, 48000, 2);
        if (!prepared.ok) throw std::runtime_error(prepared.error);
        return commitSampleAssignment(*store, prepared).ok;
    };
    check(trigger(), "SC-609: a short sample loads as 1-Shot, Trigger, Loop off");
    // 24 bars at 120 BPM in 3/4. Use source frames, independent of the engine rate.
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,3,4)");
    const auto edge = sample("edge.wav", 36 * 8000);
    const auto longer = sample("longer.wav", 36 * 8000 + 1);
    check(assign(edge) && trigger(), "SC-609: exactly 24 bars is short");
    check(assign(longer) && loop(), "SC-609: a frame beyond 24 bars opens in Classic with Loop on");
    check(History(*store).undo().ok && trigger() && History(*store).redo().ok && loop(),
          "SC-609: the replacement and its playback settings share one Undo step");
    db.exec("UPDATE tempo_map SET bpm=60 WHERE pos_ticks=0");
    check(assign(sample("cap.wav", 64 * 8000)) && trigger() &&
              assign(sample("over.wav", 64 * 8000 + 1)) && loop(),
          "SC-609: the 64 second limit wins when 24 bars take longer");
    OpRequest gate, volume;
    gate.opType = volume.opType = "device.setParam";
    gate.payload = {{"dev", id}, {"param", "11"}, {"norm", 1.}};
    volume.payload = {{"dev", id}, {"param", "18"}, {"norm", .375}};
    check(OpJournal(*store).commit(std::array{gate, volume}).ok, "SC-609: customize Gate and Volume");
    check(assign(hit) && trigger() && value("18", 0.) == .375,
          "SC-609: replacing a loop with a hit selects Trigger and leaves the volume alone");
    check(History(*store).undo().ok && loop() && value("11", 0.) == 1. && value("18", 0.) == .375,
          "SC-609: Undo restores the earlier Gate and keeps the volume");
}
void assignmentAndPlayback() {
    test::TempDirectory directory{"sample_slots","project"};StoreError error{};auto store=Store::create(directory.path()/"song.adi",error);
    if(!store)throw std::runtime_error(toString(error));
    auto& db=store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio'),(9,'master','Main')");
    const auto insert=prepareBuiltinInsert(*store,"org.adidaw.builtin.color-cab",1);check(commitBuiltinInsert(*store,insert).ok,"sample fixture inserts Color Cab through public browser API");
    const auto file=directory.path()/"sample.wav";writeSample(file);
    auto instance=load();instance->prepare(48000,64);ParamOps glue;check(glue.attach(insert.deviceId,*instance),"existing parameter/state glue attaches sample roles");
    check(std::abs(render(*instance)-0.25f)<1e-6f,"empty slot is identity before assignment");
    const auto oldHead=OpJournal(*store).headSeq();const auto prepared=prepareSampleAssignment(*store,insert.deviceId,1,file,48000,7);
    if(!prepared.ok)std::printf("prepare: %s\n",prepared.error.c_str());
    check(prepared.ok && prepared.blobs.size()==2 && prepared.requests.size()==3 && OpJournal(*store).headSeq()==oldHead &&
        db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 && db.execAndGet("SELECT count(*) FROM state_blobs").getInt()==0,
        "preparation imports/decodes/designs and captures empty baseline with no project writes");
    const auto committed=commitSampleAssignment(*store,prepared);if(!committed.ok)std::printf("commit: %s\n",committed.error.c_str());
    check(committed.ok && History(*store).nextUndo()->opCount==3 && History(*store).nextUndo()->label=="Assign device sample","import and slot state are one undo step");
    for(const auto& request:prepared.requests)if(request.opType=="device.loadState")glue.appliedState(*store,request.payload,0);
    check(std::abs(render(*instance))<1e-6f,"assigned derived silent profile changes real native processing");
    const auto saved=instance->saveState("sample:1");const auto state=Payload::from_cbor(saved);
    check(state.at("mediaHash").get<std::string>().size()==64 && state.at("derived").contains("target") && state.at("source_f32le").is_binary(),
        "state keeps media identity, derived profile and rate-portable source backup");
    auto first=SnapshotBuilder::fromStore(*store);auto shared=SnapshotBuilder::fromStore(*store,*first);
    check(first->sampleSlots.size()==1 && !first->sampleSlots[0]->empty && !first->sampleSlots[0]->missing && first->sampleSlots[0]->hasDerivedState &&
        first->sampleSlots[0]->mediaId==prepared.mediaId && first->sampleSlots[0]->name=="Impulse" && first->sampleSlots[0]==shared->sampleSlots[0],
        "snapshot exposes complete assigned slot and structurally shares unchanged metadata");
    std::filesystem::remove(file);auto missing=SnapshotBuilder::fromStore(*store,*first);
    check(missing->sampleSlots[0]->missing && !first->sampleSlots[0]->missing && missing->sampleSlots[0]!=first->sampleSlots[0],"missing original marks new snapshot without mutating old frames");
    auto restored=load();restored->prepare(44100,64);
    check(restored->loadState("sample:1",saved) && std::abs(render(*restored))<1e-6f,"derived state and rate-portable backup restore sound without the missing original at another engine rate");
    auto malformed=state;malformed["source_f32le"]=Payload::binary({0,0,128,127});
    check(!instance->loadState("sample:1",Payload::to_cbor(malformed)) && instance->saveState("sample:1")==saved,"nonfinite sample backup refuses atomically");
    malformed=state;malformed["slot"]=2;
    check(!instance->loadState("sample:1",Payload::to_cbor(malformed)) && !instance->loadState("sample:2",saved),"slot identity and role must match declarations");
    malformed=state;malformed["future"]={{"kept",true}};
    check(instance->loadState("sample:1",Payload::to_cbor(malformed)) && Payload::from_cbor(instance->saveState("sample:1")).at("future")==malformed.at("future"),"sample state retains future opaque fields");
    const auto logged=OpJournal(*store).recent(3);
    check(History(*store).undo().ok && db.execAndGet("SELECT count(*) FROM plugin_state").getInt()==0 && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0,
        "undo restores original absent media and state rows");
    for(const auto& op:logged)if(op.opType=="device.loadState" && op.inverse)glue.appliedState(*store,*op.inverse,1);
    check(std::abs(render(*instance)-0.25f)<1e-6f,"undo's captured empty baseline clears the live sample as well as SQL");
    check(History(*store).redo().ok,"sample assignment redo restores content-addressed references");
    for(const auto& request:prepared.requests)if(request.opType=="device.loadState")glue.appliedState(*store,request.payload,2);
    check(std::abs(render(*instance))<1e-6f,"redo restores the sample without file access");
    writeSample(file);const auto again=prepareSampleAssignment(*store,insert.deviceId,1,file,48000,8);
    check(again.ok && again.mediaId==prepared.mediaId && again.requests.size()==1,"same media content deduplicates and existing baseline is not repeated");
    auto poolChanged=SnapshotBuilder::fromStore(*store,*first);
    db.exec("UPDATE media_files SET missing=1");auto flagged=SnapshotBuilder::fromStore(*store,*poolChanged);
    check(flagged->sampleSlots[0]->missing && !poolChanged->sampleSlots[0]->missing,"pool missing flag changes sharing even while the locator exists");
    db.exec("UPDATE media_files SET missing=0");
    {
        const auto outside = directory.path().parent_path() / "slot_outside.wav";
        writeSample(outside);
        std::filesystem::remove(file);
        db.exec("UPDATE media_files SET rel_path='../slot_outside.wav',abs_path_hint=NULL");
        check(!SnapshotBuilder::fromStore(*store)->sampleSlots[0]->missing,
              "snapshot allows legacy '../' sample-slot path when BLAKE3 hash matches");
        {
            std::ofstream tamper(outside, std::ios::binary | std::ios::app);
            tamper.put('Z');
        }
        check(SnapshotBuilder::fromStore(*store)->sampleSlots[0]->missing,
              "snapshot refuses legacy '../' sample-slot path when BLAKE3 hash mismatches");
        std::filesystem::remove(outside);
        db.exec("UPDATE media_files SET rel_path=NULL,abs_path_hint='/\\\\server\\\\share\\\\x.wav'");
        check(SnapshotBuilder::fromStore(*store)->sampleSlots[0]->missing,
              "snapshot refuses mixed-slash UNC abs_path_hint without probing");
        db.exec("UPDATE media_files SET rel_path=NULL,abs_path_hint='C:x.wav'");
        check(SnapshotBuilder::fromStore(*store)->sampleSlots[0]->missing,
              "snapshot refuses drive-relative abs_path_hint without probing");
        writeSample(file);
        db.exec("UPDATE media_files SET rel_path='sample.wav',abs_path_hint=NULL");
    }
    db.exec("UPDATE plugin_refs SET uid='org.adidaw.builtin.utility'");auto wrongUid=SnapshotBuilder::fromStore(*store,*poolChanged);
    check(!wrongUid->sampleSlots[0]->problem.empty() && wrongUid->sampleSlots[0]!=poolChanged->sampleSlots[0],"cached state metadata still validates changed device UID");
    db.exec("UPDATE plugin_refs SET uid='org.adidaw.builtin.color-cab'");
    const auto clear=prepareSampleClear(*store,insert.deviceId,1);check(clear.ok && commitSampleAssignment(*store,clear).ok,"clear slot is an ordinary undoable state op");
    for(const auto& request:clear.requests)glue.appliedState(*store,request.payload,3);
    check(std::abs(render(*instance)-0.25f)<1e-6f && SnapshotBuilder::fromStore(*store)->sampleSlots[0]->empty,"clear restores identity and snapshot empty state");
    const auto stale=commitSampleAssignment(*store,again);check(!stale.ok && stale.stale,"stale prepared assignment refuses after another edit");
    check(!prepareSampleAssignment(*store,insert.deviceId,2,file,48000,9).ok && !prepareSampleAssignment(*store,999,1,file,48000,9).ok,
        "undeclared slot and missing device refuse before import");
    check(callbackAllocations==0,"assigned, missing-file, cleared and restored sample processing allocate nothing");
    {
        audio::CallbackScope callback;
        const auto denied=prepareSampleClear(*store,insert.deviceId,1);const auto deniedCommit=commitSampleAssignment(*store,clear);
        check(!denied.ok && !deniedCommit.ok,"sample command preparation and commit refuse on callback before SQLite");
    }
    check(audio::callbackFileIo.load(std::memory_order_relaxed)==0,"all live processing and undo/redo perform no callback file IO");
}
#endif
void callbackRefusal() {
    bool refused=false;audio::CallbackScope callback;
    try{(void)restoreBuiltinSample(emptyBuiltinSample("org.adidaw.builtin.color-cab",1),48000);}catch(const std::exception&){refused=true;}
    check(refused,"sample preparation refuses on audio thread before IO");
}
}
int main(){try{
#if ADI_WITH_PD
oneShotLoadDefaults();
assignmentAndPlayback();
#endif
callbackRefusal();}catch(const std::exception& exception){countAllocations=false;check(false,exception.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
