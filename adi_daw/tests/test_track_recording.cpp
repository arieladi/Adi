// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/track_recording.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "adi/textproj_store.hpp"
#include "adi/row_capture.hpp"
#include "adi/textproj.hpp"
#include "adi/track_image.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
namespace {
using namespace adi;using namespace adi::engine;
int checks=0,failures=0;
void check(bool ok,const char* text){++checks;if(!ok){++failures;std::printf("FAIL %s\n",text);}}
struct Project {
    test::TempDirectory directory{"track_recording","project"};std::unique_ptr<Store> store;
    Project(){StoreError error{};store=Store::create(directory.path()/"song.adi",error);if(!store)throw std::runtime_error(toString(error));store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'midi','Keys'),(2,'audio','Audio')");}
};
CommitResult set(Store& store,const char* type,Payload payload){OpRequest request;request.opType=type;request.payload=std::move(payload);return OpJournal(store).commit(request);}
void historyAndSharing() {
    Project project;auto& store=*project.store;auto& db=store.db();
    const auto first=SnapshotBuilder::fromStore(store);
    check(first->findTrack(1)->recording==TrackRecordingOptions{} && readTrackRecordingOptions(store).empty(),"old/missing rows expose 1/16 Rec-Q, free Play-Q and retained monitoring latency without writes");
    check(set(store,"track.setRecordQuantize",{{"id",1},{"on",false}}).ok && History(store).undo().ok &&
        db.execAndGet("SELECT count(*) FROM track_recording_options").getInt()==0,"undo of first policy touch restores absence, not a default row");
    check(History(store).redo().ok && !readTrackRecordingOptions(store).at(1).recordEnabled,"redo restores the captured per-track switch");
    check(History(store).undo().ok,"policy sharing fixture returns to absent defaults");
    std::shared_ptr<const TrackNode> oldTrack=first->tracks.front();auto frame=SnapshotBuilder::fromStore(store);
    const std::array<std::pair<const char*,Payload>,6> edits={{{"track.setRecordQuantize",{{"id",1},{"on",false}}},
        {"track.setRecordQuantize",{{"id",1},{"on",false},{"grid","1/8"}}},
        {"track.setPlayQuantize",{{"id",1},{"on",true}}},
        {"track.setPlayQuantize",{{"id",1},{"on",true},{"grid","1/32"}}},
        {"track.setPlayQuantize",{{"id",1},{"on",true},{"forgivenessMs",30.0}}},
        {"track.setKeepMonitoringLatency",{{"id",1},{"on",false}}}}};
    for(const auto& [type,payload]:edits) {
        const auto previous=std::move(frame);check(set(store,type,payload).ok,"policy op commits");frame=SnapshotBuilder::fromStore(store,*previous);
        check(frame->findTrack(1)!=previous->findTrack(1) && frame->findTrack(2)==previous->findTrack(2),"each recording field changes only its owning track's shared node");
    }
    const auto options=frame->findTrack(1)->recording;
    check(!options.recordEnabled && options.recordGrid=="1/8" && options.playEnabled && options.playGrid=="1/32" && options.playForgivenessMs==30 && !options.keepMonitoringLatency &&
        oldTrack->recording==TrackRecordingOptions{},"snapshot exposes every policy field and old frames stay immutable");
    const auto projection=textproj::projectStore(store).text;
    check(rows::readModel(store).tracks.front().recording==options && projection.find("recQuantizeOff")!=std::string::npos &&
        projection.find("recGrid")!=std::string::npos && projection.find("playQuantize")!=std::string::npos &&
        projection.find("playGrid")!=std::string::npos && projection.find("playForgivenessMs 30")!=std::string::npos &&
        projection.find("discardMonitoringLatency")!=std::string::npos,"row model and deterministic text projection expose all non-default recording policy");
    auto shared=SnapshotBuilder::fromStore(store,*frame);check(shared->tracks==frame->tracks,"unchanged recording policy shares nodes");
    db.exec("ALTER TABLE track_recording_options ADD COLUMN future_data BLOB");db.exec("UPDATE track_recording_options SET future_data=x'00ff00'");
    check(set(store,"track.setKeepMonitoringLatency",{{"id",1},{"on",true}}).ok,"capture complete future recording row");
    db.exec("UPDATE track_recording_options SET future_data=x'ab'");
    check(History(store).undo().ok && db.execAndGet("SELECT hex(future_data) FROM track_recording_options").getString()=="00FF00" && !readTrackRecordingOptions(store).at(1).keepMonitoringLatency,"inverse restores full typed future BLOB and original policy");
    OpContext context{store,db};bool futureIgnored=false;std::string replayError;
    for(const auto& op:trackRecordingOps())if(op.name=="track.setKeepMonitoringLatency") {
        futureIgnored=op.apply(context,{{"id",2},{"on",false},{"grid","future meaning"},{"forgivenessMs",999.0}},replayError);
    }
    check(futureIgnored && readTrackRecordingOptions(store).at(2).playGrid=="1/16" &&
        readTrackRecordingOptions(store).at(2).playForgivenessMs==0,"old log reader ignores future fields outside each op's declared contract");
    const auto count=OpJournal(store).count();
    check(!set(store,"track.setRecordQuantize",{{"id",999},{"on",true}}).ok &&
        !set(store,"track.setRecordQuantize",{{"id",1},{"on",true},{"grid","1/7"}}).ok &&
        !set(store,"track.setPlayQuantize",{{"id",1},{"on",true},{"forgivenessMs",-1.0}}).ok &&
        !set(store,"track.setPlayQuantize",{{"id",1},{"on",true},{"forgivenessMs",std::numeric_limits<double>::infinity()}}).ok &&
        !set(store,"track.setKeepMonitoringLatency",{{"id",std::numeric_limits<std::uint64_t>::max()},{"on",true}}).ok && OpJournal(store).count()==count,"missing IDs, bad grids/nonfinite forgiveness and overflowing IDs refuse atomically");
    const auto file=store.path();project.store.reset();StoreError error{};project.store=Store::open(file,error);
    check(project.store && readTrackRecordingOptions(*project.store).at(1)==options,"track policy survives close/reopen");
}
void rootDefaults() {
    test::TempDirectory directory{"track_recording","root"};StoreError error{};
    auto store=Store::createNewProject(directory.path()/"root.adi",error,"off",false);
    check(store && !History(*store).canUndo() && OpJournal(*store).count()==0 &&
        readTrackRecordingOptions(*store).size()==4 &&
        !SnapshotBuilder::fromStore(*store)->findTrack(2)->recording.recordEnabled &&
        !SnapshotBuilder::fromStore(*store)->findTrack(5)->recording.keepMonitoringLatency,
        "New captures inherited policy for all four initial tracks in the history root");
    const auto invalid=directory.path()/"invalid.adi";
    check(!Store::createNewProject(invalid,error,"bad choice",true) && !std::filesystem::exists(invalid),
        "invalid New recording defaults create no partial file");
    // SC-562: while 1.32 is staged New has no triplet table, so a triplet default records on its straight base (ADR-0286 d7).
    const auto triplets=Store::createNewProject(directory.path()/"triplets.adi",error,"1/16T",true);
    check(triplets && readTrackRecordingOptions(*triplets).size()==4 && readTrackRecordingOptions(*triplets).at(5).recordEnabled &&
        readTrackRecordingOptions(*triplets).at(5).recordGrid=="1/16" && !hasRecordQuantizeTripletStorage(*triplets),
        "New with a 1/16T default records its four tracks on straight 1/16 while 1.32 is staged");
}
void inheritedDefaultsAndLegacy() {
    Project project;auto& store=*project.store;
    auto requests=trackRecordingDefaults(3,"1/8",false);OpRequest create;create.opType="track.create";create.payload={{"id",3},{"kind","audio"},{"name","New"}};requests.insert(requests.begin(),create);
    check(OpJournal(store).commit(requests).ok && readTrackRecordingOptions(store).at(3).recordGrid=="1/8" && !readTrackRecordingOptions(store).at(3).keepMonitoringLatency,"new-track batch captures explicit app defaults rather than reading them on replay");
    check(History(store).undo().ok && store.db().execAndGet("SELECT count(*) FROM tracks WHERE id=3").getInt()==0 &&
        store.db().execAndGet("SELECT count(*) FROM track_recording_options").getInt()==0,"one undo removes inherited policy and new track together");
    check(History(store).redo().ok,"new-track defaults replay as captured");
    const auto free=trackRecordingDefaults(4,"off",true);check(!free.front().payload.at("on").get<bool>(),"off registry default creates a Free track explicitly");
    bool refused=false;try{(void)trackRecordingDefaults(4,"unexpected",true);}catch(const std::exception&){refused=true;}check(refused,"unknown registry defaults refuse instead of guessing");
    // This minor added only the optional table: removing it reconstructs the
    // frozen predecessor, with no other native DDL changes.
    {auto gone=adi::tablesAddedAfter(9);for(auto it=gone.rbegin();it!=gone.rend();++it) store.db().exec("DROP TABLE "+*it);} /* every table since 1.9 (chain) */store.db().exec("PRAGMA user_version=1009");store.db().exec("UPDATE adi_meta SET value='9' WHERE key='schema_minor'");
    const auto path=store.path();project.store.reset();StoreError error{};
    project.store=Store::open(path,error,true);
    check(project.store && project.store->schemaMinor()==9 && readTrackRecordingOptions(*project.store).empty() &&
        SnapshotBuilder::fromStore(*project.store)->findTrack(1)->recording==TrackRecordingOptions{},"read-only 1.9 file remains old and exposes policy defaults");
    project.store.reset();project.store=Store::open(path,error);
    check(project.store && project.store->schemaMinor()==adi::kSchemaMinor && project.store->upgradedFromMinor()==9 && readTrackRecordingOptions(*project.store).empty(),"writing upgrades 1.9 additively without creating fake per-track overrides");
}
// SC-562 (ADR-0286 d5, d7, d8): the triplet part lives in the staged 1.32 table.
std::string tripletRow(Store& store,std::int64_t track) {
    SQLite::Statement row(store.db(),"SELECT grid FROM track_record_quantize_triplets WHERE track_id=?");row.bind(1,track);
    return row.executeStep()?row.getColumn(0).getString():std::string{};
}
std::string storedGrid(Store& store,std::int64_t track) {
    SQLite::Statement row(store.db(),"SELECT record_grid FROM track_recording_options WHERE track_id=?");row.bind(1,track);
    return row.executeStep()?row.getColumn(0).getString():std::string{};
}
int projected(Store& store,std::string_view token) {
    const auto text=textproj::projectStore(store).text;const auto needle="recGrid "+textproj::renderLabelToken(token);int found=0;
    for(auto at=text.find(needle);at!=std::string::npos;at=text.find(needle,at+needle.size()))++found;
    return found;
}
int optionRows(Store& store){return store.db().execAndGet("SELECT count(*) FROM track_recording_options").getInt();}
Payload rec(const char* grid,const char* triplets) {
    Payload payload={{"id",1},{"on",true}};if(grid)payload["grid"]=grid;if(triplets)payload["triplets"]=triplets;return payload;
}
void nineChoices(Store& store) {
    struct Case{const char *grid,*triplets,*token,*text;};
    const std::array<Case,4> cases{{{"1/8","only","1/8T","{grid:'1/8',triplets:'only'} stores record_grid '1/8' and one '1/8T' row, projected as recGrid 1/8T"},
        {"1/8","with","1/8+1/8T","{grid:'1/8',triplets:'with'} stores record_grid '1/8' and one '1/8+1/8T' row, projected as recGrid 1/8+1/8T"},
        {"1/16","only","1/16T","{grid:'1/16',triplets:'only'} stores record_grid '1/16' and one '1/16T' row, projected as recGrid 1/16T"},
        {"1/16","with","1/16+1/16T","{grid:'1/16',triplets:'with'} stores record_grid '1/16' and one '1/16+1/16T' row, projected as recGrid 1/16+1/16T"}}};
    for(const auto& item:cases) {
        check(set(store,"track.setRecordQuantize",rec(item.grid,item.triplets)).ok && storedGrid(store,1)==item.grid &&
            tripletRow(store,1)==item.token && projected(store,item.token)==1,item.text);
        check(recordQuantizeChoice(readTrackRecordingOptions(store).at(1))==item.token &&
            recordQuantizeChoice(rows::readModel(store).tracks.front().recording)==item.token,"both readers expose the effective triplet choice");
        check(History(store).undo().ok && optionRows(store)==0 && tripletRow(store,1).empty(),"Undo of a triplet choice restores absence of both rows");
        check(History(store).redo().ok && storedGrid(store,1)==item.grid && tripletRow(store,1)==item.token,"Redo restores the options row and the triplet row");
        check(History(store).undo().ok && optionRows(store)==0,"the triplet fixture returns to absent defaults");
    }
    for(const char* grid:{"1/4","1/8","1/32"})
        check(set(store,"track.setRecordQuantize",rec(grid,nullptr)).ok && storedGrid(store,1)==grid && tripletRow(store,1).empty() &&
            projected(store,grid)==1 && History(store).undo().ok,"a straight choice stores no triplet row");
    check(set(store,"track.setRecordQuantize",{{"id",1},{"on",false}}).ok && tripletRow(store,1).empty() &&
        textproj::projectStore(store).text.find("recQuantizeOff")!=std::string::npos && History(store).undo().ok,"No Quantization stores no triplet row");
}
void tripletRefusals(Store& store) {
    const auto count=OpJournal(store).count();
    check(!set(store,"track.setRecordQuantize",rec("1/4","only")).ok && !set(store,"track.setRecordQuantize",rec("1/32","with")).ok &&
        !set(store,"track.setRecordQuantize",rec("1/8","both")).ok && !set(store,"track.setRecordQuantize",rec(nullptr,"only")).ok &&
        !set(store,"track.setRecordQuantize",rec("1/8T",nullptr)).ok && !set(store,"track.setPlayQuantize",rec("1/8T",nullptr)).ok &&
        OpJournal(store).count()==count && optionRows(store)==0,"triplets on 1/4 or 1/32, an unknown value, triplets without grid and a triplet grid refuse atomically");
}
void tripletToStraight(Store& store) {
    check(set(store,"track.setRecordQuantize",rec("1/8","only")).ok,"set 1/8T before making it straight");
    for(const char* none:{static_cast<const char*>(nullptr),"none"}) {
        const auto count=OpJournal(store).count();
        check(set(store,"track.setRecordQuantize",rec("1/8",none)).ok && OpJournal(store).count()==count+1 && storedGrid(store,1)=="1/8" &&
            tripletRow(store,1).empty() && projected(store,"1/8")==1,"on a 1/8T track, a grid of 1/8 is one step to straight 1/8");
        check(History(store).undo().ok && storedGrid(store,1)=="1/8" && tripletRow(store,1)=="1/8T","Undo of straight 1/8 brings 1/8T back");
    }
    check(set(store,"track.setRecordQuantize",rec("1/16","with")).ok && storedGrid(store,1)=="1/16" && tripletRow(store,1)=="1/16+1/16T" &&
        History(store).undo().ok && storedGrid(store,1)=="1/8" && tripletRow(store,1)=="1/8T","Undo of one triplet choice to another restores the first");
    check(History(store).undo().ok && optionRows(store)==0 && tripletRow(store,1).empty(),"the straight fixture returns to absent defaults");
}
void retainOnToggle(Store& store) {
    check(set(store,"track.setRecordQuantize",rec("1/8","only")).ok && set(store,"track.setRecordQuantize",{{"id",1},{"on",false}}).ok &&
        tripletRow(store,1)=="1/8T" && textproj::projectStore(store).text.find("recQuantizeOff")!=std::string::npos &&
        recordQuantizeChoice(readTrackRecordingOptions(store).at(1))=="off","off keeps the triplet choice");
    check(set(store,"track.setRecordQuantize",{{"id",1},{"on",true}}).ok && tripletRow(store,1)=="1/8T" && projected(store,"1/8T")==1,"off, then on, gives 1/8T again");
    check(History(store).undo().ok && History(store).undo().ok && History(store).undo().ok && optionRows(store)==0,"the toggle fixture returns to absent defaults");
}
void staleTripletIgnored(Store& store) {
    check(set(store,"track.setRecordQuantize",rec("1/8","only")).ok,"set 1/8T before an older setter changes the grid");
    store.db().exec("UPDATE track_recording_options SET record_grid='1/16' WHERE track_id=1");
    check(tripletRow(store,1)=="1/8T" && readTrackRecordingOptions(store).at(1).recordGrid=="1/16" && projected(store,"1/8T")==0 &&
        textproj::projectStore(store).text.find("recGrid")==std::string::npos,"a triplet row whose base does not match record_grid is ignored");
    store.db().exec("UPDATE track_recording_options SET record_grid='1/8' WHERE track_id=1");
    check(projected(store,"1/8T")==1,"an older build's grid moved away and back brings 1/8T back (limit a)");
    check(History(store).undo().ok && optionRows(store)==0,"the stale fixture returns to absent defaults");
}
void olderUndoSimulated(Store& store) {
    check(set(store,"track.setRecordQuantize",rec("1/8","only")).ok,"set 1/8T before an older Undo");
    const auto row=adi::detail::captureRow(store.db(),"track_recording_options","track_id",1);
    check(row && set(store,"track.restoreRecording",{{"id",1},{"row",*row}}).ok && tripletRow(store,1)=="1/8T" && storedGrid(store,1)=="1/8",
        "a pre-1.32 restore without triplets leaves the triplet row alone (limit b)");
    check(History(store).undo().ok && History(store).undo().ok && optionRows(store)==0 && tripletRow(store,1).empty(),"the older Undo fixture returns to absent defaults");
}
void tripletFollowsTrack(Store& store) {
    check(set(store,"track.setRecordQuantize",rec("1/8","only")).ok,"set 1/8T before the track's lifecycle");
    const auto capture=adi::detail::captureTrackForCopy(store.db(),1);const auto copied=adi::detail::copyTrackContents(store.db(),capture,0,2);
    const auto copyId=copied.at("root").get<std::int64_t>();
    check(set(store,"track.create",{{"id",copyId},{"kind","midi"},{"contents",copied}}).ok && copyId!=1 && tripletRow(store,copyId)=="1/8T" &&
        tripletRow(store,1)=="1/8T" && projected(store,"1/8T")==2,"duplicate copies the triplet row to the new track");
    check(set(store,"track.delete",{{"id",1}}).ok && tripletRow(store,1).empty() && tripletRow(store,copyId)=="1/8T","deleting the track removes only its triplet row");
    check(History(store).undo().ok && tripletRow(store,1)=="1/8T" && storedGrid(store,1)=="1/8","Undo of the delete restores the triplet row");
    check(set(store,"track.restoreRecording",{{"id",1}}).ok && optionRows(store)==1 && tripletRow(store,1).empty(),"restoreRecording without a row removes the triplet row with the options row");
    check(History(store).undo().ok && tripletRow(store,1)=="1/8T","Undo of the restore brings the triplet row back");
}
// SC-562 (ADR-0286 d5): the Settings default carries triplets; a song without the staged table takes its straight base (d7).
void tripletDefaults() {
    const auto emits=[](std::string_view choice,const char* grid,const char* triplets) {
        std::vector<OpRequest> requests;try{requests=trackRecordingDefaults(3,choice,true);}catch(const std::exception&){return false;}
        const auto& payload=requests.front().payload;
        return payload.at("on").get<bool>() && payload.value("grid","")==grid && payload.value("triplets","")==triplets;
    };
    check(emits("1/8+1/8T","1/8","with"),"trackRecordingDefaults(\"1/8+1/8T\") emits grid 1/8 plus triplets 'with'");
    check(emits("1/8T","1/8","only") && emits("1/16T","1/16","only") && emits("1/16+1/16T","1/16","with") && emits("1/32","1/32",""),
        "each triplet default emits its straight base plus triplets; a straight default emits the grid alone");
    Project project;auto& store=*project.store;
    check(recordQuantizeDefaultFor(store,"1/8+1/8T")=="1/8" && recordQuantizeDefaultFor(store,"1/16T")=="1/16" &&
        recordQuantizeDefaultFor(store,"1/32")=="1/32" && recordQuantizeDefaultFor(store,"off")=="off",
        "a song without the staged table takes a triplet default's straight base");
    const auto insert=[&](std::int64_t id,std::string_view choice) {
        auto requests=trackRecordingDefaults(id,recordQuantizeDefaultFor(store,choice),true);
        OpRequest create;create.opType="track.create";create.payload={{"id",id},{"kind","midi"},{"name","New"}};requests.insert(requests.begin(),create);
        return OpJournal(store).commit(requests).ok;
    };
    check(insert(3,"1/16T") && recordQuantizeChoice(readTrackRecordingOptions(store).at(3))=="1/16",
        "a new track with a 1/16T default commits on straight 1/16 in a song without the staged table");
    std::ifstream schema(ADI_RECORD_QUANTIZE_SCHEMA,std::ios::binary);check(static_cast<bool>(schema),"open staged record quantize schema");if(!schema)return;
    store.db().exec(std::string{std::istreambuf_iterator<char>(schema),std::istreambuf_iterator<char>()});
    check(recordQuantizeDefaultFor(store,"1/16T")=="1/16T" && insert(4,"1/16T") &&
        recordQuantizeChoice(readTrackRecordingOptions(store).at(4))=="1/16T" && tripletRow(store,4)=="1/16T",
        "with the staged table a new track takes a 1/16T default whole");
    check(History(store).undo().ok && store.db().execAndGet("SELECT count(*) FROM track_record_quantize_triplets").getInt()==0,
        "one Undo removes the new track with its triplet row");
}
void tripletChoices() {
    Project project;auto& store=*project.store;
    const auto before=OpJournal(store).count();
    check(!set(store,"track.setRecordQuantize",rec("1/8","only")).ok && OpJournal(store).count()==before && optionRows(store)==0,
        "a project without the staged table refuses triplets 'only' atomically");
    check(set(store,"track.setRecordQuantize",rec("1/8","none")).ok && storedGrid(store,1)=="1/8" && History(store).undo().ok && optionRows(store)==0,
        "a project without the staged table accepts triplets 'none' and its Undo");
    std::ifstream schema(ADI_RECORD_QUANTIZE_SCHEMA,std::ios::binary);check(static_cast<bool>(schema),"open staged record quantize schema");if(!schema)return;
    store.db().exec(std::string{std::istreambuf_iterator<char>(schema),std::istreambuf_iterator<char>()});
    nineChoices(store);tripletRefusals(store);tripletToStraight(store);retainOnToggle(store);staleTripletIgnored(store);olderUndoSimulated(store);
    tripletFollowsTrack(store);
}
}
int main(){try{historyAndSharing();rootDefaults();inheritedDefaultsAndLegacy();tripletChoices();tripletDefaults();}catch(const std::exception& exception){check(false,exception.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
