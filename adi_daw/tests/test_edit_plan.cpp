// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/automation_clipboard.hpp"
#include "adi/digest.hpp"
#include "adi/edit_plan.hpp"
#include "adi/history.hpp"
#include "adi/render/queue.hpp"
#include "adi/settings/store.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace adi;
using namespace adi::edit_plan;
constexpr std::int64_t q=5765760;
constexpr std::int64_t ns=500000000;
int checks=0,failures=0;
void check(bool ok,const char* what) {
    ++checks;
    if(!ok) {++failures;std::printf("FAIL %s\n",what);}
}
struct Project {
    test::TempDirectory temporary{"edit_plan","owner"};
    std::unique_ptr<Store> store;
    Project() {
        StoreError error{};store=Store::create(temporary.path()/"song.adi",error);
        if(!store)throw std::runtime_error(toString(error));
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','One'),(22,'midi','Two'),(23,'audio','Three');"
                        "DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
    }
    void reopen() {
        store.reset();StoreError error{};store=Store::open(temporary.path()/"song.adi",error);
        if(!store)throw std::runtime_error(toString(error));
    }
};
// Full typed snapshots distinguish absent/NULL/empty BLOB and retain future cells.
Payload tableRows(Store& store,const char* table,const char* where="") {
    Payload rows=Payload::array();
    SQLite::Statement query(store.db(),std::string("SELECT * FROM ")+table+" "+where+" ORDER BY 1");
    while(query.executeStep()) {
        Payload row=Payload::object();
        for(int column=0;column<query.getColumnCount();++column) {
            const auto cell=query.getColumn(column);Payload value;
            if(cell.isInteger())value=cell.getInt64();
            else if(cell.isFloat())value=cell.getDouble();
            else if(cell.isText())value=cell.getString();
            else if(cell.isBlob()) {
                std::vector<std::uint8_t> bytes;
                if(cell.getBytes()>0) {
                    const auto* begin=static_cast<const std::uint8_t*>(cell.getBlob());
                    bytes.assign(begin,begin+cell.getBytes());
                }
                value=Payload::binary(bytes);
            }
            row[query.getColumnName(column)]=Payload::array({cell.getType(),value});
        }
        rows.push_back(std::move(row));
    }
    return rows;
}
Payload typedRows(Store& store) {
    Payload result=Payload::object();
    for(const char* table:{"clips","event_streams","note_expression","audio_clips","media_files",
        "automation_lanes","automation_data","automation_segment_ranges","clip_properties",
        "clip_playback_details","clip_warp_fade_domains","tracks","lanes","project",
        "tempo_map","time_signature_map","key_map","markers","session_state","routing","device_chains","devices"})
        result[table]=tableRows(store,table);
    return result;
}
void addClip(Store& store,std::int64_t id,std::int64_t track,int base,std::int64_t begin,
             std::int64_t length,const char* kind="midi") {
    SQLite::Statement insert(store.db(),base==0?
        "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(?,?,?, ?,?,?)":
        "INSERT INTO clips(id,track_id,kind,name,time_base,pos_ticks,length_ticks,pos_ns,length_ns) VALUES(?,?,?, ?,1,NULL,NULL,?,?)");
    insert.bind(1,id);insert.bind(2,track);insert.bind(3,kind);insert.bind(4,"Material "+std::to_string(id));
    insert.bind(5,begin);insert.bind(6,length);insert.exec();
}
bool spanIs(Store& store,std::int64_t id,std::int64_t track,int base,std::int64_t begin,
            std::int64_t length,std::int64_t offset=0) {
    SQLite::Statement query(store.db(),base==0?
        "SELECT count(*) FROM clips WHERE id=? AND track_id=? AND time_base=0 AND pos_ticks=? AND length_ticks=? AND content_offset_ticks=?":
        "SELECT count(*) FROM clips WHERE id=? AND track_id=? AND time_base=1 AND pos_ns=? AND length_ns=? AND content_offset_ticks=?");
    query.bind(1,id);query.bind(2,track);query.bind(3,begin);query.bind(4,length);query.bind(5,offset);
    return query.executeStep() && query.getColumn(0).getInt()==1;
}
EditScope scope(int base=0,std::int64_t end=32*q) {
    const std::array<std::int64_t,3> tracks{21,22,23};
    return materialScope(tracks,base==0?PlacementClock::Ticks:PlacementClock::Nanoseconds,{0,end});
}
clip_edit::PreparedEdit move(Store& store,const EditScope& where,std::initializer_list<Move> moves,
                            const Options& options={}) {
    return prepareMove(store,where,std::span<const Move>{moves.begin(),moves.size()},options);
}
Options locked() {Options result;result.policy.automationFollowsClips=false;return result;}
bool commit(Store& store,const clip_edit::PreparedEdit& edit) {
    if(!edit.ok) {std::printf("prepare: %s\n",edit.error.c_str());return false;}
    const auto result=clip_edit::commitPrepared(store,edit);
    if(!result.ok)std::printf("commit: %s\n",result.error.c_str());
    return result.ok;
}
struct ReadGuard {
    Payload rows;
    std::string digest;
    std::optional<std::int64_t> head;
    std::int64_t count=0;
    int writes=0;
    explicit ReadGuard(Store& store):rows(typedRows(store)),digest(digestProject(store).text),
        head(OpJournal(store).headSeq()),count(OpJournal(store).count()),
        writes(sqlite3_total_changes(store.db().getHandle())) {}
    bool unchanged(Store& store,bool checkWrites=true) const {
        return typedRows(store)==rows && digestProject(store).text==digest &&
            OpJournal(store).headSeq()==head && OpJournal(store).count()==count &&
            (!checkWrites || sqlite3_total_changes(store.db().getHandle())==writes);
    }
};
const Effect* effectFor(const Description& description,std::int64_t id) {
    const auto found=std::find_if(description.effects.begin(),description.effects.end(),
        [id](const Effect& effect){return effect.before && effect.before->id==id;});
    return found==description.effects.end()?nullptr:&*found;
}
void anchoredLeftTrim() {
    for(const int base:{0,1})for(const bool audio:{false,true}) {
        Project project;auto& store=*project.store;auto& db=store.db();const auto unit=base==0?q:ns;
        addClip(store,7,21,base,4*unit,4*unit,audio?"audio":"midi");
        db.exec("UPDATE clips SET content_offset_ticks=5765760,fade_in_ticks=11531520,fade_out_ticks=17297280,loop_enabled=1,loop_start_ticks=5765760,loop_len_ticks=5765760");
        if(audio)db.exec("INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'trim-source','wav');"
                         "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,4000000);"
                         "INSERT INTO clip_warp_fade_domains(clip_id,in_begin_ticks,in_end_ticks,out_begin_ticks,out_end_ticks) VALUES(7,5765760,17297280,11531520,28828800)");
        else db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,7,'notes',X'010203');"
                     "INSERT INTO note_expression(clip_id,note_id,dimension,data) VALUES(7,42,1,X'FF00')");
        const ReadGuard before(store);
        const auto prepared=prepareTrim(store,scope(base,32*unit),{7,{base,6*unit}},locked());
        check(prepared.ok && before.unchanged(store),"left trim preparation is a read-only captured edit in either native clock");
        if(!prepared.ok){std::printf("trim: %s\n",prepared.error.c_str());continue;}
        const auto description=describe(prepared);
        check(description.ok && description.effects.size()==1 && description.effects.front().kind==EffectKind::Trimmed &&
                  description.effects.front().after.size()==1 && description.effects.front().after.front().nativeSpan==PlacementSpan{6*unit,8*unit},
              "trim preview describes its actual anchored native extent");
        check(commit(store,prepared) && spanIs(store,7,21,base,6*unit,2*unit,audio?3*q:q) &&
                  db.execAndGet("SELECT count(*) FROM clips WHERE fade_in_ticks=11531520 AND fade_out_ticks=11531520 AND loop_enabled=1 AND loop_start_ticks=5765760 AND loop_len_ticks=5765760").getInt()==1,
              "left trim advances source ticks, keeps the exact end/loop and clamps both fade handles");
        if(audio)check(db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==1500000000 &&
                       db.execAndGet("SELECT in_begin_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==1500000000 &&
                       db.execAndGet("SELECT out_end_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==2500000000 &&
                       db.execAndGet("SELECT out_begin_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==1500000000 &&
                       tableRows(store,"clip_warp_fade_domains")==before.rows.at("clip_warp_fade_domains"),
                       "unwarped trim advances pinned PCM and retargets/clamps physical fade domains");
        else check(tableRows(store,"event_streams")==before.rows.at("event_streams") &&
                   tableRows(store,"note_expression")==before.rows.at("note_expression"),
                   "trim retains opaque note and expression bytes; Crop is a separate content intent");
        const auto after=typedRows(store);const auto step=History(store).nextUndo();
        check(step && step->opCount==1 && History(store).undo().ok && typedRows(store)==before.rows &&
                  digestProject(store).text==before.digest && History(store).redo().ok && typedRows(store)==after &&
                  History(store).undo().ok && typedRows(store)==before.rows,
              "trim is one splice with exact Undo/Redo/Undo, including absence of physical clock rows");
        const auto expanded=prepareTrim(store,scope(base,32*unit),{7,{base,unit}},locked());
        check(commit(store,expanded) && spanIs(store,7,21,base,audio?3*unit:unit,audio?5*unit:7*unit,audio?0:-2*q),
              "audio extension clamps to source zero while MIDI can expose a signed source prefix");
        check(History(store).undo().ok && typedRows(store)==before.rows,"source-zero clamp and signed extension undo exactly");
    }
    Project zero;auto& store=*zero.store;
    addClip(store,7,21,0,4*q,4*q,"audio");
    store.db().exec("INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'zero','wav');"
                    "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,4000000)");
    const ReadGuard original(store);
    const auto clamped=prepareTrim(store,scope(),{7,{0,0}},locked());
    check(clamped.ok && clamped.requests.empty() && original.unchanged(store) && commit(store,clamped) && original.unchanged(store),
          "clamped source-zero no-op creates neither clock rows nor journal entries");
    check(!prepareTrim(store,scope(),{7,{0,9*q}},locked()).ok && original.unchanged(store),
          "trim beyond anchored end refuses without writes");
    check(!prepareTrim(store,scope(),{7,{1,0}},locked()).ok && original.unchanged(store),
          "trim clock must match explicit scope clock");
}
void trimSourceZeroAndCollapse() {
    {
        // pos 250 at 120 BPM/48 kHz lies after the centre of its sample, so a
        // centre bound would land on tick 241. Source zero has no earlier PCM.
        Project project;auto& store=*project.store;
        addClip(store,7,21,0,250,4*q,"audio");
        store.db().exec("INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'offgrid','wav');"
                        "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,4000000)");
        const ReadGuard original(store);
        const auto clamped=prepareTrim(store,scope(),{7,{0,0}},locked());
        check(clamped.ok && clamped.requests.empty() && original.unchanged(store) &&
                  tableRows(store,"clip_playback_details").empty(),
              "off-grid clip at source zero: extension is a true no-op without clock rows");
    }
    {
        Project project;
        auto& store = *project.store;
        auto& db = store.db();
        addClip(store, 7, 21, 1, 100000005, 10000000, "audio");
        db.exec("UPDATE clips SET content_offset_ticks=240 WHERE id=7;"
                "INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'one-sample','wav');"
                "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,4000000);"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns) VALUES(7,20833)");
        const ReadGuard original(store);
        const auto trim = prepareTrim(store, scope(1, 200000000), {7,{1,0}}, locked());
        check(trim.ok && original.unchanged(store) && commit(store, trim) &&
                  db.execAndGet("SELECT pos_ns FROM clips WHERE id=7").getInt64() == 99979167 &&
                  db.execAndGet("SELECT pos_ns+length_ns FROM clips WHERE id=7").getInt64() == 110000005 &&
                  db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=7").getInt64() == 0,
              "linear trim with one sample of source lead-in clamps to the source-zero sample and keeps the exact End");
        check(History(store).undo().ok && typedRows(store) == original.rows,
              "Undo restores the fractional linear placement and the one-sample offset");
    }
    for(const char* kind:{"midi","audio"}) {
        Project project;auto& store=*project.store;
        addClip(store,7,21,0,4*q,4*q,kind);
        if(std::string_view(kind)=="audio")
            store.db().exec("INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'collapse','wav');"
                            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,4000000)");
        const ReadGuard original(store);
        check(!prepareTrim(store,scope(),{7,{0,8*q}},locked()).ok && original.unchanged(store),
              "trim onto the anchored end refuses a collapsed clip without writes");
    }
    for(const bool warped:{false,true}) {
        Project project;auto& store=*project.store;
        addClip(store,7,21,0,4*q,4*q,warped?"audio":"midi");
        store.db().exec("INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,11531520)");
        if(warped)store.db().exec("INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'marker','wav');"
                                  "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled) VALUES(7,300,0,4000000,1)");
        const ReadGuard original(store);
        check(!prepareTrim(store,scope(),{7,{0,6*q}},locked()).ok && !prepareTrim(store,scope(),{7,{0,7*q}},locked()).ok &&
                  original.unchanged(store),
              "unlooped MIDI or warped trim refuses a Start at or past its End marker");
        check(commit(store,prepareTrim(store,scope(),{7,{0,5*q}},locked())) && spanIs(store,7,21,0,5*q,3*q,q),
              "trim that keeps Start before the End marker still applies");
        store.db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=46126080");
        check(commit(store,prepareTrim(store,scope(),{7,{0,7*q}},locked())) && spanIs(store,7,21,0,7*q,q,3*q),
              "a looped clip is not bound by its End marker");
        if(!warped)
            check(store.db().execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=7").getInt64()==46126080,
                  "left-trimming a looped MIDI clip past its End marker raises End to the loop end");
    }
}
void trimPhysicalPinsAndCapture() {
    Project project;auto& store=*project.store;auto& db=store.db();
    addClip(store,7,21,0,4*q,4*q,"audio");
    db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(11531520,240);"
            "UPDATE clips SET content_offset_ticks=5765760;"
            "INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'pin','wav');"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,4000000);"
            "INSERT INTO clip_playback_details(clip_id,content_offset_ns,in_begin_ns,in_end_ns,out_begin_ns,out_end_ns) VALUES(7,500000000,100000013,200000019,100000013,200000019)");
    const ReadGuard before(store);const auto source=tableRows(store,"audio_clips");
    const auto trim=prepareTrim(store,scope(),{7,{0,0}},locked());
    check(trim.ok && before.unchanged(store) && commit(store,trim) && spanIs(store,7,21,0,2*q,6*q,-q),
          "physical source-zero clamp across tempo changes can retain a signed derived tick offset");
    check(db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==0 &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE in_begin_ns=100000013 AND in_end_ns=200000019 AND out_begin_ns=100000013 AND out_end_ns=200000019").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE fade_in_ticks=0 AND fade_out_ticks=0").getInt()==1 &&
              tableRows(store,"audio_clips")==source,
          "trim preserves exact dormant inherited domains and source metadata without synthesizing fades");
    check(History(store).undo().ok && typedRows(store)==before.rows,"tempo-crossing physical clamp undoes all source and fade rows exactly");
    auto stale=prepareTrim(store,scope(),{7,{0,5*q}},locked());
    OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","Intervening"}};
    check(OpJournal(store).commit(rename).ok,"intervening real op advances the trim snapshot head");
    const ReadGuard intervening(store);const auto refused=clip_edit::commitPrepared(store,stale);
    check(!refused.ok && refused.stale && intervening.unchanged(store),"stale trim refuses without writes or another history entry");
    auto fresh=prepareTrim(store,scope(),{7,{0,5*q}},locked());
    db.exec("CREATE TEMP TRIGGER trim_failure BEFORE UPDATE OF pos_ticks ON clips BEGIN SELECT RAISE(ABORT,'trim rollback');END");
    const auto count=OpJournal(store).count();const auto head=OpJournal(store).headSeq();
    check(!clip_edit::commitPrepared(store,fresh).ok && typedRows(store)==intervening.rows &&
              digestProject(store).text==intervening.digest && OpJournal(store).count()==count && OpJournal(store).headSeq()==head,
          "actual trim publication failure rolls back source-clock updates and audit rows atomically");
    db.exec("DROP TRIGGER trim_failure");
    check(commit(store,fresh),"the authentic captured trim can retry after a rolled-back publication");
    Project tied;auto& fixed=*tied.store;addClip(fixed,7,21,1,5,34999995,"audio");
    fixed.db().exec("UPDATE clips SET fade_out_ticks=24024;"
                    "INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'tie','wav');"
                    "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,4000000)");
    auto options=locked();options.referenceRate=44100;
    const auto physical=prepareTrim(fixed,scope(1,100000000),{7,{1,10000000}},options);
    check(commit(fixed,physical) && fixed.db().execAndGet("SELECT out_end_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==35011338,
          "freezing and trimming a fractional native endpoint pins the correct final fade sample");
}
void trimWarpFadeDomains() {
    Project project;auto& store=*project.store;auto& db=store.db();
    addClip(store,7,21,0,4*q,4*q,"audio");
    db.exec("UPDATE clips SET content_offset_ticks=5765760,fade_in_ticks=11531520,fade_out_ticks=17297280;"
            "INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'warp-domain','wav');"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled) VALUES(7,300,0,4000000,1)");
    const ReadGuard before(store);const auto trim=prepareTrim(store,scope(),{7,{0,6*q}},locked());
    check(trim.ok && before.unchanged(store) && commit(store,trim) && spanIs(store,7,21,0,6*q,2*q,3*q),
          "warped trim uses the musical source clock without an unwarped physical pin");
    check(db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains WHERE clip_id=7 AND in_begin_ticks=17297280 AND in_end_ticks=28828800 AND out_begin_ticks=17297280 AND out_end_ticks=28828800").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details").getInt()==0,
          "warped trim retargets incoming and clamps outgoing tick fade domains to the retained span");
    check(History(store).undo().ok && typedRows(store)==before.rows,"warped fade trim undo restores absent domain rows");
    db.exec("INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(7,0,250000000)");
    const auto oldPhysical=tableRows(store,"clip_playback_details");
    const auto extension=prepareTrim(store,scope(),{7,{0,0}},locked());
    check(commit(store,extension) && spanIs(store,7,21,0,3*q,5*q,0) &&
              tableRows(store,"clip_playback_details")==oldPhysical,
          "warped source-zero extension uses ticks and preserves its ignored obsolete physical pins");
}
void clipEditBoundaries() {
    Project project;
    auto& store = *project.store;
    addClip(store, 7, 22, 0, q, 4*q);
    store.db().exec("INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,11531520)");
    const ReadGuard before(store);
    check(!prepareResizeEnd(store, scope(), {7,{0,q}}, locked()).ok && before.unchanged(store),
          "resizing End onto Start refuses a zero-length clip before writing");
    check(!clip_edit::prepareSplit(store, 7, 8, {0,3*q}, 48000).ok && before.unchanged(store),
          "a split on an unlooped MIDI End refuses an empty right source window");
    check(clip_edit::prepareSplit(store, 7, 8, {0,2*q}, 48000).ok && before.unchanged(store),
          "a split before End still prepares without writing");
    store.db().exec("UPDATE clips SET loop_enabled=1,loop_len_ticks=23063040 WHERE id=7");
    check(clip_edit::prepareSplit(store, 7, 8, {0,3*q}, 48000).ok,
          "an enabled source loop can split past its inactive End marker");

    addClip(store, 9, 21, 0, q, 4*q, "audio");
    store.db().exec("INSERT INTO media_files(id,hash_blake3,format) VALUES(300,'pinned-split-end','wav');"
                    "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(9,300,0,100000);"
                    "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(9,23063040);"
                    "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(9,0,1000000000)");
    const ReadGuard audioBefore(store);
    check(!clip_edit::prepareSplit(store, 9, 10, {0,3*q}, 48000).ok && audioBefore.unchanged(store),
          "an unwarped split checks the physical End when its display tick is stale");
    check(clip_edit::prepareSplit(store, 9, 10, {0,2*q}, 48000).ok && audioBefore.unchanged(store),
          "an unwarped split before the physical End still prepares");
}
void relationsAndSurvivors() {
    // Victim [2,6): disjoint, both touches, whole, prefix, suffix and middle.
    const std::array<std::pair<int,int>,8> masks={{{0,1},{0,2},{6,7},{2,6},{1,3},{5,7},{3,5},{2,3}}};
    for(const int base:{0,1})for(const auto& [begin,end]:masks) {
        Project p;auto& store=*p.store;auto& db=store.db();const auto unit=base==0?q:ns;
        addClip(store,7,21,base,2*unit,4*unit);
        addClip(store,8,22,base,10*unit,(end-begin)*unit);
        addClip(store,9,23,base,12*unit,unit);
        db.exec("UPDATE clips SET content_offset_ticks=2882880 WHERE id=7;UPDATE clips SET alias_of=7 WHERE id=9;"
                "ALTER TABLE clips ADD COLUMN future_root BLOB NOT NULL DEFAULT X'';"
                "ALTER TABLE event_streams ADD COLUMN future_blob BLOB;"
                "ALTER TABLE event_streams ADD COLUMN future_null TEXT;"
                "UPDATE clips SET future_root=X'0001FF' WHERE id=7;"
                "INSERT INTO event_streams(id,clip_id,stream_kind,data,future_blob) VALUES(61,7,'notes',X'00FF01',X'');"
                "INSERT INTO note_expression(id,clip_id,note_id,dimension,data) VALUES(62,7,-1,0,X'040506');"
                "INSERT INTO clip_properties(clip_id,end_marker_ticks,signature_numerator,signature_denominator) VALUES(7,57657600,3,4)");
        const ReadGuard before(store);
        const auto edit=move(store,scope(base,20*unit),{{8,{21,{}},{base,begin*unit}}});
        check(edit.ok && before.unchanged(store),"placement relation capture is read-only in both clocks");
        if(!edit.ok)continue;
        const auto description=describe(edit);
        const bool intersects=begin<6 && end>2,left=begin>2,right=end<6;
        const auto* victim=effectFor(description,7);
        const auto expected=left&&right?EffectKind::Split:(left||right?EffectKind::Trimmed:EffectKind::Removed);
        check(description.ok && (intersects?(victim && victim->kind==expected):victim==nullptr),
              "description names trim/split/removal lineage and omits touching victims");
        const bool applied=commit(store,edit);
        check(applied && edit.requests.size()==1 && edit.requests.front().opType=="arranger.splice",
              "placement clears and moves in one arrangement splice");
        if(!applied)continue;
        check(spanIs(store,8,21,base,begin*unit,(end-begin)*unit),"incoming identity is placed at its literal destination");
        if(!intersects) {
            check(spanIs(store,7,21,base,2*unit,4*unit,q/2) &&
                  db.execAndGet("SELECT count(*) FROM event_streams WHERE id=61 AND clip_id=7").getInt()==1,
                  "half-open touching and disjoint material retain root and child identities");
        } else if(left || right) {
            const int first=left?2:std::max(end,2),last=left?std::min(begin,6):6;
            check(spanIs(store,7,21,base,first*unit,(last-first)*unit,q/2+(first-2)*q) &&
                  db.execAndGet("SELECT count(*) FROM event_streams WHERE id=61 AND clip_id=7 AND hex(data)='00FF01' AND typeof(future_blob)='blob' AND length(future_blob)=0 AND future_null IS NULL").getInt()==1 &&
                  db.execAndGet("SELECT count(*) FROM note_expression WHERE id=62 AND clip_id=7 AND note_id=-1 AND hex(data)='040506'").getInt()==1 &&
                  db.execAndGet("SELECT count(*) FROM clips WHERE id=9 AND alias_of=7").getInt()==1,
                  "sole or left survivor keeps original IDs, opaque children, typed future cells and incoming alias");
            if(left && right) {
                SQLite::Statement tail(db,"SELECT id FROM clips WHERE id NOT IN(7,8,9)");const bool found=tail.executeStep();
                const auto id=found?tail.getColumn(0).getInt64():0;
                check(found && spanIs(store,id,21,base,end*unit,(6-end)*unit,q/2+(end-2)*q) &&
                      db.execAndGet("SELECT count(*) FROM clips WHERE hex(future_root)='0001FF'").getInt()==2 &&
                      db.execAndGet("SELECT count(*) FROM event_streams WHERE hex(data)='00FF01'").getInt()==2 &&
                      db.execAndGet("SELECT count(*) FROM clips").getInt()==4,
                      "interior replacement creates exactly one independently keyed offset-correct tail");
                check(victim && victim->after.size()==2 && victim->after.front().id==7 &&
                      victim->after.back().id==id && victim->before->name=="Material 7" &&
                      victim->after.back().span==PlacementSpan{end*unit,6*unit},
                      "split description owns exact original name, retained ID and newly allocated tail extent");
            }
        } else {
            check(db.execAndGet("SELECT count(*) FROM clips WHERE id=7").getInt()==0 &&
                  db.execAndGet("SELECT count(*) FROM event_streams WHERE clip_id=7").getInt()==0 &&
                  db.execAndGet("SELECT count(*) FROM clips WHERE id=9 AND alias_of IS NULL").getInt()==1,
                  "whole coverage removes native children and explicitly detaches the external alias");
        }
        const auto after=typedRows(store);const auto step=History(store).nextUndo();
        check(step && step->opCount==1 && History(store).undo().ok && typedRows(store)==before.rows &&
              History(store).redo().ok && typedRows(store)==after,
              "one placement undo/redo restores exact typed rows, identity and optional row absence");
    }
}
void swapsAndSparseGroups() {
    Project a,b;
    for(Store* store:{a.store.get(),b.store.get()}) {
        addClip(*store,7,21,0,0,q);addClip(*store,8,22,0,2*q,q);addClip(*store,9,23,0,4*q,q);
        store->db().exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,7,'notes',X'00FF'),(62,8,'notes',X'FF00');UPDATE clips SET alias_of=7 WHERE id=9");
    }
    const auto before=typedRows(*a.store);
    const auto first=move(*a.store,scope(),{{7,{22,{}},{0,2*q}},{8,{21,{}},{0,0}}});
    const auto reverse=move(*b.store,scope(),{{8,{21,{}},{0,0}},{7,{22,{}},{0,2*q}}});
    const bool applied=commit(*a.store,first) && commit(*b.store,reverse);
    check(applied && tableRows(*a.store,"clips")==tableRows(*b.store,"clips") &&
          tableRows(*a.store,"event_streams")==tableRows(*b.store,"event_streams"),
          "group swap is independent of input order and clears before placing all members");
    check(applied && spanIs(*a.store,7,22,0,2*q,q) && spanIs(*a.store,8,21,0,0,q) &&
          tableRows(*a.store,"event_streams")==before.at("event_streams") &&
          a.store->db().execAndGet("SELECT count(*) FROM clips WHERE id=9 AND alias_of=7").getInt()==1,
          "selected originals are never victims: group move retains child IDs and external aliases");
    const auto desc=describe(first);const auto* effect=effectFor(desc,7);
    check(desc.ok && desc.effects.size()==2 && effect && effect->kind==EffectKind::Moved &&
          effect->before->lane.track==21 && effect->after.size()==1 && effect->after.front().lane.track==22,
          "group description captures source and destination lanes for each moved identity");
    Project p;auto& store=*p.store;
    addClip(store,7,21,0,0,10*q);addClip(store,8,22,0,12*q,q);addClip(store,9,22,0,14*q,q);
    store.db().exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,7,'notes',X'010203')");
    const ReadGuard initial(store);
    const auto sparse=move(store,scope(),{{8,{21,{}},{0,2*q}},{9,{21,{}},{0,6*q}}});
    check(sparse.ok && initial.unchanged(store) && commit(store,sparse),"disjoint group destinations prepare together against one captured original");
    bool spans=spanIs(store,7,21,0,0,2*q);
    SQLite::Statement survivors(store.db(),"SELECT pos_ticks,length_ticks,content_offset_ticks FROM clips WHERE id NOT IN(8,9) ORDER BY pos_ticks");
    std::vector<std::array<std::int64_t,3>> actual;
    while(survivors.executeStep())actual.push_back({survivors.getColumn(0).getInt64(),survivors.getColumn(1).getInt64(),survivors.getColumn(2).getInt64()});
    const std::vector<std::array<std::int64_t,3>> expected{{0,2*q,0},{3*q,3*q,3*q},{7*q,3*q,7*q}};
    check(spans && actual==expected && store.db().execAndGet("SELECT count(*) FROM event_streams WHERE hex(data)='010203'").getInt()==3,
          "union of sparse masks retains the gap and cuts one staged original into three exact source pieces");
    check(History(store).undo().ok && typedRows(store)==initial.rows,"sparse-mask undo restores the one original and its child");
}
void completeChildrenAndResize() {
    for(const int base:{0,1}) {
        Project p;auto& store=*p.store;auto& db=store.db();const auto unit=base==0?q:ns;
        addClip(store,7,21,base,unit,4*unit,"audio");addClip(store,8,22,base,unit,4*unit);
        addClip(store,9,23,base,12*unit,unit);db.exec("UPDATE clips SET alias_of=7 WHERE id=9");
        db.exec("ALTER TABLE clips ADD COLUMN future_root BLOB;ALTER TABLE audio_clips ADD COLUMN future_blob BLOB;"
                "UPDATE clips SET content_offset_ticks=2882880,fade_in_ticks=11531520,fade_out_ticks=11531520,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=23063040,future_root=X'00FF' WHERE id IN(7,8);"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(300,'plan-audio','plan.wav','wav',48000,1,480000);"
                "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,future_blob) VALUES(7,300,17,400000,X'');"
                "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'010203');"
                "INSERT INTO note_expression(id,clip_id,note_id,dimension,data) VALUES(62,8,-1,0,X'040506');"
                "INSERT INTO clip_properties(clip_id,end_marker_ticks,signature_numerator,signature_denominator) VALUES(7,34594560,3,4),(8,34594560,3,4);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(91,'track',22,'pan','real');"
                "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(71,91,8,X'070809');"
                "INSERT INTO automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last) VALUES(72,71,8,0,0.2,0.7,0,1);"
                "INSERT INTO clip_playback_details(clip_id,content_offset_ns,in_tension,out_tension) VALUES(7,0,0.4,-0.2)");
        const ReadGuard before(store);
        const auto moved=move(store,scope(base,20*unit),{{7,{22,{}},{base,7*unit}},{8,{21,{}},{base,7*unit}}},locked());
        check(moved.ok && before.unchanged(store) && commit(store,moved),"captured group move freezes source clocks without writing during preparation");
        const auto after=typedRows(store);bool children=true;
        for(const char* table:{"event_streams","note_expression","audio_clips","automation_data","automation_segment_ranges","clip_properties"})
            children=children && before.rows.at(table)==after.at(table);
        check(children && spanIs(store,7,22,base,7*unit,4*unit,q/2) && spanIs(store,8,21,base,7*unit,4*unit,q/2) &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND content_offset_ns=0 AND loop_begin_ns=0 AND loop_end_ns=2000000000 AND source_end_ns=3000000000").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=9 AND alias_of=7").getInt()==1,
              "cross-track move retains opaque rows, source phase including pinned zero, loops, end marker and alias identity");
        const auto resized=prepareResizeEnd(store,scope(base,20*unit),{7,{base,8*unit}},locked());
        const auto resizedDescription=describe(resized);const auto* resizeEffect=effectFor(resizedDescription,7);
        check(resizedDescription.ok && resizeEffect && resizeEffect->kind==EffectKind::Resized &&
              resizeEffect->after.size()==1 && resizeEffect->after.front().span==PlacementSpan{7*unit,8*unit} && commit(store,resized),
              "end resize captures its anchored-start effect and commits through the placement engine");
        check(spanIs(store,7,22,base,7*unit,unit,q/2) &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=7 AND fade_in_ticks=5765760 AND fade_out_ticks=5765760").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND content_offset_ns=0 AND in_begin_ns=0 AND in_end_ns=500000000 AND out_begin_ns=0 AND out_end_ns=500000000 AND loop_end_ns=2000000000 AND source_end_ns=3000000000").getInt()==1,
              "anchored resize clamps fade handles and source fade domains while keeping source phase, loop and source end");
        check(History(store).undo().ok && typedRows(store)==after && History(store).undo().ok && typedRows(store)==before.rows,
              "move and resize undo separately and restore exact whole typed children and original optional clocks");
    }
}
void explicitScopeAndConversions() {
    Project p;auto& store=*p.store;
    addClip(store,7,21,0,q,2*q);addClip(store,8,22,1,4*ns,ns);
    store.db().exec("INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take')");
    addClip(store,9,21,0,0,20*q);store.db().exec("UPDATE clips SET lane_id=301 WHERE id=9");
    const auto take=tableRows(store,"clips","WHERE lane_id IS NOT NULL");
    // A 120 -> 60 BPM boundary at 2q makes tick/ns conversion observable.
    store.db().exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(11531520,60)");
    const ReadGuard before(store);
    auto nsScope=scope(1,12*ns);
    const auto converted=move(store,nsScope,{{7,{22,{}},{1,4*ns}}});
    check(converted.ok && before.unchanged(store) && commit(store,converted),"nanosecond scope converts a musical move through the captured tempo map");
    check(spanIs(store,7,22,0,3*q,2*q) && tableRows(store,"clips","WHERE lane_id IS NOT NULL")==take &&
          store.db().execAndGet("SELECT count(*) FROM clips WHERE id=8").getInt()==0,
          "native tick length is retained at the converted start, destination ns material is cleared and take lane stays untouched");
    check(History(store).undo().ok && typedRows(store)==before.rows,"mixed-clock replacement undo restores both native time representations");
    auto reject=[&](const EditScope& where,std::initializer_list<Move> moves,const Options& options,const char* reason) {
        const ReadGuard guard(store);const auto edit=move(store,where,moves,options);
        check(!edit.ok && !edit.error.empty() && guard.unchanged(store),reason);
    };
    auto limited=scope();limited.targets={{22,{}}};
    reject(limited,{{7,{22,{}},{0,4*q}}},{} ,"source lane outside literal scope refuses before writes");
    limited=scope();limited.targets={{21,{}}};
    reject(limited,{{7,{22,{}},{0,4*q}}},{},"destination lane outside literal scope refuses before writes");
    limited=scope();limited.bounds={2*q,10*q};
    reject(limited,{{7,{22,{}},{0,4*q}}},{},"source extent outside literal bounds refuses rather than silently expanding scope");
    limited=scope();limited.bounds={0,4*q};
    reject(limited,{{7,{22,{}},{0,3*q}}},{},"destination end outside literal bounds refuses");
    limited=scope();limited.targets.push_back(limited.targets.front());
    reject(limited,{{7,{22,{}},{0,4*q}}},{},"duplicate literal targets refuse");
    limited=scope();limited.targets.push_back({999,{}});
    reject(limited,{{7,{22,{}},{0,4*q}}},{},"nonexistent target track refuses");
    limited=scope();limited.targets.push_back({22,301});
    reject(limited,{{7,{22,{}},{0,4*q}}},{},"a take lane from the wrong track refuses");
    limited=scope();limited.domains=limited.domains|Domains::Markers;
    reject(limited,{{7,{22,{}},{0,4*q}}},{},"unimplemented scope domains refuse explicitly");
    limited=scope();limited.clock=static_cast<PlacementClock>(19);
    reject(limited,{{7,{22,{}},{0,4*q}}},{},"undeclared operation clock refuses");
    reject(scope(),{{7,{22,{}},{3,4*q}}},{},"invalid destination clock refuses");
    reject(scope(),{{7,{22,{}},{0,-1}}},{},"negative destination coordinate refuses");
    reject(scope(),{{7,{22,{}},{0,4*q}},{7,{23,{}},{0,5*q}}},{},"duplicate relocated identity refuses");
    reject(scope(),{{7,{23,{}},{0,4*q}},{8,{23,{}},{0,4*q}}},{},"overlapping incoming members refuse without choosing an order-dependent winner");
    reject(scope(),{{9,{22,{}},{0,4*q}}},{},"main-lane intent does not silently move an original take clip");
    Options bad;bad.referenceRate=std::numeric_limits<double>::quiet_NaN();
    reject(scope(),{{7,{22,{}},{0,4*q}}},bad,"nonfinite reference rate refuses");
    bad={};bad.referenceRate=0;reject(scope(),{{7,{22,{}},{0,4*q}}},bad,"zero reference rate refuses");
    bad={};bad.policy.deleteOverlaps=false;
    reject(scope(),{{7,{22,{}},{0,4*q}}},bad,"unimplemented deleteOverlaps=false policy is not silently ignored");
    bad={};bad.policy.ripple=Ripple::AllTracks;
    reject(scope(),{{7,{22,{}},{0,4*q}}},bad,"unimplemented ripple policy refuses explicitly");
    auto enormous=scope(0,std::numeric_limits<std::int64_t>::max());
    reject(enormous,{{7,{22,{}},{0,std::numeric_limits<std::int64_t>::max()-q}}},{},"overflowing final extent refuses before mutation");
    const ReadGuard resizeGuard(store);
    const auto backwards=prepareResizeEnd(store,scope(),{7,{0,0}},{});
    check(!backwards.ok && resizeGuard.unchanged(store),"end resize cannot cross its anchored start");
    Project tiny;addClip(*tiny.store,7,21,1,0,1);
    const ReadGuard tinyBefore(*tiny.store);
    const auto collapsed=move(*tiny.store,scope(),{{7,{22,{}},{0,q}}});
    check(collapsed.ok && tinyBefore.unchanged(*tiny.store) && commit(*tiny.store,collapsed) &&
          spanIs(*tiny.store,7,22,1,ns,1),
          "physically positive one-nanosecond clip remains editable when its projected tick description collapses");
    const auto tinyDescription=describe(collapsed);const auto* tinyEffect=effectFor(tinyDescription,7);
    check(tinyDescription.ok && tinyEffect && tinyEffect->after.size()==1 &&
          tinyEffect->after.front().nativeClock==PlacementClock::Nanoseconds &&
          tinyEffect->after.front().nativeSpan==PlacementSpan{ns,ns+1} &&
          tinyEffect->after.front().physicalSpan==PlacementSpan{ns,ns+1} &&
          tinyEffect->after.front().span==PlacementSpan{q,q},
          "description retains exact native and physical endpoints when projected musical endpoints coincide");
    check(History(*tiny.store).undo().ok && typedRows(*tiny.store)==tinyBefore.rows,
          "one-nanosecond native extent survives exact undo under a musical operation scope");
    Project cut;addClip(*cut.store,7,21,0,0,1);addClip(*cut.store,8,22,1,5000,1);
    const ReadGuard cutBefore(*cut.store);
    const auto unrepresentable=move(*cut.store,scope(1,10000),{{8,{21,{}},{1,1}}});
    check(!unrepresentable.ok && cutBefore.unchanged(*cut.store),
          "a required positive survivor that collapses in its native clock refuses rather than dropping material");
}
void takeLaneEdits() {
    Project project;
    auto& store=*project.store;
    store.db().exec("INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,21,'take');"
                    "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(91,'track',21,'pan')");
    addClip(store,7,21,0,q,9*q);
    addClip(store,8,21,0,q,3*q);
    addClip(store,9,21,0,q,7*q);
    store.db().exec("UPDATE clips SET lane_id=301 WHERE id=8;"
                    "UPDATE clips SET lane_id=302 WHERE id=9");
    auto take=scope();
    take.targets={{21,301}};
    const auto initial=typedRows(store);
    const auto untouched=tableRows(store,"clips","WHERE id IN (7,9)");
    const auto automation=tableRows(store,"automation_lanes");
    const auto unaffected=[&] {
        return tableRows(store,"clips","WHERE id IN (7,9)")==untouched &&
               tableRows(store,"automation_lanes")==automation;
    };
    const auto staysInTake=[&] {
        return store.db().execAndGet("SELECT lane_id FROM clips WHERE id=8").getInt64()==301;
    };
    const auto undo=[&] {return History(store).undo().ok && typedRows(store)==initial;};
    const auto moved=move(store,take,{{8,{21,301},{0,2*q}}});
    check(moved.ok && commit(store,moved) && staysInTake() && spanIs(store,8,21,0,2*q,3*q) && unaffected(),
          "moving a take keeps its lane and leaves overlapping main and sibling clips and automation unchanged");
    check(undo(),"one Undo restores the take move");
    const auto resized=prepareResizeEnd(store,take,{8,{0,5*q}},{});
    check(resized.ok && commit(store,resized) && staysInTake() && spanIs(store,8,21,0,q,4*q) && unaffected(),
          "resize-end changes only the take extension");
    check(undo(),"one Undo restores the take resize");
    const auto trimmed=prepareTrim(store,take,{8,{0,2*q}},{});
    check(trimmed.ok && commit(store,trimmed) && staysInTake() &&
          store.db().execAndGet("SELECT pos_ticks+length_ticks FROM clips WHERE id=8").getInt64()==4*q &&
          store.db().execAndGet("SELECT pos_ticks FROM clips WHERE id=8").getInt64()==2*q && unaffected(),
          "left trim moves the take start with its original end and other lanes intact");
    check(undo(),"one Undo restores the take trim");
    auto common=take;
    common.targets.push_back({22,{}});
    common.targets.push_back({21,302});
    check(!move(store,common,{{8,{22,{}},{0,2*q}}}).ok &&
          !move(store,common,{{8,{21,302},{0,2*q}}}).ok &&
          typedRows(store)==initial,
          "take moves require an explicit detach or lane change before moving outside the existing lane");
    const std::array<std::int64_t,1> ids{8};
    check(!prepareDelete(store,scope(),ids,{}).ok && typedRows(store)==initial,
          "main scope cannot delete an overlapping take");
    addClip(store,10,21,0,2*q,q);
    store.db().exec("UPDATE clips SET lane_id=301 WHERE id=10");
    const auto beforeDelete=typedRows(store);
    const auto sibling=tableRows(store,"clips","WHERE id=10");
    const auto removed=prepareDelete(store,take,ids,{});
    const auto removal=describe(removed);
    check(removed.ok && removal.ok && removal.effects.size()==1 &&
          removal.effects[0].before && removal.effects[0].before->lane==PlacementLane{21,301} &&
          commit(store,removed) && !store.db().execAndGet("SELECT count(*) FROM clips WHERE id=8").getInt() &&
          tableRows(store,"clips","WHERE id=10")==sibling && unaffected(),
          "Delete removes the selected take only, even with an overlapping clip in the same lane");
    check(History(store).undo().ok && typedRows(store)==beforeDelete,"one Undo restores exactly the removed take");
}
void takeCompEdits() {
    Project project;
    auto& store=*project.store;
    auto& db=store.db();
    db.exec("INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,21,'take'),(303,21,'take'),(304,23,'take');"
            "INSERT INTO media_files(id,hash_blake3,orig_name,format) VALUES"
            "(41,printf('%064x',41),'First.wav','wav'),(42,printf('%064x',42),'Second.wav','wav');"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(91,'track',21,'pan')");
    addClip(store,7,21,0,0,8*q,"audio");
    addClip(store,8,21,0,q,4*q,"audio");
    addClip(store,9,21,0,q,4*q,"audio");
    addClip(store,10,23,0,q,4*q,"audio");
    db.exec("UPDATE clips SET lane_id=301,name='Take 1' WHERE id=8;"
            "UPDATE clips SET lane_id=302,name='Take 2' WHERE id=9;"
            "UPDATE clips SET lane_id=304 WHERE id=10;"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES"
            "(7,41,1000,400000),(8,41,12000,400000),(9,42,29000,400000),(10,41,0,400000)");
    db.exec("UPDATE tracks SET frozen=1 WHERE id=21");
    check(!clip_edit::prepareChooseTake(store,8,48000).ok &&
          !clip_edit::prepareTakeToMain(store,21,301,{0,q},{0,2*q},48000).ok,
          "a frozen track refuses take choice and range comp placement");
    db.exec("UPDATE tracks SET frozen=0 WHERE id=21");
    const ReadGuard initial(store);
    const auto sources=tableRows(store,"clips","WHERE lane_id IS NOT NULL");
    const auto audio=tableRows(store,"audio_clips","WHERE clip_id IN (8,9,10)");
    const auto automation=tableRows(store,"automation_lanes");
    const auto unaffected=[&] {
        return tableRows(store,"clips","WHERE lane_id IS NOT NULL")==sources &&
            tableRows(store,"audio_clips","WHERE clip_id IN (8,9,10)")==audio &&
            tableRows(store,"automation_lanes")==automation;
    };
    check(!clip_edit::prepareChooseTake(store,7,48000).ok &&
          !clip_edit::prepareTakeToMain(store,21,304,{0,q},{0,2*q},48000).ok &&
          !clip_edit::prepareTakeToMain(store,21,303,{0,q},{0,2*q},48000).ok &&
          !clip_edit::prepareTakeToMain(store,21,301,{0,q},{1,ns},48000).ok && initial.unchanged(store),
          "a main clip, foreign lane, empty lane or mixed clock cannot prepare a comp change");
    const auto choose=clip_edit::prepareChooseTake(store,8,48000);
    const auto stale=clip_edit::prepareChooseTake(store,9,48000);
    check(choose.ok && choose.requests.size()==1 && choose.requests.front().opType=="arranger.splice" &&
          initial.unchanged(store) && commit(store,choose),"whole-take choice stages and commits one captured splice");
    check(db.execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id WHERE c.lane_id IS NULL "
                       "AND c.name='Take 1' AND c.pos_ticks=5765760 AND c.length_ticks=23063040 "
                       "AND c.fade_in_ticks=0 AND c.fade_out_ticks=0 AND a.media_id=41 AND a.src_start_frames=12000").getInt()==1 &&
          unaffected(),"whole-pass choice copies exact span, source and name without adding automatic fades");
    const auto chosen=typedRows(store);
    check(stale.ok && !clip_edit::commitPrepared(store,stale).ok && typedRows(store)==chosen,
          "a prepared choice cannot commit against a newer journal head");
    const auto drag=clip_edit::prepareTakeToMain(store,21,302,{0,2*q},{0,3*q},48000);
    check(drag.ok && drag.requests.size()==1 && commit(store,drag),"a forward drag commits one comp splice");
    const auto dragged=typedRows(store);
    check(db.execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id JOIN clip_playback_details p ON p.clip_id=c.id "
                       "WHERE c.lane_id IS NULL AND c.name='Take 2' AND c.pos_ticks=11531520 AND c.length_ticks=5765760 "
                       "AND c.fade_in_ticks=0 AND c.fade_out_ticks=0 AND a.media_id=42 AND a.src_start_frames=29000 "
                       "AND p.content_offset_ns=500000000").getInt()==1 && unaffected(),
          "drag uses the corresponding recorded source offset, leaving take rows and track automation unchanged");
    const auto swipe=clip_edit::prepareTakeToMain(store,21,302,{0,4*q},{0,3*q},48000);
    check(swipe.ok && swipe.requests.size()==1 && commit(store,swipe) && unaffected(),
          "a reverse swipe normalizes its endpoints and commits one comp splice");
    const auto swiped=typedRows(store);
    check(db.execAndGet("SELECT count(*) FROM clips WHERE lane_id IS NULL AND name='Take 2' AND pos_ticks=17297280 "
                       "AND length_ticks=5765760 AND fade_in_ticks=0 AND fade_out_ticks=0").getInt()==1,
          "the reverse swipe places the next aligned range without automatic fades");
    check(History(store).undo().ok && typedRows(store)==dragged && History(store).undo().ok && typedRows(store)==chosen,
          "one Undo each restores the exact prior drag and whole-take states");
    check(History(store).undo().ok && typedRows(store)==initial.rows,
          "one Undo restores the project before the whole-take choice");
    check(History(store).redo().ok && History(store).redo().ok && History(store).redo().ok && typedRows(store)==swiped,
          "one Redo each reapplies the captured comp rows");
    project.reopen();
    check(typedRows(*project.store)==swiped,"reopening the project restores the chosen comp from its saved rows");
}
void compTakeAudio() {
    Project project;
    auto& store = *project.store;
    using audio::WavFormat;
    auto& db = store.db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(29,'master','Master');"
            "INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,21,'take');"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(91,'track',21,'pan','real');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES"
            "(101,'main','main.wav','wav'),(102,'first','first.wav','wav'),(103,'second','second.wav','wav')");
    constexpr std::int64_t ms = 1000000;
    constexpr std::size_t frames = 576;
    std::array<std::vector<float>, 3> pcm{
        std::vector<float>(frames * 2), std::vector<float>(frames * 2), std::vector<float>(frames * 2)};
    const std::array names{"main.wav", "first.wav", "second.wav"};
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        for (std::size_t k = 0; k < pcm[i].size(); ++k) {
            const auto code = static_cast<int>(i) * 37 - 20 + static_cast<int>(k % 31);
            pcm[i][k] = static_cast<float>(code) / 128.0f;
        }
        audio::WavWriter writer(project.temporary.path() / names[i], 48000, 2, WavFormat::Float32);
        writer.write(pcm[i].data(), static_cast<std::uint32_t>(frames));
        writer.close();
        addClip(store, 7 + static_cast<std::int64_t>(i), 21, 1, 0, 12 * ms, "audio");
    }
    db.exec("UPDATE clips SET lane_id=301, name='Take one' WHERE id=8;"
            "UPDATE clips SET lane_id=302, name='Take two' WHERE id=9;"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES"
            "(7,101,0,576),(8,102,0,576),(9,103,0,576);");
    const auto initial = typedRows(store);
    const auto lanes = tableRows(store, "clips", "WHERE lane_id IS NOT NULL");
    const auto automation = tableRows(store, "automation_lanes");
    const auto hear = [&](const char* name) {
        render::Job job;
        job.project = store.path();
        job.directory = project.temporary.path();
        job.nameTemplate = name;
        job.endSample = static_cast<std::int64_t>(frames);
        job.session = {2, 48000, 64};
        job.source.trackId = 21;
        job.encoding.format = WavFormat::Float32;
        const auto result = render::renderWav(job, {});
        check(result.state == render::JobState::Completed,
              result.error.empty() ? "take comp render completes" : result.error.c_str());
        if (result.state != render::JobState::Completed) return std::vector<float>{};
        audio::WavReader wav(result.output);
        std::vector<float> output(frames * 2);
        if (wav.read(output.data(), static_cast<std::uint32_t>(frames)) != frames) output.clear();
        return output;
    };
    check(hear("before") == pcm[0], "uncomped playback renders the main lane only");
    const EditScope first{PlacementClock::Nanoseconds, {{21, {}}, {21, 301}}, {2 * ms, 6 * ms}, Domains::Clips};
    const EditScope second{PlacementClock::Nanoseconds, {{21, {}}, {21, 302}}, {6 * ms, 9 * ms}, Domains::Clips};
    const auto firstComp = prepareCompTake(store, first, 8, {});
    check(firstComp.ok && firstComp.requests.size() == 1 &&
          firstComp.requests.front().opType == "arranger.splice" && commit(store, firstComp),
          "one guarded splice copies the take and splits the destination");
    const auto firstUndo = History(store).nextUndo();
    check(firstUndo && firstUndo->label == "Copy Selection to Main Lane", "SC-531: comping a take names its undo step");
    const auto afterFirst = typedRows(store);
    const auto secondComp = prepareCompTake(store, second, 9, {});
    check(secondComp.ok && secondComp.requests.size() == 1 && commit(store, secondComp),
          "comping a second take applies a distinct single step");
    check(tableRows(store, "clips", "WHERE lane_id IS NOT NULL") == lanes &&
          tableRows(store, "automation_lanes") == automation &&
          db.execAndGet("SELECT count(*) FROM clips WHERE lane_id IS NULL AND name IN ('Take one','Take two')").getInt() == 2,
          "main copies keep take names and leave source takes and automation intact");

    auto reference = pcm[0];
    const auto overlay = [&](std::size_t lane, std::size_t from, std::size_t to) {
        std::copy(pcm[lane].begin() + static_cast<std::ptrdiff_t>(2 * from),
                  pcm[lane].begin() + static_cast<std::ptrdiff_t>(2 * to),
                  reference.begin() + static_cast<std::ptrdiff_t>(2 * from));
    };
    overlay(1, 96, 288);
    overlay(2, 288, 432);
    const auto comp = hear("unfaded-comp");
    check(comp == reference,"offline comp plays the exact source windows without modifying the samples at the edges");
    const auto both = typedRows(store);
    check(History(store).undo().ok && typedRows(store) == afterFirst, "one Undo removes only the second comp");
    check(History(store).undo().ok && typedRows(store) == initial, "one Undo restores the pre-comp main clip");
    check(History(store).redo().ok && History(store).redo().ok && typedRows(store) == both &&
          hear("redone-comp") == comp, "redo restores identical regions, source offsets and PCM");

    auto tooWide = second;
    tooWide.bounds.end = 13 * ms;
    const ReadGuard stable(store);
    check(!prepareCompTake(store, tooWide, 9, {}).ok && !prepareCompTake(store, second, 8, {}).ok &&
          !prepareCompTake(store, second, 7, {}).ok && stable.unchanged(store),
          "an uncovered range, wrong take lane and main input refuse without writes");
}
void compRetainsSplitFade() {
    Project project;
    auto& store=*project.store;
    auto& db=store.db();
    db.exec("INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take');"
            "INSERT INTO media_files(id,hash_blake3,orig_name,format) VALUES(41,printf('%064x',41),'Fade.wav','wav')");
    addClip(store,7,21,0,0,6*q,"audio");
    addClip(store,8,21,0,0,2*q,"audio");
    db.exec("UPDATE clips SET fade_in_ticks=28828800,fade_in_curve=2 WHERE id=7;"
            "UPDATE clips SET lane_id=301,fade_in_ticks=2882880,fade_in_curve=4 WHERE id=8;"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,41,192000),(8,41,192000)");
    check(commit(store,clip_edit::prepareSplit(store,7,9,{0,2*q},48000)),
          "split the comp during its authored 2.5-second fade-in");
    const auto right=tableRows(store,"clips","WHERE id=9");
    const auto fade=tableRows(store,"clip_playback_details","WHERE clip_id=9");
    check(db.execAndGet("SELECT count(*) FROM clips c JOIN clip_playback_details p ON p.clip_id=c.id "
                       "WHERE c.id=9 AND c.fade_in_ticks=0 AND p.in_begin_ns=0 AND p.in_end_ns=2500000000 "
                       "AND p.content_offset_ns=1000000000").getInt()==1,
          "the remaining 1.5 seconds of the split fade live in its source domain despite a zero visible handle");
    check(commit(store,clip_edit::prepareChooseTake(store,8,48000)),"choose the take immediately before the split fade");
    check(tableRows(store,"clips","WHERE id=9")==right && tableRows(store,"clip_playback_details","WHERE clip_id=9")==fade,
          "choosing against the split boundary leaves its authored fade and source clock byte-for-byte intact");
    check(db.execAndGet("SELECT count(*) FROM clips c JOIN clip_playback_details p ON p.clip_id=c.id "
                       "WHERE c.lane_id IS NULL AND c.pos_ticks=0 AND c.fade_in_ticks=2882880 AND c.fade_in_curve=4 "
                       "AND p.in_begin_ns=0 AND p.in_end_ns=250000000 AND c.fade_out_ticks=0").getInt()==1,
          "the chosen clip keeps the authored uncut fade-in while the new edge stays unfaded");
}
void compLegacyTempoPrelude() {
    for(const bool whole:{false,true}) {
        Project project;
        auto& store=*project.store;
        auto& db=store.db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(23063040,90);"
                "INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take')");
        addClip(store,7,21,1,275000000,225000000,"audio");
        addClip(store,8,21,0,0,q/2,"audio");
        db.exec("UPDATE clips SET lane_id=301 WHERE id=8");
        const auto edit=whole?clip_edit::prepareChooseTake(store,8,48000):
            clip_edit::prepareTakeToMain(store,21,301,{0,0},{0,q/2},48000);
        check(commit(store,edit) &&
              db.execAndGet("SELECT count(*) FROM clips WHERE lane_id IS NULL AND time_base=1 "
                            "AND pos_ns=333333333 AND length_ns=166666667").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE lane_id IS NULL AND time_base=0 "
                            "AND pos_ticks=0 AND length_ticks=2882880").getInt()==1,
              "a mixed-clock comp uses the first authored playback tempo before its marker and leaves no overlap");
    }
}
void roundedPhysicalBoundaries() {
    Project p;auto& store=*p.store;addClip(store,7,21,1,0,900);addClip(store,8,22,0,100,10);
    const ReadGuard before(store);const auto edit=move(store,scope(0,1000),{{8,{21,{}},{0,10}}});
    constexpr std::int64_t roundedTen=(10*ns+q/2)/q;
    check(roundedTen==867 && edit.ok && before.unchanged(store) && commit(store,edit) &&
          spanIs(store,7,21,1,0,roundedTen) && spanIs(store,8,21,0,10,10),
          "rounded musical touching cannot hide physical overlap: ns victim ends at the incoming 867ns boundary");
    const auto description=describe(edit);const auto* effect=effectFor(description,8);
    check(description.ok && effect && effect->after.size()==1 &&
          effect->after.front().nativeClock==PlacementClock::Ticks && effect->after.front().nativeSpan==PlacementSpan{10,20} &&
          effect->after.front().physicalSpan==PlacementSpan{roundedTen,(20*ns+q/2)/q},
          "mixed-clock description owns exact tick geometry and independently calculated physical nanoseconds");
    check(History(store).undo().ok && typedRows(store)==before.rows,
          "mixed-clock rounded boundary clear restores the exact 900ns original on Undo");
    Project reverse;auto& other=*reverse.store;addClip(other,7,21,0,0,20);addClip(other,8,22,1,5000,100);
    const ReadGuard reverseBefore(other);const auto placed=move(other,scope(1,10000),{{8,{21,{}},{1,900}}});
    check(placed.ok && reverseBefore.unchanged(other) && commit(other,placed) &&
          spanIs(other,7,21,0,0,10) && spanIs(other,8,21,1,900,100) &&
          other.db().execAndGet("SELECT count(*) FROM clips WHERE id NOT IN(7,8) AND pos_ticks=12 AND length_ticks=8 AND content_offset_ticks=12").getInt()==1,
          "reverse ns clear rounds tick prefix down and tail start up, leaving a harmless gap instead of renewed overlap");
    constexpr std::int64_t floorEnd=(10*ns+q/2)/q,ceilBegin=(12*ns+q/2)/q;
    check(floorEnd<=900 && ceilBegin>=1000,"independent fixed-tempo physical arithmetic proves both directed tick survivors stay outside the clear span");
    check(History(other).undo().ok && typedRows(other)==reverseBefore.rows,
          "directed native-clock cuts preserve exact outer endpoints and typed Undo");
}
void signedIdentitiesAndKinds() {
    Project p;auto& store=*p.store;
    store.db().exec("INSERT INTO tracks(id,kind,name) VALUES(0,'audio','Zero'),(-21,'midi','Negative')");
    addClip(store,0,0,0,0,q,"midi");addClip(store,-7,-21,0,2*q,q,"audio");
    store.db().exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(-61,0,'notes',X'00FF')");
    const auto before=typedRows(store);const std::array<std::int64_t,2> tracks{0,-21};
    const auto where=materialScope(tracks,PlacementClock::Ticks,{0,8*q});
    const auto edit=move(store,where,{{0,{-21,{}},{0,4*q}},{-7,{0,{}},{0,4*q}}});
    check(edit.ok && commit(store,edit) && spanIs(store,0,-21,0,4*q,q) && spanIs(store,-7,0,0,4*q,q) &&
          store.db().execAndGet("SELECT count(*) FROM event_streams WHERE id=-61 AND clip_id=0 AND hex(data)='00FF'").getInt()==1,
          "schema-valid zero/negative clip, track and child identities and mixed track kinds remain editable");
    const auto after=typedRows(store);
    check(History(store).undo().ok && typedRows(store)==before && History(store).redo().ok && typedRows(store)==after,
          "signed identity placement has exact native undo and redo");
}
OpRequest rename(std::int64_t track,const char* name) {
    OpRequest result;result.opType="track.rename";result.label="Rename owner test track";
    result.payload={{"id",track},{"name",name}};return result;
}
void preparationAndTransactions() {
    Project p,other;auto& store=*p.store;addClip(store,7,21,0,0,q);addClip(*other.store,7,21,0,0,q);
    const ReadGuard emptyHead(store);
    const auto unchanged=move(store,scope(),{{7,{21,{}},{0,0}}});
    const auto noMembers=move(store,scope(),{});
    check(unchanged.ok && unchanged.requests.empty() && describe(unchanged).ok && describe(unchanged).effects.empty() &&
          noMembers.ok && noMembers.requests.empty() && emptyHead.unchanged(store),
          "unchanged and empty group intents produce a read-only described no-op instead of an empty row-delta failure");
    auto edit=move(store,scope(),{{7,{22,{}},{0,3*q}}});
    check(edit.ok && edit.options.expectHead && !*edit.options.expectHead && emptyHead.unchanged(store),
          "prepare captures an explicitly expected null head without writes");
    const auto foreignBefore=typedRows(*other.store);
    check(!clip_edit::commitPrepared(*other.store,edit).ok && typedRows(*other.store)==foreignBefore &&
          OpJournal(*other.store).count()==0,"prepared packet refuses a foreign project with matching row identities");
    check(OpJournal(store).commit(rename(21,"Head advanced")).ok,"unrelated native edit advances the null head");
    const ReadGuard staleNull(store);const auto refusedNull=clip_edit::commitPrepared(store,edit);
    check(!refusedNull.ok && refusedNull.stale && staleNull.unchanged(store),"expected null head refuses after any intervening transaction");
    edit=move(store,scope(),{{7,{22,{}},{0,3*q}}});
    check(edit.ok && edit.options.expectHead && edit.options.expectHead->has_value(),"non-null expected head is captured explicitly");
    check(OpJournal(store).commit(rename(21,"Advanced again")).ok,"second unrelated edit advances non-null head");
    const ReadGuard staleNonNull(store);const auto refused=clip_edit::commitPrepared(store,edit);
    check(!refused.ok && refused.stale && staleNonNull.unchanged(store),"non-null stale packet refuses without writes or extra history");
    edit=move(store,scope(),{{7,{22,{}},{0,3*q}}});
    auto bad=edit;OpRequest suffix;suffix.opType="clip.setMute";suffix.payload={{"id",999999},{"muted",true}};
    bad.requests.push_back(suffix);const ReadGuard rollback(store);
    check(!clip_edit::commitPrepared(store,bad).ok && rollback.unchanged(store,false),
          "late invalid suffix rolls back placement, journal, head and every typed row atomically");
    suffix.payload={{"id",7},{"muted",true}};suffix.label="Mute moved material";edit.requests.push_back(suffix);
    const auto description=describe(edit);
    check(description.ok && description.appended.size()==1 && description.appended.front().opType==suffix.opType &&
          description.appended.front().label==suffix.label && description.appended.front().payload==suffix.payload,
          "description exposes appended operations separately from captured placement lineage");
    const auto before=typedRows(store);const bool applied=commit(store,edit);const auto step=History(store).nextUndo();
    check(applied && step && step->opCount==2 && store.db().execAndGet("SELECT count(*) FROM clips WHERE id=7 AND muted=1 AND track_id=22").getInt()==1,
          "placement plus valid suffix is one journal transaction with both operations");
    const auto after=typedRows(store);const auto undone=History(store).undo();
    check(undone.ok && undone.opsApplied==2 && typedRows(store)==before,"one Undo reverses the complete compound placement");
    const auto redone=History(store).redo();
    check(redone.ok && redone.opsApplied==2 && typedRows(store)==after,"one Redo replays captured placement and suffix together");
    const auto unjournaled=move(store,scope(),{{7,{21,{}},{0,0}}});
    store.db().exec("UPDATE clips SET color=42 WHERE id=7");const ReadGuard changedRow(store);
    check(!clip_edit::commitPrepared(store,unjournaled).ok && changedRow.unchanged(store,false),
          "captured row conflict also refuses a direct state change with unchanged journal head");
}
void descriptionBinding() {
    Project p;addClip(*p.store,7,21,0,0,q);
    auto edit=move(*p.store,scope(),{{7,{22,{}},{0,2*q}}});
    check(edit.ok && describe(edit).ok,"prepared material exposes an owned description");
    if(!edit.ok || edit.requests.empty())return;
    auto changed=edit;changed.requests.front().payload["futureMutation"]=true;
    check(!describe(changed).ok,"description refuses a changed captured request payload");
    changed=edit;changed.requests.front().label="User-facing label";
    changed.requests.front().actor=Actor::Agent;changed.requests.front().actorDetail="Owner test";
    check(describe(changed).ok,"description tolerates caller actor stamps and presentation labels without changing semantic lineage");
    changed=edit;changed.requests.front().opType="clip.move";
    check(!describe(changed).ok,"description refuses a changed captured prefix op type");
    changed=edit;changed.requests.front().targetKind="clip";changed.requests.front().targetId=999;
    check(!describe(changed).ok,"description refuses a changed captured semantic target");
    changed=edit;changed.requests.clear();
    check(!describe(changed).ok,"description refuses removal of the captured prefix");
    changed=edit;changed.requests.insert(changed.requests.begin(),rename(21,"Inserted prefix"));
    check(!describe(changed).ok,"description refuses a prepended operation instead of misdescribing a shifted prefix");
    changed=edit;changed.sourceFile+=".other";
    check(!describe(changed).ok,"description binding includes source project identity");
    changed=edit;changed.options.expectHead.reset();
    check(!describe(changed).ok,"description binding distinguishes expected null head from absent guard");
    changed=edit;changed.options.expectHead=std::optional<std::int64_t>{42};
    check(!describe(changed).ok,"description binding includes exact expected history head");
    const auto original=describe(edit);p.store.reset();const auto detached=describe(edit);
    const auto* before=effectFor(original,7);const auto* after=effectFor(detached,7);
    check(detached.ok && before && after && before->before->name==after->before->name &&
          after->before->name=="Material 7" && after->after.size()==1 && after->after.front().span==PlacementSpan{2*q,3*q},
          "description owns names, scope and extents after the Store is closed");
}
bool envelopeKnot(Store& store,std::int64_t lane,std::int64_t time,double value) {
    const auto bytes=store.getAutomationData(lane,{});
    if(!bytes)return false;
    const StreamReader<AutomationPoint> reader(*bytes,FourCC::Automation);
    std::optional<double> actual;
    for(std::uint32_t i=0;i<reader.count();++i)
        if(const auto point=reader.at(i);point && point->time==time)actual=point->value;
    return actual && *actual==value;
}
void authoredAutomation(Store& store,std::int64_t lane,std::int64_t position,double value) {
    AutomationPoint point{};point.time=position;point.value=value;point.point_id=1;
    if(!store.putAutomationData(lane,{},writeStream<AutomationPoint>(FourCC::Automation,{&point,1})))
        throw std::runtime_error("write automation fixture");
}
// SC-461. The four consecutive Arrangement drags read in Live 12.4.
// Track Volume interpolates in dB. Equal times are ordered outside/inside
// at the new start and inside/outside at the new end.
void moveAutomationEdges() {
    Project project;
    auto& store=*project.store;
    addClip(store,7,21,0,40*q,8*q,"audio");
    store.db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value)"
                    " VALUES(91,'track',21,'volume','real','dB',-150,6)");
    const auto db=[](double level){return 20.*std::log10(level);};
    const auto a=db(.3),b=db(.4),c=db(.6),d=db(.8),e=db(.9);
    const auto at36=a+.4*(b-a),at40=a+.8*(b-a),at48=d+.2*(e-d),at52=d+.6*(e-d);
    using Knot=std::pair<std::int64_t,double>;
    const std::array original{Knot{32,a},Knot{42,b},Knot{44,c},Knot{46,d},Knot{56,e}};
    std::vector<AutomationPoint> points;
    for(const auto& [beat,level]:original)
        points.push_back({beat*q,level,0,1,0,0,static_cast<std::uint64_t>(points.size()+1)});
    check(store.putAutomationData(91,{},writeStream<AutomationPoint>(FourCC::Automation,points)),
          "SC-461: Volume line with three interior points");
    const auto drag=[&](std::int64_t start,std::initializer_list<Knot> expected,const char* label) {
        const auto before=store.getAutomationData(91,{});
        const auto edit=move(store,scope(0,104*q),{{7,{21,{}},{0,start*q}}});
        check(edit.ok && commit(store,edit) && spanIs(store,7,21,0,start*q,8*q),"SC-461: move the two-bar audio clip");
        const auto after=store.getAutomationData(91,{});
        if(!after){check(false,label);return;}
        const StreamReader<AutomationPoint> reader(*after,FourCC::Automation);
        bool matches=reader.count()==expected.size();
        std::uint32_t index=0;
        for(const auto& [beat,level]:expected) {
            const auto point=reader.at(index++);
            if(!point || point->time!=beat*q || !(std::abs(point->value-level)<1e-8))matches=false;
            if(start==92 && beat==44 && (!point || point->curve!=1))matches=false;
        }
        check(matches,label);
        if(!matches)for(std::uint32_t i=0;i<reader.count();++i)
            if(const auto point=reader.at(i))
                std::printf("  beat %.6f  %.9f dB\n",static_cast<double>(point->time)/q,point->value);
        check(History(store).undo().ok && store.getAutomationData(91,{})==before &&
              History(store).redo().ok && store.getAutomationData(91,{})==after,
              "SC-461: one Undo and Redo restore the exact ordered points");
    };
    drag(36,{{32,a},{36,at36},{36,at40},{38,b},{40,c},{42,d},{44,at48},{48,at48},{56,e}},
         "SC-461a: left overlap steps at 36 and holds to the old end");
    drag(40,{{32,a},{36,at36},{40,at40},{42,b},{44,c},{46,d},{48,at48},{56,e}},
         "SC-461b: returning removes the step and leaves three points on the original line");
    drag(44,{{32,a},{36,at36},{40,at40},{44,at40},{46,b},{48,c},{50,d},{52,at48},{52,at52},{56,e}},
         "SC-461c: right overlap holds from the old start and steps at 52");
    drag(92,{{32,a},{36,at36},{40,at40},{44,at40},{52,at52},{56,e},{92,e},{92,at40},
             {94,b},{96,c},{98,d},{100,at48},{100,e}},
         "SC-461d: disjoint move joins the outside values at 44 and 52 and steps at both new edges");
}
// SC-461: the inner boundary of a group move belongs to both clips.
void touchingAutomationEdges() {
    for(const auto shift:{-4,4})for(const bool rightFirst:{false,true})for(const bool hold:{false,true}) {
        Project project;
        auto& store=*project.store;
        const std::int64_t left=rightFirst?8:7,right=rightFirst?7:8;
        addClip(store,left,21,0,40*q,8*q,"audio");
        addClip(store,right,21,0,48*q,8*q,"audio");
        store.db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value)"
                        " VALUES(91,'track',21,'volume','real','dB',-150,6)");
        std::vector<AutomationPoint> line{{44*q,-12.,0,1,0,0,1}};
        if(!hold)line.push_back({48*q,-12.,0,1,0,0,2});
        line.push_back({48*q,-2.,0,static_cast<std::uint8_t>(hold?0:1),0,0,3});
        line.push_back({52*q,hold?-8.:-2.,0,1,0,0,4});
        const auto before=writeStream<AutomationPoint>(FourCC::Automation,line);
        check(store.putAutomationData(91,{},before),"SC-461: adjacent clips with Volume automation");
        const auto seam=(48+shift)*q;
        const auto edit=move(store,scope(0,64*q),{{7,{21,{}},{0,rightFirst?seam:seam-8*q}},
                                                  {8,{21,{}},{0,rightFirst?seam-8*q:seam}}});
        check(edit.ok && commit(store,edit) && spanIs(store,left,21,0,seam-8*q,8*q) &&
              spanIs(store,right,21,0,seam,8*q),"SC-461: move both adjacent clips together");
        const auto after=store.getAutomationData(91,{});
        if(!after){check(false,"SC-461: moved line is present");continue;}
        const StreamReader<AutomationPoint> reader(*after,FourCC::Automation);
        std::vector<AutomationPoint> shared;
        for(std::uint32_t i=0;i<reader.count();++i)
            if(const auto point=reader.at(i);point && point->time==seam)shared.push_back(*point);
        if(hold)
            check(shared.size()==1 && shared.front().value==-2. && shared.front().curve==0 &&
                  envelopeKnot(store,91,seam+4*q,-8.),"SC-461: shared Hold stays flat until the next point");
        else
            check(shared.size()==2 && shared.front().value==-12. && shared.back().value==-2. &&
                  envelopeKnot(store,91,seam-4*q,-12.) && envelopeKnot(store,91,seam+4*q,-2.),
                  "SC-461: shared Volume step keeps both sides in order");
        check(History(store).undo().ok && store.getAutomationData(91,{})==before &&
              History(store).redo().ok && store.getAutomationData(91,{})==after,
              "SC-461: Undo and Redo restore the shared edge exactly");
    }
}
void automationAdmissionAndPolicy() {
    Project settingsProject;
    settings::AppSettings app(appdata::App::Daw,settingsProject.temporary.path()/"settings.json");
    const auto defaults=capturePolicy(app);
    check(defaults.deleteOverlaps && defaults.automationFollowsClips && !defaults.mutedClipsAsDeleted &&
          defaults.preset==Preset::Live && defaults.ripple==Ripple::Off,"Live policy captures registered Replace and unlocked defaults");
    app.setLogUserChanges(false);std::string error;
    check(app.set("editing.automationFollowsClips",false,{},error) && !capturePolicy(app).automationFollowsClips,
          "effective Lock setting is read from the supplied application settings snapshot");
    check(!defaults.edgeFades && app.set("record.importEdgeFades",true,{},error) && capturePolicy(app).edgeFades,
          "SC-537: Create Fades on Clip Edges is off by default and reaches the edit policy");
    for(const std::int64_t owner:{21,22,23})for(const bool crossing:{false,true}) {
        Project p;auto& store=*p.store;addClip(store,7,21,0,2*q,q);
        store.db().exec("INSERT INTO mixer_strip(track_id,pan) VALUES(22,-0.5)");
        SQLite::Statement lane(store.db(),"INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,default_value,enabled,visible) VALUES(91,'track',?,'pan','real',0.25,0,0)");
        lane.bind(1,owner);lane.exec();
        if(crossing) {
            AutomationPoint a{},b{};a.time=0;a.value=-1;a.curve=3;a.tension=0.4f;a.point_id=17;
            b.time=20*q;b.value=1;b.point_id=18;
            const auto bytes=writeStream<AutomationPoint>(FourCC::Automation,std::vector<AutomationPoint>{a,b});
            if(!store.putAutomationData(91,{},bytes))throw std::runtime_error("write crossing automation fixture");
        }
        const ReadGuard before(store);const auto edit=move(store,scope(),{{7,{22,{}},{0,6*q}}});
        check(edit.ok && before.unchanged(store) && commit(store,edit) && spanIs(store,7,22,0,6*q,q),
              "unlocked move works with source, destination and unrelated automation lanes");
        if(crossing && owner==21) {
            const auto newLane=store.db().execAndGet("SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_id=22").getInt64();
            check(envelopeKnot(store,91,2*q,0.25) && newLane>0 && newLane!=91,
                  "move clears source automation in its span and creates the matching destination lane");
            check(envelopeKnot(store,newLane,7*q,-0.5),
                  "the new destination lane preserves the destination mixer value outside the edit");
        }
        if(!crossing || owner==23)check(tableRows(store,"automation_data")==before.rows.at("automation_data"),
              "empty and unrelated automation do not create envelope data");
        check(History(store).undo().ok && typedRows(store)==before.rows,"unlocked move and automation undo together");
        const ReadGuard restored(store);
        const Options capturedLock{48000,capturePolicy(app)};
        const auto lockedEdit=move(store,scope(),{{7,{22,{}},{0,6*q}}},capturedLock);
        check(lockedEdit.ok && restored.unchanged(store) && commit(store,lockedEdit) &&
              !describe(lockedEdit).policy.automationFollowsClips &&
              tableRows(store,"automation_lanes")==before.rows.at("automation_lanes") &&
              tableRows(store,"automation_data")==before.rows.at("automation_data") &&
              tableRows(store,"automation_segment_ranges")==before.rows.at("automation_segment_ranges"),
              "explicit Lock permits material placement and keeps every global envelope row byte-identical");
        check(History(store).undo().ok && typedRows(store)==before.rows,"locked placement undo restores full state including unchanged envelopes");
    }
    for(const std::int64_t owner:{21,22})for(const bool send:{false,true}) {
        Project p;auto& store=*p.store;addClip(store,7,21,0,q,q);
        if(send) {
            SQLite::Statement route(store.db(),"INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(401,'track',?,'track',23,'send')");
            route.bind(1,owner);route.exec();
            store.db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(91,'routing',401,'gain_db')");
        } else {
            SQLite::Statement chain(store.db(),"INSERT INTO device_chains(id,track_id) VALUES(501,?)");chain.bind(1,owner);chain.exec();
            store.db().exec("INSERT INTO devices(id,chain_id,is_rack) VALUES(601,501,1);"
                            "INSERT INTO device_chains(id,parent_device_id) VALUES(502,601);"
                            "INSERT INTO devices(id,chain_id) VALUES(602,502);"
                            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(91,'device',602,'parameter.7')");
        }
        authoredAutomation(store,91,q+q/2,0.75);
        const ReadGuard before(store);const auto edit=move(store,scope(),{{7,{21,{}},{0,4*q}}});
        check(edit.ok && before.unchanged(store) && commit(store,edit) &&
              (owner==22 || (envelopeKnot(store,91,q,0.75) && envelopeKnot(store,91,2*q,0.75) &&
                             !envelopeKnot(store,91,q+q/2,0.75) && envelopeKnot(store,91,4*q+q/2,0.75))) &&
              History(store).undo().ok && typedRows(store)==before.rows,
              "same-track move carries automation owned by nested devices and outgoing sends");
        const auto fixed=move(store,scope(),{{7,{22,{}},{0,4*q}}},locked());
        check(fixed.ok && commit(store,fixed) && tableRows(store,"automation_lanes")==before.rows.at("automation_lanes") &&
              tableRows(store,"devices")==before.rows.at("devices") && tableRows(store,"routing")==before.rows.at("routing") &&
              History(store).undo().ok && typedRows(store)==before.rows,
              "locked material placement retains nested device/send rows and restores exact typed state on Undo");
    }
}
void deleteEnvelopeJoin() {
    Project project;auto& store=*project.store;
    addClip(store,7,21,0,0,4*q);
    store.db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value)"
                    " VALUES(91,'track',21,'pan','real','',-1,1)");
    std::vector<AutomationPoint> points;
    for(int i=0;i<5;++i) {
        AutomationPoint point{};point.time=i*q;point.value=i*0.25-0.5;
        point.point_id=static_cast<std::uint64_t>(i+10);point.curve=5;point.tension=0.5f;
        points.push_back(point);
    }
    if(!store.putAutomationData(91,{},writeStream<AutomationPoint>(FourCC::Automation,points)))
        throw std::runtime_error("write automation join fixture");
    const ReadGuard before(store);
    const auto joined=[&] {
        const auto bytes=store.getAutomationData(91,{});
        if(!bytes)return false;
        const StreamReader<AutomationPoint> reader(*bytes,FourCC::Automation);
        const auto left=reader.at(0),right=reader.at(1),tail=reader.at(2);
        return reader.count()==3 && left && right && tail && left->point_id==10 && left->time==0 &&
               left->value==-0.5 && left->curve==1 && left->tension==0 && right->time==3*q &&
               right->point_id==13 && right->value==0.25 && right->curve==5 && right->tension==0.5f &&
               tail->time==4*q && tail->point_id==14;
    };
    const clip_edit::RangeSelection selection{{21},{0,q},{0,3*q}};
    check(commit(store,clip_edit::prepareDeleteRange(store,selection,48000)) && joined(),
          "SC-545: range Delete joins surviving points with a straight line and no guards or time shift");
    check(History(store).undo().ok && typedRows(store)==before.rows,"SC-545: Undo restores the clip and curve");
    automation::LaneSpec pan;pan.id=91;pan.ownerId=21;pan.paramRef="pan";pan.valueDomain="real";
    const std::array selected{pan};
    check(commit(store,edit::prepareDeleteAutomationRange(store,selected,q,3*q,48000)) && joined(),
          "SC-545: deleting the envelope selection alone joins the same neighbours");
    check(History(store).undo().ok && typedRows(store)==before.rows,"SC-545: exact envelope Undo");
    check(commit(store,clip_edit::prepareDeleteRange(store,selection,locked())) &&
          tableRows(store,"automation_data")==before.rows.at("automation_data"),
          "SC-545: Lock Envelopes keeps every point and curve unchanged");
}

void explicitEnvelopeRanges() {
    Project project;auto& store=*project.store;
    addClip(store,7,21,0,0,4*q);
    store.db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value)"
                    " VALUES(91,'track',21,'pan','real','',-1,1),(92,'track',21,'volume','real','dB',-150,6)");
    authoredAutomation(store,91,2*q,0.5);
    authoredAutomation(store,92,2*q,-6);
    automation::LaneSpec pan;pan.id=91;pan.ownerId=21;pan.paramRef="pan";pan.valueDomain="real";
    automation::LaneSpec volume;volume.id=92;volume.ownerId=21;volume.paramRef="volume";volume.valueDomain="real";
    volume.unit="dB";volume.minValue=-150;volume.maxValue=6;
    const std::array source{pan,volume};
    auto newVolume=volume;newVolume.id=0;newVolume.ownerId=22;newVolume.defaultValue=-12;
    auto newPan=pan;newPan.id=0;newPan.ownerId=22;newPan.minValue=-1;newPan.maxValue=1;
    const std::array destination{newVolume,newPan};
    const ReadGuard before(store);
    const auto copied=edit::copyAutomationRange(store,source,q,3*q,48000);
    check(copied.ok && before.unchanged(store) && commit(store,edit::preparePasteAutomationRange(store,copied,destination,5*q,48000)),
          "two literal lanes paste by selection order across unlike control ranges");
    const auto lane=store.db().execAndGet("SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_id=22 AND param_ref='volume'").getInt64();
    check(envelopeKnot(store,lane,6*q,-33) && envelopeKnot(store,lane,7*q,-12) &&
          tableRows(store,"clips")==before.rows.at("clips"),
          "cross-parameter paste maps travel, guards the destination value and leaves clips alone");
    check(History(store).undo().ok && typedRows(store)==before.rows,
          "one Undo removes both destination lanes and restores the complete project state");

    const std::array selected{pan};
    check(commit(store,edit::prepareDeleteAutomationRange(store,selected,q,3*q,48000)) &&
          !envelopeKnot(store,91,2*q,0.5) && envelopeKnot(store,92,2*q,-6) &&
          tableRows(store,"clips")==before.rows.at("clips"),
          "deleting one selected envelope leaves the other and its clip untouched");
    check(History(store).undo().ok && typedRows(store)==before.rows,"envelope range Delete has exact undo");

    store.db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(1,'internal','test.act','Act');"
                    "INSERT INTO device_chains(id,track_id) VALUES(1,21);"
                    "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(7,1,0,1,'Act');"
                    "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value)"
                    " VALUES(93,'track',21,'mute','enum','',0,1),(94,'device',7,'enabled','enum','',0,1)");
    {
        const std::array<AutomationPoint,2> mutePoints{
            AutomationPoint{2*q,0.0,0.f,0,0,0,1},
            AutomationPoint{2*q+q/2,1.0,0.f,0,0,0,2}};
        check(store.putAutomationData(93,{},writeStream<AutomationPoint>(FourCC::Automation,mutePoints)),
              "seed Track Activator ON then OFF points");
    }
    automation::LaneSpec trackAct;trackAct.id=93;trackAct.ownerKind="track";trackAct.ownerId=21;
    trackAct.paramRef="mute";trackAct.valueDomain="enum";trackAct.minValue=0;trackAct.maxValue=1;
    automation::LaneSpec deviceAct;deviceAct.id=94;deviceAct.ownerKind="device";deviceAct.ownerId=7;
    deviceAct.paramRef="enabled";deviceAct.valueDomain="enum";deviceAct.minValue=0;deviceAct.maxValue=1;
    const auto copiedAct=edit::copyAutomationRange(store,std::array{trackAct},q,3*q,48000);
    check(copiedAct.ok && commit(store,edit::preparePasteAutomationRange(store,copiedAct,std::array{deviceAct},5*q,48000)) &&
          envelopeKnot(store,94,6*q,1.0) && envelopeKnot(store,94,6*q+q/2,0.0),
          "pasting Track Activator onto Device Activator keeps ON as 1.0 and OFF as 0.0");
    auto panDest=pan;panDest.id=0;panDest.ownerId=23;panDest.minValue=-1;panDest.maxValue=1;
    check(commit(store,edit::preparePasteAutomationRange(store,copiedAct,std::array{panDest},5*q,48000)),
          "paste Track Activator onto Pan");
    const auto panLane=store.db().execAndGet("SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_id=23 AND param_ref='pan'").getInt64();
    check(envelopeKnot(store,panLane,6*q,1.0) && envelopeKnot(store,panLane,6*q+q/2,-1.0),
          "pasting Track Activator onto Pan maps ON (top) to +1 and OFF (bottom) to -1");
    {
        const std::array<AutomationPoint,2> devActPoints{
            AutomationPoint{6*q,1.0,0.f,0,0,0,1},
            AutomationPoint{6*q+q/2,0.0,0.f,0,0,0,2}};
        check(store.putAutomationData(94,{},writeStream<AutomationPoint>(FourCC::Automation,devActPoints)),
              "seed Device Activator ON then OFF points independently");
    }
    const auto copiedDev=edit::copyAutomationRange(store,std::array{deviceAct},5*q,7*q,48000);
    auto trackAct2=trackAct;trackAct2.id=0;trackAct2.ownerId=22;
    check(copiedDev.ok && commit(store,edit::preparePasteAutomationRange(store,copiedDev,std::array{trackAct2},q,48000)),
          "paste Device Activator back onto another Track Activator");
    const auto trackAct2Lane=store.db().execAndGet("SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_id=22 AND param_ref='mute'").getInt64();
    check(envelopeKnot(store,trackAct2Lane,2*q,0.0) && envelopeKnot(store,trackAct2Lane,2*q+q/2,1.0),
          "pasting Device Activator onto Track Activator restores ON as 0.0 and OFF as 1.0");
}

void irrelevantRowsAndAliasDeletion() {
    for(const bool zeroLength:{false,true}) {
        Project p;auto& store=*p.store;
        addClip(store,7,22,0,0,zeroLength?0:q);
        addClip(store,9,21,0,0,2*q);
        addClip(store,99,23,0,-q,q/2);
        const ReadGuard before(store);const auto unrelated=tableRows(store,"clips","WHERE id IN(9,99)");
        const auto destination=zeroLength?q:4*q;
        const auto edit=move(store,scope(),{{7,{21,{}},{0,destination}}});
        check(edit.ok && before.unchanged(store),
              "a literal lane without positive clear masks does not validate unrelated negative-position material");
        check(commit(store,edit) && spanIs(store,7,21,0,destination,zeroLength?0:q) &&
              tableRows(store,"clips","WHERE id IN(9,99)")==unrelated,
              "zero-length incoming material clears nothing, and unrelated malformed lanes cannot veto other placement");
        const auto after=typedRows(store);
        check(History(store).undo().ok && typedRows(store)==before.rows &&
              History(store).redo().ok && typedRows(store)==after,
              "mask-free unrelated lanes and zero-length placement retain exact typed Undo and Redo");
    }
    for(int kind=0;kind<3;++kind) {
        Project p;auto& store=*p.store;addClip(store,7,21,0,0,q);
        if(kind==0)addClip(store,99,21,1,20*ns,1);
        else if(kind==1)addClip(store,99,21,0,std::numeric_limits<std::int64_t>::max()-10,100);
        else {
            addClip(store,99,21,0,20*q,q);
            store.db().exec("CREATE TABLE future_child(id INTEGER PRIMARY KEY,clip_id INTEGER REFERENCES clips(id) ON DELETE CASCADE,bytes BLOB) STRICT;"
                            "INSERT INTO future_child VALUES(501,99,X'00FF'),(502,7,X'FF00')");
        }
        const ReadGuard before(store);const auto far=tableRows(store,"clips","WHERE id=99");
        const auto future=kind==2?tableRows(store,"future_child"):Payload{};
        const auto edit=move(store,scope(),{{7,{21,{}},{0,4*q}}});
        check(edit.ok && before.unchanged(store) && commit(store,edit) && spanIs(store,7,21,0,4*q,q) &&
              tableRows(store,"clips","WHERE id=99")==far && (kind!=2 || tableRows(store,"future_child")==future),
              "unrelated tiny/overflowing extent and unknown extension rows do not block a retained-identity move outside their masks");
        check(History(store).undo().ok && typedRows(store)==before.rows &&
              (kind!=2 || tableRows(store,"future_child")==future),
              "unrelated or retained-identity future children survive exact placement undo");
    }
    for(const bool reverse:{false,true}) {
        Project p;auto& store=*p.store;const std::int64_t source=reverse?1:2,alias=reverse?2:1;
        addClip(store,source,21,0,3*q,q);addClip(store,alias,21,0,2*q,q);
        addClip(store,7,22,0,10*q,4*q);addClip(store,9,23,0,10*q,q);
        SQLite::Statement aliases(store.db(),"UPDATE clips SET alias_of=? WHERE id=? OR id=9");
        aliases.bind(1,source);aliases.bind(2,alias);aliases.exec();
        const auto before=typedRows(store);const auto edit=move(store,scope(),{{7,{21,{}},{0,q}}});
        check(edit.ok && commit(store,edit) && store.db().execAndGet("SELECT count(*) FROM clips WHERE id IN(1,2)").getInt()==0 &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE id=9 AND alias_of IS NULL").getInt()==1,
              "covering alias and source deletes both in either ID order and detaches the outside alias once");
        check(History(store).undo().ok && typedRows(store)==before,
              "alias/source joint deletion undo restores all alias links and original identities");
    }
    for(const bool split:{false,true}) {
        Project p;auto& store=*p.store;addClip(store,7,21,0,2*q,4*q);addClip(store,8,22,0,10*q,2*q);
        store.db().exec("CREATE TABLE future_child(id INTEGER PRIMARY KEY,clip_id INTEGER REFERENCES clips(id) ON DELETE CASCADE,bytes BLOB) STRICT;"
                        "INSERT INTO future_child VALUES(501,7,X'00FF')");
        const ReadGuard before(store);const auto future=tableRows(store,"future_child");
        const auto edit=move(store,scope(),{{8,{21,{}},{0,split?3*q:q}}});
        if(split)check(!edit.ok && before.unchanged(store) && tableRows(store,"future_child")==future,
                       "an unknown child refuses a required clone instead of silently omitting future material");
        else {
            check(edit.ok && before.unchanged(store) && commit(store,edit) && spanIs(store,7,21,0,3*q,3*q,q) &&
                  tableRows(store,"future_child")==future,
                  "sole-tail trim retains original unknown child references without a hypothetical deletion or clone");
            check(History(store).undo().ok && typedRows(store)==before.rows && tableRows(store,"future_child")==future,
                  "sole survivor with an unknown child undoes exactly");
        }
    }
    for(const bool interior:{false,true}) {
        Project p;auto& store=*p.store;addClip(store,7,21,0,2*q,4*q);addClip(store,8,22,0,10*q,2*q);
        addClip(store,std::numeric_limits<std::int64_t>::max(),23,0,0,q);
        const ReadGuard before(store);const auto edit=move(store,scope(),{{8,{21,{}},{0,interior?3*q:q}}});
        if(interior)check(!edit.ok && before.unchanged(store),"two-survivor placement refuses exhausted clip IDs without mutation");
        else {
            check(edit.ok && before.unchanged(store) && commit(store,edit) && spanIs(store,7,21,0,3*q,3*q,q),
                  "sole-tail replacement needs no allocation even when the clip ID space is exhausted");
            check(History(store).undo().ok && typedRows(store)==before.rows,"exhausted-ID sole survivor undoes exactly");
        }
    }
}
void placementAdapters() {
    {
        Project p;auto& store=*p.store;
        // At 120 BPM the source quarter contains 0.5 s. At 240 BPM the
        // destination quarter contains 0.25 s, while the linear image keeps
        // its 0.5 s duration and must replace material beyond the selection.
        store.db().exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(23063040,240)");
        addClip(store,7,21,1,0,ns,"audio");
        addClip(store,8,22,1,2300000000,100000000);
        addClip(store,9,22,1,2500000000,100000000);
        store.db().exec("INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(300,'range-tempo-audio','range-tempo.wav','wav',48000,1,48000);"
                        "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,48000);"
                        "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'00FF01')");
        const ReadGuard before(store);
        const auto clipboard=clip_edit::copyRange(store,{{21},{0,0},{0,q}},48000);
        const auto pasted=clip_edit::preparePasteRange(store,clipboard,{22},{0,4*q},Options{});
        const auto description=describe(pasted);const auto* victim=effectFor(description,8);
        check(clipboard.ok && pasted.ok && before.unchanged(store) && description.ok &&
              description.scope.clock==PlacementClock::Nanoseconds && description.scope.bounds.end>=2500000000 &&
              victim && victim->kind==EffectKind::Removed,
              "range paste scopes the retained physical image beyond a faster-tempo destination selection and describes its extra victim");
        check(commit(store,pasted) && pasted.requests.size()==1 && pasted.requests.front().opType=="arranger.splice" &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND time_base=1 AND pos_ns=2000000000 AND length_ns=500000000").getInt()==1 &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE id=8").getInt()==0 &&
              store.db().execAndGet("SELECT count(*) FROM event_streams WHERE id=61").getInt()==0 &&
              spanIs(store,9,22,1,2500000000,100000000),
              "range paste retains a linear half-second, clears the victim after the requested quarter, and preserves the touching next clip");
        const auto after=typedRows(store);const auto step=History(store).nextUndo();
        check(step && step->opCount==1 && History(store).undo().ok && typedRows(store)==before.rows &&
              History(store).redo().ok && typedRows(store)==after,
              "tempo-changing range paste is one exact native Undo and Redo including removed opaque children");
    }
    {
        Project p;auto& store=*p.store;addClip(store,7,21,0,0,q);addClip(store,8,22,0,2*q,4*q);
        store.db().exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,7,'notes',X'010203'),(62,8,'notes',X'040506')");
        const ReadGuard before(store);const auto clipboard=clip_edit::copyClip(store,7,48000);
        const auto pasted=clip_edit::preparePaste(store,clipboard,70,22,{0,3*q},Options{});
        check(clipboard.ok && pasted.ok && before.unchanged(store) && describe(pasted).ok && commit(store,pasted),
              "ordinary paste adapter uses the captured shared planner and its description without early mutation");
        check(pasted.requests.size()==1 && pasted.requests.front().opType=="arranger.splice" &&
              spanIs(store,70,22,0,3*q,q) && spanIs(store,8,22,0,2*q,q) &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND pos_ticks=23063040 AND length_ticks=11531520 AND content_offset_ticks=11531520").getInt()==1 &&
              store.db().execAndGet("SELECT count(*) FROM event_streams WHERE clip_id=70 AND hex(data)='010203'").getInt()==1,
              "paste reserves the requested identity, clears covered material and clones only one independent tail");
        check(History(store).undo().ok && typedRows(store)==before.rows,"paste adapter has one exact native Undo");
        const auto duplicate=clip_edit::prepareDuplicate(store,7,71,21,{0,0},Options{});
        check(duplicate.ok && describe(duplicate).ok && commit(store,duplicate) &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE id=7").getInt()==0 && spanIs(store,71,21,0,0,q),
              "duplicate at its source clears the old identity rather than exempting copied material as relocated");
        check(History(store).undo().ok && typedRows(store)==before.rows,"duplicate-over-source undo returns the original identity and bytes");
    }
    {
        Project p;auto& store=*p.store;addClip(store,7,21,0,0,q);addClip(store,8,22,0,q,q);addClip(store,9,22,0,4*q,2*q);
        store.db().exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,7,'notes',X'010203')");
        const ReadGuard before(store);
        const std::array<clip_edit::ClipPlacement,2> places{{{7,70,22,{0,2*q}},{8,71,22,{0,5*q}}}};
        const auto copies=clip_edit::prepareDuplicates(store,places,Options{});
        check(copies.ok && before.unchanged(store) && describe(copies).ok && commit(store,copies) &&
              spanIs(store,7,21,0,0,q) && spanIs(store,8,22,0,q,q) && spanIs(store,70,22,0,2*q,q) &&
              spanIs(store,71,22,0,5*q,q) && spanIs(store,9,22,0,4*q,q) &&
              store.db().execAndGet("SELECT count(*) FROM event_streams WHERE clip_id=70 AND hex(data)='010203'").getInt()==1,
              "several clips duplicate as one captured batch: the originals stay, each copy clears what it lands on");
        check(History(store).undo().ok && typedRows(store)==before.rows,"the batch duplicate is one exact Undo");
    }
    {
        Project p;auto& store=*p.store;addClip(store,7,21,0,0,q);addClip(store,8,21,0,3*q,q);addClip(store,9,22,0,10*q,6*q);
        const clip_edit::RangeSelection selection{{21},{0,0},{0,4*q}};
        const ReadGuard before(store);const auto clipboard=clip_edit::copyRange(store,selection,48000);
        const auto pasted=clip_edit::preparePasteRange(store,clipboard,{22},{0,11*q},Options{});
        check(clipboard.ok && pasted.ok && before.unchanged(store) && describe(pasted).ok && commit(store,pasted),
              "range paste adapter plans captured clipboard members and one explicit clear span together");
        check(spanIs(store,9,22,0,10*q,q) &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND pos_ticks>=69261120 AND pos_ticks<80720640").getInt()==0 &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND pos_ticks=86486400 AND length_ticks=5765760 AND content_offset_ticks=28828800").getInt()==1,
              "range paste clears its declared silent gap while retaining both outside pieces and source offsets");
        check(History(store).undo().ok && typedRows(store)==before.rows,"range paste adapter undoes its complete interval replacement");
        const auto duplicate=clip_edit::prepareDuplicateRange(store,selection,Options{});
        check(duplicate.ok && describe(duplicate).ok && commit(store,duplicate) &&
              store.db().execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND pos_ticks IN(23063040,40360320)").getInt()==2,
              "ordinary range duplicate adapter preserves captured sparse member spacing after the source selection");
        check(History(store).undo().ok && typedRows(store)==before.rows,"range duplicate is one exact undo step");
    }
    {
        Project p;auto& store=*p.store;addClip(store,7,21,0,0,4*q);
        store.db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,default_value) VALUES(91,'track',21,'pan',0.25)");
        authoredAutomation(store,91,2*q,0.75);
        const auto clipboard=clip_edit::copyClip(store,7,48000);const clip_edit::RangeSelection selection{{21},{0,q},{0,3*q}};
        const auto range=clip_edit::copyRange(store,selection,48000);const ReadGuard before(store);
        auto undo=[&] {return History(store).undo().ok && typedRows(store)==before.rows;};
        check(commit(store,clip_edit::preparePaste(store,clipboard,70,21,{0,8*q},48000)) &&
              envelopeKnot(store,91,10*q,0.75) && undo(),"clip paste carries automation and undoes it with the clip");
        check(commit(store,clip_edit::prepareDuplicate(store,7,70,21,{0,8*q},48000)) &&
              envelopeKnot(store,91,10*q,0.75) && undo(),"clip duplicate preserves and copies the original automation");
        const std::array places{clip_edit::ClipPlacement{7,70,21,{0,8*q}}};
        check(commit(store,clip_edit::prepareDuplicates(store,places,{})) &&
              envelopeKnot(store,91,10*q,0.75) && undo(),"copy drag uses the same guarded envelope replacement");
        check(commit(store,clip_edit::prepareDeleteRange(store,selection,48000)) &&
              spanIs(store,7,21,0,0,q) && !envelopeKnot(store,91,2*q,0.75) && undo(),
              "range Delete cuts the clip and clears the automation inside the same range");
        check(commit(store,clip_edit::preparePasteRange(store,range,{21},{0,8*q},48000)) &&
              envelopeKnot(store,91,9*q,0.75) && undo(),"range Paste places the captured automation");
        check(commit(store,clip_edit::prepareDuplicateRange(store,selection,48000)) &&
              envelopeKnot(store,91,4*q,0.75) && undo(),"range Duplicate carries the selected automation");
        const auto unlockedCut=clip_edit::prepareCutRange(store,selection,48000);
        check(unlockedCut.copy.ok && commit(store,unlockedCut.edit) &&
              spanIs(store,7,21,0,0,q) && !envelopeKnot(store,91,2*q,0.75) &&
              commit(store,clip_edit::preparePasteRange(store,unlockedCut.copy,{21},{0,8*q},48000)) &&
              envelopeKnot(store,91,9*q,0.75) && History(store).undo().ok && undo(),
              "range Cut owns the envelope so later Paste can restore it even after deletion");
        const auto lockedClipboard=clip_edit::copyClip(store,7,locked());
        check(commit(store,clip_edit::preparePaste(store,lockedClipboard,70,21,{0,8*q},Options{})) &&
              tableRows(store,"automation_data")==before.rows.at("automation_data") && undo(),
              "clipboard captured with Lock on does not replace the destination envelope when unlocked");
        const ReadGuard restored(store);
        const auto cut=clip_edit::prepareCutRange(store,selection,locked());
        check(cut.copy.ok && cut.edit.ok && restored.unchanged(store) && describe(cut.edit).ok && commit(store,cut.edit) &&
              tableRows(store,"automation_lanes")==before.rows.at("automation_lanes"),
              "explicit captured Lock policy enables the cut adapter with unchanged global lanes");
        check(History(store).undo().ok && typedRows(store)==before.rows,"locked adapter Undo restores the exact source and automation rows");
    }
    {
        Project p;auto& store=*p.store;addClip(store,7,21,0,0,q);
        const auto clipboard=clip_edit::copyClip(store,7,48000);
        store.db().exec("DELETE FROM clips WHERE id=7;DELETE FROM tracks WHERE id=21");
        const ReadGuard before(store);const auto defaultEdit=clip_edit::preparePaste(store,clipboard,70,22,{0,q},48000);
        check(defaultEdit.ok && before.unchanged(store) && commit(store,defaultEdit) && spanIs(store,70,22,0,q,q),
              "owned clipboard remains usable after source-track deletion with automation unlocked");
        check(History(store).undo().ok && typedRows(store)==before.rows,"paste from a removed owner undoes without resurrecting the source track");
    }
}
void sparseClipClipboard() {
    Project project;auto& store=*project.store;
    store.db().exec("INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,22,'take');"
                    "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(91,'track',21,'pan'),(92,'track',22,'pan')");
    addClip(store,7,21,0,q,2*q);
    addClip(store,8,21,0,5*q,2*q);
    addClip(store,9,21,0,3*q,2*q);
    addClip(store,10,22,0,11*q,2*q);
    addClip(store,11,21,0,0,16*q);
    addClip(store,12,22,0,0,16*q);
    store.db().exec("UPDATE clips SET lane_id=301 WHERE id=11;UPDATE clips SET lane_id=302 WHERE id=12");
    const auto writeKnots=[&](std::int64_t lane,std::initializer_list<std::pair<std::int64_t,double>> knots) {
        std::vector<AutomationPoint> points;
        for(const auto& [position,value]:knots) {
            AutomationPoint point{};point.time=position;point.value=value;point.point_id=points.size()+1;
            points.push_back(point);
        }
        if(!store.putAutomationData(lane,{},writeStream<AutomationPoint>(FourCC::Automation,points)))
            throw std::runtime_error("write sparse clipboard automation fixture");
    };
    writeKnots(91,{{2*q,0.75},{4*q,0.5},{6*q,-0.75},{12*q,0.875}});
    writeKnots(92,{{10*q,0.125},{12*q,-0.25},{14*q,-0.125}});
    const ReadGuard before(store);
    const auto takes=tableRows(store,"clips","WHERE lane_id IS NOT NULL");
    const auto takesUnchanged=[&] {return tableRows(store,"clips","WHERE lane_id IS NOT NULL")==takes;};
    const auto undo=[&] {return History(store).undo().ok && typedRows(store)==before.rows;};
    const std::array<std::int64_t,2> selected{7,8};
    const std::array<std::int64_t,2> includesTake{7,11};
    const clip_edit::RangeSelection range{{21},{0,q},{0,7*q}};
    const auto copy=clip_edit::copySelectedClips(store,range,selected,Options{});
    check(copy.ok && !copy.clearsRange && copy.images.size()==2 &&
          !clip_edit::copySelectedClips(store,range,includesTake,Options{}).ok && before.unchanged(store),
          "sparse copy captures only the picked main-lane clips in one read snapshot");
    check(!clip_edit::preparePasteRange(store,copy,{22},{0,9*q},48000,true).ok && before.unchanged(store),
          "the engine refuses Paste Time for an explicit clip selection");
    check(commit(store,clip_edit::preparePasteRange(store,copy,{22},{0,9*q},Options{})) &&
          envelopeKnot(store,92,10*q,0.75) && envelopeKnot(store,92,14*q,-0.75) &&
          envelopeKnot(store,92,12*q,-0.25) && envelopeKnot(store,91,4*q,0.5) &&
          spanIs(store,10,22,0,11*q,2*q) && takesUnchanged() && undo(),
          "sparse Paste follows each picked clip's automation, preserves the gap and takes, and undoes together");
    const auto cut=clip_edit::prepareCutClips(store,range,selected,Options{});
    check(cut.copy.ok && commit(store,cut.edit) && !spanIs(store,7,21,0,q,2*q) && !spanIs(store,8,21,0,5*q,2*q) &&
          !envelopeKnot(store,91,2*q,0.75) && !envelopeKnot(store,91,6*q,-0.75) &&
          envelopeKnot(store,91,4*q,0.5) && spanIs(store,9,21,0,3*q,2*q) && takesUnchanged(),
          "sparse Cut clears automation only in the picked main-lane clips");
    check(commit(store,clip_edit::preparePasteRange(store,cut.copy,{22},{0,9*q},Options{})) &&
          envelopeKnot(store,92,10*q,0.75) && envelopeKnot(store,92,14*q,-0.75) &&
          envelopeKnot(store,92,12*q,-0.25) && History(store).undo().ok && undo(),
          "Cut owns both envelopes for later Paste, with one Undo per edit");
    const auto lockedCopy=clip_edit::copySelectedClips(store,range,selected,locked());
    for(const auto& paste:{clip_edit::preparePasteRange(store,lockedCopy,{22},{0,9*q},Options{}),
                          clip_edit::preparePasteRange(store,copy,{22},{0,9*q},locked())}) {
        check(commit(store,paste) && tableRows(store,"automation_data")==before.rows.at("automation_data") && undo(),
              "automation Lock leaves the destination unchanged whether set at sparse Copy or Paste");
    }
    const std::array places{clip_edit::ClipPlacement{7,70,21,{0,9*q}},clip_edit::ClipPlacement{8,71,21,{0,13*q}}};
    check(commit(store,clip_edit::prepareDuplicates(store,places,Options{})) &&
          envelopeKnot(store,91,10*q,0.75) && envelopeKnot(store,91,14*q,-0.75) &&
          envelopeKnot(store,91,12*q,0.875) && takesUnchanged() && undo(),
          "the existing batch Duplicate carries both envelopes and leaves the gap and takes intact in one Undo");
}
// Independent physical-interval oracle on the fixed 120 BPM fixture. It neither
// calls TimeMap nor uses the planner's interval resolver. All generated musical
// endpoints are exact quarter-note fractions, representable in nanoseconds.
bool noOverlap(Store& store) {
    struct Interval {std::int64_t track=0,begin=0,end=0;};
    std::vector<Interval> intervals;
    SQLite::Statement query(store.db(),"SELECT track_id,time_base,pos_ticks,length_ticks,pos_ns,length_ns FROM clips WHERE lane_id IS NULL");
    while(query.executeStep()) {
        const int base=query.getColumn(1).getInt();
        const auto at=query.getColumn(base==0?2:4).getInt64(),length=query.getColumn(base==0?3:5).getInt64();
        if(at<0 || length<=0 || at>std::numeric_limits<std::int64_t>::max()-length)return false;
        const auto toNs=[](std::int64_t ticks){return (ticks/(q/2))*(ns/2);};
        if(base==0 && (at%(q/2)!=0 || length%(q/2)!=0))return false;
        intervals.push_back({query.getColumn(0).getInt64(),base==0?toNs(at):at,base==0?toNs(at+length):at+length});
    }
    for(std::size_t i=0;i<intervals.size();++i)for(std::size_t j=i+1;j<intervals.size();++j)
        if(intervals[i].track==intervals[j].track && intervals[i].begin<intervals[j].end && intervals[j].begin<intervals[i].end)return false;
    return true;
}
void seededTransactions() {
    // xorshift32, fixed unsigned arithmetic; no library distribution differences.
    constexpr std::uint32_t seed=0x217ed003U;std::uint32_t random=seed;
    auto next=[&]() {random^=random<<13;random^=random>>17;random^=random<<5;return random;};
    std::printf("edit_plan sequence seed=0x%08x, 40 native transactions\n",static_cast<unsigned>(seed));
    Project p;auto& initialStore=*p.store;
    initialStore.db().exec("ALTER TABLE clips ADD COLUMN future_blob BLOB NOT NULL DEFAULT X'';ALTER TABLE clips ADD COLUMN future_null TEXT;"
                           "INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,22,'take'),(303,23,'take');"
                           "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(300,'sequence-audio','sequence.wav','wav',48000,1,4800000)");
    for(int track=0;track<3;++track)for(int item=0;item<4;++item) {
        const auto id=10+track*10+item;const int base=item%2;const auto unit=base==0?q:ns;
        addClip(initialStore,id,21+track,base,(2+item*5)*unit,3*unit,item%3==0?"audio":"midi");
        if(item%3==0) {
            SQLite::Statement source(initialStore.db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled) VALUES(?,300,0,4000000,?)");
            source.bind(1,id);source.bind(2,track%2);source.exec();
        } else {
            SQLite::Statement stream(initialStore.db(),"INSERT INTO event_streams(clip_id,stream_kind,data) VALUES(?,'notes',X'00FF0102')");
            stream.bind(1,id);stream.exec();
        }
    }
    for(int track=0;track<3;++track) {
        addClip(initialStore,100+track,21+track,0,0,32*q);
        SQLite::Statement sentinel(initialStore.db(),"UPDATE clips SET lane_id=? WHERE id=?");
        sentinel.bind(1,301+track);sentinel.bind(2,100+track);sentinel.exec();
    }
    initialStore.db().exec("UPDATE clips SET future_blob=X'00FF8001',loop_enabled=1,loop_start_ticks=0,loop_len_ticks=17297280 WHERE lane_id IS NULL;"
                           "INSERT INTO markers(id,pos_ticks,kind) VALUES(71,11531520,'position');"
                           "INSERT INTO session_state(key,value) VALUES('transport.loop','{\"on\":true,\"start\":0,\"end\":57657600}')");
    const auto initialRows=typedRows(initialStore);const auto initialDigest=digestProject(initialStore).text;
    const auto take=tableRows(initialStore,"clips","WHERE lane_id IS NOT NULL");
    std::vector<std::string> states;std::vector<Payload> rows;
    int committed=0,groupCommits=0,resizeCommits=0;
    for(int index=0;index<40;++index) {
        auto& store=*p.store;
        struct Candidate {std::int64_t id=0,track=0,at=0,length=0;int base=0;};
        std::vector<Candidate> candidates;
        SQLite::Statement query(store.db(),"SELECT id,track_id,time_base,COALESCE(pos_ticks,pos_ns),COALESCE(length_ticks,length_ns) FROM clips WHERE lane_id IS NULL ORDER BY id");
        while(query.executeStep())candidates.push_back({query.getColumn(0).getInt64(),query.getColumn(1).getInt64(),query.getColumn(3).getInt64(),query.getColumn(4).getInt64(),query.getColumn(2).getInt()});
        if(candidates.empty()) {check(false,"seeded sequence retains material to edit");break;}
        const auto selected=candidates[next()%static_cast<std::uint32_t>(candidates.size())];
        const int operationBase=index%2;const auto unit=operationBase==0?q:ns;
        const auto where=scope(operationBase,40*unit);const ReadGuard before(store);
        clip_edit::PreparedEdit edit;
        bool grouped=false,resized=false;
        if(index==0) {
            edit=move(store,where,{{10,{22,{}},{0,2*q}},{20,{21,{}},{0,2*q}}});grouped=true;
        } else if(index%5==4) {
            const auto nativeUnit=selected.base==0?q:ns;
            auto length=(1+static_cast<std::int64_t>(next()%4U))*nativeUnit/2;
            if(length==selected.length)length+=nativeUnit/2;
            const auto end=(selected.at+length)/(nativeUnit/2)*(unit/2);
            edit=prepareResizeEnd(store,where,{selected.id,{operationBase,end}},{});resized=true;
        } else {
            const auto destination=21+static_cast<std::int64_t>(next()%3U);
            auto at=(1+static_cast<std::int64_t>(next()%48U))*unit/2;
            // Compare via exact half-quarter grid, avoiding a no-op transaction.
            const auto selectedHalf=selected.at/(selected.base==0?q/2:ns/2);
            if(destination==selected.track && at/(unit/2)==selectedHalf)at+=unit/2;
            if(index%7==0 && candidates.size()>1) {
                const auto other=candidates[(next()%static_cast<std::uint32_t>(candidates.size()-1)+1U)%candidates.size()];
                if(other.id!=selected.id && other.track!=selected.track) {
                    const auto otherAt=other.at/(other.base==0?q/2:ns/2)*(unit/2);
                    const auto selectedAt=selectedHalf*(unit/2);
                    edit=move(store,where,{{selected.id,{other.track,{}},{operationBase,otherAt}},
                                          {other.id,{selected.track,{}},{operationBase,selectedAt}}});
                    grouped=true;
                } else edit=move(store,where,{{selected.id,{destination,{}},{operationBase,at}}});
            } else edit=move(store,where,{{selected.id,{destination,{}},{operationBase,at}}});
        }
        const bool prepared=edit.ok && !edit.requests.empty();
        if(!prepared)std::printf("seed=0x%08x index=%d id=%lld error=%s\n",static_cast<unsigned>(seed),index,static_cast<long long>(selected.id),edit.error.c_str());
        check(prepared && before.unchanged(store),"seeded actual API preparation is nonempty and completely read-only");
        if(!prepared)break;
        const auto description=describe(edit);
        check(description.ok && !description.effects.empty() && description.scope.clock==where.clock,
              "seeded prepared effects describe the actual explicit operation clock");
        const bool applied=commit(store,edit);check(applied,"seeded actual placement commits successfully");
        if(!applied)break;
        ++committed;if(grouped)++groupCommits;if(resized)++resizeCommits;
        const auto step=History(store).nextUndo();
        check(edit.requests.size()==1 && edit.requests.front().opType=="arranger.splice" && step && step->opCount==1,
              "each seeded edit is exactly one native transaction and one arrangement splice");
        check(noOverlap(store),"independent SQL physical-interval oracle finds no overlap after each seeded commit");
        check(tableRows(store,"clips","WHERE lane_id IS NOT NULL")==take &&
              tableRows(store,"tempo_map")==initialRows.at("tempo_map") && tableRows(store,"markers")==initialRows.at("markers") &&
              tableRows(store,"session_state")==initialRows.at("session_state"),
              "seeded material placement leaves take sentinels, musical maps, markers and saved loop untouched");
        states.push_back(digestProject(store).text);rows.push_back(typedRows(store));
    }
    check(committed==40 && groupCommits>0 && resizeCommits==8,
          "seeded gate completes exactly 40 nonempty transactions including real groups and all eight end resizes");
    for(int i=committed;i>0;--i) {
        const bool undone=History(*p.store).undo().ok;
        check(undone && noOverlap(*p.store),"independent no-overlap oracle holds after every seeded Undo");
        if(!undone)break;
        const auto& expected=i==1?initialRows:rows[static_cast<std::size_t>(i-2)];
        check(typedRows(*p.store)==expected,"each seeded Undo restores its exact preceding typed state");
    }
    check(typedRows(*p.store)==initialRows && digestProject(*p.store).text==initialDigest && !History(*p.store).head(),
          "undo-all returns the initial project digest, whole typed rows and null history head exactly");
    p.reopen();
    p.store->db().exec("INSERT OR REPLACE INTO session_state(key,value) VALUES('unrelated.ui.selection','[999999]')");
    for(int i=0;i<committed;++i) {
        const auto redone=History(*p.store).redo();
        check(redone.ok && redone.opsApplied==1 && noOverlap(*p.store) && digestProject(*p.store).text==states[static_cast<std::size_t>(i)],
              "reopened journal replays each captured placement exactly under unrelated UI state");
        if(!redone.ok)break;
    }
}
} // namespace

int main() {
    try {
        clipEditBoundaries();anchoredLeftTrim();trimSourceZeroAndCollapse();trimPhysicalPinsAndCapture();trimWarpFadeDomains();relationsAndSurvivors();swapsAndSparseGroups();completeChildrenAndResize();explicitScopeAndConversions();takeLaneEdits();roundedPhysicalBoundaries();
        takeCompEdits();compTakeAudio();compRetainsSplitFade();compLegacyTempoPrelude();
        signedIdentitiesAndKinds();preparationAndTransactions();descriptionBinding();moveAutomationEdges();touchingAutomationEdges();automationAdmissionAndPolicy();
        deleteEnvelopeJoin();explicitEnvelopeRanges();irrelevantRowsAndAliasDeletion();placementAdapters();sparseClipClipboard();seededTransactions();
    } catch(const std::exception& error) {check(false,error.what());}
    std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;
}
