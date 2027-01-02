// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/sample_slots.hpp"
#include "adi/drum_pad.hpp"
#include "chain_mix_fixture.hpp"
#include "adi/builtin_catalog.hpp"
#include "decode_test_cache.hpp"
#include "decode_test_trace.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "juce/builtin_host.hpp"
#include "juce/builtin_samples.hpp"
#include "adi/media/media_ops.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <stop_token>
#include <vector>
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
void drumPadSample() {
    test::TempDirectory directory{"sample_slots", "drum"};
    StoreError error{};
    auto store = Store::create(directory.path()/"song.adi",error);
    if (!store) throw std::runtime_error(toString(error));
    auto& db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'midi','Kit'),(2,'audio','Audio'),(9,'master','Main');"
            "INSERT INTO device_chains(id,track_id) VALUES(5,1);"
            "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(6,5,'Kit',1,'drum');");
    test::TempDirectory library{"sample_slots", "drum-library"};
    const std::array files{library.path()/"kick.wav"};
    writeSample(files.front());
    const auto drop = [&](int key) { return prepareDrumSamples(*store,1,6,key,files,48000,7,nullptr,40); };
    check(!drop(36).ok && !db.tableExists("rack_drum_chains"), "sample drop cannot upgrade the song format");
    if (!test::installDrumChains(*store)) throw std::runtime_error("missing Drum Rack tables");
    const auto head = OpJournal(*store).headSeq();
    const auto empty = [&] {
        return db.execAndGet("SELECT count(*) FROM rack_drum_chains").getInt()==0 &&
               db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 &&
               db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==0 &&
               db.execAndGet("SELECT count(*) FROM devices").getInt()==1;
    };
    check(!drop(-1).ok && !drop(128).ok && !prepareDrumSamples(*store,2,6,36,files,48000,7).ok &&
              !prepareDrumSamples(*store,1,77,36,files,48000,7).ok && empty(),
          "SC-295: refuse invalid notes, changed track and stale rack without writes");
    db.exec("UPDATE tracks SET locked=1 WHERE id=1");
    check(!drop(36).ok && empty(), "SC-295: a locked kit rejects samples");
    db.exec("UPDATE tracks SET locked=0 WHERE id=1");
    const auto ready = drop(36);
    check(ready.ok && ready.deviceId>40 && empty() && OpJournal(*store).headSeq()==head,
          "SC-295: prepare a mapped OneShot on an empty drum pad without writing to the song");
    if (!ready.ok) { std::printf("prepare pad: %s\n",ready.error.c_str()); return; }
    const auto loaded = [&] {
        return db.execAndGet("SELECT count(*) FROM device_chains c JOIN rack_drum_chains m ON m.chain_id=c.id "
                             "JOIN devices d ON d.chain_id=c.id JOIN plugin_refs p ON p.id=d.plugin_ref_id "
                             "JOIN plugin_state s ON s.device_id=d.id AND s.stream_role='sample:1' "
                             "WHERE c.parent_device_id=6 AND c.name='kick' AND m.receive_note=36 AND m.play_note=60 "
                             "AND p.uid='org.adidaw.builtin.oneshot'").getInt()==1;
    };
    const auto inserted = commitSampleAssignment(*store,ready);
    if (!inserted.ok) std::printf("commit pad: %s\n",inserted.error.c_str());
    check(inserted.ok && loaded(), "SC-295: pad drop binds the note, sample and instrument to the new chain");
    check(db.execAndGet("SELECT count(*) FROM media_files WHERE rel_path LIKE 'audio/%' AND abs_path_hint IS NULL").getInt() == 1 &&
              std::filesystem::exists(files.front()),
          "PD-17: the drum pad owns a copy and leaves the library sample in place");
    if (!inserted.ok) return;
    History history(*store);
    check(!commitSampleAssignment(*store,ready).ok && history.undo().ok && empty() && history.redo().ok && loaded(),
          "SC-295: refuse stale sample preparation, undo and redo the whole pad once");
    db.exec("INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) "
            "SELECT 80,chain_id,5,'Echo',1,'audio_effect' FROM rack_drum_chains WHERE receive_note=36;");
    const auto replacement = drop(36);
    check(replacement.ok && replacement.deviceId!=ready.deviceId && commitSampleAssignment(*store,replacement).ok &&
              loaded() && db.execAndGet("SELECT count(*) FROM devices WHERE id=80").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM rack_drum_chains").getInt()==1 && history.undo().ok && loaded(),
          "SC-295: replacing a drum keeps its chain, effects and mapping");

    const auto chain = db.execAndGet("SELECT chain_id FROM rack_drum_chains WHERE receive_note=36").getInt64();
    const auto builtin = [](const char* uid) {
        rows::PluginRef ref;
        ref.format="internal";
        ref.uid=uid;
        return ref;
    };
    const auto audioFx = builtin("org.adidaw.builtin.utility");
    const auto midiFx = builtin("org.adidaw.builtin.pitch");
    const DrumTarget pad{1,6,36};
    const auto fx = prepareDrumDevice(*store,pad,audioFx,100);
    check(fx.ok && fx.chainId==chain && fx.deviceId>100 && commitBuiltinInsert(*store,fx).ok,
          "SC-309: an audio effect dropped on the kick joins its chain");
    if (!fx.ok) return;
    const auto pitch = prepareDrumDevice(*store,pad,midiFx,100);
    const auto ordered = [&] {
        const auto order = adi::detail::deviceChainOrder(db,chain);
        return order.size()==4 && order[0].id==pitch.deviceId && order[1].id==ready.deviceId &&
               order[2].id==80 && order[3].id==fx.deviceId && loaded();
    };
    check(pitch.ok && commitBuiltinInsert(*store,pitch).ok && ordered(),
          "SC-309: place MIDI effects ahead of the instrument and audio effects after existing effects");
    check(!commitBuiltinInsert(*store,fx).ok && history.undo().ok && adi::detail::deviceChainOrder(db,chain).size()==3 &&
              history.redo().ok && ordered(), "SC-309: reject stale edits and undo and redo just the last effect");
    db.exec("INSERT INTO device_chains(id,parent_device_id,name,ord) VALUES(90,6,'Room',8);"
            "INSERT INTO rack_drum_chains(chain_id,is_return) VALUES(90,1);");
    const DrumTarget room{1,6,-1,90};
    rows::PluginRef hosted;
    hosted.format="clap";
    hosted.uid="test.drum.room";
    hosted.name="Room";
    hosted.subtype="effect";
    const auto reverb = prepareDrumDevice(*store,room,hosted);
    check(reverb.ok && reverb.chainId==90 && commitBuiltinInsert(*store,reverb).ok &&
              !prepareDrumDevice(*store,room,midiFx).ok && !prepareDrumDevice(*store,{1,6,-1,chain},audioFx).ok,
          "SC-309: only audio effects belong on a drum return");
    const auto start = prepareDrumDevice(*store,{1,6,37},audioFx);
    check(start.ok && commitBuiltinInsert(*store,start).ok &&
              db.execAndGet("SELECT count(*) FROM rack_drum_chains WHERE receive_note=37").getInt()==1 &&
              history.undo().ok && db.execAndGet("SELECT count(*) FROM rack_drum_chains WHERE receive_note=37").getInt()==0,
          "SC-309: an effect on an empty pad creates one mapped chain in the same Undo step");
    const auto audioRack = builtin("org.adidaw.rack.audio-effect");
    const auto instRack = builtin("org.adidaw.rack.instrument");
    const auto midiRack = builtin("org.adidaw.rack.midi-effect");
    const auto drumRack = builtin("org.adidaw.rack.drum");
    const auto padAudioRack = prepareDrumDevice(*store, pad, audioRack);
    const auto returnAudioRack = prepareDrumDevice(*store, room, audioRack);
    const auto padMidiRack = prepareDrumDevice(*store, pad, midiRack);
    const auto padDrumRack = prepareDrumDevice(*store, {1, 6, 39}, drumRack);
    check(padAudioRack.ok && returnAudioRack.ok && padMidiRack.ok && padDrumRack.ok &&
              !prepareDrumDevice(*store, room, instRack).ok && !prepareDrumDevice(*store, room, midiRack).ok &&
              !prepareDrumDevice(*store, room, drumRack).ok,
          "drum pads accept all Browser racks while drum returns accept Audio Effect Rack only");
    check(commitBuiltinInsert(*store, returnAudioRack).ok &&
              db.execAndGet("SELECT count(*) FROM devices WHERE id=" + std::to_string(returnAudioRack.deviceId) +
                            " AND chain_id=90 AND is_rack=1 AND rack_kind='audio_effect'").getInt() == 1 &&
              history.undo().ok,
          "Audio Effect Rack commits cleanly onto a drum return and undoes in one step");
    const auto padInstRack = prepareDrumDevice(*store, {1, 6, 38}, instRack);
    check(padInstRack.ok && commitBuiltinInsert(*store, padInstRack).ok &&
              db.execAndGet("SELECT count(*) FROM devices WHERE id=" + std::to_string(padInstRack.deviceId) +
                            " AND is_rack=1 AND rack_kind='instrument'").getInt() == 1 &&
              history.undo().ok,
          "Instrument Rack commits cleanly onto an empty drum pad and undoes in one step");
    db.exec("UPDATE tracks SET locked=1 WHERE id=1");
    check(!prepareDrumDevice(*store,pad,audioFx).ok && !prepareDrumDevice(*store,room,hosted).ok,
          "SC-309: a locked track rejects pad and return effects");
}

void drumKitSamples() {
    test::TempDirectory directory{"sample_slots","kit"};
    StoreError error{};
    auto store = Store::create(directory.path()/"kit.adi",error);
    if (!store || !test::installDrumChains(*store)) throw std::runtime_error("create drum kit project");
    auto& db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'midi','Kit'),(9,'master','Main');"
            "INSERT INTO device_chains(id,track_id) VALUES(5,1);"
            "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(6,5,'Kit',1,'drum');");
    const auto kick = directory.path()/"kick.wav";
    const auto snare = directory.path()/"snare.wav";
    writeSample(kick);
    {
        std::vector<float> hit(256,0.25f);
        audio::WavWriter writer(snare,48000,1,audio::WavFormat::Float32);
        writer.write(hit.data(),256);
        writer.close();
    }
    const auto drop = [&](int key, const auto& files) {
        return prepareDrumSamples(*store,1,6,key,files,48000,17);
    };
    const auto empty = [&] {
        return db.execAndGet("SELECT count(*) FROM rack_drum_chains").getInt()==0 &&
               db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 &&
               db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==0 &&
               db.execAndGet("SELECT count(*) FROM devices").getInt()==1;
    };
    const auto files = std::array{kick,snare,kick};
    const auto bad = std::array{kick,directory.path()/"missing.wav",snare};
    const auto head = OpJournal(*store).headSeq();
    check(!drop(126,files).ok && !drop(36,bad).ok && empty() && OpJournal(*store).headSeq()==head,
          "SC-309: a missing middle file or pad overflow cannot partially change the kit");
    const auto prepared = drop(125,files);
    check(prepared.ok && empty(), "SC-309: prepare the last three pads as one batch without writes");
    if (!prepared.ok) { std::printf("prepare kit: %s\n",prepared.error.c_str()); return; }
    const auto loaded = [&] {
        return db.execAndGet("SELECT group_concat(v,',') FROM (SELECT m.receive_note||':'||c.name AS v "
                             "FROM rack_drum_chains m JOIN device_chains c ON c.id=m.chain_id "
                             "JOIN devices d ON d.chain_id=c.id JOIN plugin_state s ON s.device_id=d.id "
                             "WHERE s.stream_role='sample:1' ORDER BY m.receive_note)").getString()=="125:kick,126:snare,127:kick" &&
               db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==1 &&
               db.execAndGet("SELECT count(*) FROM media_files").getInt()==2 &&
               db.execAndGet("SELECT count(DISTINCT state_hash) FROM plugin_state WHERE stream_role='sample:1'").getInt()==2;
    };
    const auto applied = commitSampleAssignment(*store,prepared);
    if (!applied.ok) std::printf("commit kit: %s\n",applied.error.c_str());
    check(applied.ok && loaded(), "SC-309: consecutive pads keep file order with shared content and distinct instruments");
    if (!applied.ok) return;
    History history(*store);
    check(history.undo().ok && empty() && OpJournal(*store).headSeq()==head && history.redo().ok && loaded(),
          "SC-309: Undo and Redo cover the entire sample batch");
    check(history.undo().ok && empty(), "SC-309: return to an empty rack before layering");
    const auto layer = [&](const auto& selection) {
        return prepareDrumSamples(*store,1,6,127,selection,48000,17,nullptr,40,true);
    };
    check(!layer(bad).ok && empty(), "SC-309: a missing middle layer cannot leave a nested rack behind");
    const auto stack = layer(files);
    check(stack.ok && empty(), "SC-309: Alt-drop can stack three files even on the last pad");
    if (!stack.ok) return;
    const auto layered = [&] {
        return db.execAndGet("SELECT count(*) FROM rack_drum_chains").getInt()==1 &&
               db.execAndGet("SELECT group_concat(v,',') FROM (SELECT c.name AS v FROM rack_drum_chains m "
                             "JOIN devices r ON r.chain_id=m.chain_id AND r.rack_kind='instrument' AND r.is_rack=1 "
                             "JOIN device_chains c ON c.parent_device_id=r.id JOIN devices d ON d.chain_id=c.id "
                             "JOIN plugin_state s ON s.device_id=d.id WHERE m.receive_note=127 AND m.play_note=60 "
                             "AND s.stream_role='sample:1' AND r.id>40 AND d.id>40 ORDER BY c.ord,c.id)").getString()
                   =="kick,snare,kick" &&
               db.execAndGet("SELECT count(*) FROM media_files").getInt()==2 &&
               db.execAndGet("SELECT count(*) FROM plugin_refs").getInt()==1;
    };
    const auto stacked = commitSampleAssignment(*store,stack);
    if (!stacked.ok) std::printf("layer kit: %s\n",stacked.error.c_str());
    check(stacked.ok && layered(), "SC-309: one Receive key owns an Instrument Rack with an instrument per sample");
    check(stacked.ok && history.undo().ok && empty() && history.redo().ok && layered(),
          "SC-309: Undo and Redo cover the nested rack, all layers and all media");
    if (!stacked.ok) return;

    rows::PluginRef effect;
    effect.format = "internal";
    effect.uid = "org.adidaw.builtin.utility";
    const auto tail = prepareDrumDevice(*store,{1,6,127},effect);
    check(tail.ok && commitBuiltinInsert(*store,tail).ok, "SC-309: add a downstream effect to the layered pad");
    if (!tail.ok) return;
    const auto single = drop(127,std::array{snare});
    const auto tailPresent = [&] {
        const auto order = adi::detail::deviceChainOrder(db,tail.chainId);
        return order.size()==2 && order.back().id==tail.deviceId;
    };
    check(single.ok && commitSampleAssignment(*store,single).ok && tailPresent() &&
              db.execAndGet("SELECT count(*) FROM devices WHERE rack_kind='instrument'").getInt()==0 &&
              db.execAndGet("SELECT count(*) FROM plugin_state WHERE stream_role='sample:1'").getInt()==1,
          "SC-309: a sample drop replaces the pad's nested instrument and keeps the effect after it");
    check(single.ok && history.undo().ok && tailPresent() &&
              db.execAndGet("SELECT count(*) FROM plugin_state WHERE stream_role='sample:1'").getInt()==3 &&
              history.redo().ok && tailPresent() &&
              db.execAndGet("SELECT count(*) FROM plugin_state WHERE stream_role='sample:1'").getInt()==1,
          "SC-309: Undo restores all layers and Redo returns to the single sample");
    check(!prepareBuiltinInsert(*store,"org.adidaw.builtin.oneshot",1).ok,
          "SC-309: replacing a pad never permits an ordinary track drop to erase its entire rack");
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
    check(store->db().execAndGet("SELECT count(*) FROM media_files WHERE rel_path LIKE 'audio/%'").getInt() == 1,
          "PD-17: a new sample instrument keeps a local copy");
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
    const auto oldHead=OpJournal(*store).headSeq();const auto prepared=prepareSampleAssignment(*store,insert.deviceId,1,file,48000,7,nullptr,{},false);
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
    writeSample(file);const auto again=prepareSampleAssignment(*store,insert.deviceId,1,file,48000,8,nullptr,{},false);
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
    {
        const auto blobsBefore = db.execAndGet("SELECT count(*) FROM state_blobs").getInt();
        dsp::ColorCabOptions changed{};
        changed.gamma = 0.75;
        db.exec("UPDATE tracks SET locked=1 WHERE id=1");
        check(!prepareSampleAssignment(*store, insert.deviceId, 1, file, 48000, 10, nullptr, {}, false).ok &&
                  !prepareSampleClear(*store, insert.deviceId, 1).ok &&
                  !prepareColorCabDesign(*store, insert.deviceId, changed, 48000).ok &&
                  db.execAndGet("SELECT count(*) FROM state_blobs").getInt() == blobsBefore,
              "a locked track rejects sample assignment, clear and Color Cab design edits without writing blobs");
        db.exec("UPDATE tracks SET locked=0 WHERE id=1;"
                "INSERT INTO tracks(id,kind,name,locked) VALUES(10,'group','Group',1);"
                "UPDATE tracks SET parent_id=10 WHERE id=1;");
        check(!prepareSampleAssignment(*store, insert.deviceId, 1, file, 48000, 10, nullptr, {}, false).ok &&
                  !prepareSampleClear(*store, insert.deviceId, 1).ok &&
                  !prepareColorCabDesign(*store, insert.deviceId, changed, 48000).ok,
              "a locked enclosing group rejects sample assignment, clear and Color Cab design edits");
        db.exec("UPDATE tracks SET parent_id=NULL,frozen=1 WHERE id=1; DELETE FROM tracks WHERE id=10;");
        check(!prepareSampleAssignment(*store, insert.deviceId, 1, file, 48000, 10, nullptr, {}, false).ok &&
                  !prepareSampleClear(*store, insert.deviceId, 1).ok &&
                  !prepareColorCabDesign(*store, insert.deviceId, changed, 48000).ok &&
                  db.execAndGet("SELECT count(*) FROM state_blobs").getInt() == blobsBefore,
              "a frozen track rejects sample edits before staging or writing state blobs");
        db.exec("UPDATE tracks SET frozen=0 WHERE id=1;");
    }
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
void assignmentCancellation() {
    test::TempDirectory directory{"sample_slots", "cancel"};
    StoreError error{};
    auto store = Store::create(directory.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio'),(2,'midi','Keys'),(9,'master','Main')");
    const auto insert = prepareBuiltinInsert(*store, "org.adidaw.builtin.color-cab", 1);
    check(commitBuiltinInsert(*store, insert).ok, "insert Color Cab for cancellation check");
    const auto encoded = directory.path() / "source-8bit.wav";
    test::writeDecodeFixture(encoded, 4096);
    std::stop_source midStop;
    int checkpoints = 0;
    audio::DecodeCacheHooks hooks{};
    hooks.checkpoint = [&] { ++checkpoints; midStop.request_stop(); };
    audio::DecodeCache cancellable(directory.path() / "decoded-cancel", {32u << 20, 0}, hooks);
    const auto stopped = prepareSampleAssignment(*store, insert.deviceId, 1, encoded, 48000, 10,
                                                 &cancellable, {}, true, midStop.get_token());
    check(!stopped.ok && checkpoints == 1 && cancellable.entries().empty(),
          "prepareSampleAssignment interrupts media::prepareImport decoding when stop_token fires");
    // Evict the cache right after prepareImport finishes so sample_slots' own cache->playable(source, stop) decodes.
    {
        audio::DecodeCache seedCache(directory.path() / "decoded-seed", {32u << 20, 0});
        OpRequest seedOp;
        const auto seeded = media::prepareImport(*store, encoded, 10, 10, seedOp, &seedCache);
        check(seeded.ok && OpJournal(*store).commit(seedOp).ok,
              "seed existing media row before testing second-stage sample-slot decode cancellation");
        std::stop_source secondStop;
        bool evicted = false;
        int secondCheckpoints = 0;
        audio::DecodeCacheHooks secondHooks{};
        secondHooks.checkpoint = [&] {
            if (evicted) {
                ++secondCheckpoints;
                secondStop.request_stop();
            }
        };
        audio::DecodeCache secondCache(directory.path() / "decoded-second", {32u << 20, 0}, secondHooks);
        test::EvictOnMediaRow traceState{&secondCache, &evicted};
        struct ClearTrace {
            sqlite3* handle;
            ~ClearTrace() { sqlite3_trace_v2(handle, 0, nullptr, nullptr); }
        } clearTrace{store->db().getHandle()};
        sqlite3_trace_v2(store->db().getHandle(), SQLITE_TRACE_STMT, test::evictCacheOnMediaRow, &traceState);
        const auto stoppedSecond = prepareSampleAssignment(*store, insert.deviceId, 1, encoded, 48000, 11,
                                                           &secondCache, {}, true, secondStop.get_token());
        check(!stoppedSecond.ok && evicted && secondCheckpoints == 1 && secondCache.entries().empty(),
              "prepareSampleAssignment interrupts second-stage cache->playable(source, stop) mid-decode");
    }
    {
        std::stop_source instStop;
        int instCheckpoints = 0;
        audio::DecodeCacheHooks instHooks{};
        instHooks.checkpoint = [&] { ++instCheckpoints; instStop.request_stop(); };
        audio::DecodeCache instCache(directory.path() / "decoded-inst", {32u << 20, 0}, instHooks);
        const auto stoppedInstrument = prepareSampleInstrument(*store, 2, encoded, 48000, 12,
                                                               &instCache, 0, "org.adidaw.builtin.oneshot",
                                                               true, instStop.get_token());
        check(!stoppedInstrument.ok && instCheckpoints == 1 && instCache.entries().empty(),
              "prepareSampleInstrument interrupts non-native decoding mid-decode");
    }
    {
        if (!test::installDrumChains(*store)) throw std::runtime_error("missing Drum Rack tables");
        store->db().exec("INSERT INTO device_chains(id,track_id) VALUES(50,2);"
                         "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(60,50,'Kit',1,'drum');");
        std::stop_source drumStop;
        int drumCheckpoints = 0;
        audio::DecodeCacheHooks drumHooks{};
        drumHooks.checkpoint = [&] { ++drumCheckpoints; drumStop.request_stop(); };
        audio::DecodeCache drumCache(directory.path() / "decoded-drum", {32u << 20, 0}, drumHooks);
        const std::array files{encoded, encoded};
        const auto stoppedDrum = prepareDrumSamples(*store, 2, 60, 36, files, 48000, 13,
                                                    &drumCache, 0, false, true, drumStop.get_token());
        check(!stoppedDrum.ok && drumCheckpoints == 1 && drumCache.entries().empty(),
              "prepareDrumSamples interrupts non-native decoding mid-decode");
    }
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
drumPadSample();
drumKitSamples();
oneShotLoadDefaults();
assignmentAndPlayback();
assignmentCancellation();
#endif
callbackRefusal();}catch(const std::exception& exception){countAllocations=false;check(false,exception.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
