// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/device_copy.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include "midi_destinations_fixture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <limits>
#include <stdexcept>
namespace {
using namespace adi;
int checks=0,failures=0;
void check(bool ok,const char* what){++checks;if(!ok){++failures;std::printf("FAIL %s\n",what);}}
struct Fixture {
    test::TempDirectory temporary{"device_copy","stored"};
    std::unique_ptr<Store> store;
    std::string hash;
    Fixture() {
        StoreError error{};store=Store::create(temporary.path()/"song.adi",error);
        if(!store)throw std::runtime_error(toString(error));
        auto& db=store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(2,'audio','Destination')");
        db.exec("INSERT INTO device_chains(id,track_id,name) VALUES(10,1,'Source chain'),(20,2,'Destination')");
        db.exec("INSERT INTO plugin_refs(id,format,uid,vendor,name,version,subtype,path_hint,is_shell,shell_id) VALUES(30,'clap','test.uid','Vendor','Original','1.2','effect','not-loaded.clap',1,0)");
        db.exec("INSERT INTO remote_hosts(id,name,host,port) VALUES(50,'LAN','localhost',55000)");
        db.exec("INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name,enabled,is_rack,rack_kind,preset_name,latency_samples,remote_host_id,always_process,missing) VALUES(40,10,9223372036854775806,30,'Renamed',0,0,NULL,'Preset',5000000000,50,1,1),"
            "(51,20,5,30,'Before',1,0,NULL,'',0,NULL,0,0),(52,20,5,30,'Target',1,0,NULL,'',0,NULL,0,0),(53,20,9,30,'After',1,0,NULL,'',0,NULL,0,0)");
        db.exec("INSERT INTO plugin_params(device_id,param_id,name,normalized_value,real_value,display,unit,flags) VALUES(40,'tone','Tone',0,NULL,'Zero','Hz',9223372036854775806)");
        const std::vector<std::byte> bytes={std::byte{0},std::byte{255},std::byte{1}};
        hash=media::blake3Bytes(bytes).hex;
        SQLite::Statement blob(db,"INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
        blob.bind(1,hash);blob.bind(2,bytes.data(),static_cast<int>(bytes.size()));blob.bind(3,static_cast<std::int64_t>(bytes.size()));blob.exec();
        SQLite::Statement state(db,"INSERT INTO plugin_state(device_id,stream_role,state_hash,format_hint) VALUES(40,'state',?,'opaque')");
        state.bind(1,hash);state.exec();
        db.exec("INSERT INTO device_panels(device_id) VALUES(40);INSERT INTO device_panel_params(device_id,ord,param_id) VALUES(40,1,'unknown'),(40,0,'tone')");
        db.exec("INSERT INTO device_expression_routes(device_id,route) VALUES(40,'mpe_midi')");
    }
};
void reads() {
    Fixture f;auto& db=f.store->db();const auto before=db.execAndGet("SELECT count(*) FROM ops").getInt();
    const auto copy=readDeviceCopy(*f.store,40);
    check(copy.ok && !copy.hasNestedChains && copy.insert.at("id")==40 && copy.insert.at("chain")==10,"read captures native device identity without a live host");
    check(copy.insert.at("ord")==std::numeric_limits<std::int64_t>::max()-1 && copy.insert.at("latency")==5000000000LL,"read retains full 64-bit native order and latency");
    check(copy.insert.at("name")=="Renamed" && copy.insert.at("enabled")==false && copy.insert.at("always")==true && copy.insert.at("missing")==true && copy.insert.at("preset")=="Preset","device state flags and user name are distinct from plug-in metadata");
    check(copy.reference && copy.reference->id==30 && copy.reference->uid=="test.uid" && copy.reference->format=="clap" &&
          copy.reference->name=="Original" && copy.reference->pathHint=="not-loaded.clap" && copy.reference->isShell && copy.reference->shellId==0,"read includes the referenced plug-in metadata and explicit shell zero");
    check(copy.insert.at("rackKind").is_null() && copy.insert.at("remoteHost")==50,"native nullable rack and remote host metadata are retained");
    check(copy.insert.at("params")[0].at("norm")==0 && copy.insert.at("params")[0].at("real").is_null() &&
          copy.insert.at("params")[0].at("flags")==std::numeric_limits<std::int64_t>::max()-1,"stored params preserve zero, absent real value and full-width flags");
    check(copy.insert.at("state")[0].at("hash")==f.hash && copy.insert.at("state")[0].at("hint")=="opaque" &&
          f.store->getStateBlob(f.hash)->size()==3,"copy carries state hashes without inlining opaque pool bytes");
    check(copy.insert.at("panel")==Payload::array({"tone","unknown"}) && copy.insert.at("route")=="mpe_midi","configured panel order and expression route are readable");
    check(db.execAndGet("SELECT count(*) FROM ops").getInt()==before,"copy read appends no op");
    check(!readDeviceCopy(*f.store,999).ok,"missing device is refused");
    StoreError error{};auto readonly=Store::open(f.temporary.path()/"song.adi",error,true);
    check(readonly && readDeviceCopy(*readonly,40).ok,"read-only project supports device inspection");
    auto refused=prepareDevicePaste(*readonly,copy,70,20,52);
    check(!refused.ok,"read-only project refuses paste preparation");
    OpRequest edit;edit.opType="device.setParam";edit.payload={{"dev",40},{"param","tone"},{"norm",0.75}};
    check(OpJournal(*f.store).commit(edit).ok && readDeviceCopy(*f.store,40).insert.at("params")[0].at("norm")==0.75 &&
          copy.insert.at("params")[0].at("norm")==0,"new read reflects journal edit while retained clipboard remains immutable");
}
void pluginMpeZone() {
    Fixture f;
    auto& db = f.store->db();
    const auto set = [&](const char* zone, int count) {
        OpRequest request;
        request.opType = "device.setMpeZone";
        request.payload = {{"dev", 40}, {"mpeZone", zone}, {"mpeMembers", count}};
        return OpJournal(*f.store).commit(request).ok;
    };
    check(!set("upper", 3), "SC-406: a plain song cannot write an MPE zone");
    test::installDeviceMpeZones(*f.store);
    check(!set("upper", 0) && !set("lower", 16) && !set("middle", 1) && set("upper", 3),
          "SC-406: only a legal manager and member range are stored");
    const auto copy = readDeviceCopy(*f.store, 40);
    const auto pasted = commitDevicePaste(*f.store, prepareDevicePaste(*f.store, copy, 70, 20, 52));
    check(pasted.ok && db.execAndGet("SELECT count(*) FROM device_mpe_zones WHERE device_id=70 "
                                     "AND zone='upper' AND members=3").getInt() == 1,
          "SC-406: a copied plug-in carries its upper zone and three member channels");
    check(History(*f.store).undo().ok && db.execAndGet("SELECT count(*) FROM device_mpe_zones").getInt() == 1 &&
          History(*f.store).redo().ok && db.execAndGet("SELECT count(*) FROM device_mpe_zones").getInt() == 2,
          "SC-406: the independent zone follows Undo and Redo of device paste");
    Fixture plain;
    check(!prepareDevicePaste(*plain.store, copy, 71, 20, 52).ok,
          "SC-406: the device clipboard still refuses a foreign state pool");
    check(set("lower", 15), "SC-406: change the source zone independently");
    f.store.reset();
    StoreError error{};
    f.store = Store::open(f.temporary.path() / "song.adi", error);
    if (!f.store) throw std::runtime_error(toString(error));
    auto& reopened = f.store->db();
    check(reopened.execAndGet("SELECT members FROM device_mpe_zones WHERE device_id=70").getInt() == 3 &&
          reopened.execAndGet("SELECT members FROM device_mpe_zones WHERE device_id=40").getInt() == 15 &&
          History(*f.store).undo().ok &&
          reopened.execAndGet("SELECT count(*) FROM device_mpe_zones WHERE zone='upper' AND members=3").getInt() == 2,
          "SC-406: the source and its copy reopen independently and Undo restores the exact prior zone");
}

void hostedAxes() {
    Fixture f;
    auto& db = f.store->db();
    const Payload axes = Payload::array({"tone", "gain"});
    const auto set = [&](Payload params, Payload choices) {
        OpRequest op;
        op.opType = "device.setPanel";
        op.payload = {{"dev", 51}, {"params", std::move(params)}, {"axes", std::move(choices)}};
        return OpJournal(*f.store).commit(op).ok;
    };
    check(!set(nullptr, axes), "SC-326: an older format cannot silently accept a choice it will lose");
    const auto ddl = std::filesystem::path(__FILE__).parent_path().parent_path() /
                     "docs/format/pending/device-panel-axes-1.46.sql";
    std::ifstream sql(ddl);
    const std::string migration{std::istreambuf_iterator<char>{sql}, {}};
    if (migration.empty()) { check(false, "SC-326: missing staged axis migration"); return; }
    db.exec(migration);
    const auto read = [&](int id) {
        return readDeviceCopy(*f.store, id).insert.value("axes", Payload(nullptr));
    };
    db.exec("INSERT INTO plugin_refs(id,format,uid) VALUES(31,'internal','org.adidaw.builtin.utility');"
            "UPDATE devices SET plugin_ref_id=31 WHERE id=51");
    check(!set(nullptr, axes) && read(51).is_null(), "SC-326: only hosted devices can own axis choices");
    db.exec("UPDATE devices SET plugin_ref_id=30 WHERE id=51");
    check(!set(nullptr, {"gain", "gain"}) && !set(nullptr, {"gain", ""}) && !set(nullptr, {"gain"}),
          "SC-326: axes are two distinct valid IDs or unassigned");
    check(set(nullptr, {nullptr, "gain"}) && read(51) == Payload::array({nullptr, "gain"}),
          "SC-326: Y may be assigned first");
    check(set(nullptr, axes) && read(51) == axes && !readDeviceCopy(*f.store, 51).insert.contains("panel"),
          "SC-326: assigning both axes leaves a default panel at its default");
    History history(*f.store);
    check(history.undo().ok && read(51) == Payload::array({nullptr, "gain"}) && history.redo().ok &&
              read(51) == axes, "SC-326: Undo and Redo restore the previous chooser values");
    const auto copy = readDeviceCopy(*f.store, 51);
    const auto paste = prepareDevicePaste(*f.store, copy, 70, 20, 52);
    check(paste.ok && commitDevicePaste(*f.store, paste).ok && read(70) == axes,
          "SC-326: duplicate copies both axis choices to the new device");
    OpRequest remove;
    remove.opType = "device.remove";
    remove.payload = {{"id", 51}};
    check(OpJournal(*f.store).commit(remove).ok &&
              db.execAndGet("SELECT count(*) FROM device_panel_axes WHERE device_id=51").getInt() == 0 &&
              history.undo().ok && read(51) == axes && read(70) == axes,
          "SC-326: device deletion and its Undo leave the duplicate independent");
    OpRequest configure;
    configure.opType = "device.setPanel";
    configure.payload = {{"dev", 51}, {"params", Payload::array({"gain"})}};
    check(OpJournal(*f.store).commit(configure).ok && read(51) == Payload::array({nullptr, "gain"}) &&
              history.undo().ok && read(51) == axes, "SC-326: removing a control clears only its axis, reversibly");
    check(set(nullptr, nullptr) && read(51).is_null() && read(70) == axes,
          "SC-326: clearing axes leaves no stored choice");
}

void pasteAndUndo() {
    Fixture f;auto& db=f.store->db();const auto copy=readDeviceCopy(*f.store,40);
    const auto prepared=prepareDevicePaste(*f.store,copy,70,20,52);
    check(prepared.ok && prepared.options.expectHead && !prepared.options.expectHead->has_value(),"paste captures an expected empty undo root");
    const auto result=commitDevicePaste(*f.store,prepared);
    if(!result.ok)std::printf("paste: %s\n",result.error.c_str());
    check(result.ok,"ordered paste commits its moves and insertion as one batch");
    check(db.execAndGet("SELECT group_concat(id,',') FROM (SELECT id FROM devices WHERE chain_id=20 ORDER BY ord,id)").getString()=="51,70,52,53","paste is immediately before the selected device, including legacy order ties");
    const auto pasted=readDeviceCopy(*f.store,70);
    check(pasted.ok && pasted.insert.at("params")==copy.insert.at("params") && pasted.insert.at("state")==copy.insert.at("state") &&
          pasted.insert.at("panel")==copy.insert.at("panel") && pasted.insert.at("route")==copy.insert.at("route"),"pasted device has exact stored params, state hashes, panel and route");
    check(pasted.insert.at("latency")==5000000000LL && pasted.insert.at("remoteHost")==50,"paste preserves full-width fields and remote host reference");
    check(History(*f.store).undo().ok && db.execAndGet("SELECT count(*) FROM devices WHERE id=70").getInt()==0 &&
          db.execAndGet("SELECT ord FROM devices WHERE id=51").getInt64()==5 &&
          db.execAndGet("SELECT ord FROM devices WHERE id=52").getInt64()==5 &&
          db.execAndGet("SELECT ord FROM devices WHERE id=53").getInt64()==9,"one undo removes the copy and restores every exact original order value");
    check(History(*f.store).redo().ok && readDeviceCopy(*f.store,70).insert.at("params")==copy.insert.at("params"),"redo uses captured identity and stored values");
    const auto append=prepareDevicePaste(*f.store,copy,71,20);
    check(append.ok && commitDevicePaste(*f.store,append).ok &&
          db.execAndGet("SELECT id FROM devices WHERE chain_id=20 ORDER BY ord DESC,id DESC LIMIT 1").getInt64()==71,"null selection appends to the chosen chain");
}
void deviceRolePlacement() {
    Fixture fixture;
    auto &store = *fixture.store;
    auto &db = store.db();
    db.exec("UPDATE tracks SET kind='midi';"
            "INSERT INTO tracks(id,kind,name) VALUES(3,'audio','Audio'),(4,'midi','MIDI');"
            "INSERT INTO device_chains(id,track_id,name) VALUES(21,3,'Audio chain');"
            "INSERT INTO plugin_refs(id,format,uid,subtype) VALUES"
            "(31,'clap','test.instrument','instrument'),(32,'clap','test.midi','midi_effect');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
            "(41,10,0,31,'Instrument'),(42,10,-1,32,'MIDI effect');"
            "UPDATE devices SET plugin_ref_id=32 WHERE id=51;"
            "UPDATE devices SET plugin_ref_id=31 WHERE id=52;");
    const auto ids = [&] {
        return db.execAndGet("SELECT group_concat(id,',') FROM "
                             "(SELECT id FROM devices WHERE chain_id=20 ORDER BY ord,id)").getString();
    };
    const auto audioEffect = readDeviceCopy(store, 40);
    const auto midiEffect = readDeviceCopy(store, 42);
    const auto instrument = readDeviceCopy(store, 41);
    const auto audioPaste = prepareDevicePaste(store, audioEffect, 70, 20, 52);
    check(audioPaste.ok && commitDevicePaste(store, audioPaste).ok && ids() == "51,52,70,53",
          "SC-284: pasting an audio effect at an instrument lands after it");
    const auto midiPaste = prepareDevicePaste(store, midiEffect, 71, 20, 53);
    check(midiPaste.ok && commitDevicePaste(store, midiPaste).ok && ids() == "51,71,52,70,53",
          "SC-284: pasting a MIDI effect at an audio effect lands before the instrument");
    const auto head = OpJournal(store).headSeq();
    const auto duplicate = prepareDevicePaste(store, readDeviceCopy(store, 52), 72, 20, 70);
    check(!duplicate.ok && duplicate.error.find("already has an instrument") != std::string::npos &&
              !prepareDevicePaste(store, instrument, 72, 21).ok &&
              !prepareDevicePasteForTrack(store, midiEffect, 72, 3).ok && OpJournal(store).headSeq() == head,
          "SC-284: an instrument cannot be duplicated in its chain or pasted onto audio; MIDI effects also need MIDI tracks");
    const auto synthPaste = prepareDevicePasteForTrack(store, instrument, 72, 4);
    check(synthPaste.ok && commitDevicePaste(store, synthPaste).ok &&
              db.execAndGet("SELECT track_id FROM device_chains JOIN devices ON devices.chain_id=device_chains.id "
                           "WHERE devices.id=72").getInt64() == 4 &&
              History(store).undo().ok && OpJournal(store).headSeq() == head &&
              db.execAndGet("SELECT count(*) FROM device_chains WHERE track_id=4").getInt() == 0,
          "SC-284: a copied instrument can still be pasted onto an empty MIDI track and undone in one step");
}
void refusals() {
    Fixture f;auto& db=f.store->db();const auto copy=readDeviceCopy(*f.store,40);
    check(!prepareDevicePaste(*f.store,copy,40,20).ok && !prepareDevicePaste(*f.store,copy,51,20).ok,"paste refuses source identity and occupied IDs");
    check(!prepareDevicePaste(*f.store,copy,70,999).ok && !prepareDevicePaste(*f.store,copy,70,20,40).ok,"paste refuses missing chain and selection in another chain");
    for(const char* field:{"remoteHost","flags"}) {
        auto invalid=copy;
        if(std::string(field)=="flags")invalid.insert["params"][0]["flags"]=std::numeric_limits<std::uint64_t>::max();
        else invalid.insert[field]=std::numeric_limits<std::uint64_t>::max();
        const auto invalidPaste=prepareDevicePaste(*f.store,invalid,70,20,52);
        const auto refusedInteger=commitDevicePaste(*f.store,invalidPaste);
        check(!refusedInteger.ok && db.execAndGet("SELECT count(*) FROM devices WHERE id=70").getInt()==0 &&
              db.execAndGet("SELECT ord FROM devices WHERE id=51").getInt64()==5,"out-of-range integers roll back insertion and all earlier order moves");
    }
    const auto prepared=prepareDevicePaste(*f.store,copy,70,20,52);
    OpRequest rename;rename.opType="device.rename";rename.payload={{"id",40},{"name","Newer"}};
    check(OpJournal(*f.store).commit(rename).ok,"intervening edit fixture");
    const auto stale=commitDevicePaste(*f.store,prepared);
    check(!stale.ok && stale.stale && db.execAndGet("SELECT count(*) FROM devices WHERE id=70").getInt()==0 &&
          db.execAndGet("SELECT ord FROM devices WHERE id=51").getInt64()==5,"stale paste refuses all order changes and insertion");
    Fixture other;check(!prepareDevicePaste(*other.store,copy,70,20).ok,"clipboard cannot confuse state pools or plug-in refs from another project");
    db.exec("UPDATE devices SET is_rack=1,rack_kind='audio_effect',remote_host_id=NULL WHERE id=40");
    db.exec("INSERT INTO device_chains(id,parent_device_id,name) VALUES(60,40,'Nested')");
    const auto rack=readDeviceCopy(*f.store,40);
    check(rack.ok && rack.hasNestedChains && rack.insert.at("rackKind")=="audio_effect" && rack.insert.at("remoteHost").is_null(),"reader exposes rack metadata and nested-chain limitation");
    const auto refused=prepareDevicePaste(*f.store,rack,70,20);
    check(!refused.ok && refused.error.find("nested chain image")!=std::string::npos,"nested rack copy refuses rather than dropping its contents");
}
void reusedReferenceIds() {
    Fixture f;auto& db=f.store->db();const auto copy=readDeviceCopy(*f.store,40);
    check(copy.remoteHost && copy.remoteHost->id==50 && copy.remoteHost->host=="localhost" &&
          copy.remoteHost->port==55000 && copy.remoteHost->protocol=="audiogridder","clipboard captures remote endpoint identity without opening it");
    // Simulates ID reuse after undoing the original reference creation.
    db.exec("UPDATE plugin_refs SET uid='different.plugin' WHERE id=30");
    const auto wrong=prepareDevicePaste(*f.store,copy,70,20);
    check(!wrong.ok && wrong.error.find("identity changed")!=std::string::npos,"same project and row ID cannot select a different plug-in from an old clipboard");
    db.exec("UPDATE plugin_refs SET uid='test.uid',name='Updated label',path_hint='moved.clap' WHERE id=30");
    check(prepareDevicePaste(*f.store,copy,70,20).ok,"plug-in label and binary relocation keep the same identity");
    db.exec("UPDATE remote_hosts SET host='other-machine' WHERE id=50");
    const auto remote=prepareDevicePaste(*f.store,copy,70,20);
    check(!remote.ok && remote.error.find("identity changed")!=std::string::npos,"reused remote endpoint ID cannot redirect a copied device");
    db.exec("UPDATE remote_hosts SET host='localhost',name='New label' WHERE id=50");
    check(prepareDevicePaste(*f.store,copy,70,20).ok,"remote endpoint label does not change its identity");
}

void emptyTrack(Fixture &f) {
    f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(3,'audio','Empty')");
}
void pasteToEmptyTrack() {
    Fixture f;
    emptyTrack(f);
    auto &db = f.store->db();
    const auto copy = readDeviceCopy(*f.store, 40);
    const auto before = digestProject(*f.store).text;
    const auto prepared = prepareDevicePasteForTrack(*f.store, copy, 70, 3);
    check(prepared.ok && prepared.chainId == 21 && prepared.requests.size() == 2 &&
              prepared.requests.front().opType == "chain.create" &&
              prepared.requests.back().opType == "device.insert",
          "track paste stages the missing chain before the device");
    check(digestProject(*f.store).text == before &&
              db.execAndGet("SELECT count(*) FROM ops").getInt() == 0,
          "track paste preparation changes neither project nor journal");
    const auto result = commitDevicePaste(*f.store, prepared);
    check(result.ok &&
              db.execAndGet("SELECT count(*) FROM device_chains WHERE id=21 AND track_id=3 AND "
                            "ord=0 AND name='Devices'")
                      .getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM devices WHERE id=70 AND chain_id=21 AND ord=0")
                      .getInt() == 1,
          "one commit creates a real destination chain and its pasted device");
    check(db.execAndGet("SELECT count(*) FROM ops").getInt() == 2 &&
              db.execAndGet("SELECT count(DISTINCT txn_id) FROM ops").getInt() == 1,
          "chain creation and device insertion share one undo transaction");
    const auto pasted = readDeviceCopy(*f.store, 70);
    check(pasted.ok && copy.ok && pasted.insert.at("params") == copy.insert.at("params") &&
              pasted.insert.at("state") == copy.insert.at("state") &&
              pasted.insert.at("panel") == copy.insert.at("panel") &&
              pasted.insert.at("route") == copy.insert.at("route"),
          "empty-track paste retains exact parameter/state/panel/route bytes");
    check(History(*f.store).undo().ok && digestProject(*f.store).text == before &&
              db.execAndGet("SELECT count(*) FROM device_chains WHERE track_id=3").getInt() == 0,
          "one undo restores the exact project with no destination chain");
    const auto redone = History(*f.store).redo();
    const auto again = readDeviceCopy(*f.store, 70);
    check(redone.ok && again.ok && pasted.ok && again.insert == pasted.insert,
          "redo restores the same chain identity and stored device image");
    check(!commitDevicePaste(*f.store, prepared).ok &&
              db.execAndGet("SELECT count(*) FROM device_chains WHERE track_id=3").getInt() == 1,
          "a completed track packet cannot create a second chain");
}
void appendToTrackAndSubmitPacket() {
    Fixture f;
    const auto copy = readDeviceCopy(*f.store, 40);
    OpRequest rename;
    rename.opType = "device.rename";
    rename.payload = {{"id", 40}, {"name", "Changed after copy"}};
    check(OpJournal(*f.store).commit(rename).ok, "track append captures a non-root undo head");
    const auto before = digestProject(*f.store).text;
    const auto prepared = prepareDevicePasteForTrack(*f.store, copy, 70, 2);
    check(prepared.ok && prepared.chainId == 20 &&
              std::none_of(prepared.requests.begin(), prepared.requests.end(),
                           [](const auto &op) { return op.opType == "chain.create"; }),
          "track paste reuses the existing top-level chain");
    check(OpJournal(*f.store).commit(prepared.requests).ok &&
              f.store->db()
                      .execAndGet("SELECT group_concat(id,',') FROM (SELECT id FROM devices WHERE "
                                  "chain_id=20 ORDER BY ord,id)")
                      .getString() == "51,52,53,70",
          "ordinary outside-engine submission carries the complete prepared append");
    check(History(*f.store).undo().ok && digestProject(*f.store).text == before,
          "undo of a track append retains its original chain and exact tied orders");
}
void topLevelTrackChainChoice() {
    Fixture f;
    f.store->db().exec("INSERT INTO device_chains(id,track_id,ord,name) VALUES(25,2,-1,'First')");
    const auto before = digestProject(*f.store).text;
    const auto prepared = prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 2);
    check(
        prepared.ok && prepared.chainId == 25 && commitDevicePaste(*f.store, prepared).ok &&
            f.store->db()
                    .execAndGet("SELECT count(*) FROM devices WHERE id=70 AND chain_id=25")
                    .getInt() == 1 &&
            f.store->db()
                    .execAndGet("SELECT count(*) FROM devices WHERE chain_id=20 AND ord=5")
                    .getInt() == 2,
        "track append chooses the first top-level chain by order and leaves its sibling untouched");
    check(History(*f.store).undo().ok && digestProject(*f.store).text == before,
          "undo retains both pre-existing top-level chains");
}
void fullWidthTrackChainIdentity() {
    Fixture f;
    emptyTrack(f);
    SQLite::Statement last(f.store->db(), "INSERT INTO device_chains(id,track_id) VALUES(?,1)");
    last.bind(1, std::numeric_limits<std::int64_t>::max() - 1);
    last.exec();
    const auto before = digestProject(*f.store).text;
    const auto prepared = prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
    check(prepared.ok && prepared.chainId == std::numeric_limits<std::int64_t>::max() &&
              commitDevicePaste(*f.store, prepared).ok,
          "track paste keeps a chain identity at the full int64 boundary");
    check(History(*f.store).undo().ok && digestProject(*f.store).text == before,
          "undo of a full-width chain identity restores the exact project");
}
void staleTrackPacket(Fixture &f, const PreparedDevicePaste &prepared, const char *label) {
    const auto before = digestProject(*f.store).text;
    const auto ops = f.store->db().execAndGet("SELECT count(*) FROM ops").getInt64();
    const auto result = commitDevicePaste(*f.store, prepared);
    check(!result.ok && result.stale && digestProject(*f.store).text == before &&
              f.store->db().execAndGet("SELECT count(*) FROM ops").getInt64() == ops,
          label);
}
void trackPasteGuards() {
    {
        Fixture f;
        emptyTrack(f);
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        f.store->db().exec("INSERT INTO device_chains(id,track_id,name) VALUES(99,3,'External')");
        staleTrackPacket(f, prepared,
                         "same-head added destination chain refuses the staged empty-chain packet");
    }
    {
        Fixture f;
        emptyTrack(f);
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        f.store->db().exec("UPDATE tracks SET name='Changed' WHERE id=3");
        staleTrackPacket(f, prepared,
                         "same-head changed destination track refuses before chain creation");
    }
    {
        Fixture f;
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 2);
        f.store->db().exec("UPDATE devices SET ord=17 WHERE id=53");
        staleTrackPacket(f, prepared,
                         "same-head destination order edit is not overwritten by captured moves");
    }
    {
        Fixture f;
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 2);
        f.store->db().exec("INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) "
                           "VALUES(100,20,7,30,'External')");
        staleTrackPacket(f, prepared,
                         "same-head inserted destination device is covered by the row-set guard");
    }
    {
        Fixture f;
        emptyTrack(f);
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        f.store->db().exec(
            "INSERT OR REPLACE INTO device_chains(id,track_id,name) VALUES(21,1,'Occupied')");
        staleTrackPacket(
            f, prepared,
            "reserved chain identity reuse is a stale-target refusal without partial rows");
    }
    {
        Fixture f;
        emptyTrack(f);
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        f.store->db().exec(
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(70,10,0,30,'Reused')");
        staleTrackPacket(f, prepared,
                         "same-head new device identity reuse refuses before any chain write");
    }
    {
        Fixture f;
        emptyTrack(f);
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        f.store->db().exec("UPDATE plugin_refs SET uid='different.plugin' WHERE id=30");
        staleTrackPacket(
            f, prepared,
            "same-head plug-in reference reuse cannot redirect a prepared track paste");
    }
    {
        Fixture f;
        emptyTrack(f);
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        OpRequest change;
        change.opType = "device.rename";
        change.payload = {{"id", 40}, {"name", "Newer"}};
        check(OpJournal(*f.store).commit(change).ok,
              "intervening edit before ordinary track-packet submission");
        const auto before = digestProject(*f.store).text;
        const auto result = OpJournal(*f.store).commit(prepared.requests);
        check(!result.ok && result.stale && digestProject(*f.store).text == before,
              "ordinary submission cannot drop the captured expected undo head");
    }
}
void trackPasteAtomicRefusals() {
    {
        Fixture f;
        emptyTrack(f);
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        auto partial = prepared;
        if (!partial.requests.empty())
            partial.requests.erase(partial.requests.begin());
        check(!commitDevicePaste(*f.store, partial).ok &&
                  f.store->db()
                          .execAndGet("SELECT count(*) FROM device_chains WHERE track_id=3")
                          .getInt() == 0,
              "an incomplete outside-engine packet refuses without a chain");
        check(commitDevicePaste(*f.store, prepared).ok,
              "invalid partial offer does not poison the authentic complete packet");
    }
    {
        Fixture f;
        emptyTrack(f);
        auto invalid = readDeviceCopy(*f.store, 40);
        const auto before = digestProject(*f.store).text;
        if (invalid.ok && invalid.insert.contains("params") &&
            invalid.insert.at("params").is_array() && !invalid.insert.at("params").empty())
            invalid.insert["params"][0]["flags"] = std::numeric_limits<std::uint64_t>::max();
        const auto prepared = prepareDevicePasteForTrack(*f.store, invalid, 70, 3);
        const auto result = commitDevicePaste(*f.store, prepared);
        check(
            !result.ok && digestProject(*f.store).text == before &&
                f.store->db().execAndGet("SELECT count(*) FROM ops").getInt() == 0,
            "failed device insertion rolls back the earlier real chain.create and all audit rows");
        const auto retry =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        check(retry.ok && retry.chainId == 21 && commitDevicePaste(*f.store, retry).ok,
              "a fresh packet can reuse identities after atomic rollback");
    }
    {
        Fixture f;
        emptyTrack(f);
        SQLite::Statement max(f.store->db(), "INSERT INTO device_chains(id,track_id) VALUES(?,1)");
        max.bind(1, std::numeric_limits<std::int64_t>::max());
        max.exec();
        const auto prepared =
            prepareDevicePasteForTrack(*f.store, readDeviceCopy(*f.store, 40), 70, 3);
        check(!prepared.ok && prepared.error.find("exhausted") != std::string::npos &&
                  f.store->db()
                          .execAndGet("SELECT count(*) FROM device_chains WHERE track_id=3")
                          .getInt() == 0,
              "chain identity exhaustion refuses without signed overflow or writes");
    }
    {
        Fixture f;
        const auto copy = readDeviceCopy(*f.store, 40);
        check(!prepareDevicePasteForTrack(*f.store, copy, 70, 999).ok,
              "track paste refuses a missing destination");
        Fixture other;
        check(!prepareDevicePasteForTrack(*other.store, copy, 70, 2).ok,
              "track paste keeps the same-project clipboard identity check");
    }
}

void rangePaste() {
    Fixture f;
    auto &store = *f.store;
    auto &db = store.db();
    const std::array copies{readDeviceCopy(store, 40), readDeviceCopy(store, 51)};
    // IDs need not be adjacent or ascending. The clipboard decides the order.
    const std::array<std::int64_t, 2> newIds{90, 70};
    const auto before = digestProject(store).text;
    const auto paste = prepareDevicePaste(store, copies, newIds, 20, 52);
    check(paste.ok && digestProject(store).text == before, "SC-288: preparing an anchored range writes nothing");
    if (!paste.ok)
        return;
    auto incomplete = paste;
    incomplete.requests.pop_back();
    check(!OpJournal(store).commit(incomplete.requests).ok && digestProject(store).text == before,
          "an incomplete range cannot reach the ordinary journal");
    const auto applied = commitDevicePaste(store, paste);
    check(applied.ok && db.execAndGet("SELECT group_concat(id,',') FROM "
                                    "(SELECT id FROM devices WHERE chain_id=20 ORDER BY ord,id)").getString() ==
                            "51,90,70,52,53" &&
              db.execAndGet("SELECT count(DISTINCT txn_id) FROM ops").getInt() == 1,
          "the range lands in its original order before the anchor as one transaction");
    const auto pasted = readDeviceCopy(store, 90);
    check(pasted.ok && pasted.insert.at("params") == copies[0].insert.at("params") &&
              pasted.insert.at("state") == copies[0].insert.at("state"),
          "the pasted range keeps stored parameter and state images");
    const auto landed = digestProject(store).text;
    check(History(store).undo().ok && digestProject(store).text == before,
          "one undo removes the whole range and restores old ordinal ties");
    check(History(store).redo().ok && digestProject(store).text == landed,
          "one redo restores both pasted devices and their identities");
}

void rangePasteRoles() {
    Fixture f;
    auto &store = *f.store;
    auto &db = store.db();
    db.exec("UPDATE tracks SET kind='midi';"
            "INSERT INTO tracks(id,kind,name) VALUES(3,'audio','Empty Audio'),(4,'midi','Empty MIDI');"
            "INSERT INTO plugin_refs(id,format,uid,subtype) VALUES"
            "(31,'clap','test.instrument','instrument'),(32,'clap','test.midi','midi_effect');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
            "(41,10,0,31,'Instrument'),(42,10,-1,32,'MIDI effect');"
            "UPDATE devices SET plugin_ref_id=32 WHERE id=51;"
            "UPDATE devices SET plugin_ref_id=31 WHERE id=52;");
    const std::array copies{readDeviceCopy(store, 42), readDeviceCopy(store, 41), readDeviceCopy(store, 40)};
    const std::array<std::int64_t, 3> newIds{73, 90, 70};
    const std::array<std::int64_t, 2> twoIds{73, 90};
    const auto before = digestProject(store).text;
    const auto duplicateInstrument = prepareDevicePaste(store, copies, newIds, 20, 52);
    const std::array twoInstruments{copies[1], readDeviceCopy(store, 52)};
    const std::array separatedByInstrument{copies[0], copies[2]};
    const std::array reversed{copies[2], copies[0]};
    check(!duplicateInstrument.ok && duplicateInstrument.error.find("already has an instrument") != std::string::npos &&
              !prepareDevicePasteForTrack(store, twoInstruments, twoIds, 4).ok &&
              !prepareDevicePasteForTrack(store, copies, newIds, 3).ok &&
              !prepareDevicePaste(store, separatedByInstrument, twoIds, 20, 52).ok &&
              !prepareDevicePasteForTrack(store, reversed, twoIds, 4).ok && digestProject(store).text == before,
          "incompatible roles or source order refuse the whole range before creating anything");
    const auto paste = prepareDevicePasteForTrack(store, copies, newIds, 4);
    check(paste.ok && paste.requests.size() == 4 && paste.requests.front().opType == "chain.create" &&
              commitDevicePaste(store, paste).ok &&
              db.execAndGet("SELECT group_concat(id,',') FROM (SELECT d.id FROM devices d JOIN device_chains c "
                            "ON c.id=d.chain_id WHERE c.track_id=4 ORDER BY d.ord,d.id)").getString() == "73,90,70" &&
              db.execAndGet("SELECT count(DISTINCT txn_id) FROM ops").getInt() == 1,
          "one paste stages a new MIDI chain and keeps MIDI effect, instrument and audio effect together");
    check(History(store).undo().ok && digestProject(store).text == before,
          "one undo also removes the chain staged for a pasted range");
}

void rangePasteAtomicRefusals() {
    Fixture f;
    emptyTrack(f);
    auto &store = *f.store;
    auto &db = store.db();
    db.exec("INSERT INTO plugin_refs(id,format,uid,subtype) VALUES(31,'internal','org.adidaw.mix.eq','effect');"
            "INSERT INTO device_chains(id,track_id,name) VALUES(25,2,'Sibling chain');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
            "(41,10,0,31,'EQ'),(55,25,0,31,'Already on destination');");
    const auto effect = readDeviceCopy(store, 40);
    const auto function = readDeviceCopy(store, 41);
    const std::array<std::int64_t, 2> newIds{90, 70};
    const std::array nativeConflict{effect, function};
    const std::array nativeTwice{function, readDeviceCopy(store, 55)};
    check(!prepareDevicePaste(store, nativeConflict, newIds, 20, 52).ok &&
              !prepareDevicePasteForTrack(store, nativeTwice, newIds, 3).ok,
          "a native mix function cannot be pasted twice or duplicated elsewhere on the destination channel");

    const std::array copies{effect, readDeviceCopy(store, 51)};
    const std::array<std::int64_t, 2> repeatedId{90, 90};
    check(!prepareDevicePasteForTrack(store, copies, repeatedId, 3).ok,
          "every pasted member needs its own fresh identity");
    const auto prepared = prepareDevicePaste(store, copies, newIds, 20, 52);
    check(prepared.ok, "range anchor packet prepared before destination changes");
    db.exec("UPDATE devices SET ord=19 WHERE id=52");
    staleTrackPacket(f, prepared, "same-head destination reorder refuses the whole anchored range");

    auto invalid = std::array{effect, effect};
    invalid[1].insert["params"][0]["flags"] = std::numeric_limits<std::uint64_t>::max();
    const auto before = digestProject(store).text;
    const auto failed = prepareDevicePasteForTrack(store, invalid, newIds, 3);
    check(!commitDevicePaste(store, failed).ok && digestProject(store).text == before &&
              db.execAndGet("SELECT count(*) FROM ops").getInt() == 0,
          "failure of a later insertion rolls back the earlier device, chain, and journal rows");
}

void pasteEnclosingRackRoles() {
    Fixture f;
    auto &store = *f.store;
    auto &db = store.db();
    db.exec("UPDATE tracks SET kind='midi';"
            "CREATE TABLE IF NOT EXISTS rack_drum_chains ("
            "chain_id INTEGER PRIMARY KEY REFERENCES device_chains(id) ON DELETE CASCADE,"
            "receive_note INTEGER CHECK (receive_note BETWEEN 0 AND 127),"
            "play_note INTEGER CHECK (play_note BETWEEN 0 AND 127),"
            "choke_group INTEGER CHECK (choke_group BETWEEN 1 AND 16),"
            "is_return INTEGER NOT NULL DEFAULT 0 CHECK (is_return IN (0,1))) STRICT;"
            "INSERT INTO plugin_refs(id,format,uid,subtype) VALUES"
            "(31,'clap','test.instrument','instrument'),(32,'clap','test.midi','midi_effect'),"
            "(33,'internal','org.adidaw.mix.eq','effect');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
            "(41,10,0,31,'Instrument'),(42,10,-1,32,'MIDI effect'),(43,10,2,33,'EQ');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES"
            "(44,10,3,'Empty Audio Rack',1,'audio_effect'),(45,10,-2,'Empty MIDI Rack',1,'midi_effect');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES"
            "(60,20,-1,'MIDI Rack',1,'midi_effect'),(65,20,5,'Audio Rack',1,'audio_effect'),(75,20,6,'Drum Rack',1,'drum');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES"
            "(61,60,0,'Midi Chain'),(66,65,0,'Audio Chain'),(76,75,0,'Drum Return');"
            "INSERT INTO rack_drum_chains(chain_id,is_return) VALUES(76,1);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES"
            "(62,61,0,32,'Existing MIDI'),(67,66,0,30,'Existing Audio'),(77,76,0,30,'Return FX');"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES"
            "(63,61,1,'Nested MIDI',1,NULL),(68,66,1,'Nested Audio',1,NULL);"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(64,63,0,'Inner Midi'),(69,68,0,'Inner Audio');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(620,64,0,32,'Inner MIDI'),(670,69,0,30,'Inner Audio');");
    const auto audioFx = readDeviceCopy(store, 40);
    const auto instrument = readDeviceCopy(store, 41);
    const auto midiFx = readDeviceCopy(store, 42);
    const auto eq = readDeviceCopy(store, 43);
    const auto emptyAudioRack = readDeviceCopy(store, 44);
    const auto emptyMidiRack = readDeviceCopy(store, 45);
    const std::array rackAndFx{emptyAudioRack, audioFx};
    const std::array<std::int64_t, 2> twoIds{901, 902};

    check(!prepareDevicePaste(store, audioFx, 900, 61, 62).ok &&
              !prepareDevicePaste(store, eq, 900, 61, 62).ok &&
              !prepareDevicePaste(store, audioFx, 900, 64, 620).ok &&
              !prepareDevicePaste(store, rackAndFx, twoIds, 61, 62).ok &&
              !prepareDevicePaste(store, instrument, 900, 61, 62).ok,
          "pasting audio effects, native mix functions, Audio Effect Racks or instruments into a MIDI Effect Rack is refused");
    check(!prepareDevicePaste(store, midiFx, 900, 66, 67).ok &&
              !prepareDevicePaste(store, instrument, 900, 66, 67).ok &&
              !prepareDevicePaste(store, midiFx, 900, 69, 670).ok &&
              !prepareDevicePaste(store, emptyMidiRack, 900, 66, 67).ok,
          "pasting MIDI effects, instruments or MIDI Effect Racks into an Audio Effect Rack is refused");
    check(!prepareDevicePaste(store, midiFx, 900, 76, 77).ok &&
              !prepareDevicePaste(store, instrument, 900, 76, 77).ok &&
              !prepareDevicePaste(store, emptyMidiRack, 900, 76, 77).ok,
          "pasting MIDI effects or instruments into a Drum Rack return chain is refused");
    check(prepareDevicePaste(store, midiFx, 900, 64, 620).ok &&
              prepareDevicePaste(store, audioFx, 901, 69, 670).ok &&
              prepareDevicePaste(store, audioFx, 902, 76, 77).ok,
          "pasting matching roles into MIDI Effect, Audio Effect and Drum Rack return chains succeeds");
}
}
int main() {
    try {
        reads();
        pluginMpeZone();
        hostedAxes();
        pasteAndUndo();
        deviceRolePlacement();
        refusals();
        reusedReferenceIds();
        pasteToEmptyTrack();
        appendToTrackAndSubmitPacket();
        topLevelTrackChainChoice();
        fullWidthTrackChainIdentity();
        trackPasteGuards();
        trackPasteAtomicRefusals();
        rangePaste();
        rangePasteRoles();
        rangePasteAtomicRefusals();
        pasteEnclosingRackRoles();
    } catch (const std::exception &e) {
        check(false, e.what());
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
