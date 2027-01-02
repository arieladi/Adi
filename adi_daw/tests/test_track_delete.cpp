// SPDX-License-Identifier: GPL-3.0-or-later
#include "temp_directory.hpp"
#include "older_minor_fixture.hpp"
#include "midi_destinations_fixture.hpp"
#include "adi/check.hpp"
#include "adi/digest.hpp"
#include "adi/engine/plan.hpp"
#include "adi/engine/automation.hpp"
#include "adi/engine/mixer.hpp"
#include "adi/store_rows.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/track_audio_output.hpp"
#include "adi/track_image.hpp"
#include "adi/row_capture.hpp"
#include "adi/row_ids.hpp"
#include "adi/library_transfer.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/rack_presets.hpp"
#include "juce/builtin_samples.hpp"
#include "adi/edit_time.hpp"
#include "adi/blob.hpp"
#include "adi/media/blake3.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/media/media_ops.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <tuple>

namespace {
using namespace adi;
int checks=0,failures=0;
void check(bool ok,const std::string& message){++checks;if(!ok){++failures;std::printf("FAIL %s\n",message.c_str());}}
OpRequest op(const char* name,Payload payload){OpRequest result;result.opType=name;result.payload=std::move(payload);return result;}
struct Project {
    test::TempDirectory directory{"track_delete","project"};std::unique_ptr<Store> store;
    Project(){StoreError error{};store=Store::create(directory.path()/"song.adi",error);if(!store)throw std::runtime_error(toString(error));seed();}
    void seed() {
        store->db().exec(
            "INSERT INTO media_files(id,hash_blake3,orig_name,frames,channels,sample_rate,peaks) VALUES(1,'media','Keep.wav',96,2,44100,X'00ff');"
            "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES('state',X'001122ff',4);"
            "INSERT INTO plugin_refs(id,format,uid) VALUES(1,'internal','test');"
            "INSERT INTO tracks(id,kind,name,parent_id,color,input_ref,frozen,freeze_media_id) VALUES"
            "(100,'group','Group',NULL,5,'midi:all',1,1),(101,'audio','Audio',100,6,'hw:1',0,NULL),"
            "(103,'group','Nested',100,7,NULL,0,NULL),(104,'midi','MIDI',103,8,NULL,0,NULL),"
            "(200,'audio','Outside',NULL,9,NULL,0,NULL),(900,'master','Main',NULL,NULL,NULL,0,NULL);"
            "INSERT INTO mixer_strip(track_id,volume_db,delay_samples) SELECT id,-3.5,-23 FROM tracks;"
            "UPDATE mixer_strip SET vca_group_id=100 WHERE track_id=200;"
            "INSERT INTO group_summing(track_id,enabled,flavor,drive_db) VALUES(100,1,'console9',4);"
            "INSERT INTO lanes(id,track_id,name) VALUES(1,101,'Take');"
            "INSERT INTO clips(id,track_id,lane_id,kind,name,pos_ticks,length_ticks,alias_of) VALUES"
            "(10,101,1,'audio','Audio clip',4,960,NULL),(11,104,NULL,'midi','Notes',100,960,NULL),"
            "(12,200,1,'audio','External alias',200,960,10);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_markers) VALUES(10,1,3,72,X'00ff'),(12,1,0,48,NULL);"
            "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(1,11,'notes',X'004200ff');"
            "INSERT INTO note_expression(id,clip_id,note_id,dimension,data) VALUES(1,11,3,0,X'ff00');"
            "INSERT INTO device_chains(id,track_id,name,key_zone) VALUES(1,101,'Root',X'00ff'),(3,200,'Other',NULL);"
            "INSERT INTO devices(id,chain_id,name,is_rack,plugin_ref_id) VALUES(100,1,'Rack',1,NULL),(200,3,'Outside effect',0,1);"
            "INSERT INTO device_chains(id,parent_device_id,name) VALUES(2,100,'Nested');"
            "INSERT INTO devices(id,chain_id,name,plugin_ref_id,latency_samples,missing) VALUES(101,2,'Inside effect',1,27,1);"
            "INSERT INTO plugin_state(device_id,stream_role,state_hash,format_hint) VALUES(101,'component','state','opaque');"
            "INSERT INTO plugin_params(device_id,param_id,name,normalized_value,display) VALUES(101,'gain','Gain',0.75,'3 dB');"
            "INSERT INTO device_expression_routes(device_id,route) VALUES(101,'mpe_midi');"
            "INSERT INTO device_panels(device_id) VALUES(101);"
            "INSERT INTO device_panel_params(device_id,ord,param_id) VALUES(101,4,'gain');"
            "INSERT INTO macros(id,device_id,ord,name) VALUES(55,100,0,'Macro'),(56,200,0,'Other');"
            "INSERT INTO macro_mappings(id,macro_id,target_device_id,target_param_ref) VALUES(66,55,200,'gain'),(67,56,101,'gain');"
            "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,channel_map) VALUES"
            "(1,'track',101,'track',200,'main',X'ff00'),(2,'track',200,'track',100,'send',NULL),"
            "(3,'device',101,'device',200,'sidechain',NULL),(4,'track',100,'track',200,'vca',NULL),"
            "(5,'track',101,'hw_out',100,'cue',NULL),(6,'track',200,'hw_out',100,'main',X''),"
            "(7,'device',200,'hw_out',101,'main',NULL);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(1,'track',101,'volume'),(2,'device',101,'gain'),(3,'clip',11,'gain'),(4,'routing',2,'gain'),(5,'track',200,'pan');"
            "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(1,1,NULL,X'ff00'),(2,2,NULL,X'0011'),(3,3,11,X''),(4,4,NULL,X'55'),(5,5,NULL,X'77');"
            "INSERT INTO controller_maps(id,target_kind,target_id,target_param) VALUES(1,'track',101,'mute'),(2,'device',101,'gain'),(3,'routing',2,'gain'),(4,'track',200,'pan');"
            "INSERT INTO remarks(id,target_kind,target_id,author,text,created_utc) VALUES(1,'track',101,'user','Keep orphan',1),(2,'device',101,'agent','Keep provenance',2);"
            "INSERT INTO ui_view(id,scope_kind,scope_id,key,value) VALUES(1,'track',101,'height','80');"
            "INSERT INTO extensions(id,ns,key,scope_kind,scope_id,data) VALUES(2,'org.test','future','track',101,X'ff00');"
            "ALTER TABLE tracks ADD COLUMN future_track BLOB;UPDATE tracks SET future_track=X'00ff' WHERE id=100;"
            "ALTER TABLE devices ADD COLUMN future_device TEXT;UPDATE devices SET future_device='keep' WHERE id=101;"
            "CREATE TABLE future_child(track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,tag TEXT NOT NULL,bytes BLOB NOT NULL,PRIMARY KEY(track_id,tag)) STRICT,WITHOUT ROWID;"
            "INSERT INTO future_child VALUES(101,'a',X''),(104,'b',X'00ff');"
            "CREATE TABLE future_grandchild(id INTEGER PRIMARY KEY,track INTEGER,tag TEXT,payload BLOB,FOREIGN KEY(track,tag) REFERENCES future_child(track_id,tag) ON DELETE CASCADE) STRICT;"
            "INSERT INTO future_grandchild VALUES(1,101,'a',X'1122');");
    }
    std::int64_t scalar(const char* sql){return store->db().execAndGet(sql).getInt64();}
};
void fullInverse() {
    Project project;auto& store=*project.store;OpJournal journal(store);History history(store);const auto before=digestProject(store).text;
    const auto removed=journal.commit(op("track.delete",{{"id",100}}));check(removed.ok,"delete populated group: "+removed.error);
    check(project.scalar("SELECT count(*) FROM tracks")==2 && project.scalar("SELECT count(*) FROM clips")==1 && project.scalar("SELECT count(*) FROM devices")==1,"delete removes the entire descendant hierarchy and nested devices");
    check(project.scalar("SELECT count(*) FROM routing")==2 && project.scalar("SELECT count(*) FROM routing WHERE id IN(6,7)")==2,"all internal routing kinds removed, equal hardware ids and surviving endpoints retained");
    check(project.scalar("SELECT count(*) FROM automation_lanes")==1 && project.scalar("SELECT count(*) FROM automation_data")==1 && project.scalar("SELECT count(*) FROM controller_maps")==1,"polymorphic automation and controller targets removed with their owner");
    check(project.scalar("SELECT alias_of IS NULL AND lane_id IS NULL FROM clips WHERE id=12")==1 && project.scalar("SELECT vca_group_id IS NULL FROM mixer_strip WHERE track_id=200")==1,"surviving alias, take-lane and VCA links follow SQLite SET NULL");
    check(project.scalar("SELECT count(*) FROM future_child")==0 && project.scalar("SELECT count(*) FROM future_grandchild")==0,"future composite foreign-key descendants are captured");
    check(project.scalar("SELECT count(*) FROM media_files")==1 && project.scalar("SELECT count(*) FROM state_blobs")==1 && project.scalar("SELECT count(*) FROM plugin_refs")==1,"shared media, state bytes and plug-in identity stay pooled");
    check(project.scalar("SELECT count(*) FROM remarks")==2 && project.scalar("SELECT count(*) FROM ui_view")==1 && project.scalar("SELECT count(*) FROM extensions WHERE ns='org.test'")==1 && project.scalar("SELECT count(*) FROM extensions")==3 && project.scalar("SELECT count(*) FROM extensions WHERE id=0 AND ns='org.adidaw.clip-warp' AND key='settings' AND min_reader=1030")==1 && project.scalar("SELECT count(*) FROM extensions WHERE id=-1031 AND ns='org.adidaw.track-routing' AND key='audio_io' AND min_reader=1031")==1,"weak remarks, session views and unknown scoped extension data remain preserved");
    const auto after=digestProject(store).text;
    for(int cycle=0;cycle<2;++cycle) {
        const auto undone=history.undo();check(undone.ok,"undo full track image: "+undone.error);
        check(digestProject(store).text==before,"every project row and storage value returns exactly on undo");
        check(project.scalar("SELECT typeof(bytes)='blob' AND length(bytes)=0 FROM future_child WHERE tag='a'")==1 && project.scalar("SELECT future_track=X'00ff' FROM tracks WHERE id=100")==1,"future columns and empty BLOB remain distinct from NULL");
        const auto redone=history.redo();check(redone.ok && digestProject(store).text==after,"redo repeats exact deletion and cross-owner cleanup: "+redone.error);
    }
    const auto path=store.path();project.store.reset();StoreError error{};project.store=Store::open(path,error);
    check(project.store && History(*project.store).undo().ok && digestProject(*project.store).text==before,"CBOR inverse survives close/reopen with full typed metadata");
    check(project.scalar("PRAGMA defer_foreign_keys")==0 && project.scalar("PRAGMA foreign_keys")==1,"temporary FK deferral never leaks to the caller");
}
void mainCannotBeDeleted() {
    Project project;
    auto& store = *project.store;
    OpJournal journal(store);
    const auto before = digestProject(store).text;
    const auto head = journal.headSeq();
    const auto deleted = journal.commit(op("track.delete", {{"id", 900}}));
    check(!deleted.ok && deleted.error.find("Main track cannot be deleted") != std::string::npos,
          "SC-01: deleting a track of kind master is refused");
    check(digestProject(store).text == before && journal.headSeq() == head,
          "SC-01: the refused delete changes neither project data nor history");

    store.db().exec("UPDATE tracks SET parent_id=100 WHERE id=900");
    const auto grouped = digestProject(store).text;
    const auto group = journal.commit(op("track.delete", {{"id", 100}}));
    check(!group.ok && group.error.find("Main track cannot be deleted") != std::string::npos &&
              digestProject(store).text == grouped && journal.headSeq() == head,
          "SC-01: Main is protected as a descendant in an existing project's track tree");
}
void pasteDropsCrossGroupReturnSend() {
    test::TempDirectory folder{"track_delete", "grouped-return-paste"};
    StoreError error{};
    auto store = Store::create(folder.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    auto &db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name,parent_id,index_in_parent) VALUES"
            "(10,'group','Group A',NULL,0),(20,'group','Group B',NULL,1),"
            "(11,'audio','In A',10,0),(30,'audio','Top',NULL,2),"
            "(50,'return','A Return',NULL,3),(60,'return','Shared Return',NULL,4),(90,'master','Main',NULL,5);"
            "INSERT INTO mixer_strip(track_id) SELECT id FROM tracks;"
            "INSERT INTO clips(id,track_id,lane_id,kind,name,pos_ticks,length_ticks) VALUES(101,11,NULL,'audio','Clip',0,960);"
            "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) "
            "VALUES(1,'track',30,'track',50,'send',-6.0);"
            "INSERT INTO routing_send_taps(routing_id,tap) VALUES(1,'post_fx');"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(1,'routing',1,'gain');"
            "INSERT INTO controller_maps(id,target_kind,target_id,target_param) VALUES(1,'routing',1,'gain');");
    check(checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "baseline project with a top-level send is valid");

    const auto capturedTop = detail::captureTrackForCopy(db, 30);
    check(OpJournal(*store).commit(op("track.setParent", {{"id", 50}, {"parent", 10}})).ok,
          "move the return into Group A after copying the top-level sender");
    const auto pastedTop = detail::copyTrackContents(db, capturedTop, 0, 6);
    const auto pastedTopId = pastedTop.at("root").get<std::int64_t>();
    const auto createdTop = OpJournal(*store).commit(
        op("track.create", {{"id", pastedTopId}, {"kind", "audio"}, {"contents", pastedTop}}));
    check(createdTop.ok &&
              db.execAndGet("SELECT count(*) FROM routing WHERE kind='send' AND src_id=" + std::to_string(pastedTopId)).getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM routing_send_taps").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM automation_lanes WHERE owner_kind='routing'").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM controller_maps WHERE target_kind='routing'").getInt() == 0 &&
              checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "pasting a top-level track drops sends whose return moved into a group: " + createdTop.error);

    check(OpJournal(*store).commit(op("routing.connect",
              {{"id", 1000}, {"srcKind", "track"}, {"src", 11}, {"dstKind", "track"}, {"dst", 50}, {"kind", "send"}})).ok,
          "connect a valid send inside Group A");
    const auto capturedInGroup = detail::captureTrackForCopy(db, 11);
    const auto sameGroupCopy = detail::copyTrackContents(db, capturedInGroup, 10, 1);
    const auto sameGroupId = sameGroupCopy.at("root").get<std::int64_t>();
    const auto createdSame = OpJournal(*store).commit(
        op("track.create", {{"id", sameGroupId}, {"kind", "audio"}, {"contents", sameGroupCopy}}));
    check(createdSame.ok &&
              db.execAndGet("SELECT count(*) FROM routing WHERE kind='send' AND src_id=" + std::to_string(sameGroupId) +
                            " AND dst_id=50").getInt() == 1 &&
              checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "pasting inside the same group keeps the valid grouped-return send");

    const auto dropCopy = detail::copyTrackForClipDrop(db, 11, 101, true, 0, 7);
    const auto createdDropCopy = OpJournal(*store).commit(
        op("track.create", {{"id", dropCopy.id}, {"kind", "audio"}, {"contents", dropCopy.contents}}));
    check(createdDropCopy.ok &&
              db.execAndGet("SELECT count(*) FROM routing WHERE kind='send' AND src_id=" + std::to_string(dropCopy.id)).getInt() == 0 &&
              checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "clip-copy drop to a new top-level track drops the source group's return send: " + createdDropCopy.error);
    const auto dropMove = detail::copyTrackForClipDrop(db, 11, 101, false, 0, 8);
    const auto createdDropMove = OpJournal(*store).commit(
        op("track.create", {{"id", dropMove.id}, {"kind", "audio"}, {"contents", dropMove.contents}}));
    check(createdDropMove.ok &&
              db.execAndGet("SELECT count(*) FROM routing WHERE kind='send' AND src_id=" + std::to_string(dropMove.id)).getInt() == 0 &&
              checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "clip-move drop to a new top-level track drops the source group's return send: " + createdDropMove.error);

    check(OpJournal(*store).commit(op("routing.connect",
              {{"id", 2000}, {"srcKind", "track"}, {"src", 11}, {"dstKind", "track"}, {"dst", 60}, {"kind", "send"}})).ok,
          "connect Group A's child to top-level Return 60 before copying Group A");
    const auto capturedGroupBefore = detail::captureTrackForCopy(db, 10);
    check(OpJournal(*store).commit(op("track.setParent", {{"id", 60}, {"parent", 10}})).ok,
          "move Return 60 into Group A after copying Group A");
    const auto pastedSiblingGroup = detail::copyTrackContents(db, capturedGroupBefore, 0, 9);
    const auto siblingGroupId = pastedSiblingGroup.at("root").get<std::int64_t>();
    const auto createdSiblingGroup = OpJournal(*store).commit(
        op("track.create", {{"id", siblingGroupId}, {"kind", "group"}, {"contents", pastedSiblingGroup}}));
    check(createdSiblingGroup.ok &&
              db.execAndGet("SELECT count(*) FROM routing WHERE kind='send' AND dst_id=60 AND src_id IN "
                            "(SELECT id FROM tracks WHERE parent_id=" + std::to_string(siblingGroupId) + ")").getInt() == 0 &&
              checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "pasting a copied group as a sibling drops sends to a return later moved into the original group: " + createdSiblingGroup.error);

    const auto capturedGroupWithReturn = detail::captureTrackForCopy(db, 10);
    const auto duplicatedGroup = detail::copyTrackContents(db, capturedGroupWithReturn, 0, 10);
    const auto duplicatedGroupId = duplicatedGroup.at("root").get<std::int64_t>();
    const auto createdDupGroup = OpJournal(*store).commit(
        op("track.create", {{"id", duplicatedGroupId}, {"kind", "group"}, {"contents", duplicatedGroup}}));
    check(createdDupGroup.ok &&
              db.execAndGet("SELECT count(*) FROM routing r JOIN tracks s ON s.id=r.src_id JOIN tracks d ON d.id=r.dst_id "
                            "WHERE r.kind='send' AND s.parent_id=" + std::to_string(duplicatedGroupId) +
                            " AND d.parent_id=" + std::to_string(duplicatedGroupId) + " AND d.kind='return'").getInt() >= 2 &&
              checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "duplicating a group that owns its returns preserves internal sends to the cloned returns");

    check(OpJournal(*store).commit(op("track.setParent", {{"id", 50}, {"parent", 20}})).ok,
          "move the grouped return from Group A to Group B");
    const auto crossGroupCopy = detail::copyTrackContents(db, capturedInGroup, 10, 2);
    const auto crossGroupId = crossGroupCopy.at("root").get<std::int64_t>();
    const auto beforeCross = digestProject(*store).text;
    const auto createdCross = OpJournal(*store).commit(
        op("track.create", {{"id", crossGroupId}, {"kind", "audio"}, {"contents", crossGroupCopy}}));
    check(createdCross.ok &&
              db.execAndGet("SELECT count(*) FROM routing WHERE kind='send' AND src_id=" + std::to_string(crossGroupId)).getInt() == 0 &&
              checkProject(*store).clean() && engine::planGraph(rows::readModel(*store)).problems.empty(),
          "pasting inside Group A drops sends whose grouped return moved to Group B: " + createdCross.error);
    check(History(*store).undo().ok && checkProject(*store).clean() && digestProject(*store).text == beforeCross,
          "Undo after grouped-return paste restores the entire project");
}
void copyAGroup() {
    Project project;
    auto& store = *project.store;
    OpJournal journal(store);
    store.db().exec("INSERT INTO tracks(id,kind,name) VALUES(901,'return','Delay');"
                    "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) "
                    "VALUES(8,'track',101,'track',901,'send',-8.5);");
    const auto before = digestProject(store).text;
    const auto source = detail::captureTrackForCopy(store.db(), 100);
    const auto copied = detail::copyTrackContents(store.db(), source, 0, 4, 500);
    const auto id = copied.at("root").get<std::int64_t>();
    const auto created = journal.commit(op("track.create", {{"id", id}, {"kind", "group"}, {"contents", copied}}));
    check(created.ok && id > 901, "copy the group through track.create: " + created.error);
    if (!created.ok)
        return;
    const auto audio = store.db().execAndGet("SELECT id FROM tracks WHERE kind='audio' AND parent_id=" + std::to_string(id)).getInt64();
    check(store.db().execAndGet("SELECT count(*) FROM routing WHERE src_kind='track' AND src_id=" + std::to_string(audio) +
                                " AND kind='send' AND gain_db=-8.5 AND dst_id=901").getInt() == 1,
          "the copied track sends independently to the same return");
    check(project.scalar("SELECT count(*) FROM routing WHERE src_id=200 AND kind='send'") == 1,
          "the sender of an incoming send still has only its original send");
    check(project.scalar("SELECT count(*) FROM audio_clips WHERE media_id=1 AND src_start_frames=3") == 2 &&
              project.scalar("SELECT count(*) FROM plugin_state WHERE state_hash='state'") == 2 &&
              project.scalar("SELECT count(*) FROM automation_data WHERE data=X'0011'") == 2 &&
              project.scalar("SELECT count(*) FROM device_panel_params WHERE param_id='gain'") == 2,
          "clip media, nested device state and panel, and automation follow the copy");
    check(project.scalar("SELECT count(*) FROM devices WHERE id>500") == 2,
          "copied devices skip IDs retained by the running session");
    check(project.scalar("SELECT count(*) FROM future_grandchild WHERE track<>101 AND payload=X'1122'") == 1,
          "a schema extension's composite foreign keys also follow the copied track");
    const auto after = digestProject(store).text;
    check(History(store).undo().ok && digestProject(store).text == before &&
              History(store).redo().ok && digestProject(store).text == after,
          "one Undo and Redo round trip the complete copy");
    store.db().exec("UPDATE media_files SET hash_blake3='other-sample' WHERE id=1");
    bool refused = false;
    try {
        (void)detail::copyTrackContents(store.db(), source, 0, 4);
    } catch (const std::exception &error) {
        refused = std::string(error.what()).find("identities have changed") != std::string::npos;
    }
    check(refused, "a clipboard cannot attach a different sample that took the old media ID");
}
void batchAndConflicts() {
    Project project;auto& store=*project.store;const auto before=digestProject(store).text;
    std::array<OpRequest,2> batch={op("track.delete",{{"id",100}}),op("track.rename",{{"id",200},{"name","Kept"}})};
    check(OpJournal(store).commit(batch).ok,"delete and surviving track edit are one transaction");
    check(History(store).undo().ok && digestProject(store).text==before,"batch undo restores deletion after undoing later edit");
    std::array<OpRequest,2> bad={op("track.delete",{{"id",100}}),op("track.create",{{"id",200},{"kind","audio"}})};
    const auto count=project.scalar("SELECT count(*) FROM ops");check(!OpJournal(store).commit(bad).ok && digestProject(store).text==before && project.scalar("SELECT count(*) FROM ops")==count,"late batch failure rolls back deletion, captures and log together");
    check(OpJournal(store).commit(op("track.delete",{{"id",100}})).ok,"delete for collision guard");
    store.db().exec("INSERT INTO tracks(id,kind,name) VALUES(101,'audio','Collision')");const auto collision=digestProject(store).text;
    check(!History(store).undo().ok && digestProject(store).text==collision,"undo refuses occupied descendant ids without partial restoration");
    store.db().exec("DELETE FROM tracks WHERE id=101;UPDATE clips SET name='Unrelated edit' WHERE id=12");const auto changed=digestProject(store).text;
    check(!History(store).undo().ok && digestProject(store).text==changed,"changed SET NULL row refuses before overwriting unrelated work");
}
void ungroupAndGuards() {
    Project project;auto& store=*project.store;const auto before=digestProject(store).text;
    std::array<OpRequest,3> ungroup={op("track.setParent",{{"id",101}}),op("track.setParent",{{"id",103}}),op("track.delete",{{"id",100}})};
    const auto result=OpJournal(store).commit(ungroup);check(result.ok,"ungroup reparent + delete transaction: "+result.error);
    check(project.scalar("SELECT count(*) FROM tracks")==5 && project.scalar("SELECT count(*) FROM clips")==3,"ungroup keeps reparented children and their content");
    check(History(store).undo().ok && digestProject(store).text==before,"undo ungroup restores group metadata and exact routing");
    store.db().exec("CREATE TRIGGER unknown_delete AFTER DELETE ON tracks BEGIN UPDATE project SET name='Surprise';END;");
    const auto triggerState=digestProject(store).text;const auto rejected=OpJournal(store).commit(op("track.delete",{{"id",100}}));
    check(!rejected.ok && rejected.error.find("trigger")!=std::string::npos && digestProject(store).text==triggerState,"unknown affected triggers refuse atomically rather than losing side effects");
    store.db().exec("DROP TRIGGER unknown_delete");
    Payload packet=detail::captureTrack(store.db(),100);packet["rows"].push_back({{"table","project"},{"key",{{"id",1}}},{"before",{{"id",1}}},{"after",nullptr}});
    check(OpJournal(store).commit(op("track.delete",{{"id",100}})).ok,"delete before malformed restore test");
    const auto deleted=digestProject(store).text;const auto malformed=OpJournal(store).commit(op("track.create",{{"id",100},{"kind","group"},{"contents",packet}}));
    check(!malformed.ok && digestProject(store).text==deleted,"captured inverse validates row shapes before any write");
    packet["rows"].back()={{"table","arranger_sections"},{"key",{{"id",77}}},
        {"before",{{"id",77},{"name","Injected"},{"start_ticks",0},{"end_ticks",1},{"color",nullptr}}},{"after",nullptr}};
    const auto unrelated=OpJournal(store).commit(op("track.create",{{"id",100},{"kind","group"},{"contents",packet}}));
    check(!unrelated.ok && unrelated.error.find("unrelated")!=std::string::npos && digestProject(store).text==deleted && project.scalar("PRAGMA defer_foreign_keys")==0,
        "well-shaped unrelated captured rows refuse after causal verification and roll back all restoration");

}
void legacyAndReplay() {
    test::TempDirectory directory{"track_delete","legacy"};StoreError error{};auto first=Store::create(directory.path()/"one.adi",error);auto second=Store::create(directory.path()/"two.adi",error);
    const std::array<OpRequest,4> log={op("track.create",{{"id",1},{"kind","group"},{"name","G"}}),op("track.create",{{"id",2},{"kind","audio"},{"parent",1}}),op("track.setColor",{{"id",2},{"color",55}}),op("track.delete",{{"id",1}})};
    first->db().exec("INSERT INTO session_state VALUES('selection','1')");second->db().exec("INSERT INTO session_state VALUES('selection','other')");
    for(const auto& request:log)check(OpJournal(*first).commit(request).ok && OpJournal(*second).commit(request).ok,"same literal op replays under different ambient selection");
    check(digestProject(*first).text==digestProject(*second).text && History(*first).undo().ok && History(*second).undo().ok && digestProject(*first).text==digestProject(*second).text,"captured inverses replay the same complete subtree");
    check(first->db().execAndGet("SELECT color FROM tracks WHERE id=2").getInt()==55,"descendant colour survives replay undo");
    OpContext context{*first,first->db()};std::string why;
    // Old logs captured the four descriptive track fields, without contents.
    {SQLite::Transaction transaction(first->db());check(OpRegistry::instance().find("track.create")->apply(context,{{"id",3},{"kind","audio"},{"name","Legacy"},{"parent",nullptr},{"index",4}},why),"old four-field captured inverse remains playable");transaction.commit();}
}
void transferPanelAxes() {
    test::TempDirectory dir{"track_delete", "panel-axes"};
    StoreError error{};
    auto plain = Store::createEmpty(dir.path() / "plain.adi", error);
    auto staged = Store::createEmpty(dir.path() / "axes.adi", error);
    check(plain && staged, "SC-326: open plain and staged songs");
    if (!plain || !staged) return;
    for (auto* store : {plain.get(), staged.get()})
        store->db().exec("INSERT INTO plugin_refs(id,format,uid) VALUES(1,'clap','test.xy');"
                         "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(9,'master','Main');"
                         "INSERT INTO device_chains(id,track_id) VALUES(10,1);"
                         "INSERT INTO devices(id,chain_id,plugin_ref_id) VALUES(20,10,1);"
                         "INSERT INTO device_panels(device_id) VALUES(20);"
                         "INSERT INTO device_panel_params(device_id,ord,param_id) VALUES(20,0,'gain'),(20,1,'freq')");
    std::ifstream ddl(std::filesystem::path(__FILE__).parent_path().parent_path() /
                      "docs/format/pending/device-panel-axes-1.46.sql");
    staged->db().exec(std::string{std::istreambuf_iterator<char>{ddl}, {}});
    staged->db().exec("INSERT INTO device_panel_axes VALUES(20,'freq','gain')");
    const auto copy = [&](Store& from, Store& to, bool expectAxes) {
        try {
            const auto transfer = library::prepare(to, library::capture(from, 1, std::nullopt));
            const auto result = library::commit(to, transfer, Actor::User);
            if (!result.ok) throw std::runtime_error(result.error);
            const auto device = to.db().execAndGet("SELECT max(device_id) FROM device_panels").getInt64();
            const bool controls = device != 20 && to.db().execAndGet(
                "SELECT count(*) FROM device_panel_params WHERE device_id<>20").getInt() == 2;
            const bool assigned = to.db().tableExists("device_panel_axes") && to.db().execAndGet(
                "SELECT count(*) FROM device_panel_axes WHERE device_id<>20 AND x_param_id='freq' AND y_param_id='gain'").getInt() == 1;
            return controls && assigned == expectAxes && History(to).undo().ok;
        } catch (const std::exception& e) {
            std::printf("Panel transfer: %s\n", e.what());
            return false;
        }
    };
    check(copy(*staged, *plain, false), "SC-326: a plain track destination keeps controls and omits optional axes");
    check(copy(*plain, *staged, false), "SC-326: a plain track source invents no axis choices in a staged song");
    check(copy(*staged, *staged, true), "SC-326: importing a track remaps the axis row to the copied device");

    std::ifstream info(std::filesystem::path(__FILE__).parent_path().parent_path() /
                       "docs/format/pending/info-text-1.41.sql");
    staged->db().exec(std::string{std::istreambuf_iterator<char>{info}, {}});
    staged->db().exec("INSERT INTO object_info(kind,device_id,text) VALUES('device',20,'Try the X-Y field')");
    check(copy(*staged, *plain, false), "SC-326: tracks with Info Text and axes import into a plain song");
    check(copy(*plain, *staged, false), "SC-326: an older song imports without inventing assignments or notes");
    const auto captured = detail::captureTrackForCopy(staged->db(), 1);
    const auto contents = detail::copyTrackContents(staged->db(), captured, 0, 1);
    check(OpJournal(*staged).commit(op("track.create", {{"id", contents.at("root")}, {"kind", "audio"},
                                                         {"contents", contents}})).ok &&
              staged->db().execAndGet("SELECT count(*) FROM device_panel_axes a JOIN object_info i "
                                      "ON i.device_id=a.device_id WHERE a.device_id<>20 AND a.x_param_id='freq' "
                                      "AND a.y_param_id='gain' AND i.text='Try the X-Y field'").getInt() == 1 &&
              History(*staged).undo().ok, "SC-326: duplicating a track keeps its panel choices and note together");

    staged->db().exec("UPDATE plugin_refs SET name='Test' WHERE id=1;"
                      "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(30,10,'FX',1,'audio_effect');"
                      "INSERT INTO device_chains(id,parent_device_id,name) VALUES(31,30,'Inner');"
                      "UPDATE devices SET chain_id=31 WHERE id=20");
    const auto rack = preset::captureChain(*staged, rows::readModel(*staged), 30, 31);
    const auto restored = preset::read(preset::write(dir.path(), rack));
    const auto& child = restored.chains.at(0).devices.at(0).preset;
    check(child.panel && child.panel->size() == 2 && child.axes[0] == "freq" && child.axes[1] == "gain",
          "SC-326: a rack preset keeps an inactive hosted child's panel and both axis choices");
}

// SC-305: an Auto Select row goes with its rack where the song can hold it.
void transferRackAutoSelect() {
    test::TempDirectory dir{"track_delete", "rack-auto-select"};
    StoreError error{};
    auto plain = Store::createEmpty(dir.path() / "plain.adi", error);
    auto staged = Store::createEmpty(dir.path() / "auto-select.adi", error);
    check(plain && staged, "SC-305: open plain and staged songs");
    if (!plain || !staged) return;
    for (auto* store : {plain.get(), staged.get()})
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(9,'master','Main');"
                         "INSERT INTO device_chains(id,track_id) VALUES(10,1);"
                         "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(20,10,'FX',1,'audio_effect')");
    std::ifstream ddl(std::filesystem::path(__FILE__).parent_path().parent_path() /
                      "docs/format/pending/rack-auto-select-1.50.sql");
    staged->db().exec(std::string{std::istreambuf_iterator<char>{ddl}, {}});
    staged->db().exec("INSERT INTO rack_auto_select VALUES(20,1)");
    const auto rows = [](Store& store) {
        return store.db().tableExists("rack_auto_select")
                   ? store.db().execAndGet("SELECT count(*) FROM rack_auto_select").getInt() : -1;
    };
    const auto copy = [&](Store& from, Store& to, std::optional<bool> expected) {
        try {
            const auto before = rows(to);
            const auto transfer = library::prepare(to, library::capture(from, 1, std::nullopt));
            const auto result = library::commit(to, transfer, Actor::User);
            if (!result.ok) throw std::runtime_error(result.error);
            const auto rack = to.db().execAndGet("SELECT max(id) FROM devices WHERE is_rack=1").getInt64();
            std::optional<bool> enabled;
            if (to.db().tableExists("rack_auto_select")) {
                SQLite::Statement row(to.db(), "SELECT enabled FROM rack_auto_select WHERE device_id=?");
                row.bind(1, rack);
                if (row.executeStep()) enabled = row.getColumn(0).getInt() != 0;
            }
            return rack != 20 && enabled == expected && History(to).undo().ok && rows(to) == before &&
                   to.db().execAndGet("SELECT count(*) FROM devices").getInt() == 1;
        } catch (const std::exception& e) {
            std::printf("Auto Select transfer: %s\n", e.what());
            return false;
        }
    };
    check(copy(*staged, *plain, std::nullopt),
          "SC-305: a plain song imports a staged rack track without its Auto Select row, and Undo removes it");
    check(copy(*plain, *staged, std::nullopt), "SC-305: a plain rack track imports into a staged song with the default");
    check(copy(*staged, *staged, true), "SC-305: a staged song imports the rack with its Auto Select row");
}

void outputModeFollowsTrackLifecycle() {
    test::TempDirectory directory{"track_delete", "output-mode"};
    const auto path = directory.path() / "song.adi";
    StoreError error{};
    auto store = Store::createEmpty(path, error);
    check(store != nullptr, "create project for track output mode lifecycle");
    if (!store) return;
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Source'),(9,'master','Main')");
    check(hasTrackAudioOutputStorage(*store), "a 1.31 song stores Audio To modes");

    const std::array<std::int64_t, 1> source{1};
    const auto route = [&](const char* ref) {
        return OpJournal(*store).commit(op("routing.setTrackAudioOutputMode", {{"id", 1}, {"mode", "ext_out"}, {"ref", ref}}));
    };
    check(!route("ext:mono:0").ok && !route("ext:stereo:03").ok && !route("ext:stereo:").ok &&
          !OpJournal(*store).commit(op("routing.setTrackAudioOutputMode",
              {{"id", 1}, {"mode", "sends_only"}, {"ref", "ext:stereo:3"}})).ok,
          "SC-628: malformed and misplaced output refs are refused");
    const auto mono = prepareTrackAudioOutputMode(*store, source, rows::TrackAudioOutputMode::ExtOut, "ext:mono:3");
    check(mono.ok && OpJournal(*store).commit(mono.requests).ok, "SC-615: prepare and commit a mono track output");
    check(route("ext:stereo:4").ok, "SC-628: an even left channel is a valid track output");
    const auto edit = prepareTrackAudioOutputMode(*store, source, rows::TrackAudioOutputMode::ExtOut, "ext:stereo:3");
    const bool saved = edit.ok && OpJournal(*store).commit(edit.requests).ok;
    check(saved, "save Ext. Out on the original track");
    if (!saved) return;

    const auto capture = detail::captureTrackForCopy(store->db(), 1);
    const auto copied = detail::copyTrackContents(store->db(), capture, 0, 2);
    const auto copyId = copied.at("root").get<std::int64_t>();
    const auto created = OpJournal(*store).commit(op("track.create", {{"id", copyId}, {"kind", "audio"}, {"contents", copied}}));
    const auto mode = [&store](std::int64_t track) {
        SQLite::Statement row(store->db(), "SELECT output_ref FROM track_outputs WHERE mode='ext_out' AND track_id=?");
        row.bind(1, track);
        return row.executeStep() ? row.getColumn(0).getString() : std::string{};
    };
    check(created.ok && copyId != 1 && mode(1) == "ext:stereo:3" && mode(copyId) == "ext:stereo:3",
          "duplicate remaps the owned mode to the new track");
    check(OpJournal(*store).commit(op("track.delete", {{"id", 1}})).ok && mode(1).empty() && mode(copyId) == "ext:stereo:3",
          "deleting the source removes only its output mode");
    store.reset();
    store = Store::open(path, error);
    check(store && History(*store).undo().ok && mode(1) == "ext:stereo:3" && mode(copyId) == "ext:stereo:3",
          "reopening and Undo restore the original mode row without changing the duplicate");
    check(store && History(*store).redo().ok && mode(1).empty() && mode(copyId) == "ext:stereo:3",
          "Redo cascades only the original mode again");
}
void instrumentClearsMidiTo() {
    test::TempDirectory directory{"track_delete", "instrument-midi-to"};
    for (const bool hardware : {false, true}) {
        StoreError error{};
        const auto path = directory.path() / (hardware ? "hardware.adi" : "track.adi");
        auto store = Store::createEmpty(path, error);
        if (!store) throw std::runtime_error(toString(error));
        auto &db = store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'midi','Keys'),(12,'instrument','Synth'),(15,'master','Main');"
                "INSERT INTO device_chains(id,track_id) VALUES(1,11);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'clap','test.keys','Keys','instrument'),"
                "(2,'clap','test.fx','FX','effect')");
        if (!hardware)
            test::installMidiTrackOutputs(*store);
        const auto route = hardware
            ? op("routing.connect", {{"id", 81}, {"srcKind", "track"}, {"src", 11}, {"dstKind", "hw_out"},
                                     {"dst", 0}, {"kind", "main"}, {"midiPort", "out:keys"}, {"midiChannel", 7},
                                     {"mpeZone", "upper"}, {"mpeMembers", 3}})
            : op("routing.setMidiTrackOutput", {{"id", 11}, {"destination", 12}, {"channel", 3}});
        const auto routed = OpJournal(*store).commit(route);
        check(routed.ok, "SC-277: store a MIDI To before inserting an instrument. " + routed.error);
        if (!routed.ok) continue;
        auto captured = route;
        if (hardware) {
            captured.payload = {{"id", 81}, {"srcKind", "track"}, {"src", 11}, {"dstKind", "hw_out"},
                                {"dst", 0}, {"kind", "main"}, {"row", *detail::captureRow(db, "routing", "id", 81)}};
        }
        const auto count = [&] {
            return db.execAndGet(hardware ? "SELECT count(*) FROM routing WHERE id=81"
                                         : "SELECT count(*) FROM midi_track_outputs WHERE track_id=11").getInt();
        };
        const auto insert = [&](int id, int ref) {
            return OpJournal(*store).commit(op("device.insert", {{"id", id}, {"chain", 1}, {"ord", id-1},
                                                {"ref", ref}, {"name", ref == 1 ? "Keys" : "FX"}, {"latency", 0}}));
        };
        check(insert(1, 2).ok && count() == 1, "SC-277: an effect preserves the MIDI To route");
        const auto before = digestProject(*store).text;
        const auto inserted = insert(2, 1);
        check(inserted.ok && count() == 0, hardware ? "SC-404: instrument insertion removes hardware MIDI To"
                                                   : "SC-277: instrument insertion removes track MIDI To");
        if (!inserted.ok) continue;
        check(History(*store).undo().ok && count() == 1 && digestProject(*store).text == before,
              "SC-277: one Undo restores the exact route with its channel and zone");
        check(History(*store).redo().ok && count() == 0 && db.execAndGet("SELECT count(*) FROM devices").getInt() == 2,
              "SC-277: one Redo inserts the instrument and clears its outgoing MIDI To");
        const auto withInstrument = digestProject(*store).text;
        const auto refused = OpJournal(*store).commit(route);
        check(!refused.ok && refused.error.find("instrument") != std::string::npos &&
                  count() == 0 && digestProject(*store).text == withInstrument,
              hardware ? "SC-404: refuse a hardware MIDI To after instrument insertion without changing the song"
                       : "SC-277: refuse a track MIDI To after instrument insertion without changing the song");
        if (hardware) {
            const auto restored = OpJournal(*store).commit(captured);
            check(!restored.ok && restored.error.find("instrument") != std::string::npos &&
                      count() == 0 && digestProject(*store).text == withInstrument,
                  "SC-404: a fresh routing.connect with a captured MIDI row also checks the sender");
        }
    }
}

void instrumentMoveClearsMidiTo() {
    test::TempDirectory directory{"track_delete", "instrument-move-midi-to"};
    for (const bool hardware : {false, true}) {
        StoreError error{};
        auto store = Store::createEmpty(directory.path() / (hardware ? "hardware.adi" : "track.adi"), error);
        if (!store) throw std::runtime_error(toString(error));
        auto &db = store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'midi','Keys'),(12,'instrument','Synth'),"
                "(13,'midi','Lead'),(15,'master','Main');"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'clap','test.keys','Keys','instrument');"
                "INSERT INTO device_chains(id,track_id) VALUES(2,13);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(5,2,0,1,'Keys')");
        if (!hardware)
            test::installMidiTrackOutputs(*store);
        const auto routed = OpJournal(*store).commit(hardware
            ? op("routing.connect", {{"id", 81}, {"srcKind", "track"}, {"src", 11}, {"dstKind", "hw_out"},
                                     {"dst", 0}, {"kind", "main"}, {"midiPort", "out:keys"}, {"midiChannel", 7},
                                     {"mpeZone", "upper"}, {"mpeMembers", 3}})
            : op("routing.setMidiTrackOutput", {{"id", 11}, {"destination", 12}, {"channel", 3}}));
        check(routed.ok, "SC-277: store a MIDI To before moving an instrument. " + routed.error);
        if (!routed.ok) continue;
        const auto count = [&] {
            return db.execAndGet(hardware ? "SELECT count(*) FROM routing WHERE id=81"
                                         : "SELECT count(*) FROM midi_track_outputs WHERE track_id=11").getInt();
        };
        const auto onKeys = [&] {
            return db.execAndGet("SELECT count(*) FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                                 "WHERE d.id=5 AND c.track_id=11").getInt() == 1;
        };
        const auto before = digestProject(*store).text;
        const auto moved = commitDeviceMove(*store, prepareDeviceMove(*store, DeviceMoveSource{5, 13, 2}, 11, {}));
        check(moved.ok && onKeys() && count() == 0,
              hardware ? "SC-404: moving an instrument onto the track removes its hardware MIDI To"
                       : "SC-277: moving an instrument onto the track removes its track MIDI To");
        if (!moved.ok) continue;
        check(History(*store).undo().ok && !onKeys() && count() == 1 && digestProject(*store).text == before,
              "SC-277: one Undo of the move restores the exact route with its channel and zone");
        check(History(*store).redo().ok && onKeys() && count() == 0,
              "SC-277: one Redo moves the instrument and clears the MIDI To again");
    }
}

void midiOutputFollowsTrackLifecycle() {
    test::TempDirectory directory{"track_delete", "midi-to"};
    StoreError error{};
    const auto path = directory.path() / "routes.adi";
    auto store = Store::createEmpty(path, error);
    if (!store) throw std::runtime_error(toString(error));
    store->db().exec("INSERT INTO tracks(id,kind,name,parent_id) VALUES"
                     "(10,'group','Parts',NULL),(11,'midi','Keys',10),(12,'instrument','Synth',10),"
                     "(13,'midi','Bass',NULL),(14,'audio','Audio',NULL),(15,'master','Main',NULL)");
    const auto set = [&](int source, int target, int channel) {
        return OpJournal(*store).commit(op("routing.setMidiTrackOutput",
                                          {{"id", source}, {"destination", target}, {"channel", channel}}));
    };
    const auto count = [&] {
        return store->db().execAndGet("SELECT count(*) FROM midi_track_outputs").getInt();
    };
    check(!set(11, 12, 1).ok, "SC-277: an unstaged song cannot write MIDI track destinations");
    test::installMidiTrackOutputs(*store);
    check(!set(11, 11, 1).ok && !set(11, 12, 0).ok && !set(11, 12, 17).ok &&
          !set(11, 14, 1).ok && !set(14, 12, 1).ok && !set(11, 999, 1).ok && count() == 0,
          "SC-277: reject invalid channels, self, absent and audio endpoints");
    const auto routed = set(11, 12, 1);
    check(routed.ok && set(13, 12, 16).ok && count() == 2 && !set(12, 11, 3).ok,
          "SC-277: different sources can share a receiver without feedback. " + routed.error);
    if (!routed.ok) return;
    auto model = rows::readModel(*store);
    const auto solo = [&](int id) {
        for (auto& track : model.tracks) track.soloed = track.id == id;
        return engine::audibleTracks(model, engine::planGraph(model));
    };
    const auto soloKeys = solo(11);
    const auto soloSynth = solo(12);
    check(soloKeys.at(12) && !soloKeys.at(13) && soloSynth.at(11) && soloSynth.at(13),
          "SC-277: solo the sender to hear it alone, or the instrument to hear both inputs");
    const auto channels = [&] {
        return store->db().execAndGet("SELECT sum(channel) FROM midi_track_outputs WHERE destination_track_id=12").getInt();
    };
    check(set(11, 12, 4).ok && channels() == 20 && History(*store).undo().ok && channels() == 17,
          "SC-277: changing the channel replaces a single source route and Undo restores it");
    const auto duplicate = [&](int track) {
        const auto image = detail::captureTrackForCopy(store->db(), track);
        const auto copy = detail::copyTrackContents(store->db(), image, 0, 6);
        return OpJournal(*store).commit(op("track.create", {{"id", copy.at("root")}, {"kind", track == 12 ? "instrument" : "midi"}, {"contents", copy}}));
    };
    check(duplicate(13).ok && count() == 3 && channels() == 33 && History(*store).undo().ok &&
          duplicate(12).ok && count() == 2 && History(*store).undo().ok,
          "SC-277: duplicating a source keeps its external destination, duplicating a receiver leaves senders alone");
    const auto deleted = OpJournal(*store).commit(op("track.delete", {{"id", 12}}));
    check(deleted.ok && count() == 0, "SC-277: deleting the receiver clears both routes. " + deleted.error);
    store.reset();
    store = Store::open(path, error);
    if (!store) throw std::runtime_error(toString(error));
    check(History(*store).undo().ok && count() == 2 && channels() == 17 &&
          History(*store).redo().ok && count() == 0 && History(*store).undo().ok && count() == 2,
          "SC-277: after reopen Undo and Redo restore and clear the exact inbound routes");
    auto plain = Store::createEmpty(directory.path() / "plain.adi", error);
    auto staged = Store::createEmpty(directory.path() / "staged.adi", error);
    if (!plain || !staged) throw std::runtime_error(toString(error));
    test::installMidiTrackOutputs(*staged);
    test::installDeviceMpeZones(*store);
    test::installDeviceMpeZones(*staged);
    store->db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'clap','test.mpe','Synth','instrument');"
                     "INSERT INTO device_chains(id,track_id) VALUES(1,12);"
                     "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Synth');"
                     "INSERT INTO device_mpe_zones VALUES(1,'upper',3)");
    const auto paste = [&](Store& from, Store& into, std::int64_t id) {
        auto transfer = library::prepare(into, library::capture(from, id, std::nullopt));
        const auto result = library::commit(into, transfer, Actor::User);
        check(result.ok, "SC-277: transfer a track across projects. " + result.error);
        return transfer.track;
    };
    const auto group = paste(*store, *plain, 10);
    check(!plain->db().tableExists("midi_track_outputs") && plain->db().execAndGet("SELECT count(*) FROM tracks").getInt() == 3,
          "SC-277: a plain song keeps all tracks without gaining the staged table");
    if (group <= 0) return;
    paste(*plain, *staged, group);
    check(!plain->db().tableExists("device_mpe_zones") &&
          plain->db().execAndGet("SELECT count(*) FROM devices").getInt() == 1 &&
          staged->db().execAndGet("SELECT count(*) FROM device_mpe_zones").getInt() == 0,
          "SC-406: library transfers retain the device and omit unsupported settings in either direction");
    paste(*store, *staged, 13);
    check(staged->db().execAndGet("SELECT count(*) FROM midi_track_outputs").getInt() == 0,
          "SC-277: plain sources and a lone sender pasted into a staged song acquire no destination");
    paste(*store, *staged, 10);
    check(staged->db().execAndGet("SELECT count(*) FROM device_mpe_zones z JOIN devices d ON d.id=z.device_id "
                                  "WHERE z.zone='upper' AND z.members=3 AND d.name='Synth'").getInt() == 1,
          "SC-406: a staged library import remaps the copied device's MPE setting");
    check(staged->db().execAndGet("SELECT count(*) FROM midi_track_outputs o JOIN tracks a ON a.id=o.track_id "
                                  "JOIN tracks b ON b.id=o.destination_track_id WHERE a.parent_id=b.parent_id "
                                  "AND a.name='Keys' AND b.name='Synth' AND o.channel=1").getInt() == 1,
          "SC-277: pasting a group into a staged song remaps both endpoints inside the group");
}
void audioInputFollowsReceiverLifecycle() {
    test::TempDirectory directory{"track_delete", "audio-input"};
    const auto path = directory.path() / "song.adi";
    StoreError error{};
    auto store = Store::createEmpty(path, error);
    check(store != nullptr, "create project for Audio From lifecycle");
    if (!store) return;
    store->db().exec(
        "INSERT INTO tracks(id,kind,name,parent_id) VALUES"
        "(10,'group','Group',NULL),(11,'audio','Source',10),(12,'audio','Receiver',10),"
        "(13,'audio','External Source Receiver',10),(20,'audio','Outside Receiver',NULL),"
        "(21,'audio','Outside Source',NULL),(22,'midi','MIDI',NULL),(90,'master','Main',NULL)");
    using engine::Tap;
    using rows::TrackAudioInput;
    const TrackAudioInput internal{11, Tap::PostFx}, externalSource{21, Tap::PreFx},
        externalReceiver{11, Tap::PostMixer};
    const auto write = [&](std::int64_t receiver, std::optional<TrackAudioInput> input) {
        return OpJournal(*store).commit(setTrackAudioInput(receiver, input)).ok;
    };
    // A song saved before 1.31 has no table for the route and refuses it;
    // opening it for writing upgrades it.
    test::reshapeAsMinor(store->db(), 30);
    check(!hasTrackAudioInputStorage(*store) && !write(12, internal),
          "a 1.30 song without the routing table refuses the edit");
    store.reset();
    store = Store::open(path, error);
    check(store && !store->readOnly() && store->upgradedFromMinor() == 30,
          "opening the 1.30 song for writing upgrades it to 1.31");
    if (!store) return;
    const auto olderProblem = store->essentialExtensionProblem(kSessionSchemaUserVersion);
    check(olderProblem.find("org.adidaw.track-routing/audio_io") != std::string::npos &&
              olderProblem.find("minimum reader 1.31") != std::string::npos &&
              store->essentialExtensionProblem(kPlaybackSchemaUserVersion).empty(),
          "the essential routing marker blocks older playback and is understood by this build's playback");
    check(hasTrackAudioInputStorage(*store) && !write(12, {TrackAudioInput{12, Tap::PreFx}}) &&
              !write(12, {TrackAudioInput{90, Tap::PreFx}}) && !write(22, internal),
          "the audio route rejects self-routing, Main as a source, and a MIDI receiver");
    const bool saved = write(12, internal) && write(13, externalSource) && write(20, externalReceiver);
    check(saved, "store pre-FX, post-FX and post-mixer Audio From routes");
    if (!saved) return;

    const auto input = [&](std::int64_t receiver) -> std::optional<TrackAudioInput> {
        const auto model = rows::readModel(*store);
        const auto track = std::ranges::find(model.tracks, receiver, &rows::Track::id);
        return track == model.tracks.end() ? std::nullopt : track->audioInput;
    };
    check(input(12) == internal && input(13) == externalSource && input(20) == externalReceiver,
          "project the saved source IDs and all three audio taps");
    check(store->db().execAndGet("SELECT on_delete FROM pragma_foreign_key_list('track_inputs') "
                                "WHERE \"from\"='source_track_id'").getString() == "NO ACTION",
          "older generic copies do not walk a source reference as ownership");
    check(write(12, std::nullopt) && !input(12) && History(*store).undo().ok && input(12) == internal,
          "one Undo restores the cleared audio input and its tap");

    store->db().exec("INSERT INTO plugin_refs(id,format,uid) VALUES(51,'clap','multi');"
                     "INSERT INTO device_chains(id,track_id) VALUES(51,11);"
                     "INSERT INTO devices(id,chain_id,plugin_ref_id) VALUES(52,51,51)");
    const auto pluginRoute = [&](std::int64_t source, std::int64_t port) {
        return OpJournal(*store).commit(op("routing.setTrackAudioInput",
            {{"id",12},{"source",source},{"tap","plugin_output"},{"device",52},{"output",port}})).ok;
    };
    const auto portStored = [&] {
        return store->db().execAndGet("SELECT COUNT(*) FROM track_inputs WHERE track_id=12 "
            "AND tap='plugin_output' AND source_device_id=52 AND output_index=37").getInt() == 1;
    };
    check(!pluginRoute(21,37) && !pluginRoute(11,-1) && !pluginRoute(11,4294967295LL),
          "SC-331: reject foreign devices and invalid port IDs");
    const bool connected = pluginRoute(11,37);
    check(connected, "SC-331: Audio From stores one device output on its source track");
    if (connected) {
        check(portStored() && write(12,internal) && History(*store).undo().ok && portStored(),
              "SC-331: Undo restores the CLAP port after an ordinary tap");
        for (const auto& removal : {op("device.remove",{{"id",52}}),op("track.delete",{{"id",11}}),
                                    op("track.delete",{{"id",12}})}) {
            check(OpJournal(*store).commit(removal).ok && !input(12) && History(*store).undo().ok && portStored(),
                  "SC-331: deleting device, source or receiver clears the route and Undo restores it");
        }
        const auto captured = detail::captureTrackForCopy(store->db(), 12);
        check(OpJournal(*store).commit(op("device.remove", {{"id", 52}})).ok,
              "SC-331: remove only the instrument after copying its receiver");
        const auto pasted = detail::copyTrackContents(store->db(), captured, 0, 4);
        const auto pastedId = pasted.at("root").get<std::int64_t>();
        const auto created = OpJournal(*store).commit(
            op("track.create", {{"id", pastedId}, {"kind", "audio"}, {"contents", pasted}}));
        check(created.ok && !input(pastedId),
              "SC-331: paste the receiver without its missing source device: " + created.error);
        if (created.ok) check(History(*store).undo().ok, "Undo the receiver paste");
        check(History(*store).undo().ok && portStored(), "Undo restores the source device and its route");
        check(write(12,internal), "SC-331: restore regular tap");
    }

    const auto duplicate = [&](std::int64_t track, std::string_view kind) -> std::int64_t {
        const auto capture = detail::captureTrackForCopy(store->db(), track);
        const auto copy = detail::copyTrackContents(store->db(), capture, 0, 4);
        const auto id = copy.at("root").get<std::int64_t>();
        const auto created = OpJournal(*store).commit(
            op("track.create", {{"id", id}, {"kind", kind}, {"contents", copy}}));
        check(created.ok, "duplicate the audio input fixture track: " + created.error);
        return created.ok ? id : 0;
    };
    const auto sourceCopy = duplicate(11, "audio");
    check(sourceCopy != 0 && !input(sourceCopy) &&
              store->db().execAndGet("SELECT count(*) FROM track_inputs").getInt() == 3 &&
              input(20) == externalReceiver,
          "duplicating a source leaves every original receiver and route intact");
    const auto receiverCopy = duplicate(12, "audio");
    check(receiverCopy != 0 && input(receiverCopy) == internal,
          "duplicating a receiver keeps its existing external source and tap");

    const auto groupCopy = duplicate(10, "group");
    if (groupCopy == 0 || receiverCopy == 0) return;
    const auto copiedChild = [&](const char* name) -> std::int64_t {
        SQLite::Statement row(store->db(), "SELECT id FROM tracks WHERE parent_id=? AND name=?");
        row.bind(1, groupCopy);
        row.bind(2, name);
        return row.executeStep() ? row.getColumn(0).getInt64() : 0;
    };
    const auto copiedSource = copiedChild("Source");
    const auto copiedReceiver = copiedChild("Receiver");
    const auto copiedExternal = copiedChild("External Source Receiver");
    check(copiedSource != 0 && input(copiedReceiver) == TrackAudioInput{copiedSource, Tap::PostFx} &&
              input(copiedExternal) == externalSource && input(20) == externalReceiver,
          "group copy remaps its internal source but preserves genuinely external routing");

    check(OpJournal(*store).commit(op("track.delete", {{"id", 11}})).ok &&
              !input(12) && !input(20) && !input(receiverCopy) &&
              input(copiedReceiver) == TrackAudioInput{copiedSource, Tap::PostFx},
          "deleting the source clears all and only the audio inputs that listened to it");
    store.reset();
    store = Store::open(path, error);
    check(store && History(*store).undo().ok && input(12) == internal &&
              input(20) == externalReceiver && input(receiverCopy) == internal,
          "reopen and Undo restore original and outside receivers with their exact taps");
    check(store && History(*store).redo().ok && !input(12) && !input(20) && !input(receiverCopy) &&
              input(copiedReceiver) == TrackAudioInput{copiedSource, Tap::PostFx},
          "Redo clears the restored source references without changing the copied group");
}

// ADR-0292: Audio From names a device on the top level of its source track.
// Moving the device elsewhere clears the choice in the same Undo step.
void audioInputFollowsDeviceMove() {
    test::TempDirectory directory{"track_delete", "audio-input-device-move"};
    for (const bool intoRack : {false, true}) {
        StoreError error{};
        auto store = Store::createEmpty(directory.path() / (intoRack ? "rack.adi" : "track.adi"), error);
        if (!store) throw std::runtime_error(toString(error));
        auto &db = store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'instrument','Multi'),(12,'audio','Out 3'),"
                "(13,'instrument','Other'),(90,'master','Main');"
                "INSERT INTO mixer_strip(track_id) VALUES(11),(12),(13);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(51,'clap','multi','Multi','instrument'),"
                "(53,'clap','fx','FX','effect');"
                "INSERT INTO device_chains(id,track_id) VALUES(51,11);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(52,51,0,51,'Multi');"
                "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(60,51,1,'Audio Effect Rack',1,'audio');"
                "INSERT INTO device_chains(id,parent_device_id,name) VALUES(61,60,'Chain');"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(62,61,0,53,'FX')");
        const auto routed = OpJournal(*store).commit(op("routing.setTrackAudioInput",
            {{"id", 12}, {"source", 11}, {"tap", "plugin_output"}, {"device", 52}, {"output", 37}}));
        check(routed.ok, "SC-331: route a plug-in output before moving its device. " + routed.error);
        if (!routed.ok) continue;
        const auto stored = [&] {
            return db.execAndGet("SELECT count(*) FROM track_inputs WHERE track_id=12 AND source_track_id=11 "
                                 "AND source_device_id=52 AND output_index=37").getInt() == 1;
        };
        const auto cleared = [&] { return db.execAndGet("SELECT count(*) FROM track_inputs").getInt() == 0; };
        const auto before = digestProject(*store).text;
        if (intoRack) {
            const auto bare = OpJournal(*store).commit(op("device.move", {{"id", 52}, {"chain", 61}, {"ord", 1}}));
            check(!bare.ok && bare.error.find("Audio From") != std::string::npos &&
                      digestProject(*store).text == before,
                  "SC-331: an agent's bare device.move refuses to leave the Audio From behind");
        }
        const auto prepared = intoRack ? prepareDeviceMove(*store, DeviceMoveSource{52, 11, 51}, 11, 62)
                                       : prepareDeviceMove(*store, DeviceMoveSource{52, 11, 51}, 13, {});
        const auto moved = commitDeviceMove(*store, prepared);
        check(moved.ok && cleared() && rows::readModel(*store).problems.empty(),
              intoRack ? "SC-331: moving the device into a rack chain clears the Audio From that named it. " + moved.error
                       : "SC-331: moving the device to another track clears the Audio From that named it. " + moved.error);
        if (!moved.ok) continue;
        check(History(*store).undo().ok && stored() && digestProject(*store).text == before,
              "SC-331: one Undo of the move brings the device and its Audio From back");
        check(History(*store).redo().ok && cleared(), "SC-331: one Redo moves the device and clears the route again");
        check(History(*store).undo().ok && stored(), "SC-331: Undo once more for the stale-row check");
        // A song written elsewhere may still hold the stale row; the reader names it.
        db.exec("PRAGMA foreign_keys=OFF");
        db.exec("UPDATE devices SET chain_id=61 WHERE id=52");
        db.exec("PRAGMA foreign_keys=ON");
        const auto problems = rows::readModel(*store).problems;
        check(std::ranges::any_of(problems, [](const std::string &problem) {
                  return problem.find("track_inputs#12") != std::string::npos &&
                         problem.find("not on its source track") != std::string::npos;
              }),
              "SC-331: the model reader reports a plug-in output that is not on its source track");
    }
}

// A Browser import of a whole song keeps the routes between the tracks that
// come in together, whatever their order, and clears only the others.
void libraryImportKeepsRoutesBetweenTracks() {
    using engine::Tap;
    using rows::TrackAudioInput;
    test::TempDirectory directory{"track_delete", "library-routes"};
    StoreError error{};
    auto from = Store::createEmpty(directory.path() / "from.adi", error);
    if (!from) throw std::runtime_error(toString(error));
    auto &source = from->db();
    test::installMidiTrackOutputs(*from);
    source.exec("INSERT INTO tracks(id,kind,name,parent_id,index_in_parent) VALUES"
                "(1,'audio','Resample',NULL,0),(2,'audio','Drums',NULL,1),(3,'group','Bus',NULL,2),"
                "(4,'audio','Inner Src',3,0),(5,'audio','Inner Rcv',3,1),(6,'audio','Hardware',NULL,3),"
                "(9,'midi','Keys',NULL,4),(8,'audio','Out 3',NULL,5),(7,'instrument','Synth',NULL,6),"
                "(90,'master','Main',NULL,0);"
                "INSERT INTO mixer_strip(track_id) VALUES(1),(2),(3),(4),(5),(6),(7),(8),(9);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(51,'clap','multi','Multi','instrument');"
                "INSERT INTO device_chains(id,track_id) VALUES(51,7);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(52,51,0,51,'Multi')");
    const bool routed =
        OpJournal(*from).commit(setTrackAudioInput(1, TrackAudioInput{2, Tap::PostFx})).ok &&
        OpJournal(*from).commit(setTrackAudioInput(5, TrackAudioInput{4, Tap::PreFx})).ok &&
        OpJournal(*from).commit(op("routing.setTrackAudioOutputMode",
                                   {{"id", 6}, {"mode", "ext_out"}, {"ref", "ext:stereo:3"}})).ok &&
        OpJournal(*from).commit(op("routing.setTrackAudioInput",
            {{"id", 8}, {"source", 7}, {"tap", "plugin_output"}, {"device", 52}, {"output", 37}})).ok &&
        OpJournal(*from).commit(op("routing.setMidiTrackOutput", {{"id", 9}, {"destination", 7}, {"channel", 3}})).ok;
    check(routed, "SC-277: store the routes of the song to import");
    if (!routed) return;
    auto into = Store::createEmpty(directory.path() / "into.adi", error);
    if (!into) throw std::runtime_error(toString(error));
    auto &db = into->db();
    test::installMidiTrackOutputs(*into);
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(90,'master','Main')");
    const auto empty = digestProject(*into).text;
    const auto transfer = library::prepare(*into, library::capture(*from, 0, std::nullopt));
    const auto result = library::commit(*into, transfer, Actor::User);
    check(result.ok && db.execAndGet("SELECT count(*) FROM tracks WHERE kind<>'master'").getInt() == 9,
          "SC-277: import every top-level track of the song. " + result.error);
    if (!result.ok) return;
    const auto inputs = [&] {
        std::string text;
        SQLite::Statement rows(db, "SELECT r.name,s.name,i.tap,coalesce(d.name,''),coalesce(i.output_index,-1),"
                                   "coalesce(c.track_id=s.id,1) FROM track_inputs i "
                                   "JOIN tracks r ON r.id=i.track_id JOIN tracks s ON s.id=i.source_track_id "
                                   "LEFT JOIN devices d ON d.id=i.source_device_id "
                                   "LEFT JOIN device_chains c ON c.id=d.chain_id ORDER BY r.name");
        while (rows.executeStep())
            for (int i = 0; i < 6; ++i) text += rows.getColumn(i).getString() + (i == 5 ? ";" : ",");
        return text;
    };
    check(inputs() == "Inner Rcv,Inner Src,pre_fx,,-1,1;Out 3,Synth,plugin_output,Multi,37,1;"
                      "Resample,Drums,post_fx,,-1,1;",
          "SC-277, SC-331: the routes between imported tracks name the new copies: " + inputs());
    check(db.execAndGet("SELECT count(*) FROM midi_track_outputs o JOIN tracks s ON s.id=o.track_id "
                        "JOIN tracks d ON d.id=o.destination_track_id "
                        "WHERE s.name='Keys' AND d.name='Synth' AND o.channel=3").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM track_outputs o JOIN tracks t ON t.id=o.track_id "
                            "WHERE t.name='Hardware' AND o.mode='ext_out' AND o.output_ref='ext:stereo:3'").getInt() == 1,
          "SC-277: MIDI To and Ext. Out come along with the imported tracks");
    check(rows::readModel(*into).problems.empty(), "SC-277: the imported song reads without a problem");
    const auto after = digestProject(*into).text;
    check(History(*into).undo().ok && digestProject(*into).text == empty,
          "SC-277: one Undo removes the imported tracks and their routes");
    check(History(*into).redo().ok && digestProject(*into).text == after,
          "SC-277: one Redo brings them back with the same routes");
}

void libraryTrackImport(Store &source, const std::filesystem::path &target) {
    StoreError error{};
    auto into = Store::create(target, error);
    if (!into)
        throw std::runtime_error(toString(error));
    auto &db = into->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Existing');"
            "INSERT INTO media_files(id,hash_blake3,orig_name) VALUES(1,'other','Drum.wav');"
            "INSERT INTO plugin_refs(id,format,uid) VALUES(1,'internal','other-effect');");
    const auto before = digestProject(source).text;
    const auto transfer = library::prepare(*into, library::capture(source, 1, std::nullopt));
    const auto result = library::commit(*into, transfer, Actor::User);
    check(result.ok && transfer.track != 1 && db.execAndGet("SELECT count(*) FROM tracks").getInt() == 2,
          "SC-403: import a track alongside the destination track: " + result.error);
    if (!result.ok)
        return;
    check(db.execAndGet("SELECT count(*) FROM clips c JOIN tracks t ON t.id=c.track_id "
                        "JOIN audio_clips a ON a.clip_id=c.id JOIN media_files m ON m.id=a.media_id "
                        "WHERE t.name='Voice' AND m.orig_name='Voice.wav'").getInt() == 2 &&
              db.execAndGet("SELECT count(*) FROM devices d JOIN plugin_state p ON p.device_id=d.id "
                            "JOIN state_blobs b ON b.hash_blake3=p.state_hash JOIN plugin_refs r ON r.id=d.plugin_ref_id "
                            "WHERE r.uid='source-effect' AND b.data=X'010203'").getInt() == 1,
          "SC-403: remap the two clips, their media, the device reference and its state");
    const auto after = digestProject(*into).text;
    check(History(*into).undo().ok && db.execAndGet("SELECT count(*) FROM tracks").getInt() == 1 &&
              History(*into).redo().ok && after == digestProject(*into).text && before == digestProject(source).text,
          "SC-403: Undo and Redo are local to the target and restore all imported state");
}
void libraryTrackSave(Store &source, const std::filesystem::path &target) {
    std::filesystem::create_directory(target.parent_path());
    const auto before = digestProject(source).text;
    auto item = library::capture(source, 1, std::nullopt);
    const auto saved = library::save(item, target);
    check(saved.ok && before == digestProject(source).text, "SC-144: save the entire track from a snapshot: " + saved.error);
    if (!saved.ok)
        return;
    StoreError error{};
    auto project = Store::open(target, error, true);
    if (!project)
        throw std::runtime_error(toString(error));
    auto &db = project->db();
    check(db.execAndGet("SELECT count(*) FROM clips").getInt() == 2 &&
              db.execAndGet("SELECT min(pos_ticks) FROM clips").getInt() == 400 &&
              db.execAndGet("SELECT max(pos_ticks) FROM clips").getInt() == 640 &&
              db.execAndGet("SELECT count(DISTINCT media_id) FROM audio_clips").getInt() == 1,
          "SC-144: both audio clips retain their offsets and share one sample");
    check(db.execAndGet("SELECT count(*) FROM devices d JOIN plugin_state p ON p.device_id=d.id "
                        "JOIN state_blobs b ON b.hash_blake3=p.state_hash JOIN automation_lanes l ON "
                        "l.owner_kind='device' AND l.owner_id=d.id JOIN automation_data a ON a.lane_id=l.id "
                        "JOIN clips c ON c.id=a.clip_id WHERE c.name='Verse' AND b.data=X'010203'").getInt() == 1,
          "SC-144: the device, its state and its clip envelope remain connected");
    const auto id = db.execAndGet("SELECT media_id FROM audio_clips").getInt64();
    std::string problem;
    const auto sound = media::resolveMedia(media::projectFolder(*project), media::mediaRow(db, id), problem);
    std::error_code same; // the project may name its folder by the real path (macOS temp is under a link)
    check(!sound.empty() && std::filesystem::equivalent(sound.parent_path().parent_path(), target.parent_path(), same),
          "SC-144: the saved track has its own audio: " + problem);
}
void librarySharedMedia(Store &source, const library::Item &item, const std::filesystem::path &destination) {
    namespace fs = std::filesystem;
    const auto folder = destination.parent_path();
    const auto savedPath = [](const fs::path &file) -> fs::path {
        StoreError error{};
        auto saved = Store::open(file, error, true);
        if (!saved)
            return {};
        return file.parent_path() / media::pathFromUtf8(saved->db().execAndGet("SELECT rel_path FROM media_files").getString());
    };
    const auto first = savedPath(destination);
    const auto originalHash = media::blake3File(first).hex;
    const auto second = folder / "Again.clip.adi";
    const auto again = library::save(item, second);
    check(again.ok && savedPath(second) == first, "SC-143: reuse identical collected audio: " + again.error);
    const auto track = folder / "Both.adi";
    const auto whole = library::save(library::capture(source, 1, std::nullopt), track);
    check(whole.ok && savedPath(track) == first, "SC-144: a track can share the library sample: " + whole.error);
    const auto different = folder / "Another" / "Voice.wav";
    fs::create_directory(different.parent_path());
    {
        audio::WavWriter writer(different, 48000, 1, audio::WavFormat::Float32);
        std::array<float, 9600> data{};
        data.fill(.5f);
        writer.write(data.data(), 9600);
    }
    auto alternate = item;
    const auto differentHash = media::blake3File(different).hex;
    auto &row = alternate.media.at(1);
    row["hash_blake3"] = differentHash;
    row["rel_path"] = nullptr;
    row["abs_path_hint"] = media::pathUtf8(different);
    const auto third = folder / "New.clip.adi";
    const auto collision = library::save(alternate, third);
    check(collision.ok && savedPath(third) != first && media::blake3File(savedPath(third)).hex == differentHash &&
              media::blake3File(first).hex == originalHash, "SC-143: different Voice.wav keeps both sounds: " + collision.error);

    // The device state alone can be complete even without a sample in the media pool.
    const auto sampleState = [&](const Payload &value) {
        const auto data = Payload::to_cbor(value);
        const auto hash = media::blake3Bytes(std::as_bytes(std::span(data))).hex;
        auto &db = source.db();
        SQLite::Statement blob(db, "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
        blob.bind(1, hash);
        blob.bind(2, data.data(), static_cast<int>(data.size()));
        blob.bind(3, static_cast<int>(data.size()));
        blob.exec();
        SQLite::Statement link(db, "INSERT OR REPLACE INTO plugin_state(device_id,stream_role,state_hash,format_hint) "
                                   "VALUES(1,'sample:1',?,?)");
        link.bind(1, hash);
        link.bind(2, device::kPresetSampleStateHint);
        link.exec();
        try {
            return library::capture(source, 1, 1).states.contains(hash) &&
                   library::capture(source, 1, std::nullopt).states.contains(hash) &&
                   library::capture(source, 0, std::nullopt).states.contains(hash);
        } catch (const std::exception &) {
            return false;
        }
    };
    constexpr auto uid = "org.adidaw.builtin.oneshot";
    check(sampleState(device::emptyBuiltinSample(uid, 1)), "SC-144: a cleared sample slot needs no media file");
#if ADI_WITH_PD
    const auto portable = device::captureBuiltinSample(uid, 1, different, different, 48000.);
    check(sampleState(portable), "SC-403: an embedded sample is complete without a media row");
    auto incomplete = portable;
    incomplete.erase("source_f32le");
    check(!sampleState(incomplete), "SC-403: a missing sample without a source backup is still refused");
#endif
    source.db().exec("DELETE FROM plugin_state WHERE stream_role='sample:1'");
}
void libraryClipTransfer() {
    test::TempDirectory folder("track_delete", "library-clip");
    StoreError error{};
    auto from = Store::createEmpty(folder.path() / "source.adi", error);
    auto into = Store::createEmpty(folder.path() / "target.adi", error);
    if (!from || !into)
        throw std::runtime_error(toString(error));
    const auto original = folder.path() / "Voice.wav";
    {
        audio::WavWriter file(original, 48000, 1, audio::WavFormat::Float32);
        std::array<float, 9600> audioData{};
        audioData.fill(.25f);
        file.write(audioData.data(), 9600);
    }
    OpRequest mediaOp;
    const auto captured = media::prepareImport(*from, original, 1, 1, mediaOp);
    if (!captured.ok || !OpJournal(*from).commit(mediaOp).ok)
        throw std::runtime_error("Capture a sample for a library clip: " + captured.error);
    from->db().exec(
        "INSERT INTO project(id,name) VALUES(1,'Source');"
        "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Voice');"
        "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
        "(1,1,'audio','Verse',400,160),(2,1,'audio','Other',640,160);"
        "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,120,960),(2,1,0,60);"
        "INSERT INTO plugin_refs(id,format,uid) VALUES(1,'internal','source-effect');"
        "INSERT INTO device_chains(id,track_id,name) VALUES(1,1,'Voice chain');"
        "INSERT INTO devices(id,chain_id,name,plugin_ref_id) VALUES(1,1,'Compressor',1);"
        "INSERT INTO plugin_params(device_id,param_id,name,normalized_value) VALUES(1,'gain','Gain',0.75);");
    const std::array<std::byte, 3> bytes{std::byte{1}, std::byte{2}, std::byte{3}};
    const auto hash = media::blake3Bytes(bytes).hex;
    {
        SQLite::Statement state(from->db(), "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,X'010203',3)");
        state.bind(1, hash);
        state.exec();
        SQLite::Statement link(from->db(), "INSERT INTO plugin_state(device_id,stream_role,state_hash) VALUES(1,'component',?)");
        link.bind(1, hash);
        link.exec();
        from->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(1,'device',1,'gain');");
        const std::array<AutomationPoint, 1> points{{{12, 0.5, 0.f, 0, 0, 0, 1}}};
        const auto stream = writeStream<AutomationPoint>(FourCC::Automation, points);
        SQLite::Statement envelope(from->db(), "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(1,1,1,?)");
        envelope.bind(1, stream.data(), static_cast<int>(stream.size()));
        envelope.exec();
    }
    auto &db = into->db();
    db.exec("INSERT INTO project(id,name) VALUES(1,'Target');"
            "INSERT INTO media_files(id,hash_blake3,orig_name) VALUES(1,'other','Drum.wav');"
            "INSERT INTO plugin_refs(id,format,uid) VALUES(1,'internal','other-effect');");
    const auto source = digestProject(*from).text;
    // A pooled blob must remain for Redo. Compute the exact expected Undo
    // image in a rolled-back transaction, then start with no state in the pool.
    std::string expectedUndo;
    {
        SQLite::Transaction preview(db);
        SQLite::Statement blob(db, "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,X'010203',3)");
        blob.bind(1, hash);
        blob.exec();
        expectedUndo = digestProject(*into).text;
    }
    check(!into->getStateBlob(hash), "SC-143: destination starts without the device state");
    const auto item = library::capture(*from, 1, 1);
    const auto transfer = library::prepare(*into, item);
    const auto result = library::commit(*into, transfer, Actor::User);
    check(result.ok, "SC-143: transfer a single library clip and its chain: " + result.error);
    if (!result.ok)
        return;
    check(db.execAndGet("SELECT count(*) FROM clips").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON c.id=a.clip_id "
                            "JOIN media_files f ON f.id=a.media_id WHERE c.name='Verse' AND c.pos_ticks=0 "
                            "AND a.src_start_frames=120 AND f.orig_name='Voice.wav'").getInt() == 1,
          "SC-143: just the chosen clip at the start, using its own media despite conflicting ids");
    check(db.execAndGet("SELECT count(*) FROM devices d JOIN plugin_refs r ON r.id=d.plugin_ref_id "
                        "JOIN plugin_params p ON p.device_id=d.id WHERE r.uid='source-effect' "
                        "AND p.param_id='gain' AND p.normalized_value=0.75").getInt() == 1,
          "SC-143: the original effect and its parameters survive an unrelated plug-in at the same id");
    const auto stateArrived = [&](Store &song) {
        const auto state = song.getStateBlob(hash);
        return state && std::ranges::equal(*state, bytes);
    };
    check(stateArrived(*into) && db.execAndGet("SELECT count(*) FROM automation_data a "
          "JOIN automation_lanes l ON l.id=a.lane_id JOIN devices d ON d.id=l.owner_id "
          "JOIN clips c ON c.id=a.clip_id WHERE l.param_ref='gain' AND c.name='Verse'").getInt() == 1,
          "SC-143: state by hash and the envelope connected to the copied device");
    const auto after = digestProject(*into).text;
    const auto undone = History(*into).undo();
    check(undone.ok && digestProject(*into).text == expectedUndo,
          "SC-143: one Undo leaves only the original project and the blob for Redo: " + undone.error);
    const auto redone = History(*into).redo();
    check(redone.ok && digestProject(*into).text == after, "SC-143: Redo restores the exact import: " + redone.error);
    check(digestProject(*from).text == source, "SC-143: the source song remains untouched");
    check(db.execAndGet("SELECT count(*) FROM media_files WHERE orig_name='Voice.wav' "
                        "AND rel_path LIKE 'audio/%' AND abs_path_hint IS NULL").getInt() == 1,
          "PD-17: a Browser clip brings its audio into the destination song");
    libraryTrackSave(*from, folder.path() / "Tracks" / "Voice.adi");
    libraryTrackImport(*from, folder.path() / "Import.adi");
    const auto destination = folder.path() / "Clips" / "Verse.clip.adi";
    std::filesystem::create_directory(destination.parent_path());
    const auto saved = library::save(item, destination);
    check(saved.ok, "SC-143: save a native project for the library clip: " + saved.error);
    if (!saved.ok)
        return;
    check(!library::save(item, destination).ok, "SC-143: refuse an existing library clip without changing it");
    librarySharedMedia(*from, item, destination);
    std::filesystem::remove(original);
    auto reopened = Store::open(destination, error, true);
    if (!reopened)
        throw std::runtime_error(toString(error));
    auto &savedDb = reopened->db();
    std::string problem;
    const auto audioId = savedDb.execAndGet("SELECT media_id FROM audio_clips").getInt64();
    const auto sound = media::resolveMedia(media::projectFolder(*reopened), media::mediaRow(savedDb, audioId), problem);
    std::error_code same; // the project may name its folder by the real path (macOS temp is under a link)
    check(stateArrived(*reopened) && !sound.empty() &&
              std::filesystem::equivalent(sound.parent_path().parent_path(), destination.parent_path(), same) &&
              savedDb.execAndGet("SELECT count(*) FROM clips").getInt() == 1 &&
              savedDb.execAndGet("SELECT count(*) FROM devices").getInt() == 1,
          "SC-143: reopen the clip with its own audio after removing the source sample: " + problem);
    const auto savedTrack = savedDb.execAndGet("SELECT track_id FROM clips").getInt64();
    const auto savedClip = savedDb.execAndGet("SELECT id FROM clips").getInt64();
    const auto copy = library::capture(*reopened, savedTrack, savedClip);
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(80,'audio','Empty'),(81,'audio','Busy');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(80,81,'audio',0,100);");
    const auto initial = digestProject(*into).text;
    const auto empty = library::prepare(*into, copy, 80, 720);
    const auto placed = library::commit(*into, empty, Actor::User);
    check(placed.ok && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=80 AND pos_ticks=720").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM devices d JOIN device_chains c ON d.chain_id=c.id WHERE c.track_id=80").getInt() == 1,
          "SC-143: include devices on an empty track at the drop tick: " + placed.error);
    check(placed.ok && db.execAndGet("SELECT count(*) FROM automation_data a JOIN clips c ON c.id=a.clip_id "
                                       "WHERE c.track_id=80").getInt() == 1, "SC-143: a device envelope follows the empty-track drop");
    check(placed.ok && History(*into).undo().ok && digestProject(*into).text == initial,
          "SC-143: undo restores the empty track");
    const auto busy = library::prepare(*into, copy, 81, 960);
    const auto pasted = library::commit(*into, busy, Actor::User);
    check(pasted.ok && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=81").getInt() == 2 &&
              db.execAndGet("SELECT count(*) FROM device_chains WHERE track_id=81").getInt() == 0,
          "SC-143: a populated track receives only the clip: " + pasted.error);
    // The source has song automation for volume but only Pan has a clip envelope.
    from->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(2,'track',1,'volume','real'),(3,'track',1,'pan','real');"
                    "INSERT INTO automation_data(id,lane_id,clip_id,data) SELECT 2,2,NULL,data FROM automation_data WHERE id=1;"
                    "INSERT INTO automation_data(id,lane_id,clip_id,data) SELECT 3,3,1,data FROM automation_data WHERE id=1;");
    db.exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(80,'track',81,'volume','real'),(81,'track',81,'pan','real');"
            "INSERT INTO automation_data(id,lane_id,clip_id,data) SELECT 80,80,NULL,data FROM automation_data LIMIT 1;"
            "INSERT INTO automation_data(id,lane_id,clip_id,data) SELECT 81,81,NULL,data FROM automation_data LIMIT 1;");
    const auto withPan = library::capture(*from, 1, 1);
    const auto old = digestProject(*into).text;
    const auto over = library::prepare(*into, withPan, 81, 1040);
    const auto dropped = library::commit(*into, over, Actor::User);
    check(dropped.ok && db.execAndGet("SELECT count(*) FROM automation_lanes WHERE owner_kind='track' AND owner_id=81").getInt() == 2 &&
              db.execAndGet("SELECT count(*) FROM automation_data WHERE lane_id=81 AND clip_id IS NOT NULL").getInt() == 1,
          "SC-143: reuse Pan and omit the unused volume lane: " + dropped.error);
    check(dropped.ok && db.execAndGet("SELECT length_ticks FROM clips WHERE track_id=81 AND pos_ticks=960").getInt64() == 80,
          "SC-143: trim the old clip at the new clip's start");
    const auto bound = engine::bindStripAutomation(engine::compileAutomation(rows::readModel(*into), 48000.), {});
    const auto strip = bound->byTrack.find(81);
    check(strip != bound->byTrack.end() && strip->second.pan && strip->second.pan->clipEnvelopes.size() == 1,
          "SC-143: the played Pan lane has the imported envelope");
    check(dropped.ok && History(*into).undo().ok && digestProject(*into).text == old,
          "SC-143: Undo restores the whole overlapped clip and original lanes");
    const auto fresh = library::commit(*into, library::prepare(*into, withPan, 80, 0), Actor::User);
    check(fresh.ok && db.execAndGet("SELECT count(*) FROM automation_lanes WHERE owner_kind='track' AND owner_id=80").getInt() == 1,
          "SC-143: a fresh track gets only the lane carrying the envelope");
    check(fresh.ok && History(*into).undo().ok, "SC-143: remove the fresh-track drop");
    const auto newTrack = library::prepare(*into, withPan);
    const auto newDrop = library::commit(*into, newTrack, Actor::User);
    check(newDrop.ok && db.execAndGet("SELECT count(*) FROM automation_lanes WHERE owner_kind='track' AND owner_id=" +
              std::to_string(newTrack.track)).getInt() == 1, "SC-143: a new track omits the source song's empty lanes");
    check(newDrop.ok && History(*into).undo().ok, "SC-143: remove the new track");
    from->db().exec("UPDATE clips SET length_ticks=40 WHERE id=1");
    const auto middle = library::prepare(*into, library::capture(*from, 1, 1), 81, 1000);
    const auto split = library::commit(*into, middle, Actor::User);
    check(split.ok && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=81 AND ((pos_ticks=960 AND length_ticks=40)"
                                    " OR (pos_ticks=1000 AND length_ticks=40) OR (pos_ticks=1040 AND length_ticks=80))").getInt() == 3,
          "SC-143: a middle drop keeps both uncovered parts with distinct ids: " + split.error);
    check(split.ok && History(*into).undo().ok && digestProject(*into).text == old,
          "SC-143: one Undo rejoins both parts");
    from->db().exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,"
                    "pos_ns=4567,length_ns=9000000 WHERE id=2");
    const auto linear = library::prepare(*into, library::capture(*from, 1, 2), 81, 1920);
    const auto timed = library::commit(*into, linear, Actor::User);
    check(timed.ok && db.execAndGet("SELECT pos_ns FROM clips WHERE name='Other'").getInt64() == edit::TimeMap(db).nanos(1920) &&
              db.execAndGet("SELECT pos_ticks IS NULL FROM clips WHERE name='Other'").getInt() == 1,
          "SC-143: a linear clip lands in nanoseconds at the destination song's drop tick: " + timed.error);
}

// SC-56, SC-143: a Browser clip dropped onto an existing MIDI track keeps its
// Bank, Sub-Bank and Program, as it does on a new track. Undo takes them away
// with the clip.
void libraryClipKeepsProgram() {
    test::TempDirectory directory{"track_delete", "library-program"};
    StoreError error{};
    auto from = Store::create(directory.path() / "from.adi", error);
    auto into = from ? Store::create(directory.path() / "into.adi", error) : nullptr;
    if (!into) throw std::runtime_error(toString(error));
    from->db().exec("INSERT INTO tracks(id,kind,name) VALUES(12,'midi','Keys');INSERT INTO mixer_strip(track_id) VALUES(12);"
                    "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(31,12,'midi','Verse',0,960)");
    check(OpJournal(*from).commit(op("clip.setProgram", {{"id", 31}, {"bank", 2}, {"subBank", 5}, {"program", 42}})).ok,
          "SC-56: set the source clip's Bank, Sub-Bank and Program");
    const auto item = library::capture(*from, 12, 31);
    auto &db = into->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(80,'midi','Empty'),(81,'midi','Busy');"
            "INSERT INTO mixer_strip(track_id) VALUES(80),(81);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(90,81,'midi',0,100)");
    const auto kept = [&](std::int64_t track) {
        return db.execAndGet("SELECT count(*) FROM midi_clip_programs p JOIN clips c ON c.id=p.clip_id WHERE c.track_id=" +
                             std::to_string(track) + " AND p.bank=2 AND p.sub_bank=5 AND p.program=42").getInt();
    };
    const auto initial = digestProject(*into).text;
    for (const auto &[target, tick, clips, name] : {std::tuple<std::int64_t, std::int64_t, int, const char *>{80, 720, 1, "an empty"},
                                                    std::tuple<std::int64_t, std::int64_t, int, const char *>{81, 960, 2, "a busy"}}) {
        const auto placed = library::commit(*into, library::prepare(*into, item, target, tick), Actor::User);
        check(placed.ok && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=" + std::to_string(target)).getInt() == clips &&
                  kept(target) == 1,
              std::string("SC-56, SC-143: a Browser clip dropped on ") + name + " MIDI track keeps its program: " + placed.error);
        check(placed.ok && History(*into).undo().ok && digestProject(*into).text == initial &&
                  db.execAndGet("SELECT count(*) FROM midi_clip_programs").getInt() == 0,
              std::string("SC-56, SC-143: Undo of the drop on ") + name + " MIDI track removes the program with the clip");
    }
    const auto fresh = library::prepare(*into, item);
    const auto added = library::commit(*into, fresh, Actor::User);
    check(added.ok && kept(fresh.track) == 1, "SC-56, SC-143: a Browser clip on a new track keeps its program: " + added.error);
}

// A track with one Arrangement clip and one clip in a Session slot. Slot rows keep their scene ids,
// so they only mean something in their own song.
void slotSource(Store &store, const std::filesystem::path &wav, bool launch) {
    {
        audio::WavWriter file(wav, 48000, 1, audio::WavFormat::Float32);
        std::array<float, 9600> audioData{};
        audioData.fill(.25f);
        file.write(audioData.data(), 9600);
    }
    OpRequest mediaOp;
    const auto captured = media::prepareImport(store, wav, 1, 1, mediaOp);
    if (!captured.ok || !OpJournal(store).commit(mediaOp).ok)
        throw std::runtime_error("Capture a sample for the slot source: " + captured.error);
    store.db().exec(
        "INSERT INTO media_files(id,hash_blake3,orig_name) VALUES(2,lower(hex(zeroblob(32))),'Slot.wav');"
        "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Loops'),(9,'master','Main');"
        "INSERT INTO scenes(id,ord,name) VALUES(7,0,'Verse'),(8,1,'Chorus');"
        "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
        "(11,1,'audio','Placed',400,160),(12,1,'audio','Slotted',0,320);"
        "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(11,1,0,960),(12,2,0,960);"
        "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(12,320);"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(1,7,12,1),(1,8,NULL,0);"
        "INSERT INTO device_chains(id,track_id,name) VALUES(1,1,'Chain');"
        "INSERT INTO devices(id,chain_id,name) VALUES(1,1,'Gain');"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES"
        "(1,'track',1,'volume'),(2,'track',1,'pan'),(3,'device',1,'gain');");
    if (launch)
        store.db().exec("INSERT INTO clip_launch(clip_id,launch_mode,follow_a,follow_a_scene_id) VALUES(12,1,9,8)");
    // Volume carries an envelope of each clip, Pan only the slotted clip's, and the device only the song's.
    const std::array<AutomationPoint, 1> points{{{12, 0.5, 0.f, 0, 0, 0, 1}}};
    const auto stream = writeStream<AutomationPoint>(FourCC::Automation, points);
    SQLite::Statement envelope(store.db(), "INSERT INTO automation_data(lane_id,clip_id,data) VALUES(?,?,?)");
    for (const auto &[lane, clip] : {std::pair{1, 11}, {1, 12}, {2, 12}, {3, 0}}) {
        envelope.bind(1, lane);
        if (clip != 0)
            envelope.bind(2, clip);
        else
            envelope.bind(2);
        envelope.bind(3, stream.data(), static_cast<int>(stream.size()));
        envelope.exec();
        envelope.reset();
    }
}
// Only the Arrangement clip and what belongs to it are on the new track, and no row points outside the song.
bool onlyPlacedClip(SQLite::Database &db, std::int64_t track, std::int64_t position) {
    const auto id = std::to_string(track);
    SQLite::Statement violations(db, "PRAGMA foreign_key_check");
    return db.execAndGet("SELECT count(*) FROM clips WHERE track_id=" + id).getInt() == 1 &&
           db.execAndGet("SELECT count(*) FROM clips WHERE name='Placed' AND pos_ticks=" + std::to_string(position) +
                         " AND track_id=" + id).getInt() == 1 &&
           db.execAndGet("SELECT count(*) FROM clip_slots WHERE track_id=" + id).getInt() == 0 &&
           !violations.executeStep();
}
void slotsStayInTheirSong() {
    const auto attempt = [](const std::string &what, const auto &work) {
        try {
            work();
        } catch (const std::exception &e) {
            check(false, what + ": " + e.what());
        }
    };
    for (const bool launch : {false, true}) {
        test::TempDirectory folder("track_delete", "session-slots");
        const std::string with = launch ? " (with launch settings)" : "";
        StoreError error{};
        const auto from = Store::create(folder.path() / "source.adi", error);
        const auto noScenes = Store::create(folder.path() / "no-scenes.adi", error);
        const auto sameScene = Store::create(folder.path() / "same-scene.adi", error);
        if (!from || !noScenes || !sameScene)
            throw std::runtime_error(toString(error));
        slotSource(*from, folder.path() / "Placed.wav", launch);
        for (auto *song : {noScenes.get(), sameScene.get()})
            song->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Own'),(2,'audio','Empty'),(9,'master','Main');"
                            "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(12,1,'audio','Mine',0,100)");
        sameScene->db().exec("INSERT INTO scenes(id,ord,name) VALUES(7,0,'Unrelated');"
                             "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,7,12)");
        const auto source = digestProject(*from).text;
        const auto undone = [](Store &song, const std::string &before) {
            const auto after = digestProject(song).text;
            return History(song).undo().ok && digestProject(song).text == before && History(song).redo().ok &&
                   digestProject(song).text == after && History(song).undo().ok && digestProject(song).text == before;
        };

        for (auto *song : {noScenes.get(), sameScene.get()}) {
            const auto into = (song == noScenes.get() ? " into a song without scenes" : " into a song with the same scene id") + with;
            auto &db = song->db();
            const auto before = digestProject(*song).text;
            const auto slots = db.execAndGet("SELECT count(*) FROM clip_slots").getInt();
            attempt("import a track" + into, [&] {
                const auto item = library::capture(*from, 1, std::nullopt);
                check(item.omittedSessionClips, "the person can be told that Session clips stay behind" + into);
                const auto transfer = library::prepare(*song, item);
                const auto result = library::commit(*song, transfer, Actor::User);
                check(result.ok, "import a track" + into + ": " + result.error);
                if (!result.ok)
                    return;
                const auto track = std::to_string(transfer.track);
                check(onlyPlacedClip(db, transfer.track, 400) &&
                          db.execAndGet("SELECT count(*) FROM clip_slots").getInt() == slots &&
                          db.execAndGet("SELECT count(*) FROM clip_launch").getInt() == 0,
                      "the Arrangement clip comes alone, never a slotted clip at position zero," + into);
                check(db.execAndGet("SELECT count(*) FROM media_files").getInt() == 1 &&
                          db.execAndGet("SELECT count(*) FROM clip_properties").getInt() == 0 &&
                          db.execAndGet("SELECT count(*) FROM automation_data").getInt() == 2 &&
                          db.execAndGet("SELECT count(*) FROM automation_lanes WHERE param_ref='volume' AND owner_id=" + track).getInt() == 1 &&
                          db.execAndGet("SELECT count(*) FROM automation_lanes").getInt() == 2,
                      "the slotted clip's sample, settings and envelopes stay out" + into);
                check(undone(*song, before), "Undo of the track gives the song back exactly" + into);
            });
            for (const std::int64_t target : {0, 1, 2})
                attempt("one clip on track " + std::to_string(target) + into, [&] {
                    const auto item = library::capture(*from, 1, 11);
                    check(!item.omittedSessionClips, "one clip on its own leaves nothing out to tell about");
                    const auto transfer = library::prepare(*song, item, target, 960);
                    const auto result = library::commit(*song, transfer, Actor::User);
                    check(result.ok && db.execAndGet("SELECT count(*) FROM clips WHERE name='Placed' AND pos_ticks=960 AND track_id=" +
                                                     std::to_string(transfer.track)).getInt() == 1 &&
                              db.execAndGet("SELECT count(*) FROM clips").getInt() == 2 &&
                              db.execAndGet("SELECT count(*) FROM clip_slots").getInt() == slots,
                          "one Browser clip lands on track " + std::to_string(target) + into + ": " + result.error);
                    check(result.ok && undone(*song, before), "Undo of the one clip gives the song back exactly" + into);
                });
        }

        for (const bool single : {false, true})
            attempt("save to the Browser" + with, [&] {
                const auto file = folder.path() / "Library" / (single ? "Placed.clip.adi" : "Loops.adi");
                std::filesystem::create_directories(file.parent_path());
                const auto saved = library::save(library::capture(*from, 1, single ? std::optional<std::int64_t>(11) : std::nullopt), file);
                check(saved.ok, "save to the Browser" + with + ": " + saved.error);
                if (!saved.ok)
                    return;
                const auto copy = Store::open(file, error, true);
                check(copy && onlyPlacedClip(copy->db(), copy->db().execAndGet("SELECT id FROM tracks WHERE name='Loops'").getInt64(),
                                             single ? 0 : 400) &&
                          copy->db().execAndGet("SELECT count(*) FROM clips").getInt() == 1 &&
                          copy->db().execAndGet("SELECT count(*) FROM scenes").getInt() == 0 &&
                          copy->db().execAndGet("SELECT count(*) FROM clip_launch").getInt() == 0,
                      "the library file holds the Arrangement clip without Session rows" + with);
            });

        // Inside the song the clip can be copied or moved to a new track, and the slots stay where they are.
        auto &db = from->db();
        for (const bool copy : {true, false})
            attempt((copy ? "copy" : "move") + std::string(" the Arrangement clip to a new track") + with, [&] {
                auto drop = detail::copyTrackForClipDrop(db, 1, 11, copy, 0, 1);
                std::vector<OpRequest> ops{op("track.create", {{"id", drop.id}, {"kind", "audio"}, {"contents", drop.contents}}),
                                           op("clip.move", {{"id", drop.clip}, {"track", drop.id}, {"to", 960}})};
                if (drop.moveEnvelopes)
                    ops.push_back(*drop.moveEnvelopes);
                const auto result = OpJournal(*from).commit(ops);
                check(result.ok && onlyPlacedClip(db, drop.id, 960) &&
                          db.execAndGet("SELECT count(*) FROM clips WHERE track_id=1").getInt() == (copy ? 2 : 1) &&
                          db.execAndGet("SELECT count(*) FROM clip_slots WHERE track_id=1").getInt() == 2 &&
                          db.execAndGet("SELECT count(*) FROM clip_launch").getInt() == (launch ? 1 : 0),
                      (copy ? "copy" : "move") + std::string(" the Arrangement clip to a new track") + with + ": " + result.error);
                check(result.ok && undone(*from, source), "Undo of the new track gives the song back exactly" + with);
            });

        attempt("duplicate the track" + with, [&] {
            const auto contents = detail::copyTrackContents(db, detail::captureTrackForCopy(db, 1), 0, 1);
            const auto id = std::to_string(contents.at("root").get<std::int64_t>());
            const auto result = OpJournal(*from).commit(op("track.create", {{"id", contents.at("root")}, {"kind", "audio"}, {"contents", contents}}));
            check(result.ok && db.execAndGet("SELECT count(*) FROM clip_slots s JOIN clips c ON c.id=s.clip_id "
                                             "WHERE s.scene_id=7 AND c.id<>12 AND c.name='Slotted' AND c.track_id=s.track_id AND s.track_id=" + id).getInt() == 1 &&
                      db.execAndGet("SELECT count(*) FROM clip_slots WHERE scene_id=8 AND clip_id IS NULL AND has_stop=0 AND track_id=" + id).getInt() == 1 &&
                      db.execAndGet("SELECT count(*) FROM clip_launch WHERE follow_a_scene_id=8").getInt() == (launch ? 2 : 0) &&
                      db.execAndGet("SELECT count(*) FROM clips WHERE track_id=" + id).getInt() == 2,
                  "Duplicate Track in the same song keeps the slots" + with + ": " + result.error);
            check(result.ok && undone(*from, source), "Undo of Duplicate Track gives the song back exactly" + with);
        });
        attempt("paste a copied track after deleting scenes" + with, [&] {
            // The arrangement clip was linked to the slot clip when copied.
            db.exec("UPDATE clips SET alias_of=12 WHERE id=11");
            if (launch) db.exec("UPDATE clip_launch SET follow_b=9,follow_b_scene_id=8 WHERE clip_id=12");
            const auto copied = detail::captureTrackForCopy(db, 1);
            db.exec("UPDATE clips SET alias_of=NULL WHERE id=11");
            if (launch) db.exec("UPDATE clip_launch SET follow_b=0,follow_b_scene_id=NULL WHERE clip_id=12");
            check(OpJournal(*from).commit(op("scene.delete", {{"id", 8}})).ok,
                  "delete scene 8 referenced by a copied Stop-disabled slot and Follow Action" + with);
            const auto contents = detail::copyTrackContents(db, copied, 0, 1);
            const auto id = std::to_string(contents.at("root").get<std::int64_t>());
            const auto result = OpJournal(*from).commit(op("track.create", {{"id", contents.at("root")}, {"kind", "audio"}, {"contents", contents}}));
            check(result.ok && db.execAndGet("SELECT count(*) FROM pragma_foreign_key_check").getInt() == 0 &&
                      db.execAndGet("SELECT count(*) FROM clip_slots WHERE scene_id=8 AND track_id=" + id).getInt() == 0 &&
                      db.execAndGet("SELECT count(*) FROM clips c JOIN clip_slots s ON c.alias_of=s.clip_id "
                                    "WHERE s.track_id=c.track_id AND c.track_id=" + id).getInt() == 1 &&
                      db.execAndGet("SELECT count(*) FROM clip_slots WHERE scene_id=7 AND clip_id IS NOT NULL AND track_id=" + id).getInt() == 1 &&
                      db.execAndGet("SELECT count(*) FROM clip_launch l JOIN clips c ON c.id=l.clip_id "
                                    "WHERE c.track_id=" + id + " AND l.follow_a=0 AND l.follow_a_scene_id IS NULL "
                                    "AND l.follow_b=0 AND l.follow_b_scene_id IS NULL").getInt() == (launch ? 1 : 0),
                  "pasting after deleting scene 8 drops the missing slot and clears the dangling Jump" + with + ": " + result.error);
            check(OpJournal(*from).commit(op("scene.delete", {{"id", 7}})).ok,
                  "delete scene 7 referenced by a copied occupied slot" + with);
            const auto withoutBoth = detail::copyTrackContents(db, copied, 0, 2);
            const auto id2 = std::to_string(withoutBoth.at("root").get<std::int64_t>());
            const auto result2 = OpJournal(*from).commit(op("track.create", {{"id", withoutBoth.at("root")}, {"kind", "audio"}, {"contents", withoutBoth}}));
            check(result2.ok && db.execAndGet("SELECT count(*) FROM pragma_foreign_key_check").getInt() == 0 &&
                      db.execAndGet("SELECT count(*) FROM clip_slots WHERE track_id=" + id2).getInt() == 0 &&
                      db.execAndGet("SELECT alias_of IS NULL FROM clips WHERE track_id=" + id2).getInt() == 1 &&
                      onlyPlacedClip(db, withoutBoth.at("root").get<std::int64_t>(), 400),
                  "pasting after deleting scene 7 omits its slot clip instead of placing it at bar 1" + with + ": " + result2.error);
            History history(*from);
            check(history.undo().ok && history.undo().ok && history.undo().ok && history.undo().ok &&
                      digestProject(*from).text == source,
                  "undoing scene deletions and pastes restores the song exactly" + with);
        });
        check(digestProject(*from).text == source, "the source song remains untouched" + with);
    }
}

void copyTrackAfterDeletingExternalTargets() {
    test::TempDirectory folder("track_delete", "external-targets");
    StoreError error{};
    auto store = Store::create(folder.path() / "song.adi", error);
    auto other = Store::create(folder.path() / "other.adi", error);
    if (!store || !other)
        throw std::runtime_error(toString(error));
    const char *staged =
        "CREATE TABLE IF NOT EXISTS groove_pool ("
        "id INTEGER PRIMARY KEY CHECK (id>0), name TEXT NOT NULL CHECK (length(name)>0),"
        "length_ticks INTEGER NOT NULL CHECK (length_ticks>0), base_ticks INTEGER NOT NULL CHECK (base_ticks>0),"
        "quantize REAL NOT NULL DEFAULT 0, timing REAL NOT NULL DEFAULT 100,"
        "random REAL NOT NULL DEFAULT 0, velocity REAL NOT NULL DEFAULT 0, data BLOB NOT NULL) STRICT;"
        "CREATE TABLE IF NOT EXISTS clip_grooves ("
        "clip_id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,"
        "groove_id INTEGER NOT NULL REFERENCES groove_pool(id) ON DELETE CASCADE) STRICT;"
        "CREATE TABLE IF NOT EXISTS rack_drum_chains ("
        "chain_id INTEGER PRIMARY KEY REFERENCES device_chains(id) ON DELETE CASCADE,"
        "receive_note INTEGER CHECK (receive_note BETWEEN 0 AND 127),"
        "play_note INTEGER CHECK (play_note BETWEEN 0 AND 127),"
        "choke_group INTEGER CHECK (choke_group BETWEEN 1 AND 16),"
        "is_return INTEGER NOT NULL DEFAULT 0 CHECK (is_return IN (0,1))) STRICT;"
        "CREATE TABLE IF NOT EXISTS rack_chain_sends ("
        "id INTEGER PRIMARY KEY,"
        "chain_id INTEGER NOT NULL REFERENCES rack_drum_chains(chain_id) ON DELETE CASCADE,"
        "return_chain_id INTEGER REFERENCES rack_drum_chains(chain_id) ON DELETE CASCADE,"
        "return_track_id INTEGER REFERENCES tracks(id) ON DELETE CASCADE,"
        "gain_db REAL NOT NULL DEFAULT 0.0 CHECK (gain_db BETWEEN -150.0 AND 6.0),"
        "CHECK ((return_chain_id IS NULL) <> (return_track_id IS NULL))) STRICT;";
    auto &db = store->db();
    auto &otherDb = other->db();
    db.exec(staged);
    otherDb.exec(staged);
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(10,'group','VCA'),(11,'return','Verb'),(12,'audio','Drums'),(900,'master','Main');"
            "INSERT INTO tracks(id,kind,name) VALUES(13,'group','Group A'),(14,'group','Group B');"
            "INSERT INTO tracks(id,kind,name,parent_id) VALUES(15,'return','Group A Verb',13),(16,'audio','Grouped Drums',13);"
            "INSERT INTO mixer_strip(track_id,vca_group_id) VALUES(12,10);"
            "INSERT INTO remote_hosts(id,name,host,port) VALUES(50,'Studio','127.0.0.1',55055);"
            "INSERT INTO groove_pool(id,name,length_ticks,base_ticks,data) VALUES(70,'Swing',5765760,1441440,X'00');"
            "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(100,12,'audio','Loop',0,960);"
            "INSERT INTO clip_grooves(clip_id,groove_id) VALUES(100,70);"
            "INSERT INTO device_chains(id,track_id,name) VALUES(20,12,'Root'),(22,16,'Grouped Root');"
            "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind,remote_host_id) VALUES(30,20,'Drum Rack',1,'drum',50),(31,22,'Grouped Drum Rack',1,'drum',NULL);"
            "INSERT INTO device_chains(id,parent_device_id,name) VALUES(21,30,'Pad'),(23,31,'Grouped Pad');"
            "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,is_return) VALUES(21,36,36,0),(23,36,36,0);"
            "INSERT INTO rack_chain_sends(id,chain_id,return_track_id,gain_db) VALUES(40,21,11,-6.0),(41,23,15,-4.0);");
    const auto copied = detail::captureTrackForCopy(db, 12);
    const auto groupedCopied = detail::captureTrackForCopy(db, 16);
    const auto libraryCopied = detail::captureLibraryRows(db, 12, std::nullopt);

    // Pasting a drum track with a grouped return send into a different group drops the unreachable send,
    // while pasting inside the same group keeps it.
    {
        const auto crossGroup = detail::copyTrackContents(db, groupedCopied, 14, 0);
        const auto crossId = crossGroup.at("root").get<std::int64_t>();
        const auto crossCommit = OpJournal(*store).commit(op("track.create", {{"id", crossId}, {"kind", "audio"}, {"contents", crossGroup}}));
        check(crossCommit.ok &&
                  db.execAndGet("SELECT count(*) FROM rack_chain_sends s JOIN device_chains c ON c.id=s.chain_id "
                                "JOIN devices d ON d.id=c.parent_device_id JOIN device_chains r ON r.id=d.chain_id "
                                "WHERE r.track_id=" + std::to_string(crossId)).getInt() == 0,
              "pasting a drum track into another group drops its send to the source group's private return");
        const auto sameGroup = detail::copyTrackContents(db, groupedCopied, 13, 1);
        const auto sameId = sameGroup.at("root").get<std::int64_t>();
        const auto sameCommit = OpJournal(*store).commit(op("track.create", {{"id", sameId}, {"kind", "audio"}, {"contents", sameGroup}}));
        check(sameCommit.ok &&
                  db.execAndGet("SELECT count(*) FROM rack_chain_sends s JOIN device_chains c ON c.id=s.chain_id "
                                "JOIN devices d ON d.id=c.parent_device_id JOIN device_chains r ON r.id=d.chain_id "
                                "WHERE r.track_id=" + std::to_string(sameId) + " AND s.return_track_id=15").getInt() == 1,
              "pasting a drum track inside the same group keeps its send to that group's return");
        check(History(*store).undo().ok && History(*store).undo().ok, "undo grouped drum send pastes");
    }

    // Delete all four external targets before pasting in the same project.
    check(OpJournal(*store).commit(op("track.delete", {{"id", 10}})).ok &&
              OpJournal(*store).commit(op("track.delete", {{"id", 11}})).ok,
          "delete VCA group track and return track");
    db.exec("DELETE FROM remote_hosts WHERE id=50; DELETE FROM groove_pool WHERE id=70;");
    const auto beforePaste = digestProject(*store).text;
    const auto contents = detail::copyTrackContents(db, copied, 0, 2);
    const auto pastedId = contents.at("root").get<std::int64_t>();
    const auto pasted = OpJournal(*store).commit(op("track.create", {{"id", pastedId}, {"kind", "audio"}, {"contents", contents}}));
    const auto sid = std::to_string(pastedId);
    check(pasted.ok && db.execAndGet("SELECT count(*) FROM pragma_foreign_key_check").getInt() == 0 &&
              db.execAndGet("SELECT vca_group_id IS NULL FROM mixer_strip WHERE track_id=" + sid).getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                            "WHERE c.track_id=" + sid + " AND d.remote_host_id IS NULL").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clip_grooves g JOIN clips c ON c.id=g.clip_id "
                            "WHERE c.track_id=" + sid).getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM rack_chain_sends s JOIN device_chains c ON c.id=s.chain_id "
                            "JOIN devices d ON d.id=c.parent_device_id JOIN device_chains r ON r.id=d.chain_id "
                            "WHERE r.track_id=" + sid).getInt() == 0,
          "pasting a track after deleting its VCA group, remote host, groove and drum return succeeds cleanly: " + pasted.error);
    const auto afterPaste = digestProject(*store).text;
    History history(*store);
    check(history.undo().ok && digestProject(*store).text == beforePaste &&
              history.redo().ok && digestProject(*store).text == afterPaste,
          "Undo and Redo of the cleaned track paste match exactly");

    // In another song with colliding IDs, none of the external references may bind across songs.
    otherDb.exec("INSERT INTO tracks(id,kind,name) VALUES(10,'group','OtherVCA'),(11,'return','OtherVerb'),(900,'master','Main');"
                 "INSERT INTO remote_hosts(id,name,host,port) VALUES(50,'Other','127.0.0.2',55056);"
                 "INSERT INTO groove_pool(id,name,length_ticks,base_ticks,data) VALUES(70,'OtherSwing',5765760,1441440,X'00');");
    RowIds foreignIds(otherDb);
    const auto imported = detail::cloneLibraryRows(otherDb, libraryCopied, std::nullopt, 0, 0, foreignIds);
    const auto created = OpJournal(*other).commit(op("track.create", {{"id", imported.id}, {"kind", "audio"}, {"contents", imported.contents}}));
    const auto fid = std::to_string(imported.id);
    check(created.ok && otherDb.execAndGet("SELECT count(*) FROM pragma_foreign_key_check").getInt() == 0 &&
              otherDb.execAndGet("SELECT vca_group_id IS NULL FROM mixer_strip WHERE track_id=" + fid).getInt() == 1 &&
              otherDb.execAndGet("SELECT count(*) FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                                 "WHERE c.track_id=" + fid + " AND d.remote_host_id IS NULL").getInt() == 1 &&
              otherDb.execAndGet("SELECT count(*) FROM clip_grooves").getInt() == 0 &&
              otherDb.execAndGet("SELECT count(*) FROM rack_chain_sends").getInt() == 0,
          "foreign track import never binds VCA, remote host, groove or drum return by colliding numeric ID: " + created.error);
}

}
int main(){try{fullInverse();libraryClipTransfer();libraryClipKeepsProgram();mainCannotBeDeleted();copyAGroup();pasteDropsCrossGroupReturnSend();batchAndConflicts();ungroupAndGuards();legacyAndReplay();transferPanelAxes();transferRackAutoSelect();outputModeFollowsTrackLifecycle();instrumentClearsMidiTo();instrumentMoveClearsMidiTo();midiOutputFollowsTrackLifecycle();audioInputFollowsReceiverLifecycle();audioInputFollowsDeviceMove();libraryImportKeepsRoutesBetweenTracks();slotsStayInTheirSong();copyTrackAfterDeletingExternalTargets();}catch(const std::exception& error){check(false,error.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
