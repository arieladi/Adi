// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/clip_edit_ops.hpp"
#include "adi/json_reader.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_volume.hpp"
#include "adi/clip_modulation.hpp"
#include "adi/groove.hpp"
#include "adi/edit_rows.hpp"
#include "adi/edit_time.hpp"
#include "adi/row_capture.hpp"
#include "adi/engine/snapshot.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

namespace adi {
namespace {
constexpr std::array<const char*,2> sides={"in","out"};
constexpr std::array<const char*,2> tickColumns={"fade_in_ticks","fade_out_ticks"};
constexpr std::array<const char*,2> curveColumns={"fade_in_curve","fade_out_curve"};
constexpr std::array<const char*,2> tensionColumns={"in_tension","out_tension"};
struct FadeTarget {std::int64_t id=0,span=0;std::array<std::int64_t,2> ticks{},curves{};bool warp=false;};
FadeTarget target(OpContext& context,const Payload& payload,bool needSpan) {
    FadeTarget result;result.id=detail::signedInteger(payload.at("id"));
    SQLite::Statement st(context.db,"SELECT kind,time_base,pos_ns,length_ticks,length_ns,fade_in_ticks,fade_out_ticks,"
        "fade_in_curve,fade_out_curve,COALESCE(a.warp_enabled,0) FROM clips c LEFT JOIN audio_clips a ON c.id=a.clip_id WHERE c.id=?");
    st.bind(1,result.id);
    if(!st.executeStep() || st.getColumn(0).getString()!="audio")throw std::runtime_error("fade target must be an existing audio clip");
    result.ticks={st.getColumn(5).getInt64(),st.getColumn(6).getInt64()};
    result.curves={st.getColumn(7).getInt64(),st.getColumn(8).getInt64()};
    result.warp=st.getColumn(9).getInt()!=0;
    if(!needSpan)return result;
    if(st.getColumn(1).getInt64()==0) {
        if(st.getColumn(3).isNull())throw std::runtime_error("fade needs a finite clip length");
        result.span=st.getColumn(3).getInt64();
    } else {
        if(st.getColumn(2).isNull() || st.getColumn(4).isNull())throw std::runtime_error("fade needs a finite linear clip");
        const auto begin=st.getColumn(2).getInt64(),length=st.getColumn(4).getInt64();
        if(begin<0 || length<0 || begin>std::numeric_limits<std::int64_t>::max()-length)throw std::runtime_error("linear fade time is outside range");
        engine::TempoMap tempo;
        SQLite::Statement points(context.db,"SELECT pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks,id");
        double fastest=120;
        while(points.executeStep()) {
            const auto position=points.getColumn(0).getInt64();const auto bpm=points.getColumn(1).getDouble();
            if(position<0 || !std::isfinite(bpm) || bpm<=0)throw std::runtime_error("fade tempo map is invalid");
            fastest=std::max(fastest,bpm);
            tempo.events.push_back({position,bpm,points.getColumn(2).getInt(),points.getColumn(3).getDouble()});
        }
        const long double bound=static_cast<long double>(begin+length)/1e9L*fastest*textproj::kPPQ/60;
        if(!std::isfinite(bound) || bound>static_cast<long double>(std::numeric_limits<std::int64_t>::max())-4096)
            throw std::runtime_error("linear fade exceeds supported tick range");
        if(tempo.events.empty() || tempo.events.front().posTicks!=0)tempo.events.insert(tempo.events.begin(),{0,120,0});
        result.span=tempo.storedNanosecondsToTicks(begin+length)-tempo.storedNanosecondsToTicks(begin);
    }
    if(result.span<0)throw std::runtime_error("fade needs a nonnegative clip length");
    return result;
}
const Payload& selected(const Payload& payload) {
    return payload.contains("_restore")?payload.at("_restore").at("sides"):payload;
}
bool removesFade(const Payload& edit) {
    return !edit.contains("source") && edit.contains("ticks") &&
        detail::signedInteger(edit.at("ticks"))==0;
}
void writeFadeDomain(SQLite::Database& db,std::int64_t id,std::size_t side,bool warp,
                     std::int64_t first,std::int64_t last) {
    if(first<0 || last<=first)throw std::runtime_error("fade handles have no extent in the source clock");
    const std::string table=warp?"clip_warp_fade_domains":"clip_playback_details";
    const std::string suffix=warp?"_ticks":"_ns";
    const std::string prefix=sides[side];
    const std::string begin=prefix+"_begin"+suffix,end=prefix+"_end"+suffix;
    SQLite::Statement update(db,"INSERT INTO "+table+"(clip_id,"+begin+","+end+") VALUES(?,?,?) "
        "ON CONFLICT(clip_id) DO UPDATE SET "+begin+"=excluded."+begin+","+end+"=excluded."+end);
    update.bind(1,id);update.bind(2,first);update.bind(3,last);update.exec();
}
void pinFadeDomain(OpContext& context,std::int64_t id,std::size_t side,std::int64_t peak,std::int64_t zero) {
    SQLite::Statement clip(context.db,
        "SELECT c.time_base,c.pos_ticks,c.length_ticks,c.pos_ns,c.length_ns,c.content_offset_ticks,"
        "COALESCE(a.warp_enabled,0),p.content_offset_ns FROM clips c "
        "LEFT JOIN audio_clips a ON a.clip_id=c.id LEFT JOIN clip_playback_details p ON p.clip_id=c.id WHERE c.id=?");
    clip.bind(1,id);
    if(!clip.executeStep())throw std::runtime_error("fade target is missing");
    const edit::TimeMap time(context.db);
    const bool musical=clip.getColumn(0).getInt()==0;
    const auto beginNs=musical?time.nanos(clip.getColumn(1).getInt64()):clip.getColumn(3).getInt64();
    const auto origin=musical?clip.getColumn(1).getInt64():time.ticks(beginNs);
    const auto endNs=musical?time.nanos(edit::addTime(origin,clip.getColumn(2).getInt64())):
        edit::addTime(beginNs,clip.getColumn(4).getInt64());
    const auto endTick=musical?edit::addTime(origin,clip.getColumn(2).getInt64()):time.ticks(endNs);
    const auto span=endTick-origin;
    const auto offset=clip.getColumn(5).getInt64();
    const bool warp=clip.getColumn(6).getInt()!=0;
    const auto sourceTime=[&](std::int64_t fromLeft) {
        if(warp)return edit::addTime(offset,fromLeft);
        // Linear placement edges need their stored nanoseconds, including
        // the sub-tick remainder lost by the display's musical projection.
        const auto at=fromLeft==0?beginNs:fromLeft==span?endNs:
            std::clamp(time.nanos(edit::addTime(origin,fromLeft)),beginNs,endNs);
        const auto sourceOffset=clip.getColumn(7).isNull()?time.duration(origin,offset):clip.getColumn(7).getInt64();
        return edit::addTime(sourceOffset,at-beginNs);
    };
    const auto first=sourceTime(side==0?zero:span-peak);
    const auto last=sourceTime(side==0?peak:span-zero);
    writeFadeDomain(context.db,id,side,warp,first,last);
}
bool fadeInverse(OpContext& context,const Payload& payload,Payload& inverse,std::string& error) {
    try {
        const auto clip=target(context,payload,false);const auto& edits=selected(payload);
        const bool restoring=payload.contains("_restore");
        Payload before={{"sides",Payload::object()}};bool any=false;
        std::optional<clip_fade_shapes::Sides> priorShapes;
        for(std::size_t side=0;side<sides.size();++side)if(edits.contains(sides[side])) {
            any=true;
            auto& prior=before["sides"][sides[side]];
            prior={{"ticks",clip.ticks[side]},{"curve",clip.curves[side]}};
            const auto& edit=edits.at(sides[side]);
            const bool explicitShape=edit.contains("shape");
            if(explicitShape || (!restoring && removesFade(edit))) {
                if(!priorShapes)priorShapes=clip_fade_shapes::read(context.db,clip.id);
                const auto& priorShape=(*priorShapes)[side];
                if(explicitShape || !priorShape.empty())prior["shape"]=clip_fade_shapes::payload(priorShape);
            }
        }
        if(!any)throw std::runtime_error("fade edit needs an in or out side");
        if(!restoring || payload.at("_restore").contains("shape")) {
            const auto row=detail::captureRow(context.db,"clip_playback_details","clip_id",clip.id);
            before["shape"]=row?*row:Payload{};
            if(!payload.contains("_restore") || payload.at("_restore").contains("warpShape")) {
                const auto warp=detail::captureRow(context.db,"clip_warp_fade_domains","clip_id",clip.id);
                before["warpShape"]=warp?*warp:Payload{};
            }
        }
        inverse={{"id",clip.id},{"_restore",before}};return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
bool fadeApply(OpContext& context,const Payload& payload,std::string& error) {
    try {
        const bool restoring=payload.contains("_restore");const auto clip=target(context,payload,!restoring);
        const auto& edits=selected(payload);bool any=false;
        std::optional<clip_fade_shapes::Sides> updatedShapes;
        bool shapeChanged=false;
        for(std::size_t side=0;side<sides.size();++side)if(edits.contains(sides[side])) {
            const auto& edit=edits.at(sides[side]);
            const auto source=edit.find("source");
            const auto authoredShape=edit.find("shape");
            const bool hasShape=authoredShape!=edit.end();
            if(!edit.is_object() || (!edit.contains("ticks") && !edit.contains("startTicks") && !edit.contains("curve") &&
                !edit.contains("tension") && source==edit.end() && !hasShape))
                throw std::runtime_error("fade side needs length, curvature, shape points or a source interval");
            for(auto it=edit.begin();it!=edit.end();++it)
                if(it.key()!="ticks" && it.key()!="startTicks" && it.key()!="curve" && it.key()!="tension" &&
                   it.key()!="source" && it.key()!="shape")throw std::runtime_error("unknown fade field");
            const auto ticks=edit.contains("ticks")?detail::signedInteger(edit.at("ticks")):clip.ticks[side];
            const auto start=edit.contains("startTicks")?detail::signedInteger(edit.at("startTicks")):0;
            const auto curve=edit.contains("curve")?detail::signedInteger(edit.at("curve")):clip.curves[side];
            if(!restoring && (ticks<0 || ticks>clip.span || curve<0 || curve>5))throw std::runtime_error("fade length or curve is outside range");
            if(start<0 || (start>0 && start>=ticks))throw std::runtime_error("fade start must be before the fade peak");
            if(hasShape || (!restoring && removesFade(edit))) {
                if(!updatedShapes)updatedShapes=clip_fade_shapes::read(context.db,clip.id);
                auto& current=(*updatedShapes)[side];
                auto next=hasShape?clip_fade_shapes::parse(*authoredShape):engine::FadeShape{};
                shapeChanged=shapeChanged || current!=next;
                current=std::move(next);
            }
            if(edit.contains("tension") && !edit.at("tension").is_null()) {
                const auto& value=edit.at("tension");
                if(!value.is_number() || !std::isfinite(value.get<double>()) || std::abs(value.get<double>())>1)
                    throw std::runtime_error("fade tension must be finite in -1..1 or null");
            }
            // All changes belong to the journal's existing transaction. A bad
            // second side rolls back the first, including an inserted shape row.
            SQLite::Statement update(context.db,std::string("UPDATE clips SET ")+tickColumns[side]+"=?,"+curveColumns[side]+"=? WHERE id=?");
            update.bind(1,ticks);update.bind(2,curve);update.bind(3,clip.id);update.exec();
            const bool changesDomain=edit.contains("ticks") || edit.contains("startTicks") || source!=edit.end();
            if(!restoring && changesDomain) {
                const std::string prefix=side==0?"in":"out";
                SQLite::Statement reset(context.db,"UPDATE clip_playback_details SET "+prefix+"_begin_ns=NULL,"+prefix+"_end_ns=NULL WHERE clip_id=?");
                reset.bind(1,clip.id);reset.exec();
                SQLite::Statement resetWarp(context.db,"UPDATE clip_warp_fade_domains SET "+prefix+"_begin_ticks=NULL,"+prefix+"_end_ticks=NULL WHERE clip_id=?");
                resetWarp.bind(1,clip.id);resetWarp.exec();
                if(source!=edit.end()) {
                    if(!source->is_object() || source->size()!=3 || edit.contains("startTicks") ||
                        detail::signedInteger(source->at("base"))!=(clip.warp?0:1))
                        throw std::runtime_error("fade source clock does not match its audio clip");
                    writeFadeDomain(context.db,clip.id,side,clip.warp,detail::signedInteger(source->at("begin")),
                                    detail::signedInteger(source->at("end")));
                } else if(start>0)pinFadeDomain(context,clip.id,side,ticks,start);
            }
            if(!restoring && edit.contains("tension")) {
                SQLite::Statement insert(context.db,"INSERT OR IGNORE INTO clip_playback_details(clip_id) VALUES(?)");insert.bind(1,clip.id);insert.exec();
                SQLite::Statement shape(context.db,std::string("UPDATE clip_playback_details SET ")+tensionColumns[side]+"=? WHERE clip_id=?");
                if(edit.at("tension").is_null())shape.bind(1);else shape.bind(1,edit.at("tension").get<double>());
                shape.bind(2,clip.id);shape.exec();
            }
            any=true;
        }
        if(!any)throw std::runtime_error("fade edit needs an in or out side");
        if(shapeChanged)clip_fade_shapes::write(context.db,clip.id,*updatedShapes);
        if(restoring && payload.at("_restore").contains("shape")) {
            const auto& shape=payload.at("_restore").at("shape");
            if(shape.is_null()) {
                SQLite::Statement erase(context.db,"DELETE FROM clip_playback_details WHERE clip_id=?");erase.bind(1,clip.id);erase.exec();
            } else {
                if(detail::signedInteger(shape.at("clip_id"))!=clip.id)throw std::runtime_error("captured fade belongs to another clip");
                const bool exists=detail::captureRow(context.db,"clip_playback_details","clip_id",clip.id).has_value();
                detail::restoreRow(context.db,"clip_playback_details",shape,exists?"clip_id":"");
            }
        }
        if(restoring && payload.at("_restore").contains("warpShape")) {
            const auto& shape=payload.at("_restore").at("warpShape");
            if(shape.is_null()) {
                SQLite::Statement erase(context.db,"DELETE FROM clip_warp_fade_domains WHERE clip_id=?");erase.bind(1,clip.id);erase.exec();
            } else {
                if(detail::signedInteger(shape.at("clip_id"))!=clip.id)throw std::runtime_error("captured Warp fade belongs to another clip");
                const bool exists=detail::captureRow(context.db,"clip_warp_fade_domains","clip_id",clip.id).has_value();
                detail::restoreRow(context.db,"clip_warp_fade_domains",shape,exists?"clip_id":"");
            }
        }
        return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
constexpr char pitchExtractions[]="clip_pitch_extractions";
const std::set<std::string> clipTables={"clips","event_streams","note_expression","note_variations","audio_clips","clip_modulation","clip_grooves","object_info","automation_data","automation_segment_ranges","clip_properties","midi_clip_programs","clip_playback_details","clip_warp_fade_domains","clip_ram","clip_warp_settings","clip_beat_origins","clip_pitch_edits",pitchExtractions,clip_volume::kTable,clip_fade_shapes::kTable,"extensions"};
void validDuplicate(const Payload& payload) {
    const auto id=detail::signedInteger(payload.at("id"));std::size_t roots=0;
    bool midi=false,audio=false,extraction=false,program=false,variation=false,fadeOrVolume=false;
    for(const auto& change:payload.at("changes")) {
        const auto table=change.at("table").get<std::string>();
        if(!clipTables.contains(table) || !change.at("before").is_null() || !change.at("after").is_object())
            throw std::runtime_error("duplicate can only create captured clip rows");
        const auto& row=change.at("after");
        if(table=="clips") {
            if(detail::signedInteger(row.at("id"))!=id)throw std::runtime_error("duplicate clip id differs");
            ++roots;midi=row.at("kind")=="midi";audio=row.at("kind")=="audio";
        } else {
            if(detail::signedInteger(row.at(table=="extensions"?"scope_id":"clip_id"))!=id)
                throw std::runtime_error("duplicate child belongs to another clip");
            extraction|=table==pitchExtractions;
            program|=table=="midi_clip_programs";
            variation|=table=="note_variations";
            fadeOrVolume|=table==clip_volume::kTable || table==clip_fade_shapes::kTable;
        }
    }
    if(roots!=1)throw std::runtime_error("duplicate needs one new clip");
    if(program && !midi)throw std::runtime_error("program changes require a MIDI clip");
    if(variation && !midi)throw std::runtime_error("note variations require a MIDI clip");
    if(extraction && !midi)throw std::runtime_error("pitch extraction ownership requires a MIDI clip");
    if(fadeOrVolume && !audio)throw std::runtime_error("fade and volume shapes require an audio clip");
}
bool duplicateApply(OpContext& context,const Payload& payload,std::string& error) {
    try{validDuplicate(payload);return edit::applyRows(context,payload,error);}
    catch(const std::exception& exception){error=exception.what();return false;}
}
bool duplicateInverse(OpContext&,const Payload& payload,Payload& inverse,std::string& error) {
    try{validDuplicate(payload);inverse={{"id",payload.at("id")}};return true;}
    catch(const std::exception& exception){error=exception.what();return false;}
}
void validSplit(const Payload& payload,bool joining) {
    const auto id=detail::signedInteger(payload.at("id"));
    const Payload* sourceBefore=nullptr;const Payload* sourceAfter=nullptr;
    std::array<const Payload*,2> pieces{};
    std::array<std::int64_t,2> createdIds{};
    std::size_t created=0;
    auto createdOwner=[&](std::int64_t owner) {
        for(std::size_t i=0;i<created;++i) {
            if(createdIds[i]==owner)return true;
        }
        return false;
    };
    for(const auto& change:payload.at("changes"))if(change.at("table")=="clips") {
        const auto key=detail::signedInteger(change.at("id"));
        if(key==id) {
            if(sourceBefore || !change.at("before").is_object() || !change.at("after").is_object())throw std::runtime_error("split needs its original clip");
            sourceBefore=&change.at("before");sourceAfter=&change.at("after");
        } else {
            if(created==pieces.size() || createdOwner(key))
                throw std::runtime_error("split needs one or two distinct new clip identities");
            const auto& absent=change.at(joining?"after":"before");
            const auto& present=change.at(joining?"before":"after");
            if(!absent.is_null() || !present.is_object())throw std::runtime_error("split/join direction differs");
            pieces[created]=&present;createdIds[created]=key;++created;
        }
    }
    if(!sourceBefore || !sourceAfter || created==0)throw std::runtime_error("split needs its source and new pieces");
    for(std::size_t i=0;i<created;++i) {
        if(pieces[i]->at("kind")!=sourceBefore->at("kind") || pieces[i]->at("track_id")!=sourceBefore->at("track_id") ||
           pieces[i]->at("time_base")!=sourceBefore->at("time_base"))
            throw std::runtime_error("split must keep the track, kind and time base");
    }
    const std::set<std::string> changedCore={"length_ticks","length_ns","fade_in_ticks","fade_out_ticks"};
    for(auto it=sourceBefore->begin();it!=sourceBefore->end();++it)
        if(!changedCore.contains(it.key()) && sourceAfter->at(it.key())!=it.value())
            throw std::runtime_error("split cannot change unrelated clip fields");
    // A pinned offset can leave the clock row unchanged when a tick fade
    // is removed. A retained ramp instead has only a source clock.
    const auto clearsOut=[&] {
        const auto& whole=joining?*sourceAfter:*sourceBefore;
        const auto& left=joining?*sourceBefore:*sourceAfter;
        if(detail::signedInteger(left.at("fade_out_ticks"))!=0)return false;
        bool hadFade=detail::signedInteger(whole.at("fade_out_ticks"))>0;
        for(const auto& item:payload.at("changes")) {
            const bool warp=item.at("table")=="clip_warp_fade_domains";
            if(!warp && item.at("table")!="clip_playback_details")continue;
            if(detail::signedInteger(item.at("id"))!=id)continue;
            const auto& original=item.at(joining?"after":"before");
            const auto& shortened=item.at(joining?"before":"after");
            const char* begin=warp?"out_begin_ticks":"out_begin_ns";
            if(original.is_object() && !original.at(begin).is_null())hadFade=true;
            if(!shortened.is_object() || !shortened.at(begin).is_null() ||
               !shortened.at(warp?"out_end_ticks":"out_end_ns").is_null())return false;
        }
        return hadFade;
    };
    const std::set<std::string> clocks={"content_offset_ns","loop_begin_ns","loop_end_ns","source_end_ns","in_begin_ns","in_end_ns","out_begin_ns","out_end_ns","in_begin_ticks","in_end_ticks","out_begin_ticks","out_end_ticks"};
    for(const auto& change:payload.at("changes")) {
        const auto table=change.at("table").get<std::string>();
        if(!clipTables.contains(table))throw std::runtime_error("split cannot change unrelated tables");
        if(table=="note_variations" && sourceBefore->at("kind")!="midi")
            throw std::runtime_error("note variations require a MIDI clip");
        if(table=="midi_clip_programs" && sourceBefore->at("kind")!="midi")
            throw std::runtime_error("program changes require a MIDI clip");
        if(table==pitchExtractions && sourceBefore->at("kind")!="midi")
            throw std::runtime_error("pitch extraction ownership requires a MIDI clip");
        if(table==clip_fade_shapes::kTable && sourceBefore->at("kind")!="audio")
            throw std::runtime_error("fade shape ownership requires an audio clip");
        if(table=="clips")continue;
        for(const auto* row:{&change.at("before"),&change.at("after")})if(!row->is_null()) {
            const auto owner=detail::signedInteger(row->at(table=="extensions"?"scope_id":"clip_id"));
            if(owner!=id && !createdOwner(owner))throw std::runtime_error("split child belongs to another clip");
            if(owner==id && table!="clip_playback_details" && table!="clip_warp_fade_domains" && table!=clip_volume::kTable && table!=clip_fade_shapes::kTable)
                throw std::runtime_error("split cannot rewrite the original material");
        }
        const auto& before=change.at("before");const auto& after=change.at("after");
        if(table==clip_fade_shapes::kTable && detail::signedInteger(change.at("id"))==id) {
            auto expected=joining?after:before;
            if(!clearsOut() || !expected.is_object() || expected.at("out_shape").is_null())
                throw std::runtime_error("split cannot rewrite the original fade shape");
            expected["out_shape"]=nullptr;
            if(expected.at("in_shape").is_null())expected=nullptr;
            if((joining?before:after)!=expected)
                throw std::runtime_error("split must preserve the original fade-in");
            continue;
        }
        if(table==clip_volume::kTable) {
            if(sourceBefore->at("kind")!="audio")
                throw std::runtime_error("volume envelope ownership requires an audio clip");
            if(detail::signedInteger(change.at("id"))==id &&
               (!before.is_object() || !after.is_object() ||
                !clip_volume::isSubdivision(joining?after:before,joining?before:after)))
                throw std::runtime_error("split must preserve the original clip volume curve");
            continue;
        }
        if(before.is_object() && after.is_object() && detail::signedInteger(before.at(table=="extensions"?"scope_id":"clip_id"))==id)
            for(auto it=before.begin();it!=before.end();++it)
                if(!clocks.contains(it.key()) && after.at(it.key())!=it.value() &&
                   !(table=="clip_playback_details" && it.key()=="out_tension" && clearsOut() &&
                     (joining?before:after).at(it.key()).is_null()))
                    throw std::runtime_error("split cannot rewrite unrelated playback details");
    }
}
template<bool Joining>
bool splitApply(OpContext& context,const Payload& payload,std::string& error) {
    try{validSplit(payload,Joining);return edit::applyRows(context,payload,error);}
    catch(const std::exception& exception){error=exception.what();return false;}
}
template<bool Joining>
bool splitInverse(OpContext& context,const Payload& payload,Payload& inverse,std::string& error) {
    try{validSplit(payload,Joining);return edit::inverseRows(context,payload,inverse,error);}
    catch(const std::exception& exception){error=exception.what();return false;}
}
// History moves the brace only when it still has the captured position. This
// lets old sessions keep any brace placed later by a legacy transport command.
// Replay also keeps the live legacy switch instead of writing an old flag.
std::optional<Payload> replayedLoop(const Payload& stored,const Payload& expected,const Payload& after,
                                   const Payload& region) {
    try {
        if(!stored.is_string() || !expected.is_string())return std::nullopt;
        const auto now=json_reader::parse(stored.get_ref<const std::string&>());
        const auto left=json_reader::parse(expected.get_ref<const std::string&>());
        if(!now.is_object() || !left.is_object() || !now.at("on").is_boolean() ||
           detail::signedInteger(now.at("start"))!=detail::signedInteger(left.at("start")) ||
           detail::signedInteger(now.at("end"))!=detail::signedInteger(left.at("end")))
            return std::nullopt;
        if (after.is_null() || region.at("on") == now.at("on")) return after;
        auto value=region;value["on"]=now.at("on");
        return Payload(value.dump());
    } catch(const std::exception&) {return std::nullopt;}
}
bool arrangerApply(OpContext& context,const Payload& payload,std::string& error) {
    try {
        std::optional<Payload> loop;
        if(payload.contains("loop")) {
            const auto& change=payload.at("loop");
            SQLite::Statement read(context.db,"SELECT value FROM session_state WHERE key='transport.loop'");
            const Payload before=read.executeStep()?Payload(read.getColumn(0).getString()):Payload{};
            const auto& expected=change.at("before");
            const auto& after=change.at("after");
            Payload region;
            if (after.is_string()) {
                region = json_reader::parse(after.get_ref<const std::string&>());
                const auto start=detail::signedInteger(region.at("start")),end=detail::signedInteger(region.at("end"));
                if(!region.at("on").is_boolean() || start<0 || end<=start)
                    throw std::runtime_error("captured loop is invalid");
            } else if (!after.is_null() || !expected.is_string() || !context.replay || !context.replay->asInverse) {
                throw std::runtime_error("captured loop must retain its stored value");
            }
            if (context.replay) {
                loop = replayedLoop(before, expected, after, region);
            } else {
                if (before != expected) throw std::runtime_error("loop changed after edit preparation");
                const bool storedSwitch = before.is_string() &&
                    json_reader::parse(before.get_ref<const std::string&>()).at("on").get<bool>();
                if (region.at("on").get<bool>() != storedSwitch)
                    throw std::runtime_error("A time edit cannot change the Loop switch. Use transport.setLoopEnabled.");
            }
            if (!loop && before == expected) loop = after;
        }
        if(!payload.at("changes").empty() && !edit::applyRows(context,payload,error))return false;
        if(payload.at("changes").empty() && !payload.contains("loop"))throw std::runtime_error("arrangement edit is empty");
        if(loop) {
            if (loop->is_null()) {
                context.db.exec("DELETE FROM session_state WHERE key='transport.loop'");
            } else {
                SQLite::Statement write(context.db, "INSERT INTO session_state(key,value) VALUES('transport.loop',?) "
                                                   "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
                write.bind(1, loop->get_ref<const std::string&>());
                write.exec();
            }
        }
        return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
bool arrangerInverse(OpContext& context,const Payload& payload,Payload& inverse,std::string& error) {
    if(payload.at("changes").empty())inverse=payload;
    else if(!edit::inverseRows(context,payload,inverse,error))return false;
    if(inverse.contains("loop"))std::swap(inverse["loop"]["before"],inverse["loop"]["after"]);
    return true;
}
void validSourceReplacement(const Payload& payload) {
    const auto& changes=payload.at("changes");
    const auto id=detail::signedInteger(payload.at("id"));
    if(changes.size()!=1 || changes[0].at("table")!="audio_clips" || detail::signedInteger(changes[0].at("id"))!=id)
        throw std::runtime_error("sample replacement edits exactly one audio source");
    const auto& before=changes[0].at("before");
    const auto& after=changes[0].at("after");
    if(!before.is_object() || !after.is_object() || detail::signedInteger(before.at("clip_id"))!=id ||
       detail::signedInteger(after.at("clip_id"))!=id)
        throw std::runtime_error("sample replacement requires an existing audio clip");
    for(auto field=before.begin();field!=before.end();++field) {
        const auto& name=field.key();
        if(name!="media_id" && name!="src_start_frames" && name!="src_len_frames" && name!="warp_markers" && after.at(name)!=field.value())
            throw std::runtime_error("sample replacement cannot change other clip settings");
    }
}
bool sourceReplacementApply(OpContext& context,const Payload& payload,std::string& error) {
    try {
        validSourceReplacement(payload);
        if(!context.replay) {
            const auto& source=payload.at("changes")[0].at("after");
            const auto start=detail::signedInteger(source.at("src_start_frames"));
            const auto count=detail::signedInteger(source.at("src_len_frames"));
            SQLite::Statement media(context.db,"SELECT frames,embedded,missing FROM media_files WHERE id=?");
            media.bind(1,detail::signedInteger(source.at("media_id")));
            if(!media.executeStep() || media.getColumn(1).getInt()!=0 || media.getColumn(2).getInt()!=0 || start<0 || count<=0)
                throw std::runtime_error("sample replacement needs a playable source window");
            if(!media.getColumn(0).isNull()) {
                const auto frames=media.getColumn(0).getInt64();
                if(start>frames || count>frames-start)throw std::runtime_error("replacement source window exceeds the sample");
            }
        }
        return edit::applyRows(context,payload,error);
    }
    catch(const std::exception& exception){error=exception.what();return false;}
}
bool sourceReplacementInverse(OpContext& context,const Payload& payload,Payload& inverse,std::string& error) {
    try{validSourceReplacement(payload);return edit::inverseRows(context,payload,inverse,error);}
    catch(const std::exception& exception){error=exception.what();return false;}
}
constexpr char warpTable[]="clip_warp_settings";
constexpr std::array warpKeys{"preserve","loop_mode","transient_envelope","tones_grain","texture_grain",
                              "fluctuation","formants","envelope","seed"};
bool warpSettingsInverse(OpContext& context,const Payload& payload,Payload& inverse,std::string& error) {
    try {
        const auto id=detail::signedInteger(payload.at("id"));
        auto row=detail::captureRow(context.db,warpTable,"clip_id",id);
        auto values=Payload::object();
        if (row) for (const auto* key:warpKeys) values[key]=row->at(key);
        inverse={{"id",id},{"settings",std::move(values)}};
        return true;
    } catch (const std::exception& e) { error=e.what(); return false; }
}
bool warpSettingsApply(OpContext& context,const Payload& payload,std::string& error) {
    try {
        const auto id=detail::signedInteger(payload.at("id"));
        const auto& patch=payload.at("settings");
        SQLite::Statement owner(context.db,"SELECT 1 FROM audio_clips WHERE clip_id=?");
        owner.bind(1,id);
        if (!owner.executeStep()) throw std::runtime_error("Warp settings require an audio clip");
        if (patch.empty()) {
            detail::eraseRowKey(context.db,warpTable,{{"clip_id",id}});
            return true;
        }
        auto row=detail::captureRow(context.db,warpTable,"clip_id",id);
        const bool exists=row.has_value();
        if (!row) row=edit::defaultRow(context.db,warpTable,{{"clip_id",id}});
        for (const auto& [key,value]:patch.items()) {
            if (std::find(warpKeys.begin(),warpKeys.end(),key)==warpKeys.end() ||
                !(value.is_null() || (value.is_number() && std::isfinite(value.get<double>()))))
                throw std::runtime_error("invalid Warp setting");
            (*row)[key]=value;
        }
        detail::restoreRow(context.db,warpTable,*row,exists?"clip_id":"");
        return true;
    } catch (const std::exception& e) { error=e.what(); return false; }
}
constexpr std::array<Field,2> warpFields={{{"id",FieldType::Int},{"settings",FieldType::Object}}};
bool ramInverse(OpContext& context,const Payload& payload,Payload& inverse,std::string& error) {
    try {
        if (!context.db.tableExists("clip_ram")) throw std::runtime_error("clip RAM mode is unavailable in this format");
        const auto id=detail::signedInteger(payload.at("id"));
        inverse={{"id",id},{"ram",detail::captureRow(context.db,"clip_ram","clip_id",id).has_value()}};
        return true;
    } catch (const std::exception& e) { error=e.what(); return false; }
}
bool ramApply(OpContext& context,const Payload& payload,std::string& error) {
    try {
        const auto id=detail::signedInteger(payload.at("id"));
        SQLite::Statement owner(context.db,"SELECT 1 FROM audio_clips WHERE clip_id=?");
        owner.bind(1,id);
        if (!owner.executeStep()) throw std::runtime_error("RAM mode requires an audio clip");
        if (context.db.tableExists("clip_slots")) {
            SQLite::Statement slot(context.db,"SELECT 1 FROM clip_slots WHERE clip_id=?");
            slot.bind(1,id);
            if (slot.executeStep()) throw std::runtime_error("use the Session clip's launch settings for RAM mode");
        }
        const Payload key{{"clip_id",id}};
        if (!payload.at("ram").get<bool>()) detail::eraseRowKey(context.db,"clip_ram",key);
        else if (!detail::captureRow(context.db,"clip_ram","clip_id",id))
            detail::restoreRow(context.db,"clip_ram",key);
        return true;
    } catch (const std::exception& e) { error=e.what(); return false; }
}
constexpr std::array<Field,2> ramFields={{{"id",FieldType::Int},{"ram",FieldType::Bool}}};
constexpr std::array<Field,4> fields={{{"id",FieldType::Int},{"in",FieldType::Object,false},{"out",FieldType::Object,false},{"_restore",FieldType::Object,false}}};
constexpr std::array<Field,2> changeFields={{{"id",FieldType::Int},{"changes",FieldType::Array}}};
constexpr std::array<Field,3> arrangerFields={{{"id",FieldType::Int},{"changes",FieldType::Array},{"loop",FieldType::Object,false}}};
const std::array<OpDescriptor,12> descriptors={{
    clip_mod::operation(),
    groove::setPattern(), groove::assign(), groove::setAmount(),
    {"audioClip.setRam","Set clip RAM mode",Scope::Edit,EngineImpact::GraphRebuild,ramFields,false,false,ramApply,ramInverse,""},
    {"audioClip.setWarpSettings","Set clip Warp controls",Scope::Edit,EngineImpact::GraphRebuild,warpFields,false,false,warpSettingsApply,warpSettingsInverse,""},
    {"arranger.splice","Apply a captured arrangement edit",Scope::Edit,EngineImpact::GraphRebuild,arrangerFields,false,false,arrangerApply,arrangerInverse,""},
    {"clip.split","Split a clip with captured source clocks",Scope::Edit,EngineImpact::GraphRebuild,changeFields,false,false,splitApply<false>,splitInverse<false>,"clip.join"},
    {"clip.join","Restore the pieces of a captured split",Scope::Edit,EngineImpact::GraphRebuild,changeFields,false,false,splitApply<true>,splitInverse<true>,"clip.split"},
    {"clip.duplicate","Paste a captured independent clip",Scope::Edit,EngineImpact::GraphRebuild,changeFields,false,false,duplicateApply,duplicateInverse,"clip.delete"},
    {"audioClip.setSource","Replace one audio clip's sample",Scope::Edit,EngineImpact::GraphRebuild,changeFields,false,false,sourceReplacementApply,sourceReplacementInverse,""},
    {"clip.setFades","Set audio clip fade handles and continuous curvature",Scope::Edit,EngineImpact::Snapshot,fields,false,false,fadeApply,fadeInverse,""}
}};
}
std::span<const OpDescriptor> clipEditOps(){return descriptors;}
} // namespace adi
