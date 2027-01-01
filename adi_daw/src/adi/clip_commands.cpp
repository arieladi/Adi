// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/clip_commands.hpp"
#include "adi/json_reader.hpp"
#include "adi/audio/progressive_decode.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/clip_image.hpp"
#include "adi/edit_capture_schema.hpp"
#include "adi/clip_volume.hpp"
#include "adi/clip_modulation.hpp"
#include "adi/automation_time_edit.hpp"
#include "adi/automation_clipboard.hpp"
#include "adi/edit_time.hpp"
#include "adi/edit_plan.hpp"
#include "adi/engine/curves.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/material_commands.hpp"
#include "adi/import_copy.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/note_stream_detail.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/transport_settings.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <set>

namespace adi::clip_edit {
namespace {
struct Read {
    std::optional<SQLite::Transaction> transaction;
    explicit Read(SQLite::Database& db) {
        if(sqlite3_get_autocommit(db.getHandle())!=0)transaction.emplace(db,SQLite::TransactionBehavior::DEFERRED);
    }
};
std::string filename(Store& store) {
    SQLite::Statement st(store.db(),"PRAGMA database_list");
    while(st.executeStep())if(st.getColumn(1).getString()=="main")return st.getColumn(2).getString();
    throw std::runtime_error("edit needs a project connection");
}
Payload mediaKey(SQLite::Database& db,std::int64_t id) {
    SQLite::Statement row(db,"SELECT hash_blake3,orig_name,rel_path,abs_path_hint,sample_rate,channels,frames,format FROM media_files WHERE id=?");
    row.bind(1,id);
    if(!row.executeStep())throw std::runtime_error("copied clip media reference is missing");
    Payload key={{"id",id},{"hash",nullptr}};
    const auto hash=row.getColumn(0).isNull()?std::string{}:row.getColumn(0).getString();
    if(!row.getColumn(0).isNull())key["hash"]=hash;
    if(hash.empty()) {
        // Legacy un-hashed rows have no content identity yet. Preserve their
        // locator/dimensions without copying potentially huge peaks BLOBs.
        constexpr std::array<const char*,7> names={"name","relative","absolute","rate","channels","frames","format"};
        auto& legacy=key["legacy"];legacy=Payload::object();
        for(int column=1;column<=7;++column) {
            auto& cell=legacy[names[static_cast<std::size_t>(column-1)]];
            if(row.getColumn(column).isNull())cell=nullptr;
            else if(column>=4 && column<=6)cell=row.getColumn(column).getInt64();
            else cell=row.getColumn(column).getString();
        }
    }
    return key;
}
void captureMediaKeys(Store& store,Payload& image) {
    auto& keys=image["mediaKeys"];keys=Payload::array();
    for(const auto& source:image.at("children").at("audio_clips"))
        keys.push_back(mediaKey(store.db(),detail::signedInteger(source.at("media_id"))));
}
void verifyMediaKeys(Store& store,const Payload& image) {
    const auto& sources=image.at("children").at("audio_clips");
    if(sources.empty())return;
    if(!image.contains("mediaKeys") || !image.at("mediaKeys").is_array() || image.at("mediaKeys").size()!=sources.size())
        throw std::runtime_error("copied media identity is not captured");
    for(const auto& source:sources) {
        const auto id=detail::signedInteger(source.at("media_id"));
        const auto& keys=image.at("mediaKeys");
        const auto found=std::find_if(keys.begin(),keys.end(),[&](const Payload& key){return detail::signedInteger(key.at("id"))==id;});
        if(found==keys.end() || *found!=mediaKey(store.db(),id))
            throw std::runtime_error("media identity changed after clip copy");
    }
}
void validRate(double rate) {
    if(!std::isfinite(rate) || rate<=0 || rate>768000)throw std::runtime_error("invalid reference render rate");
}
std::int64_t sample(double seconds,double rate) {
    const double value=seconds*rate;
    if(!std::isfinite(value) || value<0 || value>0x1p50)throw std::runtime_error("source time is outside supported sample range");
    return static_cast<std::int64_t>(std::llround(value));
}
std::int64_t sampleNanos(std::int64_t value,double rate) {
    if(value<0)throw std::runtime_error("negative source sample position");
    const auto nanos=edit::nanosFromSeconds(static_cast<double>(value)/rate);
    if(sample(static_cast<double>(nanos)*1e-9,rate)!=value)throw std::runtime_error("source clock cannot preserve this sample boundary");
    return nanos;
}
double startSeconds(const Payload& row,const edit::TimeMap& time) {
    return row.at("time_base")==0?time.seconds(detail::signedInteger(row.at("pos_ticks"))):
        static_cast<double>(detail::signedInteger(row.at("pos_ns")))*1e-9;
}
double endSeconds(const Payload& row,const edit::TimeMap& time) {
    if(row.at("time_base")==0)
        return time.seconds(edit::addTime(detail::signedInteger(row.at("pos_ticks")),detail::signedInteger(row.at("length_ticks"))));
    return static_cast<double>(edit::addTime(detail::signedInteger(row.at("pos_ns")),
        detail::signedInteger(row.at("length_ns"))))*1e-9;
}
std::int64_t originTicks(const Payload& row,const edit::TimeMap& time) {
    return row.at("time_base")==0?detail::signedInteger(row.at("pos_ticks")):time.ticks(detail::signedInteger(row.at("pos_ns")));
}
Payload* playback(Payload& image) {
    auto& records=image["children"]["clip_playback_details"];
    return records.empty()?nullptr:&records[0];
}
Payload& ensurePlayback(Store& store,Payload& image) {
    if(auto* existing=playback(image))return *existing;
    auto row=edit::defaultRow(store.db(),"clip_playback_details",{{"clip_id",image.at("id")}});
    image["children"]["clip_playback_details"].push_back(std::move(row));
    return image["children"]["clip_playback_details"][0];
}
void retainDetails(edit::RowEdits& plan,const Payload& image) {
    const auto id=detail::signedInteger(image.at("id"));
    for(const char* table:{"clip_playback_details","clip_warp_fade_domains","clip_properties",clip_volume::kTable})
        if(image.at("children").contains(table))
            for(const auto& row:image.at("children").at(table))plan.set(table,id,row);
    if(image.at("children").contains("clip_modulation"))
        for(const auto& row:image.at("children").at("clip_modulation"))
            plan.set("clip_modulation",detail::signedInteger(row.at("id")),row);
}
void advanceUnlinkedModulation(Payload& image,std::int64_t elapsed) {
    if(elapsed==0)return;
    auto& children=image.at("children");
    const auto found=children.find("clip_modulation");
    if(found==children.end() || !found->is_array() || found->empty())return;
    for(auto& row:*found) {
        if(detail::signedInteger(row.at("linked"))!=0)continue;
        const bool looping=detail::signedInteger(row.at("loop_enabled"))!=0;
        auto start=detail::signedInteger(row.at("start_ticks"));
        auto end=detail::signedInteger(row.at("end_ticks"));
        const auto loopStart=detail::signedInteger(row.at("loop_start_ticks"));
        const auto loopLength=detail::signedInteger(row.at("loop_len_ticks"));
        if(start<0 || end<=start || loopStart<0 || loopLength<=0)
            throw std::runtime_error("invalid clip envelope region");
        if(elapsed>0) {
            const auto next=edit::addTime(start,elapsed);
            if(looping) {
                const auto stop=edit::addTime(loopStart,loopLength);
                start=next<stop?next:loopStart+(next-loopStart)%loopLength;
                end=std::max(end,edit::addTime(start,1));
            } else if(next<end) {
                start=next;
            } else {
                if(!row.at("data").is_binary())throw std::runtime_error("unsupported clip modulation stream");
                const auto& raw=row.at("data").get_binary();
                StreamReader<AutomationPoint> reader(
                    {reinterpret_cast<const std::byte*>(raw.data()),raw.size()},FourCC::Automation);
                auto points=reader.all(1000000);
                if(!points || points->empty() || reader.version()!=1 ||
                   reader.header().flags!=StreamFlags::SortedByTime || reader.hasUnknownTail() ||
                   raw.size()!=sizeof(StreamHeader)+points->size()*sizeof(AutomationPoint))
                    throw std::runtime_error("unsupported clip modulation stream");
                clip_mod::Envelope lane;
                lane.points=std::move(*points);
                const auto held=lane.at(static_cast<double>(end));
                start=end-1;
                lane.points={{start,held,0,0,0,0,lane.points.back().point_id}};
                const auto encoded=writeStream<AutomationPoint>(FourCC::Automation,lane.points);
                const auto* bytes=reinterpret_cast<const std::uint8_t*>(encoded.data());
                row["data"]=Payload::binary(std::vector<std::uint8_t>(bytes,bytes+encoded.size()));
            }
        } else {
            if(elapsed==std::numeric_limits<std::int64_t>::min())
                throw std::runtime_error("clip envelope shift is outside supported range");
            const auto back=-elapsed;
            if(looping && start>=loopStart) {
                const auto phase=(start-loopStart)%loopLength;
                const auto step=back%loopLength;
                start=edit::addTime(loopStart,phase>=step?phase-step:loopLength-(step-phase));
                end=std::max(end,edit::addTime(start,1));
            } else {
                start=start>back?start-back:0;
            }
        }
        row["start_ticks"]=start;
        row["end_ticks"]=end;
    }
}
void mirrorLinkedModulation(Payload& image,std::int64_t size) {
    if(size<=0)return;
    auto& children=image.at("children");
    const auto found=children.find("clip_modulation");
    if(found==children.end() || !found->is_array() || found->empty())return;
    for(auto& row:*found) {
        if(detail::signedInteger(row.at("linked"))==0)continue;
        if(!row.at("data").is_binary())throw std::runtime_error("unsupported clip modulation stream");
        const auto& raw=row.at("data").get_binary();
        StreamReader<AutomationPoint> reader(
            {reinterpret_cast<const std::byte*>(raw.data()),raw.size()},FourCC::Automation);
        auto points=reader.all(1000000);
        if(!points || points->empty() || reader.version()!=1 ||
           reader.header().flags!=StreamFlags::SortedByTime || reader.hasUnknownTail() ||
           raw.size()!=sizeof(StreamHeader)+points->size()*sizeof(AutomationPoint))
            throw std::runtime_error("unsupported clip modulation stream");
        if(points->size()<=1)continue;
        clip_mod::Envelope lane;
        lane.points=std::move(*points);
        std::vector<AutomationPoint> clipped;
        clipped.reserve(lane.points.size()+1);
        for(const auto& pt:lane.points) {
            if(pt.time<=size)clipped.push_back(pt);
            else break;
        }
        std::vector<AutomationPoint> reversed;
        std::uint64_t nextId=1;
        auto emit=[&](std::int64_t t,double v,std::uint8_t c) {
            if(!reversed.empty() && reversed.back().time==t && reversed.back().value==v) {
                reversed.back().curve=c;
            } else {
                reversed.push_back({t,v,0,c,0,0,nextId++});
            }
        };
        if(clipped.empty()) {
            emit(0,lane.points.front().value,0);
        } else {
            if(clipped.back().time<size && clipped.size()<lane.points.size())
                clipped.push_back({size,lane.at(static_cast<double>(size)),0,0,0,0,0});
            if(clipped.back().time<size)
                emit(0,clipped.back().value,0);
            for(std::size_t i=clipped.size()-1;i-->0;) {
                const auto& a=clipped[i];
                const auto& b=clipped[i+1];
                if(a.time==b.time)continue;
                const auto u0=size-b.time;
                const auto u1=size-a.time;
                if(a.curve==1) {
                    emit(u0,b.value,1);
                    emit(u1,a.value,0);
                } else {
                    emit(u0,a.value,0);
                }
            }
            if(clipped.front().time>0)
                emit(size-clipped.front().time,clipped.front().value,0);
            if(reversed.empty())
                emit(0,clipped.front().value,0);
        }
        const auto encoded=writeStream<AutomationPoint>(FourCC::Automation,reversed);
        const auto* bytes=reinterpret_cast<const std::uint8_t*>(encoded.data());
        row["data"]=Payload::binary(std::vector<std::uint8_t>(bytes,bytes+encoded.size()));
    }
}
void freezeWarpFades(Store& store,Payload& image,const edit::TimeMap& time) {
    const auto& row=image.at("row");
    const auto offset=detail::signedInteger(row.at("content_offset_ticks"));
    const auto origin=originTicks(row,time);
    const auto last=row.at("time_base")==0?edit::addTime(origin,detail::signedInteger(row.at("length_ticks"))):
        time.ticks(edit::addTime(detail::signedInteger(row.at("pos_ns")),detail::signedInteger(row.at("length_ns"))));
    if(offset<0 || last<origin)throw std::runtime_error("warped clip needs a valid source clock");
    const auto span=last-origin;
    const auto in=detail::signedInteger(row.at("fade_in_ticks"));
    const auto out=std::min(span,detail::signedInteger(row.at("fade_out_ticks")));
    if(in<0 || out<0 || in>span)throw std::runtime_error("warped clip fades exceed its visible musical span");
    if(in==0 && out==0)return;
    auto& records=image["children"]["clip_warp_fade_domains"];
    if(records.empty())records.push_back(edit::defaultRow(store.db(),"clip_warp_fade_domains",{{"clip_id",image.at("id")}}));
    auto& domain=records[0];
    if(in>0 && domain.at("in_begin_ticks").is_null()) {
        domain["in_begin_ticks"]=offset;domain["in_end_ticks"]=edit::addTime(offset,in);
    }
    if(out>0 && domain.at("out_begin_ticks").is_null()) {
        const auto end=edit::addTime(offset,span);
        domain["out_begin_ticks"]=end-out;domain["out_end_ticks"]=end;
    }
}
void freezeAudio(Store& store,Payload& image,const edit::TimeMap& time,double rate) {
    const auto& row=image.at("row");
    if(row.at("kind")!="audio")return;
    if(!row.at("alias_of").is_null())throw std::runtime_error("audio alias editing needs alias resolution");
    const auto& sources=image.at("children").at("audio_clips");
    if(sources.empty())return; // keep unattached/missing metadata editable
    if(sources[0].at("warp_enabled")!=0){freezeWarpFades(store,image,time);return;}
    const auto origin=originTicks(row,time);
    auto& clock=ensurePlayback(store,image);
    auto readSample=[&](const char* column,std::int64_t ticks) {
        return clock.at(column).is_null()?sample(time.durationSeconds(origin,ticks),rate):
            sample(static_cast<double>(detail::signedInteger(clock.at(column)))*1e-9,rate);
    };
    const auto offset=readSample("content_offset_ns",detail::signedInteger(row.at("content_offset_ticks")));
    clock["content_offset_ns"]=sampleNanos(offset,rate);
    std::optional<std::int64_t> marker;
    if(image.at("children").contains("clip_properties")) {
        const auto& properties=image.at("children").at("clip_properties");
        if(!properties.empty() && !properties[0].at("end_marker_ticks").is_null())
            marker=detail::signedInteger(properties[0].at("end_marker_ticks"));
    }
    const auto span=sample(endSeconds(row,time),rate)-sample(startSeconds(row,time),rate);
    if(span<0)throw std::runtime_error("clip duration is negative");
    if(clock.at("source_end_ns").is_null() && marker)
        clock["source_end_ns"]=sampleNanos(sample(time.durationSeconds(origin,*marker),rate),rate);
    const auto fadeIn=detail::signedInteger(row.at("fade_in_ticks")),fadeOut=detail::signedInteger(row.at("fade_out_ticks"));
    if(fadeIn<0 || fadeOut<0)throw std::runtime_error("clip has invalid fades");
    if(fadeIn>0 && clock.at("in_begin_ns").is_null()) {
        const auto length=sample(time.durationSeconds(origin,fadeIn),rate);
        if(length>0) {clock["in_begin_ns"]=sampleNanos(offset,rate);clock["in_end_ns"]=sampleNanos(edit::addTime(offset,length),rate);}
    }
    if(fadeOut>0 && clock.at("out_begin_ns").is_null()) {
        const auto lastTick=row.at("time_base")==0?edit::addTime(origin,detail::signedInteger(row.at("length_ticks"))):
            time.ticks(edit::addTime(detail::signedInteger(row.at("pos_ns")),detail::signedInteger(row.at("length_ns"))));
        const auto length=fadeOut>lastTick-origin?span:
            std::min(span,sample(time.seconds(lastTick)-time.seconds(lastTick-fadeOut),rate));
        if(length>0) {
            clock["out_begin_ns"]=sampleNanos(edit::addTime(offset,span)-length,rate);
            clock["out_end_ns"]=sampleNanos(edit::addTime(offset,span),rate);
        }
    }
    if(row.at("loop_enabled")!=0) {
        const auto begin=detail::signedInteger(row.at("loop_start_ticks"));
        const auto length=detail::signedInteger(row.at("loop_len_ticks"));
        const auto first=readSample("loop_begin_ns",begin),last=readSample("loop_end_ns",edit::addTime(begin,length));
        if(length<=0 || last<=first)throw std::runtime_error("clip loop is invalid at this render rate");
        clock["loop_begin_ns"]=sampleNanos(first,rate);clock["loop_end_ns"]=sampleNanos(last,rate);
    }
}
std::int64_t coordinate(TimePoint point,int base,const edit::TimeMap& time) {
    if((point.base!=0 && point.base!=1) || point.value<0)throw std::runtime_error("invalid edit coordinate");
    if(point.base==base)return point.value;
    return base==0?time.ticks(point.value):time.nanos(point.value);
}
void relocate(Payload& row,std::int64_t track,TimePoint point,const edit::TimeMap& time) {
    const int base=static_cast<int>(detail::signedInteger(row.at("time_base")));
    row[base==0?"pos_ticks":"pos_ns"]=coordinate(point,base,time);
    if(detail::signedInteger(row.at("track_id"))!=track)row["lane_id"]=nullptr;
    row["track_id"]=track;
}
void packet(Store& store,PreparedEdit& result,const char* name,const char* label,std::int64_t id,edit::RowEdits& plan) {
    const auto changes=plan.changes();
    if(!changes.empty()) {
        OpRequest request;request.opType=name;request.payload={{"id",id},{"changes",changes}};
        request.label=label;request.targetKind="clip";request.targetId=id;result.requests.push_back(std::move(request));
    }
    result.sourceFile=filename(store);result.ok=true;
}
std::int64_t wrapCut(std::int64_t position, std::int64_t begin, std::int64_t end) {
    if(begin>=0 && end>begin && position>=end)
        return begin+(position-begin)%(end-begin);
    return position;
}
struct ImageCut {
    const char* position=nullptr;
    const char* length=nullptr;
    std::int64_t first=0,last=0,cut=0,beforeTicks=0,afterTicks=0;
    std::int64_t fadeIn=0,fadeOut=0,rightOffsetTicks=0;
    std::optional<std::int64_t> rightOffsetNs;
    std::optional<std::int64_t> rightEndMarkerTicks;
    bool rightBeforeEnd = true;
};
ImageCut calculateImageCut(Payload& image,TimePoint point,
                         const edit::TimeMap& time,double referenceRate) {
    const auto kind=image.at("row").at("kind").get<std::string>();
    if(kind!="audio" && kind!="midi")throw std::runtime_error("this clip kind has no split playback");
    if(!image.at("row").at("alias_of").is_null())throw std::runtime_error("split needs alias resolution");
    const auto old=image.at("row");
    const int base=static_cast<int>(detail::signedInteger(old.at("time_base")));
    ImageCut result;
    result.position=base==0?"pos_ticks":"pos_ns";result.length=base==0?"length_ticks":"length_ns";
    result.first=detail::signedInteger(old.at(result.position));
    const auto extent=detail::signedInteger(old.at(result.length));
    result.last=edit::addTime(result.first,extent);result.cut=coordinate(point,base,time);
    if(extent<=0 || result.cut<=result.first || result.cut>=result.last)
        throw std::runtime_error("split must lie strictly inside the clip");
    const auto splitTick=base==0?result.cut:time.ticks(result.cut);
    const auto firstTick=originTicks(old,time),lastTick=base==0?result.last:time.ticks(result.last);
    result.beforeTicks=splitTick-firstTick;result.afterTicks=lastTick-splitTick;
    if(result.beforeTicks<0 || result.afterTicks<0)throw std::runtime_error("split has an invalid musical span");
    result.fadeIn=detail::signedInteger(old.at("fade_in_ticks"));
    result.fadeOut=detail::signedInteger(old.at("fade_out_ticks"));
    if(result.fadeIn<0 || result.fadeOut<0)throw std::runtime_error("split needs valid existing fades");
    result.rightOffsetTicks=edit::addTime(detail::signedInteger(old.at("content_offset_ticks")),result.beforeTicks);
    const auto& children = image.at("children");
    if (kind == "midi" && old.at("loop_enabled") != 0 && !old.at("loop_len_ticks").is_null()) {
        const auto loopStart = detail::signedInteger(old.at("loop_start_ticks"));
        const auto loopLen = detail::signedInteger(old.at("loop_len_ticks"));
        if (loopStart >= 0 && loopLen > 0) {
            const auto loopEnd = edit::addTime(loopStart, loopLen);
            result.rightOffsetTicks = wrapCut(result.rightOffsetTicks, loopStart, loopEnd);
            if (children.contains("clip_properties") && !children.at("clip_properties").empty()) {
                const auto& marker = children.at("clip_properties").front().at("end_marker_ticks");
                if (!marker.is_null() && detail::signedInteger(marker) <= result.rightOffsetTicks)
                    result.rightEndMarkerTicks = loopEnd;
            }
        }
    }
    std::optional<bool> beforePhysicalEnd;
    if(kind=="audio") {
        const auto* clock=playback(image);
        if(clock && !clock->at("content_offset_ns").is_null()) {
            const auto offset=sample(static_cast<double>(detail::signedInteger(clock->at("content_offset_ns")))*1e-9,referenceRate);
            const double cutSeconds=base==0?time.seconds(result.cut):static_cast<double>(result.cut)*1e-9;
            const auto passed=sample(cutSeconds,referenceRate)-sample(startSeconds(old,time),referenceRate);
            const auto rightSample=edit::addTime(offset,passed);
            result.rightOffsetNs=sampleNanos(rightSample,referenceRate);
            const auto& sources=children.at("audio_clips");
            if (old.at("loop_enabled")==0 && !sources.empty() && sources.front().at("warp_enabled")==0 &&
                !clock->at("source_end_ns").is_null())
                beforePhysicalEnd=rightSample < sample(
                    static_cast<double>(detail::signedInteger(clock->at("source_end_ns")))*1e-9,
                    referenceRate);
        }
    }
    if (old.at("loop_enabled")==0) {
        if (beforePhysicalEnd) {
            result.rightBeforeEnd=*beforePhysicalEnd;
        } else if (children.contains("clip_properties") && !children.at("clip_properties").empty()) {
            const auto& marker=children.at("clip_properties").front().at("end_marker_ticks");
            if (!marker.is_null()) result.rightBeforeEnd=result.rightOffsetTicks < detail::signedInteger(marker);
        }
    }
    return result;
}
ImageCut prepareImageCut(Store& store,Payload& image,TimePoint point,
                         const edit::TimeMap& time,double referenceRate) {
    freezeAudio(store,image,time,referenceRate);
    return calculateImageCut(image,point,time,referenceRate);
}
void keepLeft(Payload& image,const ImageCut& cut) {
    auto& row=image["row"];
    row[cut.length]=cut.cut-cut.first;row["fade_out_ticks"]=0;
    row["fade_in_ticks"]=std::min(cut.fadeIn,cut.beforeTicks);
}
void keepRight(Payload& image,const ImageCut& cut) {
    if (!cut.rightBeforeEnd) throw std::runtime_error("right clip must start before its source End");
    auto& row=image["row"];
    row[cut.position]=cut.cut;row[cut.length]=cut.last-cut.cut;row["fade_in_ticks"]=0;
    row["fade_out_ticks"]=std::min(cut.fadeOut,cut.afterTicks);
    row["content_offset_ticks"]=cut.rightOffsetTicks;
    if (cut.rightEndMarkerTicks) {
        auto& properties = image["children"]["clip_properties"];
        if (properties.is_array() && !properties.empty())
            properties.front()["end_marker_ticks"] = *cut.rightEndMarkerTicks;
    }
    if(cut.rightOffsetNs) {
        auto* clock=playback(image);
        if(!clock)throw std::runtime_error("right clip lost its captured source clock");
        (*clock)["content_offset_ns"]=*cut.rightOffsetNs;
    }
    advanceUnlinkedModulation(image,cut.beforeTicks);
}
std::int64_t sourceSampleRate(Store& store,std::int64_t id);
std::optional<double> volumeCutFrame(Store& store, Payload& image, const ImageCut& cut) {
    const auto& sources=image.at("children").at("audio_clips");
    if(sources.empty())return std::nullopt;
    const auto& source=sources.front();
    const auto frames=detail::signedInteger(source.at("src_len_frames"));
    const auto start=detail::signedInteger(source.at("src_start_frames"));
    if(start<0 || frames<=0)return std::nullopt;
    const double firstFrame=static_cast<double>(start);
    const auto& clip=image.at("row");
    const bool reversed=source.at("reverse")!=0;
    const bool looping=clip.at("loop_enabled")!=0;
    if(source.at("warp_enabled")!=0) {
        if(!source.at("warp_markers").is_binary())return std::nullopt;
        const auto& bytes=source.at("warp_markers").get_binary();
        const auto map=audio::readWarpMap(std::as_bytes(std::span(bytes)),static_cast<std::uint64_t>(frames));
        if(!map)return std::nullopt;
        const auto lastTick=map.markers.back().tick;
        auto tick=cut.rightOffsetTicks;
        if(looping && !clip.at("loop_len_ticks").is_null()) {
            const auto begin=detail::signedInteger(clip.at("loop_start_ticks"));
            const auto end=edit::addTime(begin,detail::signedInteger(clip.at("loop_len_ticks")));
            if(end<=lastTick)tick=wrapCut(tick,begin,end);
        }
        if(tick<0 || tick>lastTick)return std::nullopt;
        if(reversed)tick=lastTick-tick;
        const auto next=std::lower_bound(map.markers.begin(),map.markers.end(),tick,
            [](const WarpMarker& marker,std::int64_t at){return marker.tick<at;});
        if(next->tick==tick)return firstFrame+static_cast<double>(next->sourceFrame);
        const auto& before=*(next-1);
        const auto fraction=static_cast<double>(tick-before.tick)/static_cast<double>(next->tick-before.tick);
        return firstFrame+std::lerp(static_cast<double>(before.sourceFrame),static_cast<double>(next->sourceFrame),fraction);
    }
    if(!cut.rightOffsetNs)return std::nullopt;
    auto offset=*cut.rightOffsetNs;
    if(looping) {
        const auto* clock=playback(image);
        if(clock && !clock->at("loop_begin_ns").is_null() && !clock->at("loop_end_ns").is_null())
            offset=wrapCut(offset,detail::signedInteger(clock->at("loop_begin_ns")),
                           detail::signedInteger(clock->at("loop_end_ns")));
    }
    double sourceRate=0;
    try {
        sourceRate=static_cast<double>(sourceSampleRate(store,detail::signedInteger(source.at("media_id"))));
    } catch(const std::exception&) {
        // Missing media with no known rate can still be split. Both pieces
        // retain their untouched source curve when the file becomes available.
        return std::nullopt;
    }
    const double rate=audio::pitchedSampleRate(sourceRate,source.at("transpose_semis").get<double>());
    const double frame=static_cast<double>(offset)*1e-9*rate;
    if(rate<=0 || frame<0 || frame>static_cast<double>(frames))return std::nullopt;
    return firstFrame+(reversed?static_cast<double>(frames)-frame:frame);
}
Payload splitImage(Store& store,Payload& image,std::int64_t rightId,TimePoint point,
                   const edit::TimeMap& time,double referenceRate,CopyIds& ids) {
    const auto cut=prepareImageCut(store,image,point,time,referenceRate);
    if(auto envelope=image["children"].find(clip_volume::kTable);envelope!=image["children"].end()) {
        if(const auto frame=volumeCutFrame(store,image,cut))
            clip_volume::subdivideRow(envelope->front(),*frame);
    }
    auto right=cloneImage(image,rightId,ids,ClonePurpose::SplitPiece);
    keepLeft(image,cut);keepRight(right,cut);
    return right;
}
using ClockRange=std::pair<std::int64_t,std::int64_t>;
struct ReverseWindow {std::int64_t start,end;bool loop;};
ReverseWindow reverseWindow(std::int64_t size,std::int64_t offset,std::int64_t span,
                            std::optional<std::int64_t> end,std::optional<ClockRange> loop) {
    if(offset<0 || span<=0)throw std::runtime_error("audio does not cover the selected range");
    const auto endOfSelection=edit::addTime(offset,span);
    if(loop) {
        const auto [first,last]=*loop;
        if(first<0 || last<=first || last>size)throw std::runtime_error("clip loop is outside its source");
        if(offset<first) {
            // The clip plays contiguous material until its first wrap. Reversed
            // repeats followed by an outro need more than one clip window.
            if(endOfSelection>last)throw std::runtime_error("Select either the intro or the repeating loop to reverse it.");
            return {size-endOfSelection,size-offset,false};
        }
        const auto final=first+(endOfSelection-1-first)%(last-first);
        const auto start=size-1-final;
        // A split on a later repeat can store an unrolled Start beyond the
        // file. Use the mirrored loop End when that Start cannot give an End.
        const auto mirroredEnd=size-offset;
        return {start,mirroredEnd>start?mirroredEnd:size-first,true};
    }
    const auto through=std::min({size,endOfSelection,end.value_or(size)});
    if(through<=offset)throw std::runtime_error("audio does not cover the selected range");
    return {size-through,size-offset,false};
}
void shiftFadeClocks(Payload& row,Payload& clocks,const char* in,const char* inEnd,const char* out,const char* outEnd,
                     std::int64_t delta,std::int64_t start) {
    for(const auto& pair:{std::pair{in,inEnd},std::pair{out,outEnd}}) {
        if(clocks.at(pair.first).is_null())continue;
        const auto begin=edit::addTime(detail::signedInteger(clocks.at(pair.first)),delta);
        const auto end=edit::addTime(detail::signedInteger(clocks.at(pair.second)),delta);
        if(begin<0) {
            // A split can retain a fade-in that already finished before this
            // piece began. It has no gain effect in the reversed placement.
            if(pair.first==in && end<=start) {
                clocks[pair.first]=nullptr;clocks[pair.second]=nullptr;
                row["fade_in_ticks"]=0;
                continue;
            }
            throw std::runtime_error("Reverse cannot retain this clip's fade clock");
        }
        clocks[pair.first]=begin;clocks[pair.second]=end;
    }
}
std::int64_t sourceSampleRate(Store& store,std::int64_t id) {
    SQLite::Statement row(store.db(),"SELECT sample_rate FROM media_files WHERE id=?");row.bind(1,id);
    if(!row.executeStep())throw std::runtime_error("clip media is missing");
    if(!row.getColumn(0).isNull() && row.getColumn(0).getInt64()>0)return row.getColumn(0).getInt64();
    std::string error;
    const auto path=media::resolveMedia(media::projectFolder(store),media::mediaRow(store.db(),id),error);
    if(path.empty())throw std::runtime_error(error.empty()?"clip media is missing":error);
    return audio::inspectPcm(path).sampleRate;
}
void reverseImage(Store& store,Payload& image,const edit::TimeMap& time,double rate) {
    auto& row=image.at("row");
    auto& children=image.at("children");
    auto& sources=children.at("audio_clips");
    if(row.at("kind")!="audio" || !row.at("alias_of").is_null() || sources.size()!=1)
        throw std::runtime_error("Reverse needs attached, independent audio clips");
    freezeAudio(store,image,time,rate);
    auto& source=sources[0];
    const auto frames=detail::signedInteger(source.at("src_len_frames"));
    if(frames<=0)throw std::runtime_error("audio source window is empty");
    const auto origin=originTicks(row,time);
    const auto offsetTicks=detail::signedInteger(row.at("content_offset_ticks"));
    auto& properties=children.at("clip_properties");
    auto* end=properties.empty()?nullptr:&properties[0].at("end_marker_ticks");
    const bool hasEnd=end && !end->is_null();
    const auto loopTicks=detail::signedInteger(row.at("loop_start_ticks"));
    const auto& loopLength=row.at("loop_len_ticks");
    const bool looping=row.at("loop_enabled")!=0;
    const bool hasLoop=!loopLength.is_null() && detail::signedInteger(loopLength)>0;
    if(looping && !hasLoop)throw std::runtime_error("clip has an invalid loop");
    if(source.at("warp_enabled")!=0) {
        if(!source.at("warp_markers").is_binary())throw std::runtime_error("Reverse needs the clip's Warp map");
        const auto& bytes=source.at("warp_markers").get_binary();
        const auto markers=audio::readWarpMap(std::as_bytes(std::span(bytes)),static_cast<std::uint64_t>(frames));
        if(!markers)throw std::runtime_error("Reverse needs a readable Warp map");
        const auto size=markers.markers.back().tick;
        const auto span=row.at("time_base")==0?detail::signedInteger(row.at("length_ticks")):
            time.ticks(edit::addTime(detail::signedInteger(row.at("pos_ns")),detail::signedInteger(row.at("length_ns"))))-origin;
        const auto lastLoop=hasLoop?edit::addTime(loopTicks,detail::signedInteger(loopLength)):0;
        const auto window=reverseWindow(size,offsetTicks,span,hasEnd?std::optional{detail::signedInteger(*end)}:std::nullopt,
            looping?std::optional{ClockRange{loopTicks,lastLoop}}:std::nullopt);
        row["content_offset_ticks"]=window.start;
        row["loop_enabled"]=window.loop?1:0;
        if(hasEnd)*end=window.end;
        if(hasLoop && loopTicks>=0 && lastLoop<=size)row["loop_start_ticks"]=size-lastLoop;
        for(auto& clocks:children.at("clip_warp_fade_domains"))
            shiftFadeClocks(row,clocks,"in_begin_ticks","in_end_ticks","out_begin_ticks","out_end_ticks",
                            window.start-offsetTicks,window.start);
        mirrorLinkedModulation(image,size);
    } else {
        auto& clocks=ensurePlayback(store,image);
        const auto clockSample=[&](const char* column) {
            return sample(static_cast<double>(detail::signedInteger(clocks.at(column)))*1e-9,rate);
        };
        const auto offset=clockSample("content_offset_ns");
        const auto physicalEnd=clocks.at("source_end_ns").is_null()?std::nullopt:std::optional{clockSample("source_end_ns")};
        const auto span=sample(endSeconds(row,time),rate)-sample(startSeconds(row,time),rate);
        const auto sourceRate=sourceSampleRate(store,detail::signedInteger(source.at("media_id")));
        if(sourceRate<=0)throw std::runtime_error("audio source sample rate is unavailable");
        const auto size=sample(static_cast<double>(frames)/static_cast<double>(sourceRate),rate);
        const auto authoredLoop=looping?std::optional{ClockRange{clockSample("loop_begin_ns"),clockSample("loop_end_ns")}}:std::nullopt;
        const auto window=reverseWindow(size,offset,span,physicalEnd,authoredLoop);
        const auto ticksAt=[&](std::int64_t at){return time.ticks(edit::addTime(time.nanos(origin),sampleNanos(at,rate)))-origin;};
        const auto startNs=sampleNanos(window.start,rate);
        shiftFadeClocks(row,clocks,"in_begin_ns","in_end_ns","out_begin_ns","out_end_ns",
                       startNs-detail::signedInteger(clocks.at("content_offset_ns")),startNs);
        row["content_offset_ticks"]=ticksAt(window.start);
        row["loop_enabled"]=window.loop?1:0;
        clocks["content_offset_ns"]=startNs;
        if(physicalEnd)clocks["source_end_ns"]=sampleNanos(window.end,rate);
        if(hasEnd)*end=ticksAt(window.end);
        if(authoredLoop) {
            const auto [first,last]=*authoredLoop;
            clocks["loop_begin_ns"]=sampleNanos(size-last,rate);
            clocks["loop_end_ns"]=sampleNanos(size-first,rate);
            row["loop_start_ticks"]=ticksAt(size-last);
            row["loop_len_ticks"]=std::max<std::int64_t>(1,ticksAt(size-first)-ticksAt(size-last));
        }
    }
    source["reverse"]=source.at("reverse")==0?1:0;
}
void validRange(const RangeSelection& range) {
    if(range.begin.base!=range.end.base || (range.begin.base!=0 && range.begin.base!=1) ||
       range.begin.value<0 || range.end.value<=range.begin.value || range.tracks.empty())
        throw std::runtime_error("range needs ordered endpoints in one clock and selected tracks");
    std::set<std::int64_t> tracks;
    for(const auto id:range.tracks)if(!tracks.insert(id).second)throw std::runtime_error("range has duplicate tracks");
}
enum class ClipLaneScope { MainLane, AllLanes, OneTake };
std::string clipRangeQuery(const SQLite::Database& db, ClipLaneScope scope) {
    std::string select = "SELECT id FROM clips WHERE track_id=?";
    switch (scope) {
    case ClipLaneScope::MainLane:
        // SC-1103: use the track index. The lane index also satisfies
        // ORDER BY id but walks every main-lane clip for each track.
        select += " AND +lane_id IS NULL";
        break;
    case ClipLaneScope::OneTake:
        select += " AND lane_id=?";
        break;
    case ClipLaneScope::AllLanes:
        break;
    default:
        throw std::logic_error("unknown clip lane scope");
    }
    return select + engine::excludeSlotClips(db, "clips.id") + " ORDER BY id";
}
void eraseRange(Store& store,edit::RowEdits& plan,CopyIds& ids,const RangeSelection& range,
                const edit::TimeMap& time,double rate,ClipLaneScope scope,std::vector<OpRequest>* fades=nullptr) {
    OpContext context{store,store.db()};
    for(const auto track:range.tracks) {
        SQLite::Statement clips(store.db(),clipRangeQuery(store.db(), scope));clips.bind(1,track);
        while(clips.executeStep()) {
            const auto id=clips.getColumn(0).getInt64();auto image=captureDeleted(context,id);
            const auto& core=image.at("row");const int base=static_cast<int>(detail::signedInteger(core.at("time_base")));
            const char* position=base==0?"pos_ticks":"pos_ns";const char* length=base==0?"length_ticks":"length_ns";
            if(core.at(length).is_null())throw std::runtime_error("range editing needs finite clip extents");
            const auto first=detail::signedInteger(core.at(position)),last=edit::addTime(first,detail::signedInteger(core.at(length)));
            const auto begin=coordinate(range.begin,base,time),end=coordinate(range.end,base,time);
            if(last<=begin || first>=end)continue;
            if(first>=begin && last<=end){deleteImage(plan,image);continue;}
            if(first<begin && last>end) {
                auto tail=splitImage(store,image,ids.next("clips"),{base,begin},time,rate,ids);
                const auto cut=prepareImageCut(store,tail,{base,end},time,rate);
                keepRight(tail,cut);
                plan.set("clips",id,image.at("row"));retainDetails(plan,image);
                createImage(plan,tail);
                if(fades)edit_plan::detail::appendEdgeFades(*fades,tail.at("row"),true,false,time,"Delete Time");
            } else if(first<begin) {
                const auto cut=prepareImageCut(store,image,{base,begin},time,rate);
                keepLeft(image,cut);
                plan.set("clips",id,image.at("row"));retainDetails(plan,image);
            } else {
                const auto cut=prepareImageCut(store,image,{base,end},time,rate);
                keepRight(image,cut);
                plan.set("clips",id,image.at("row"));retainDetails(plan,image);
            }
            if(fades)edit_plan::detail::appendEdgeFades(*fades,image.at("row"),first>=begin,first<begin,time,"Delete Time");
        }
    }
}
void expectedHead(Store& store,PreparedEdit& result) {result.options.expectHead.emplace(OpJournal(store).headSeq());}
}
std::optional<TimePoint> audioResizeLimit(Store& store,std::int64_t clipId,const edit::TimeMap& time,
                                          bool keepExistingExtension) {
    SQLite::Statement query(store.db(),
        "SELECT c.time_base,c.pos_ticks,c.pos_ns,c.length_ticks,c.length_ns,c.content_offset_ticks,"
        "d.content_offset_ns,d.source_end_ns,p.end_marker_ticks,a.src_len_frames,"
        "a.warp_enabled,a.warp_markers,a.transpose_semis,a.media_id "
        "FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
        "LEFT JOIN clip_playback_details d ON d.clip_id=c.id "
        "LEFT JOIN clip_properties p ON p.clip_id=c.id "
        "WHERE c.id=? AND c.kind='audio' AND c.loop_enabled=0");
    query.bind(1,clipId);
    if(!query.executeStep())return std::nullopt;
    const auto row=detail::captureQueryRow(query);
    const auto frames=detail::signedInteger(row.at("src_len_frames"));
    if(frames<=0)return std::nullopt;
    const bool linear=row.at("time_base")==1;
    const auto first=detail::signedInteger(row.at(linear?"pos_ns":"pos_ticks"));
    const auto length=detail::signedInteger(row.at(linear?"length_ns":"length_ticks"));
    const auto origin=originTicks(row,time);
    const auto offsetTicks=detail::signedInteger(row.at("content_offset_ticks"));
    const auto& endMarker=row.at("end_marker_ticks");
    auto end=first;
    if(row.at("warp_enabled")!=0) {
        const auto& map=row.at("warp_markers");
        if(!map.is_binary())return std::nullopt;
        const auto markers=audio::readWarpMap(std::as_bytes(std::span(map.get_binary())),static_cast<std::uint64_t>(frames));
        if(!markers)return std::nullopt;
        auto terminal=markers.markers.back().tick;
        if(!endMarker.is_null())terminal=std::min(terminal,detail::signedInteger(endMarker));
        const auto tick=edit::addTime(origin,std::max<std::int64_t>(0,terminal-offsetTicks));
        if(!keepExistingExtension)return TimePoint{0,tick};
        end=linear?time.nanos(tick):tick;
    } else {
        double rate;
        try {
            rate=audio::pitchedSampleRate(static_cast<double>(sourceSampleRate(store,detail::signedInteger(row.at("media_id")))),
                                         row.at("transpose_semis").get<double>());
        } catch(const std::exception&) {
            return std::nullopt; // An offline legacy source may have no stored sample rate.
        }
        if(rate<=0)return std::nullopt;
        auto terminal=edit::nanosFromSeconds(static_cast<double>(frames)/rate);
        const auto& pinnedEnd=row.at("source_end_ns");
        if(!pinnedEnd.is_null())terminal=std::min(terminal,detail::signedInteger(pinnedEnd));
        else if(!endMarker.is_null())terminal=std::min(terminal,time.duration(origin,detail::signedInteger(endMarker)));
        const auto& pinnedOffset=row.at("content_offset_ns");
        const auto offset=pinnedOffset.is_null()?time.duration(origin,offsetTicks):detail::signedInteger(pinnedOffset);
        const auto endNs=edit::addTime(linear?first:time.nanos(first),std::max<std::int64_t>(0,terminal-offset));
        if(!keepExistingExtension)return TimePoint{1,endNs};
        end=linear?endNs:time.ticks(endNs);
    }
    return TimePoint{linear?1:0,std::max(edit::addTime(first,length),end)};
}
PreparedEdit prepareSetSource(Store& store,std::int64_t clipId,std::int64_t mediaId,
                              std::int64_t frames,std::int64_t sampleRate,OpRequest capturedMedia,
                              bool copyIn,const std::filesystem::path& droppedFile) {
    if (audio::onAudioThread) return {};
    PreparedEdit result;
    try {
        if(mediaId<=0 || frames<=0 || sampleRate<=0 || sampleRate>768000)
            throw std::runtime_error("replacement must be a readable audio file");
        if(!capturedMedia.opType.empty() && ((capturedMedia.opType!="media.import" && capturedMedia.opType!="media.relink") ||
                                           detail::signedInteger(capturedMedia.payload.at("id"))!=mediaId))
            throw std::runtime_error("replacement media capture differs from its source");
        Read read(store.db());expectedHead(store,result);
        OpContext context{store,store.db()};
        const auto clip=captureDeleted(context,clipId);
        const auto& core=clip.at("row");
        const auto& audio=clip.at("children").at("audio_clips");
        if(core.at("kind")!="audio" || !core.at("alias_of").is_null() || audio.size()!=1)
            throw std::runtime_error("choose one audio clip with its own sample");
        auto source=audio[0];
        std::optional<Payload> updatedClocks;
        const auto oldId=detail::signedInteger(source.at("media_id"));
        if(mediaId!=oldId) {
            const auto oldStart=detail::signedInteger(source.at("src_start_frames"));
            const auto oldLength=detail::signedInteger(source.at("src_len_frames"));
            if(oldStart<0 || oldLength<=0)
                throw std::runtime_error("the original clip lacks a valid source window");
            SQLite::Statement oldMedia(store.db(),"SELECT frames,sample_rate FROM media_files WHERE id=?");
            oldMedia.bind(1,oldId);
            if(!oldMedia.executeStep())throw std::runtime_error("the original clip has no media row");
            const auto oldFrames=oldMedia.getColumn(0).getInt64(),oldRate=oldMedia.getColumn(1).getInt64();
            bool sameDuration=false;
            if(oldFrames>0 && oldRate>0) {
                const auto oldDivisor=std::gcd(oldFrames,oldRate),newDivisor=std::gcd(frames,sampleRate);
                sameDuration=oldFrames/oldDivisor==frames/newDivisor && oldRate/oldDivisor==sampleRate/newDivisor;
            }
            auto& stored=source.at("warp_markers");
            if(!sameDuration || oldRate!=sampleRate) {
                const auto rescale=[&](std::int64_t frame) {
                    return std::llround(static_cast<long double>(frame)*static_cast<long double>(sampleRate)/
                                        static_cast<long double>(oldRate));
                };
                const auto first=sameDuration?rescale(oldStart):0;
                const auto count=sameDuration?rescale(edit::addTime(oldStart,oldLength))-first:frames;
                source["src_start_frames"]=first;
                source["src_len_frames"]=count;
                if(source.at("warp_enabled")!=0 || (sameDuration && !stored.is_null())) {
                    if(!stored.is_binary())throw std::runtime_error("Warp replacement needs a readable source map");
                    const auto& bytes=stored.get_binary();
                    const std::span raw(reinterpret_cast<const std::byte*>(bytes.data()),bytes.size());
                    auto map=audio::readWarpMap(raw,static_cast<std::uint64_t>(oldLength));
                    if(!map || map.futureLayout)throw std::runtime_error("Warp replacement cannot rewrite this source map");
                    if(sameDuration) {
                        for(auto& marker:map.markers)marker.sourceFrame=rescale(marker.sourceFrame);
                        map.markers.back().sourceFrame=count;
                    } else {
                        // Keep the clip's musical source span and replace the hand-aligned points with a fresh linear map.
                        map.markers={{0,0},{count,map.markers.back().tick}};
                    }
                    const auto replacement=audio::writeWarpMap(map.markers,static_cast<std::uint64_t>(count));
                    if(!replacement)throw std::runtime_error("replacement cannot carry a valid Warp map");
                    const auto* begin=reinterpret_cast<const std::uint8_t*>(replacement.bytes.data());
                    stored=Payload::binary(std::vector<std::uint8_t>(begin,begin+replacement.bytes.size()));
                } else {
                    stored=nullptr;
                }
            }
            // A legacy Warp-off loop can wrap its offset or fall back to the
            // start of the file. The retained Start must be playable for a one-shot.
            if(source.at("warp_enabled")==0 && core.at("loop_enabled")==0) {
                const auto rate=audio::pitchedSampleRate(static_cast<double>(sampleRate),source.at("transpose_semis").get<double>());
                const auto& clocks=clip.at("children").at("clip_playback_details");
                long double retainedStart;
                if(!clocks.empty() && !clocks.front().at("content_offset_ns").is_null()) {
                    retainedStart=static_cast<long double>(detail::signedInteger(clocks.front().at("content_offset_ns")))/1e9L;
                } else {
                    const edit::TimeMap time(store.db());
                    retainedStart=time.durationSeconds(originTicks(core,time),detail::signedInteger(core.at("content_offset_ticks")));
                }
                const auto window=detail::signedInteger(source.at("src_len_frames"));
                if(rate>0 && retainedStart>=static_cast<long double>(window)/rate)
                    throw std::runtime_error("The replacement sample ends at or before the clip's Start at its current Pitch.");
            }
            if(!sameDuration && source.at("warp_enabled")==0 && oldFrames>0 && oldRate>0) {
                const auto& clocks=clip.at("children").at("clip_playback_details");
                if(!clocks.empty()) {
                    const double semis=source.at("transpose_semis").get<double>();
                    const double newPitchedRate=audio::pitchedSampleRate(static_cast<double>(sampleRate),semis);
                    const double oldPitchedRate=audio::pitchedSampleRate(static_cast<double>(oldRate),semis);
                    if(newPitchedRate>0 && oldPitchedRate>0) {
                        const auto newDurationNs=edit::nanosFromSeconds(static_cast<double>(frames)/newPitchedRate);
                        const auto oldRawNs=edit::nanosFromSeconds(static_cast<double>(oldFrames)/static_cast<double>(oldRate));
                        const auto oldPitchedNs=edit::nanosFromSeconds(static_cast<double>(oldLength)/oldPitchedRate);
                        const auto& properties=clip.at("children").at("clip_properties");
                        const bool hasEndMarker=!properties.empty() && !properties.front().at("end_marker_ticks").is_null();
                        auto nextClocks=clocks.front();
                        bool changedClocks=false;
                        if(!nextClocks.at("source_end_ns").is_null()) {
                            const auto oldEndNs=detail::signedInteger(nextClocks.at("source_end_ns"));
                            const bool atPitchedFull=std::abs(oldEndNs-oldPitchedNs)<=1000;
                            const bool atRawFull=std::abs(oldEndNs-oldRawNs)<=1000 && (!hasEndMarker || oldRawNs>=oldPitchedNs);
                            const bool pastBothFull=oldEndNs>std::max(oldRawNs,oldPitchedNs);
                            if(newDurationNs>oldEndNs && (atPitchedFull || atRawFull || pastBothFull)) {
                                nextClocks["source_end_ns"]=newDurationNs;
                                changedClocks=true;
                            }
                        }
                        if(core.at("loop_enabled")!=0 && !nextClocks.at("loop_end_ns").is_null() &&
                           detail::signedInteger(nextClocks.at("loop_end_ns"))>newDurationNs) {
                            const auto loopBeginNs=nextClocks.at("loop_begin_ns").is_null()?
                                std::int64_t{0}:detail::signedInteger(nextClocks.at("loop_begin_ns"));
                            if(loopBeginNs<newDurationNs) {
                                nextClocks["loop_end_ns"]=newDurationNs;
                            } else {
                                nextClocks["loop_begin_ns"]=nullptr;
                                nextClocks["loop_end_ns"]=nullptr;
                            }
                            changedClocks=true;
                        }
                        if(changedClocks)updatedClocks=std::move(nextClocks);
                    }
                }
            }
            source["media_id"]=mediaId;
        }
        if (copyIn && (!capturedMedia.opType.empty() || !droppedFile.empty())) {
            auto row = capturedMedia.opType == "media.import" ? capturedMedia.payload.at("row")
                                                              : media::mediaRow(store.db(), mediaId);
            if (capturedMedia.opType == "media.relink") row.update(capturedMedia.payload.at("paths"));
            std::string error;
            const auto file = droppedFile.empty() ? media::resolveMedia(media::projectFolder(store), row, error)
                                                  : droppedFile;
            if (file.empty()) throw std::runtime_error(error);
            result.importedFile = stageImportCopy(store, mediaId, capturedMedia, file,
                                                  row.at("hash_blake3").get<std::string>());
        }
        if(!capturedMedia.opType.empty()) {
            capturedMedia.label="Replace Clip Sample";
            result.requests.push_back(std::move(capturedMedia));
        }
        edit::RowEdits rows(store.db());rows.set("audio_clips",clipId,std::move(source));
        if(updatedClocks)rows.set("clip_playback_details",clipId,std::move(*updatedClocks));
        packet(store,result,"audioClip.setSource","Replace Clip Sample",clipId,rows);
    } catch(const std::exception& exception){result.error=exception.what();}
    return result;
}
namespace {
// Groove ids belong to one project. A clipboard can outlive its assignment
// or land in a file without the staged tables. Filter before allocating ids.
Payload cloneForPaste(SQLite::Database& db, const Payload& source, std::int64_t id, CopyIds& ids,
                      bool foreign, std::string& notice, ClonePurpose purpose = ClonePurpose::Independent) {
    const auto& children = source.at("children");
    const auto links = children.find("clip_grooves");
    const auto lanes = children.find("clip_modulation");
    bool omitGroove = links != children.end() && !links->empty();
    if (omitGroove && !foreign && tablePresent(db,"clip_grooves") && tablePresent(db,"groove_pool")) {
        SQLite::Statement pool(db, "SELECT 1 FROM groove_pool WHERE id=?");
        pool.bind(1, detail::signedInteger(links->front().at("groove_id")));
        omitGroove = !pool.executeStep();
    }
    const bool omitModulation = lanes != children.end() && !lanes->empty() && !tablePresent(db,"clip_modulation");
    if (!omitGroove && !omitModulation) return cloneImage(source, id, ids, purpose, foreign);
    auto filtered = source;
    if (omitGroove) filtered["children"].erase("clip_grooves");
    if (omitModulation) filtered["children"].erase("clip_modulation");
    if (notice.empty())
        notice = omitGroove ? (omitModulation ? "Pasted without the source groove and clip modulation."
                                              : "Pasted without the source groove.")
                            : "Pasted without clip modulation.";
    return cloneImage(filtered, id, ids, purpose, foreign);
}
Payload tuningKey(Store&,std::int64_t);
Payload clipTuning(Store& store,const Payload& image,const edit::TimeMap& time) {
    const auto& properties=image.at("children").at("clip_properties");
    if(image.at("row").at("kind")!="midi" || (!properties.empty() && !properties.front().at("scale_root").is_null()) ||
       !tablePresent(store.db(),"key_map_tunings"))return nullptr;
    SQLite::Statement query(store.db(),"SELECT t.tuning_id FROM key_map k LEFT JOIN key_map_tunings t ON t.key_map_id=k.id "
                                       "WHERE k.pos_ticks<=? ORDER BY k.pos_ticks DESC LIMIT 1");
    query.bind(1,originTicks(image.at("row"),time));
    if(!query.executeStep() || query.getColumn(0).isNull())return nullptr;
    auto key=tuningKey(store,query.getColumn(0).getInt64());
    key["row"].erase("id");
    for(auto& degree:key["degrees"])degree.erase("tuning_id");
    return key;
}
}
ClipCopy copyClip(Store& store,std::int64_t id,double referenceRate) {
    return copyClip(store,id,edit_plan::Options{referenceRate,{}});
}
ClipCopy copyClip(Store& store,std::int64_t id,const edit_plan::Options& options) {
    const auto referenceRate=options.referenceRate;
    ClipCopy result;
    try {
        validRate(referenceRate);Read read(store.db());OpContext context{store,store.db()};
        result.sourceFile=filename(store);result.image=captureDeleted(context,id);
        detachPitchExtraction(result.image);captureMediaKeys(store,result.image);
        edit::TimeMap time(store.db());freezeAudio(store,result.image,time,referenceRate);
        const auto& row=result.image.at("row");
        if(!result.image.at("mediaKeys").empty()) {
            SQLite::Statement file(store.db(),"SELECT rel_path,abs_path_hint,orig_name,coalesce(hash_blake3,'') AS hash_blake3 "
                                              "FROM media_files WHERE id=?");
            file.bind(1,detail::signedInteger(result.image.at("mediaKeys").front().at("id")));
            if(!file.executeStep())throw std::runtime_error("copied clip media reference is missing");
            auto& source=result.image["audioSource"];
            source=detail::captureQueryRow(file);
            source["folder"]=media::pathUtf8(media::projectFolder(store));
        }
        result.image["tuning"]=clipTuning(store,result.image,time);
        if(options.policy.automationFollowsClips && row.at("lane_id").is_null()) {
            const auto base=static_cast<int>(detail::signedInteger(row.at("time_base")));
            const auto first=detail::signedInteger(row.at(base==0?"pos_ticks":"pos_ns"));
            const auto& length=row.at(base==0?"length_ticks":"length_ns");
            if(!length.is_null() && detail::signedInteger(length)>0)
                result.envelopes=edit::copyAutomationMaterial(store,time,detail::signedInteger(row.at("track_id")),
                    {base,first},{base,edit::addTime(first,detail::signedInteger(length))},referenceRate);
        }
        if(!result.envelopes.empty() || !result.image.at("children").at("automation_data").empty())
            edit::captureClipTargets(store,result.image);
        result.ok=true;
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
ClipCut prepareCutClip(Store& store,std::int64_t id,double referenceRate) {
    return prepareCutClip(store,id,edit_plan::Options{referenceRate,{}});
}
ClipCut prepareCutClip(Store& store,std::int64_t id,const edit_plan::Options& options) {
    ClipCut result;
    try {
        Read read(store.db());result.copy=copyClip(store,id,options);
        if(!result.copy.ok)throw std::runtime_error(result.copy.error);
        const std::array clips{id};
        result.edit=edit_plan::prepareDelete(store,clips,options);
        for(auto& request:result.edit.requests)request.label="Cut Clip";
    } catch(const std::exception& exception){result.edit.error=exception.what();}
    return result;
}
PreparedEdit preparePaste(Store& store,const ClipCopy& copy,std::int64_t newId,std::int64_t track,TimePoint point,double referenceRate) {
    return preparePaste(store,copy,newId,track,point,edit_plan::Options{referenceRate,{}});
}
PreparedEdit preparePaste(Store& store,const ClipCopy& copy,std::int64_t newId,std::int64_t track,TimePoint point,const edit_plan::Options& options) {
    PreparedEdit result;
    try {
        validRate(options.referenceRate);if(!copy.ok)throw std::runtime_error(copy.error);
        Read read(store.db());
        const bool foreign=filename(store)!=copy.sourceFile;
        if(!foreign)verifyMediaKeys(store,copy.image);
        // A copy from a project with staged tables carries their rows. A child
        // table the receiving project lacks stays behind, before any ID is
        // drawn from it, and the paste says so when rows were left out. A groove
        // or clip modulation that has rows is left to cloneForPaste, which names it.
        auto source=copy.image;std::vector<std::string> absent;bool withoutSettings=false;
        for(const auto& child:source.at("children").items()) {
            if(tablePresent(store.db(),child.key()))continue;
            const bool named=(child.key()=="clip_grooves" || child.key()=="clip_modulation") && !child.value().empty();
            if(named)continue;
            absent.push_back(child.key());
            withoutSettings=withoutSettings || !child.value().empty();
        }
        for(const auto& table:absent)source["children"].erase(table);
        CopyIds ids(store.db());
        std::string notice;
        auto image=cloneForPaste(store.db(),source,newId,ids,foreign,notice);
        edit::TimeMap time(store.db());
        relocate(image["row"],track,point,time);
        image["row"]["lane_id"]=nullptr;
        auto envelopes=copy.envelopes;
        MaterialEdit imported;
        if(foreign) {
            image["row"]["alias_of"]=nullptr;
            if(image.at("row").at("kind")=="audio") {
                imported=prepareClipboardAudio(store,image.at("audioSource"),options.referenceRate);
                image.at("children").at("audio_clips").at(0)["media_id"]=*imported.renderedMediaId;
            }
            const bool omitted=image.contains("clipTargets") && edit::remapClipTargets(store,image,envelopes,ids);
            const bool tuning=!image.at("tuning").is_null() && image.at("tuning")!=clipTuning(store,image,time);
            if(omitted || tuning) {
                if (!notice.empty()) notice += " ";
                notice+=omitted ? (tuning ? "Pasted without unavailable device envelopes and tuning." :
                                          "Pasted without unavailable device envelopes.") : "Pasted without the source tuning.";
            }
        }
        if(withoutSettings)
            notice+=std::string(notice.empty()?"":" ")+"Pasted without clip settings this project's format cannot hold.";
        const auto sourceTrack=foreign?track:detail::signedInteger(copy.image.at("row").at("track_id"));
        const auto& core=image.at("row");const int base=static_cast<int>(detail::signedInteger(core.at("time_base")));
        const auto first=detail::signedInteger(core.at(base==0?"pos_ticks":"pos_ns"));
        const auto last=edit::addTime(first,detail::signedInteger(core.at(base==0?"length_ticks":"length_ns")));
        const auto oldFirst=detail::signedInteger(copy.image.at("row").at(base==0?"pos_ticks":"pos_ns"));
        const auto oldLast=edit::addTime(oldFirst,detail::signedInteger(copy.image.at("row").at(base==0?"length_ticks":"length_ns")));
        std::vector<std::int64_t> tracks{track};
        if(track!=sourceTrack && detail::captureRow(store.db(),"tracks","id",sourceTrack))tracks.push_back(sourceTrack);
        auto end=std::max(last,oldLast);const auto begin=std::min(first,oldFirst);
        if(end==begin)end=edit::addTime(end,1);
        auto scope=edit_plan::materialScope(tracks,base==0?edit_plan::PlacementClock::Ticks:edit_plan::PlacementClock::Nanoseconds,{begin,end});
        edit_plan::detail::PlacementBatch batch;batch.incoming.push_back(std::move(image));batch.sourceTracks.push_back(sourceTrack);
        if(!envelopes.is_null())batch.envelopes.push_back({track,{base,first},{base,last},std::move(envelopes)});
        result=edit_plan::detail::prepareCaptured(store,scope,std::move(batch),options,ids,"Paste Clip");
        result.notice=std::move(notice);
        if(result.ok && !imported.files.empty()) {
            result.importedFile=imported.files.front();
            for(auto& request:imported.edit.requests)request.label="Paste Clip";
            result.requests.insert(result.requests.begin(),imported.edit.requests.begin(),imported.edit.requests.end());
        }
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
PreparedEdit prepareDuplicate(Store& store,std::int64_t sourceId,std::int64_t newId,std::int64_t track,TimePoint point,double referenceRate) {
    return prepareDuplicate(store,sourceId,newId,track,point,edit_plan::Options{referenceRate,{}});
}
PreparedEdit prepareDuplicate(Store& store,std::int64_t sourceId,std::int64_t newId,std::int64_t track,TimePoint point,const edit_plan::Options& options) {
    // Both reads share one snapshot; no second writer can change material
    // between capturing the copy and capturing the expected undo head.
    try {
        Read read(store.db());auto copy=copyClip(store,sourceId,options);
        auto result=preparePaste(store,copy,newId,track,point,options);
        if(result.ok && !result.requests.empty())result.requests[0].label="Duplicate Clip";
        return result;
    } catch(const std::exception& exception){PreparedEdit result;result.error=exception.what();return result;}
}
PreparedEdit prepareDuplicates(Store& store,std::span<const ClipPlacement> places,const edit_plan::Options& options) {
    // preparePaste for several clips in one batch: each copy clears what it
    // lands on; the scope covers every source and destination, in nanoseconds.
    PreparedEdit result;
    try {
        validRate(options.referenceRate);if(places.empty())throw std::runtime_error("no clip to duplicate");
        Read read(store.db());edit::TimeMap time(store.db());CopyIds ids(store.db());
        for(const auto& place:places)ids.reserve("clips",place.newId);
        std::set<std::int64_t> tracks;auto begin=std::numeric_limits<std::int64_t>::max();std::int64_t end=0;
        edit_plan::detail::PlacementBatch batch;
        for(const auto& place:places) {
            const auto copy=copyClip(store,place.sourceId,options);
            if(!copy.ok)throw std::runtime_error(copy.error);
            verifyMediaKeys(store,copy.image);
            auto image=cloneImage(copy.image,place.newId,ids);
            relocate(image["row"],place.track,place.point,time);image["row"]["lane_id"]=nullptr;
            const std::array<const Payload*,2> spans{&copy.image.at("row"),&image.at("row")};
            for(const auto* row:spans) {
                const int base=static_cast<int>(detail::signedInteger(row->at("time_base")));
                const auto first=detail::signedInteger(row->at(base==0?"pos_ticks":"pos_ns"));
                const auto last=edit::addTime(first,detail::signedInteger(row->at(base==0?"length_ticks":"length_ns")));
                begin=std::min(begin,coordinate({base,first},1,time));end=std::max(end,coordinate({base,last},1,time));
            }
            const auto sourceTrack=detail::signedInteger(copy.image.at("row").at("track_id"));
            tracks.insert(place.track);
            if(sourceTrack!=place.track && detail::captureRow(store.db(),"tracks","id",sourceTrack))tracks.insert(sourceTrack);
            const auto& row=image.at("row");
            const auto base=static_cast<int>(detail::signedInteger(row.at("time_base")));
            const auto first=detail::signedInteger(row.at(base==0?"pos_ticks":"pos_ns"));
            const auto last=edit::addTime(first,detail::signedInteger(row.at(base==0?"length_ticks":"length_ns")));
            if(!copy.envelopes.is_null())batch.envelopes.push_back({place.track,{base,first},{base,last},copy.envelopes});
            batch.sourceTracks.push_back(sourceTrack);batch.incoming.push_back(std::move(image));
        }
        const std::vector<std::int64_t> literals(tracks.begin(),tracks.end());
        const auto scope=edit_plan::materialScope(literals,edit_plan::PlacementClock::Nanoseconds,
            {begin,std::max(end,edit::addTime(begin,1))});
        result=edit_plan::detail::prepareCaptured(store,scope,std::move(batch),options,ids,
            places.size()==1?"Duplicate Clip":"Duplicate Clips");
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();result.requests.clear();}
    return result;
}
namespace {
OpRequest captureSplit(Store& store,const ClipSplit& split,std::int64_t firstId,
                       std::optional<std::int64_t> secondId,const edit::TimeMap& time,
                       double rate,CopyIds& ids,std::vector<OpRequest>* fades=nullptr) {
    auto first=split.first;
    auto second=split.second;
    if(second) {
        if(split.clipId==firstId || split.clipId==*secondId || firstId==*secondId)
            throw std::runtime_error("split needs three distinct clip identities");
        if(first.base!=second->base || (first.base!=0 && first.base!=1) || first.value<0 || second->value<=first.value)
            throw std::runtime_error("split needs ordered endpoints in one clock");
    }
    OpContext context{store,store.db()};
    auto image=captureDeleted(context,split.clipId);
    if(second) {
        const int base=static_cast<int>(detail::signedInteger(image.at("row").at("time_base")));
        first={base,coordinate(first,base,time)};
        second=TimePoint{base,coordinate(*second,base,time)};
        if(second->value<=first.value)throw std::runtime_error("split endpoints coincide in the clip's clock");
    }
    auto next=splitImage(store,image,firstId,first,time,rate,ids);
    std::optional<Payload> tail;
    if(second)tail=splitImage(store,next,*secondId,*second,time,rate,ids);
    edit::RowEdits plan(store.db());
    plan.set("clips",split.clipId,image.at("row"));
    retainDetails(plan,image);
    createImage(plan,next);
    if(tail)createImage(plan,*tail);
    if(fades) {
        edit_plan::detail::appendEdgeFades(*fades,image.at("row"),false,true,time,"Split Clip");
        edit_plan::detail::appendEdgeFades(*fades,next.at("row"),true,tail.has_value(),time,"Split Clip");
        if(tail)edit_plan::detail::appendEdgeFades(*fades,tail->at("row"),true,false,time,"Split Clip");
    }
    OpRequest request;
    request.opType="clip.split";
    request.payload={{"id",split.clipId},{"changes",plan.changes()}};
    request.label="Split Clip";
    request.targetKind="clip";request.targetId=split.clipId;
    return request;
}

PreparedEdit prepareOneSplit(Store& store,const ClipSplit& split,std::int64_t firstId,
                             std::optional<std::int64_t> secondId,const edit_plan::Options& options) {
    PreparedEdit result;
    try {
        validRate(options.referenceRate);Read read(store.db());expectedHead(store,result);
        result.sourceFile=filename(store);
        const edit::TimeMap time(store.db());
        CopyIds ids(store.db());
        std::vector<OpRequest> fades;
        result.requests.push_back(captureSplit(store,split,firstId,secondId,time,options.referenceRate,ids,
                                               options.policy.edgeFades?&fades:nullptr));
        for(auto& fade:fades)result.requests.push_back(std::move(fade));
        result.ok=true;
    } catch(const std::exception& exception){result.error=exception.what();}
    return result;
}
}
PreparedEdit prepareSplit(Store& store,std::int64_t sourceId,std::int64_t rightId,TimePoint point,double referenceRate) {
    return prepareSplit(store,sourceId,rightId,point,edit_plan::Options{referenceRate,{}});
}
PreparedEdit prepareSplit(Store& store,std::int64_t sourceId,std::int64_t rightId,TimePoint point,const edit_plan::Options& options) {
    return prepareOneSplit(store,{sourceId,point,{}},rightId,{},options);
}
PreparedEdit prepareSplit(Store& store,std::int64_t sourceId,std::int64_t middleId,std::int64_t rightId,
                          TimePoint begin,TimePoint end,double referenceRate) {
    return prepareSplit(store,sourceId,middleId,rightId,begin,end,edit_plan::Options{referenceRate,{}});
}
PreparedEdit prepareSplit(Store& store,std::int64_t sourceId,std::int64_t middleId,std::int64_t rightId,
                          TimePoint begin,TimePoint end,const edit_plan::Options& options) {
    return prepareOneSplit(store,{sourceId,begin,end},middleId,rightId,options);
}
PreparedSplits prepareSplits(Store& store,std::span<const ClipSplit> splits,double referenceRate) {
    return prepareSplits(store,splits,edit_plan::Options{referenceRate,{}});
}
PreparedSplits prepareSplits(Store& store,std::span<const ClipSplit> splits,const edit_plan::Options& options) {
    PreparedSplits result;
    const auto referenceRate=options.referenceRate;
    try {
        validRate(referenceRate);Read read(store.db());expectedHead(store,result.edit);
        result.edit.sourceFile=filename(store);
        const edit::TimeMap time(store.db());
        std::optional<CopyIds> ids(std::in_place,store.db());
        std::set<std::int64_t> seen;
        // Fades join the edit after the loop: a refusal re-reserves IDs from the split requests alone.
        std::vector<OpRequest> fades;
        for(const auto& split:splits) {
            try {
                if(!seen.insert(split.clipId).second)throw std::runtime_error("clip appears twice in the split selection");
                const auto firstId=ids->next("clips");
                std::optional<std::int64_t> secondId;
                if(split.second)secondId=ids->next("clips");
                std::vector<OpRequest> pieceFades;
                auto request=captureSplit(store,split,firstId,secondId,time,referenceRate,*ids,
                                          options.policy.edgeFades?&pieceFades:nullptr);
                result.edit.requests.push_back(std::move(request));
                for(auto& fade:pieceFades)fades.push_back(std::move(fade));
            } catch(const std::exception& exception){
                result.refused.push_back({split.clipId,exception.what()});
                // A refused split may have reserved the last available ID.
                // Carry only the actual insertions from accepted requests.
                ids.emplace(store.db());
                for(const auto& accepted:result.edit.requests)for(const auto& change:accepted.payload.at("changes")) {
                    const auto& table=change.at("table").get_ref<const std::string&>();
                    if(change.at("before").is_null() && !change.at("after").is_null() &&
                       std::string_view(edit::rowSpec(table).key)=="id")
                        ids->reserve(table,detail::signedInteger(change.at("id")));
                }
            }
        }
        if(result.edit.requests.empty()) {
            result.edit.error=result.refused.empty()?"split selection is empty":result.refused.front().error;
            return result;
        }
        if(result.edit.requests.size()>1)for(auto& request:result.edit.requests)request.label="Split Clips";
        for(auto& fade:fades) {
            fade.label=result.edit.requests.front().label;
            result.edit.requests.push_back(std::move(fade));
        }
        result.edit.ok=true;
    } catch(const std::exception& exception){result.edit.error=exception.what();}
    return result;
}
PreparedEdit prepareReverse(Store& store,std::span<const std::int64_t> clipIds,
    std::optional<std::pair<std::int64_t,std::int64_t>> range,double referenceRate) {
    return prepareReverse(store,clipIds,range,edit_plan::Options{referenceRate,{}});
}
PreparedEdit prepareReverse(Store& store,std::span<const std::int64_t> clipIds,
    std::optional<std::pair<std::int64_t,std::int64_t>> range,const edit_plan::Options& options) {
    PreparedEdit result;
    const auto referenceRate=options.referenceRate;
    try {
        std::vector<OpRequest> fades;
        validRate(referenceRate);
        if(clipIds.empty() || (range && (range->first<0 || range->second<=range->first)))
            throw std::runtime_error("Select audio clips or an audio time range to reverse");
        Read read(store.db());expectedHead(store,result);
        const edit::TimeMap time(store.db());edit::RowEdits plan(store.db());CopyIds ids(store.db());
        OpContext context{store,store.db()};std::set<std::int64_t> seen;
        for(const auto id:clipIds) {
            if(!seen.insert(id).second)continue;
            auto original=captureDeleted(context,id);
            Payload* selected=&original;
            std::optional<Payload> middle,tail;
            if(range) {
                const auto& row=original.at("row");
                const int base=static_cast<int>(detail::signedInteger(row.at("time_base")));
                const auto from=coordinate({0,range->first},base,time),to=coordinate({0,range->second},base,time);
                const auto begin=detail::signedInteger(row.at(base==0?"pos_ticks":"pos_ns"));
                const auto end=edit::addTime(begin,detail::signedInteger(row.at(base==0?"length_ticks":"length_ns")));
                if(from>=end || to<=begin || from>=to)continue;
                if(from>begin) {
                    middle=splitImage(store,original,ids.next("clips"),{base,from},time,referenceRate,ids);
                    selected=&*middle;
                }
                if(to<end)tail=splitImage(store,*selected,ids.next("clips"),{base,to},time,referenceRate,ids);
            }
            reverseImage(store,*selected,time,referenceRate);
            if(options.policy.edgeFades) {
                edit_plan::detail::appendEdgeFades(fades,original.at("row"),false,middle || tail,time,"Reverse Clip(s)");
                if(middle)edit_plan::detail::appendEdgeFades(fades,middle->at("row"),true,tail.has_value(),time,"Reverse Clip(s)");
                if(tail)edit_plan::detail::appendEdgeFades(fades,tail->at("row"),true,false,time,"Reverse Clip(s)");
            }
            plan.set("clips",id,original.at("row"));
            retainDetails(plan,original);
            if(middle)createImage(plan,*middle);
            else {
                plan.set("audio_clips",id,original.at("children").at("audio_clips")[0]);
                const auto& properties=original.at("children").at("clip_properties");
                if(!properties.empty())plan.set("clip_properties",id,properties[0]);
            }
            if(tail)createImage(plan,*tail);
        }
        packet(store,result,"arranger.splice","Reverse Clip(s)",clipIds.front(),plan);
        if(result.requests.empty()) {result.ok=false;result.error="No audio covers the selected range";}
        for(auto& fade:fades)result.requests.push_back(std::move(fade));
    } catch(const std::exception& exception){result.error=exception.what();}
    return result;
}
PreparedEdit prepareVolumeLevelMove(Store& store,std::span<const std::int64_t> clipIds,
                                    double deltaDb,bool gradeByTime) {
    PreparedEdit result;
    try {
        if(!std::isfinite(deltaDb))throw std::runtime_error("clip volume level move needs a finite dB delta");
        Read read(store.db());
        result.sourceFile=filename(store);
        expectedHead(store,result);
        if(clipIds.empty() || deltaDb==0.0) {
            result.ok=true;
            return result;
        }
        if(!tablePresent(store.db(),clip_volume::kTable))
            throw std::runtime_error("this project schema does not support clip volume envelopes");
        std::optional<edit::TimeMap> time;
        if(gradeByTime)time.emplace(store.db());
        struct Target {std::int64_t id=0,startNs=0,sourceStart=0;};
        std::vector<Target> targets;
        std::set<std::int64_t> seen;
        SQLite::Statement clip(store.db(),
            "SELECT c.kind,c.time_base,c.pos_ticks,c.pos_ns,COALESCE(a.src_start_frames,0) "
            "FROM clips c LEFT JOIN audio_clips a ON a.clip_id=c.id WHERE c.id=?");
        for(const auto id:clipIds) {
            if(!seen.insert(id).second)continue;
            clip.bind(1,id);
            if(!clip.executeStep() || clip.getColumn(0).getString()!="audio")
                throw std::runtime_error("clip volume level move requires selected audio clips");
            std::int64_t startNs=0;
            if(time) {
                const bool musical=clip.getColumn(1).getInt()==0;
                const auto position=clip.getColumn(musical?2:3);
                if(position.isNull())throw std::runtime_error("selected clip has no position in its clock");
                const auto start=position.getInt64();
                if(!musical)startNs=start;
                else if(start>=0)startNs=time->nanos(start);
                else startNs=-edit::nanosFromSeconds(
                    -static_cast<double>(start)*60.0/(textproj::kPPQ*time->bpmBefore(0)));
            }
            targets.push_back({id,startNs,clip.getColumn(4).getInt64()});
            clip.reset();
        }
        const auto [first,last]=std::minmax_element(targets.begin(),targets.end(),
            [](const Target& left,const Target& right){return left.startNs<right.startNs;});
        const auto distance=[](std::int64_t from,std::int64_t to) {
            return static_cast<std::uint64_t>(to)-static_cast<std::uint64_t>(from);
        };
        const auto timeSpan=distance(first->startNs,last->startNs);
        for(const auto& target:targets) {
            const double delta=timeSpan==0?deltaDb:std::lerp(0.0,deltaDb,
                static_cast<double>(distance(first->startNs,target.startNs))/static_cast<double>(timeSpan));
            if(delta==0.0)continue;
            const auto before=clip_volume::read(store,target.id);
            const auto after=clip_volume::moveLevel(before,delta,static_cast<double>(target.sourceStart));
            if(after==before)continue;
            auto request=clip_volume::set(target.id,after);
            request.label="Move Clip Volume";
            result.requests.push_back(std::move(request));
        }
        result.ok=true;
    } catch(const std::exception& exception) {
        result.error=exception.what();
        result.requests.clear();
    }
    return result;
}
namespace {
struct TimeEditLoop {
    std::optional<std::int64_t> rowId;
    Payload region;
    std::int64_t start, end;
};

std::optional<TimeEditLoop> captureTimeEditLoop(Store &store) {
    if (store.db().tableExists("extensions")) {
        if (const auto row = arranger_loop::loopRow(store.db())) {
            const auto region = arranger_loop::parseLoopData(*row);
            if (!region) throw std::runtime_error("stored loop region is invalid");
            return TimeEditLoop{detail::signedInteger(row->at("id")), *region,
                                detail::signedInteger(region->at("start")),
                                detail::signedInteger(region->at("end"))};
        }
    }
    SQLite::Statement row(store.db(), "SELECT value FROM session_state WHERE key='transport.loop'");
    if (row.executeStep()) {
        auto region = json_reader::parse(row.getColumn(0).getString());
        const auto start = detail::signedInteger(region.at("start"));
        const auto end = detail::signedInteger(region.at("end"));
        if (!region.at("on").is_boolean() || start < 0 || end <= start)
            throw std::runtime_error("stored loop region is invalid");
        region.erase("on");
        return TimeEditLoop{std::nullopt, std::move(region), start, end};
    }
    const auto settings = readTransportSettings(store);
    if (!settings.loopEnabled && !settings.punchIn && !settings.punchOut) return std::nullopt;
    const auto start = settings.loopStartTicks, end = settings.loopEndTicks;
    // Moving the active default authors a brace without changing the separate switches.
    return TimeEditLoop{std::nullopt, {{"start", start}, {"end", end}}, start, end};
}

void writeTimeEditLoop(SQLite::Database &db, edit::RowEdits &plan, CopyIds &ids,
                       const TimeEditLoop &loop, const Payload &region) {
    const auto id = loop.rowId ? *loop.rowId : ids.next("extensions");
    plan.set("extensions", id, arranger_loop::makeLoopRow(db, id, region));
}
// SC-537: each new edge's fade, measured again where its piece finally lies, on the tempo map the edit leaves.
void appendPlannedFades(SQLite::Database& db,edit::RowEdits& plan,const std::vector<OpRequest>& fades,std::vector<OpRequest>& requests) {
    if(fades.empty())return;
    engine::TempoMap tempo;std::set<std::int64_t> tempoIds;SQLite::Statement points(db,"SELECT id FROM tempo_map");
    while(points.executeStep())tempoIds.insert(points.getColumn(0).getInt64());
    for(const auto& change:plan.changes())if(change.at("table")=="tempo_map")tempoIds.insert(detail::signedInteger(change.at("id"))); // Paste Time adds points
    for(const auto id:tempoIds)if(const auto point=plan.current("tempo_map",id))
        tempo.events.push_back({detail::signedInteger(point->at("pos_ticks")),point->at("bpm").get<double>(),
            static_cast<int>(detail::signedInteger(point->at("curve"))),point->at("tension").is_null()?0.0:point->at("tension").get<double>()});
    std::ranges::sort(tempo.events,{},&engine::TempoEvent::posTicks);
    const edit::TimeMap time(std::move(tempo));
    for(const auto& fade:fades)if(const auto row=plan.current("clips",fade.targetId.value()))
        edit_plan::detail::appendEdgeFades(requests,*row,fade.payload.contains("in"),fade.payload.contains("out"),time,fade.label.c_str());
}

struct TempoRow {
    std::int64_t id=0,pos=0;
    double bpm=120.0,tension=0.0;
    int curve=0;
    Payload row;
};
bool isTempoRamp(const TempoRow& a,const TempoRow& b) noexcept {
    return (a.curve==1 || a.curve==2) && b.pos>a.pos && a.bpm!=b.bpm;
}
std::vector<TempoRow> readTempoRows(SQLite::Database& db,edit::RowEdits* plan=nullptr) {
    std::set<std::int64_t> ids;
    SQLite::Statement rows(db,"SELECT id FROM tempo_map ORDER BY pos_ticks,id");
    while(rows.executeStep())ids.insert(rows.getColumn(0).getInt64());
    if(plan)for(const auto& change:plan->changes())
        if(change.at("table")=="tempo_map")ids.insert(detail::signedInteger(change.at("id")));
    std::vector<TempoRow> out;
    for(const auto id:ids) {
        const auto row=plan?plan->current("tempo_map",id):edit::row(db,"tempo_map",id);
        if(!row)continue;
        out.push_back({id,detail::signedInteger(row->at("pos_ticks")),row->at("bpm").get<double>(),
                       row->at("tension").get<double>(),static_cast<int>(detail::signedInteger(row->at("curve"))),*row});
    }
    std::sort(out.begin(),out.end(),[](const TempoRow& a,const TempoRow& b) {
        return a.pos<b.pos || (a.pos==b.pos && a.id<b.id);
    });
    return out;
}
Payload makeTempoRow(SQLite::Database& db,std::int64_t id,std::int64_t pos,double bpm,int curve,double tension) {
    return edit::defaultRow(db,"tempo_map",{{"id",id},{"pos_ticks",pos},{"bpm",bpm},{"curve",curve},{"tension",tension}});
}
struct TempoPiece {
    std::int64_t pos=0;
    double bpm=120.0;
    int curve=0;
    double tension=0.0;
};
double tempoBezierParam(double x,double tension) noexcept {
    if(x<=0.0)return 0.0;
    if(x>=1.0)return 1.0;
    const double b=1.0+tension;
    const double disc=std::max(0.0,b*b-4.0*tension*x);
    const double denom=b+std::sqrt(disc);
    return denom>0.0?2.0*x/denom:0.0;
}
// An edited curve can only store a single tension per segment. Match the
// midpoint and subdivide if that would move the rest of the curve too far.
double fitTempoBezierTension(double u0,double u1,double tension) noexcept {
    constexpr auto bezier=static_cast<std::uint8_t>(engine::CurveShape::Bezier);
    const double y0=engine::curveShape(bezier,u0,tension);
    const double y1=engine::curveShape(bezier,u1,tension);
    const double span=y1-y0;
    if(!(std::abs(span)>1e-15))return 0.0;
    const double ym=(engine::curveShape(bezier,0.5*(u0+u1),tension)-y0)/span;
    const double s=0.5*(ym+0.5);
    const double denom=s*(1.0-s);
    if(!(denom>1e-15))return ym<0.5?1.0:-1.0;
    return std::clamp((0.5-s)/denom,-1.0,1.0);
}
double tempoBezierSubError(double u0,double u1,double tension,double fitted) noexcept {
    constexpr auto bezier=static_cast<std::uint8_t>(engine::CurveShape::Bezier);
    const double y0=engine::curveShape(bezier,u0,tension);
    const double y1=engine::curveShape(bezier,u1,tension);
    const double span=y1-y0;
    constexpr std::array<double,9> probes{0.05,0.15,0.25,0.35,0.65,0.75,0.85,0.95,0.99};
    double worst=0.0;
    for(const double f:probes) {
        const double approx=y0+span*engine::curveShape(bezier,f,fitted);
        const double exact=engine::curveShape(bezier,u0+(u1-u0)*f,tension);
        worst=std::max(worst,std::abs(approx-exact));
    }
    return worst;
}
void appendTempoBezierPieces(const TempoRow& left,const TempoRow& right,
                             std::int64_t segBegin,std::int64_t segEnd,int depth,
                             std::vector<TempoPiece>& out) {
    constexpr auto bezier=static_cast<std::uint8_t>(engine::CurveShape::Bezier);
    const double parentSpan=static_cast<double>(right.pos-left.pos);
    const double tension=std::isfinite(left.tension)?std::clamp(left.tension,-1.0,1.0):0.0;
    const double u0=std::clamp(static_cast<double>(segBegin-left.pos)/parentSpan,0.0,1.0);
    const double u1=std::clamp(static_cast<double>(segEnd-left.pos)/parentSpan,0.0,1.0);
    const double startBpm=engine::curveValue(left.bpm,right.bpm,u0,bezier,tension);
    const double fitted=fitTempoBezierTension(u0,u1,tension);
    constexpr double toleranceBpm=0.005;
    if(depth>=10 || segEnd-segBegin<=1 ||
       std::abs(right.bpm-left.bpm)*tempoBezierSubError(u0,u1,tension,fitted)<=toleranceBpm) {
        out.push_back({segBegin,startBpm,2,fitted});
        return;
    }
    const double s0=tempoBezierParam(u0,tension);
    const double s1=tempoBezierParam(u1,tension);
    const double sm=0.5*(s0+s1);
    const double um=std::clamp((1.0+tension)*sm-tension*sm*sm,u0,u1);
    const auto midTick=left.pos+static_cast<std::int64_t>(std::llround(um*parentSpan));
    if(midTick<=segBegin || midTick>=segEnd) {
        out.push_back({segBegin,startBpm,2,fitted});
        return;
    }
    appendTempoBezierPieces(left,right,segBegin,midTick,depth+1,out);
    appendTempoBezierPieces(left,right,midTick,segEnd,depth+1,out);
}
std::vector<TempoPiece> tempoRampPieces(const TempoRow& left,const TempoRow& right,
                                        std::int64_t segBegin,std::int64_t segEnd) {
    const double parentSpan=static_cast<double>(right.pos-left.pos);
    const double tension=left.curve==2 && std::isfinite(left.tension)?std::clamp(left.tension,-1.0,1.0):0.0;
    const double u0=std::clamp(static_cast<double>(segBegin-left.pos)/parentSpan,0.0,1.0);
    const double startBpm=engine::curveValue(left.bpm,right.bpm,u0,
        static_cast<std::uint8_t>(engine::CurveShape::Bezier),tension);
    if(left.curve!=2 || tension==0.0 || (segBegin==left.pos && segEnd==right.pos))
        return {{segBegin,startBpm,left.curve,left.curve==2?tension:0.0}};
    std::vector<TempoPiece> out;
    appendTempoBezierPieces(left,right,segBegin,segEnd,0,out);
    return out;
}
void insertTempoTime(SQLite::Database& db,edit::RowEdits& plan,CopyIds& ids,const edit::TimeMap& time,
                     std::int64_t atTicks,std::int64_t ticks) {
    const auto rows=readTempoRows(db,&plan);
    for(const auto& entry:rows) {
        if(entry.pos>=atTicks && entry.pos!=0) {
            auto moved=entry.row;
            moved["pos_ticks"]=edit::addTime(entry.pos,ticks);
            plan.set("tempo_map",entry.id,moved);
        }
    }
    if(atTicks==0) {
        if(rows.size()>=2 && rows[0].pos==0 && isTempoRamp(rows[0],rows[1])) {
            auto root=rows[0].row;
            root["curve"]=0;root["tension"]=0.0;
            plan.set("tempo_map",rows[0].id,root);
            const auto resumeId=ids.next("tempo_map");
            plan.set("tempo_map",resumeId,makeTempoRow(db,resumeId,ticks,rows[0].bpm,rows[0].curve,rows[0].tension));
        }
        return;
    }
    const auto rightIt=std::lower_bound(rows.begin(),rows.end(),atTicks,
        [](const TempoRow& entry,std::int64_t pos){return entry.pos<pos;});
    if(rightIt==rows.begin() || rightIt==rows.end())return;
    const auto& left=*(rightIt-1);
    const auto& right=*rightIt;
    if(!isTempoRamp(left,right))return;
    if(atTicks<right.pos) {
        const double midBpm=time.bpmAt(atTicks);
        const auto leftPieces=tempoRampPieces(left,right,left.pos,atTicks);
        for(std::size_t i=0;i<leftPieces.size();++i) {
            const auto& piece=leftPieces[i];
            if(i==0) {
                auto updated=left.row;
                updated["curve"]=piece.curve;
                updated["tension"]=piece.tension;
                plan.set("tempo_map",left.id,updated);
            } else {
                const auto knotId=ids.next("tempo_map");
                plan.set("tempo_map",knotId,makeTempoRow(db,knotId,piece.pos,piece.bpm,piece.curve,piece.tension));
            }
        }
        const auto holdId=ids.next("tempo_map");
        plan.set("tempo_map",holdId,makeTempoRow(db,holdId,atTicks,midBpm,0,0.0));
        const auto rightPieces=tempoRampPieces(left,right,atTicks,right.pos);
        for(const auto& piece:rightPieces) {
            const auto resumeId=ids.next("tempo_map");
            plan.set("tempo_map",resumeId,
                     makeTempoRow(db,resumeId,edit::addTime(piece.pos,ticks),piece.bpm,piece.curve,piece.tension));
        }
    } else {
        const auto holdId=ids.next("tempo_map");
        plan.set("tempo_map",holdId,makeTempoRow(db,holdId,atTicks,right.bpm,0,0.0));
    }
}
void deleteTempoTime(SQLite::Database& db,edit::RowEdits& plan,CopyIds& ids,const edit::TimeMap& time,
                     std::int64_t beginTicks,std::int64_t endTicks) {
    const auto rows=readTempoRows(db,&plan);
    const bool hasRamp=std::any_of(rows.begin(),rows.end(),[](const TempoRow& entry){return entry.curve!=0;});
    if(!hasRamp) {
        std::optional<std::int64_t> active;
        for(const auto& entry:rows)if(entry.pos<=endTicks)active=entry.id;
        for(const auto& entry:rows) {
            if(entry.pos>=beginTicks && entry.pos<endTicks && active!=entry.id)
                plan.set("tempo_map",entry.id,std::nullopt);
            else if(entry.pos>=beginTicks) {
                auto moved=entry.row;
                moved["pos_ticks"]=entry.pos>=endTicks?entry.pos-(endTicks-beginTicks):beginTicks;
                plan.set("tempo_map",entry.id,moved);
            }
        }
        return;
    }
    const auto beginRight=std::lower_bound(rows.begin(),rows.end(),beginTicks,
        [](const TempoRow& entry,std::int64_t pos){return entry.pos<pos;});
    const bool hasIncomingRamp=beginTicks>0 && beginRight!=rows.begin() && beginRight!=rows.end() &&
                               isTempoRamp(*(beginRight-1),*beginRight);
    const double incomingBpm=hasIncomingRamp?time.bpmBefore(beginTicks):0.0;
    const auto endRight=std::upper_bound(rows.begin(),rows.end(),endTicks,
        [](std::int64_t pos,const TempoRow& entry){return pos<entry.pos;});
    const bool exactEnd=endRight!=rows.begin() && (endRight-1)->pos==endTicks;
    const bool endInRamp=!exactEnd && endRight!=rows.begin() && endRight!=rows.end() &&
                         isTempoRamp(*(endRight-1),*endRight);
    const double afterBpm=exactEnd?(endRight-1)->bpm:endInRamp?time.bpmAt(endTicks):
                          endRight!=rows.begin()?(endRight-1)->bpm:
                          rows.empty()?120.0:rows.front().bpm;
    const int afterCurve=exactEnd?(endRight-1)->curve:endInRamp?(endRight-1)->curve:0;
    const double afterTension=exactEnd?(endRight-1)->tension:endInRamp?(endRight-1)->tension:0.0;
    std::optional<std::int64_t> reusedAtBegin;
    if(!exactEnd && beginTicks==0 && !rows.empty() && rows.front().pos==0)reusedAtBegin=rows.front().id;
    for(const auto& entry:rows) {
        if(entry.pos>=beginTicks && entry.pos<endTicks && reusedAtBegin!=entry.id)
            plan.set("tempo_map",entry.id,std::nullopt);
        else if(entry.pos>=endTicks) {
            auto moved=entry.row;
            moved["pos_ticks"]=entry.pos-(endTicks-beginTicks);
            plan.set("tempo_map",entry.id,moved);
        }
    }
    if(!exactEnd) {
        const bool interiorChanged=std::any_of(rows.begin(),rows.end(),[&](const TempoRow& entry) {
            return entry.pos>=beginTicks && entry.pos<endTicks;
        });
        if(endInRamp) {
            const auto outPieces=tempoRampPieces(*(endRight-1),*endRight,endTicks,endRight->pos);
            for(std::size_t i=0;i<outPieces.size();++i) {
                const auto& piece=outPieces[i];
                const auto pos=piece.pos-(endTicks-beginTicks);
                if(i==0 && reusedAtBegin) {
                    plan.set("tempo_map",*reusedAtBegin,
                             makeTempoRow(db,*reusedAtBegin,0,piece.bpm,piece.curve,piece.tension));
                } else {
                    const auto joinId=ids.next("tempo_map");
                    plan.set("tempo_map",joinId,
                             makeTempoRow(db,joinId,pos,piece.bpm,piece.curve,piece.tension));
                }
            }
        } else if(reusedAtBegin) {
            plan.set("tempo_map",*reusedAtBegin,makeTempoRow(db,*reusedAtBegin,0,afterBpm,afterCurve,afterTension));
        } else if(hasIncomingRamp || interiorChanged) {
            const auto joinId=ids.next("tempo_map");
            plan.set("tempo_map",joinId,makeTempoRow(db,joinId,beginTicks,afterBpm,afterCurve,afterTension));
        }
    }
    if(hasIncomingRamp) {
        const auto& left=*(beginRight-1);
        const auto& right=*beginRight;
        if(incomingBpm!=afterBpm) {
            if(beginTicks-1>left.pos) {
                const auto inPieces=tempoRampPieces(left,right,left.pos,beginTicks-1);
                for(std::size_t i=0;i<inPieces.size();++i) {
                    const auto& piece=inPieces[i];
                    if(i==0) {
                        auto updated=left.row;
                        updated["curve"]=piece.curve;
                        updated["tension"]=piece.tension;
                        plan.set("tempo_map",left.id,updated);
                    } else {
                        const auto knotId=ids.next("tempo_map");
                        plan.set("tempo_map",knotId,
                                 makeTempoRow(db,knotId,piece.pos,piece.bpm,piece.curve,piece.tension));
                    }
                }
                const auto capId=ids.next("tempo_map");
                // There can be only one point at the join. End the incoming
                // slope at the last surviving tick and hold to the jump.
                plan.set("tempo_map",capId,makeTempoRow(db,capId,beginTicks-1,time.bpmAt(beginTicks-1),0,0.0));
            } else {
                auto flat=left.row;
                flat["curve"]=0;flat["tension"]=0.0;
                plan.set("tempo_map",left.id,flat);
            }
        } else if(beginTicks<right.pos) {
            const auto inPieces=tempoRampPieces(left,right,left.pos,beginTicks);
            for(std::size_t i=0;i<inPieces.size();++i) {
                const auto& piece=inPieces[i];
                if(i==0) {
                    auto updated=left.row;
                    updated["curve"]=piece.curve;
                    updated["tension"]=piece.tension;
                    plan.set("tempo_map",left.id,updated);
                } else {
                    const auto knotId=ids.next("tempo_map");
                    plan.set("tempo_map",knotId,
                             makeTempoRow(db,knotId,piece.pos,piece.bpm,piece.curve,piece.tension));
                }
            }
        }
    }
}

PreparedEdit prepareInsertion(Store& store,std::int64_t atTicks,std::int64_t ticks,double referenceRate,
                              std::optional<std::int64_t> exactNanos,bool keepMeterAtStart=false,bool edgeFades=false) {
    PreparedEdit result;
    try {
        validRate(referenceRate);
        if(atTicks<0 || ticks<=0)throw std::runtime_error("Insert Silence needs a nonnegative start and positive length");
        (void)edit::addTime(atTicks,ticks);
        Read read(store.db());expectedHead(store,result);auto& db=store.db();
        edit::TimeMap time(db);edit::RowEdits plan(db);CopyIds ids(db);OpContext context{store,db};
        const auto atNs=time.nanos(atTicks);
        const auto gapNs=exactNanos?*exactNanos:edit::nanosFromSeconds(static_cast<double>(ticks)/textproj::kPPQ*60/time.bpmBefore(atTicks));
        if(gapNs<=0)throw std::runtime_error("Insert Silence is shorter than a nanosecond");
        std::vector<OpRequest> fades;
        SQLite::Statement clips(db,"SELECT id FROM clips WHERE 1" +
            engine::excludeSlotClips(db, "clips.id") + " ORDER BY id");
        while(clips.executeStep()) {
            const auto id=clips.getColumn(0).getInt64();auto core=*plan.current("clips",id);
            const int base=static_cast<int>(detail::signedInteger(core.at("time_base")));
            const char* position=base==0?"pos_ticks":"pos_ns";const char* length=base==0?"length_ticks":"length_ns";
            const auto at=base==0?atTicks:atNs,gap=base==0?ticks:gapNs;
            const auto first=detail::signedInteger(core.at(position));
            if(core.at(length).is_null())throw std::runtime_error("Insert Silence needs finite clip extents");
            const auto extent=detail::signedInteger(core.at(length));
            if(first<0 || extent<0)throw std::runtime_error("Insert Silence needs valid clip placement");
            const auto last=edit::addTime(first,extent);
            if(last<=at && first<at)continue;
            auto image=captureDeleted(context,id);
            if(first>=at) {
                freezeAudio(store,image,time,referenceRate);image["row"][position]=edit::addTime(first,gap);
            } else {
                auto right=splitImage(store,image,ids.next("clips"),{base,at},time,referenceRate,ids);
                if(edgeFades) {
                    edit_plan::detail::appendEdgeFades(fades,image.at("row"),false,true,time,"Insert Silence");
                    edit_plan::detail::appendEdgeFades(fades,right.at("row"),true,false,time,"Insert Silence");
                }
                right["row"][position]=edit::addTime(at,gap);createImage(plan,right);
            }
            plan.set("clips",id,image.at("row"));
            retainDetails(plan,image);
        }
        insertTempoTime(db,plan,ids,time,atTicks,ticks);
        for(const char* table:{"time_signature_map","key_map"}) {
            SQLite::Statement points(db,"SELECT id FROM "+std::string(table)+" WHERE pos_ticks>=? AND pos_ticks<>0 ORDER BY pos_ticks");
            points.bind(1,atTicks);
            while(points.executeStep()) {
                const auto id=points.getColumn(0).getInt64();auto point=*plan.current(table,id);
                const auto position=detail::signedInteger(point.at("pos_ticks"));
                if(keepMeterAtStart && position==atTicks && std::string_view(table)=="time_signature_map")continue;
                point["pos_ticks"]=edit::addTime(position,ticks);plan.set(table,id,point);
            }
        }
        SQLite::Statement markers(db,"SELECT id FROM markers ORDER BY id");
        while(markers.executeStep()) {
            const auto id=markers.getColumn(0).getInt64();auto row=*plan.current("markers",id);
            const bool musical=row.at("time_base")==0;
            const char* position=musical?"pos_ticks":"pos_ns";const char* length=musical?"length_ticks":"length_ns";
            const auto at=musical?atTicks:atNs,gap=musical?ticks:gapNs,first=detail::signedInteger(row.at(position));
            if(first>=at)row[position]=edit::addTime(first,gap);
            else if(!row.at(length).is_null() && edit::addTime(first,detail::signedInteger(row.at(length)))>at)
                row[length]=edit::addTime(detail::signedInteger(row.at(length)),gap);
            plan.set("markers",id,row);
        }
        SQLite::Statement sections(db,"SELECT id FROM arranger_sections ORDER BY id");
        while(sections.executeStep()) {
            const auto id=sections.getColumn(0).getInt64();auto row=*plan.current("arranger_sections",id);
            for(const char* endpoint:{"start_ticks","end_ticks"})
                if(detail::signedInteger(row.at(endpoint))>=atTicks)
                    row[endpoint]=edit::addTime(detail::signedInteger(row.at(endpoint)),ticks);
            plan.set("arranger_sections",id,row);
        }
        edit::insertAutomationTime(store,plan,ids,time,atTicks,ticks,atNs,gapNs,referenceRate);
        auto project=plan.current("project",1);
        if(project && detail::signedInteger(project->at("length_ticks"))>0 &&
           detail::signedInteger(project->at("length_ticks"))>=atTicks) {
            (*project)["length_ticks"]=edit::addTime(detail::signedInteger(project->at("length_ticks")),ticks);plan.set("project",1,project);
        }
        if (const auto loop = captureTimeEditLoop(store); loop && atTicks < loop->end) {
            auto region = loop->region;
            if (atTicks <= loop->start) region["start"] = edit::addTime(loop->start, ticks);
            region["end"] = edit::addTime(loop->end, ticks);
            writeTimeEditLoop(db, plan, ids, *loop, region);
        }
        packet(store,result,"arranger.splice","Insert Silence",0,plan);
        appendPlannedFades(db,plan,fades,result.requests);
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
} // namespace
PreparedEdit prepareInsertSilence(Store& store,std::int64_t atTicks,std::int64_t ticks,double referenceRate) {
    return prepareInsertion(store,atTicks,ticks,referenceRate,std::nullopt);
}
PreparedEdit prepareInsertSilence(Store& store,std::int64_t atTicks,std::int64_t ticks,const edit_plan::Options& options) {
    return prepareInsertion(store,atTicks,ticks,options.referenceRate,std::nullopt,false,options.policy.edgeFades);
}
PreparedEdit prepareCompleteFragmentaryBar(Store& store,std::int64_t atTicks,std::int64_t missingTicks,double referenceRate,bool edgeFades) {
    return prepareInsertion(store,atTicks,missingTicks,referenceRate,std::nullopt,true,edgeFades);
}

PreparedEdit prepareDeleteTime(Store& store,std::int64_t beginTicks,std::int64_t endTicks,double referenceRate) {
    return prepareDeleteTime(store,beginTicks,endTicks,edit_plan::Options{referenceRate,{}});
}
PreparedEdit prepareDeleteTime(Store& store,std::int64_t beginTicks,std::int64_t endTicks,const edit_plan::Options& options) {
    PreparedEdit result;
    const auto referenceRate=options.referenceRate;
    try {
        validRate(referenceRate);
        if(beginTicks<0 || endTicks<=beginTicks)throw std::runtime_error("Delete Time needs ordered nonnegative endpoints");
        Read read(store.db());expectedHead(store,result);auto& db=store.db();
        edit::TimeMap time(db);edit::RowEdits plan(db);CopyIds ids(db);
        const auto beginNs=time.nanos(beginTicks),endNs=time.nanos(endTicks);
        if(endNs<=beginNs)throw std::runtime_error("Delete Time is shorter than a nanosecond");
        auto collapse=[](std::int64_t value,std::int64_t begin,std::int64_t end) {
            if(value<0)throw std::runtime_error("Delete Time needs nonnegative placement");
            return value<begin?value:value>=end?value-(end-begin):begin;
        };
        std::vector<std::int64_t> tracks;
        SQLite::Statement trackRows(db,"SELECT id FROM tracks ORDER BY id");
        while(trackRows.executeStep())tracks.push_back(trackRows.getColumn(0).getInt64());
        // The same allocator spans trimming and relocation, including newly
        // created right pieces. No intermediate edit is committed.
        std::vector<OpRequest> fades;
        if(!tracks.empty())eraseRange(store,plan,ids,{tracks,{0,beginTicks},{0,endTicks}},time,referenceRate,ClipLaneScope::AllLanes,
                                      options.policy.edgeFades?&fades:nullptr);
        std::set<std::int64_t> candidates;
        SQLite::Statement clips(db,"SELECT id FROM clips WHERE 1" +
            engine::excludeSlotClips(db, "clips.id") + " ORDER BY id");
        while(clips.executeStep())candidates.insert(clips.getColumn(0).getInt64());
        for(const auto& change:plan.changes())if(change.at("table")=="clips" && !change.at("after").is_null())
            candidates.insert(detail::signedInteger(change.at("id")));
        const bool properties=db.tableExists("clip_properties");OpContext context{store,db};
        for(const auto id:candidates) {
            auto core=plan.current("clips",id);if(!core)continue;
            const int base=static_cast<int>(detail::signedInteger(core->at("time_base")));
            if(base!=0 && base!=1)throw std::runtime_error("Delete Time found an unknown clip clock");
            const char* position=base==0?"pos_ticks":"pos_ns";
            const char* length=base==0?"length_ticks":"length_ns";
            if(core->at(length).is_null() || detail::signedInteger(core->at(length))<0)
                throw std::runtime_error("Delete Time needs finite nonnegative clip extents");
            const auto first=detail::signedInteger(core->at(position)),begin=base==0?beginTicks:beginNs,end=base==0?endTicks:endNs;
            if(first<0)throw std::runtime_error("Delete Time needs nonnegative clip placement");
            if(first>=begin && first<end && detail::signedInteger(core->at(length))==0) {
                deleteImage(plan,captureDeleted(context,id));continue;
            }
            if(first<end)continue;
            Payload image={{"id",id},{"row",*core},{"children",Payload::object()}};
            for(const char* child:{"audio_clips","clip_playback_details","clip_warp_fade_domains","clip_properties"}) {
                image["children"][child]=Payload::array();
                if(std::string(child)=="clip_properties" && !properties)continue;
                if(const auto value=plan.current(child,id))image["children"][child].push_back(*value);
            }
            // Resolve the old source clock before changing its timeline origin.
            freezeAudio(store,image,time,referenceRate);
            image["row"][position]=first-(end-begin);plan.set("clips",id,image.at("row"));
            retainDetails(plan,image);
        }
        deleteTempoTime(db,plan,ids,time,beginTicks,endTicks);
        for(const char* table:{"time_signature_map","key_map"}) {
            std::vector<Payload> points;
            SQLite::Statement rows(db,"SELECT id FROM "+std::string(table)+" ORDER BY pos_ticks,id");
            while(rows.executeStep())points.push_back(*plan.current(table,rows.getColumn(0).getInt64()));
            std::optional<std::int64_t> active;
            for(const auto& point:points)if(detail::signedInteger(point.at("pos_ticks"))<=endTicks)
                active=detail::signedInteger(point.at("id"));
            for(auto point:points) {
                const auto id=detail::signedInteger(point.at("id")),position=detail::signedInteger(point.at("pos_ticks"));
                if(position>=beginTicks && position<endTicks && active!=id) {
                    if(std::string(table)=="key_map") {
                        SQLite::Statement degrees(db,"SELECT degree FROM key_map_degrees WHERE key_map_id=?");degrees.bind(1,id);
                        while(degrees.executeStep())plan.setKey("key_map_degrees",{{"key_map_id",id},{"degree",degrees.getColumn(0).getInt64()}},std::nullopt);
                        if(plan.current("key_map_tunings",id))plan.set("key_map_tunings",id,std::nullopt);
                    }
                    plan.set(table,id,std::nullopt);
                } else if(position>=beginTicks) {
                    point["pos_ticks"]=collapse(position,beginTicks,endTicks);plan.set(table,id,point);
                }
            }
        }
        SQLite::Statement markers(db,"SELECT id FROM markers ORDER BY id");
        while(markers.executeStep()) {
            const auto id=markers.getColumn(0).getInt64();auto row=*plan.current("markers",id);
            const auto base=detail::signedInteger(row.at("time_base"));
            if(base!=0 && base!=1)throw std::runtime_error("Delete Time found an unknown marker clock");
            const char* position=base==0?"pos_ticks":"pos_ns";const char* length=base==0?"length_ticks":"length_ns";
            const auto begin=base==0?beginTicks:beginNs,end=base==0?endTicks:endNs,first=detail::signedInteger(row.at(position));
            bool remove=false;
            if(row.at(length).is_null())remove=first>=begin && first<end;
            else {
                const auto extent=detail::signedInteger(row.at(length));
                if(extent<0)throw std::runtime_error("Delete Time found a negative marker span");
                const auto last=edit::addTime(first,extent),mapped=collapse(last,begin,end)-collapse(first,begin,end);
                remove=mapped==0 && first>=begin && last<=end;
                row[length]=mapped;
            }
            if(remove) {
                if(db.tableExists("marker_details") && plan.current("marker_details",id))plan.set("marker_details",id,std::nullopt);
                plan.set("markers",id,std::nullopt);
            } else {row[position]=collapse(first,begin,end);plan.set("markers",id,row);}
        }
        SQLite::Statement sections(db,"SELECT id FROM arranger_sections ORDER BY id");
        while(sections.executeStep()) {
            const auto id=sections.getColumn(0).getInt64();auto row=*plan.current("arranger_sections",id);
            const auto first=collapse(detail::signedInteger(row.at("start_ticks")),beginTicks,endTicks);
            const auto last=collapse(detail::signedInteger(row.at("end_ticks")),beginTicks,endTicks);
            if(last<=first) {
                SQLite::Statement chain(db,"SELECT id FROM arranger_chain WHERE section_id=?");chain.bind(1,id);
                while(chain.executeStep())plan.set("arranger_chain",chain.getColumn(0).getInt64(),std::nullopt);
                plan.set("arranger_sections",id,std::nullopt);
            } else {row["start_ticks"]=first;row["end_ticks"]=last;plan.set("arranger_sections",id,row);}
        }
        edit::deleteAutomationTime(store,plan,ids,time,beginTicks,endTicks,beginNs,endNs,referenceRate);
        if(auto project=plan.current("project",1);project && detail::signedInteger(project->at("length_ticks"))>0) {
            (*project)["length_ticks"]=collapse(detail::signedInteger(project->at("length_ticks")),beginTicks,endTicks);plan.set("project",1,project);
        }
        bool disableLoop = false;
        if (const auto loop = captureTimeEditLoop(store)) {
            const auto start = collapse(loop->start, beginTicks, endTicks);
            const auto end = collapse(loop->end, beginTicks, endTicks);
            const bool removed = end <= start;
            auto region = loop->region;
            region["start"] = start;
            region["end"] = removed ? edit::addTime(start, loop->end - loop->start) : end;
            if (region != loop->region)
                writeTimeEditLoop(db, plan, ids, *loop, region);
            disableLoop = removed;
        }
        packet(store,result,"arranger.splice","Delete Time",0,plan);
        appendPlannedFades(db,plan,fades,result.requests);
        if (disableLoop) {
            // Keep the existing positive brace and disable the switch only on the original edit.
            OpRequest disable;
            disable.opType = "transport.setLoopEnabled";
            disable.payload = {{"on", false}};
            disable.label = "Delete Time";
            result.requests.push_back(std::move(disable));
        }
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}

namespace {
enum class RangeCapture { Clipboard, Move };

RangeCopy copyRangeImpl(Store& store,const RangeSelection& selection,double referenceRate,ClipLaneScope scope,
                        std::optional<std::int64_t> lane={},std::span<const std::int64_t> selectedClips={},
                        bool copyClipEnvelopes=false,RangeCapture purpose=RangeCapture::Clipboard,
                        const edit::TimeMap* compClock=nullptr) {
    RangeCopy result;result.selection=selection;result.clearsRange=selectedClips.empty();
    try {
        validRange(selection);validRate(referenceRate);Read read(store.db());
        result.sourceFile=filename(store);
        std::optional<edit::TimeMap> storedClock;
        if(!compClock)storedClock.emplace(store.db());
        const auto& time=compClock?*compClock:*storedClock;
        CopyIds ids(store.db());OpContext context{store,store.db()};
        std::optional<edit::CaptureSchema> schema;
        for(std::size_t track=0;track<selection.tracks.size();++track) {
            SQLite::Statement clips(store.db(),clipRangeQuery(store.db(), scope));clips.bind(1,selection.tracks[track]);
            if (lane)
                clips.bind(2, *lane);
            while(clips.executeStep()) {
                const auto id=clips.getColumn(0).getInt64();
                if(!result.clearsRange && std::find(selectedClips.begin(),selectedClips.end(),id)==selectedClips.end())
                    continue;
                const auto root=*edit::row(store.db(),"clips",id);
                const int base=static_cast<int>(detail::signedInteger(root.at("time_base")));
                const char* position=base==0?"pos_ticks":"pos_ns";const char* length=base==0?"length_ticks":"length_ns";
                const auto begin=coordinate(selection.begin,base,time),end=coordinate(selection.end,base,time);
                const auto first=detail::signedInteger(root.at(position));
                if(result.clearsRange && first>=end)continue;
                if(root.at(length).is_null())throw std::runtime_error("copy range needs finite clip extents");
                const auto last=edit::addTime(first,detail::signedInteger(root.at(length)));
                if(result.clearsRange && last<=begin)continue;
                if (!schema) schema.emplace(store.db()).checkClipLinks(store.db());
                auto image=captureDeleted(context,id,&*schema);
                if (purpose == RangeCapture::Move) {
                    if (!root.at("alias_of").is_null() || !image.at("alias_links").empty())
                        throw std::runtime_error("Moving a time selection with linked clips is not supported.");
                } else {
                    detachPitchExtraction(image);
                }
                captureMediaKeys(store,image);
                freezeAudio(store,image,time,referenceRate);
                const bool cutIn=result.clearsRange && first<begin;
                const bool cutOut=result.clearsRange && last>end;
                if(cutIn)image=splitImage(store,image,ids.next("clips"),{base,begin},time,referenceRate,ids);
                if(cutOut)(void)splitImage(store,image,ids.next("clips"),{base,end},time,referenceRate,ids);
                image["cutIn"]=cutIn;image["cutOut"]=cutOut; // SC-537: a paste may fade these edges where they land
                image["row"][position]=detail::signedInteger(image.at("row").at(position))-begin;
                if(copyClipEnvelopes)
                    result.clipEnvelopes.push_back(edit::copyAutomationMaterial(store,time,selection.tracks[track],
                        {base,first},{base,last},referenceRate));
                if (!image.at("children").at("automation_data").empty()) edit::captureClipTargets(store,image);
                image["trackIndex"]=track;result.images.push_back(std::move(image));
            }
        }
        if(!result.clearsRange && result.images.size()!=selectedClips.size())
            throw std::runtime_error("A selected clip is no longer in the Arrangement.");
        result.ok=true;
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
void captureRangeEnvelopes(Store& store,RangeCopy& copy,const edit::TimeMap& time,double referenceRate) {
    for(const auto track:copy.selection.tracks)
        copy.envelopes.push_back(edit::copyAutomationMaterial(store,time,track,
            copy.selection.begin,copy.selection.end,referenceRate));
}
} // namespace
RangeCopy copyRange(Store& store,const RangeSelection& selection,double referenceRate) {
    return copyRange(store,selection,edit_plan::Options{referenceRate,{}});
}
RangeCopy copyRange(Store& store,const RangeSelection& selection,const edit_plan::Options& options) {
    RangeCopy result;
    try {
        Read read(store.db());
        result=copyRangeImpl(store,selection,options.referenceRate,ClipLaneScope::MainLane);
        if(result.ok && options.policy.automationFollowsClips) {
            const edit::TimeMap time(store.db());
            captureRangeEnvelopes(store,result,time,options.referenceRate);
        }
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
RangeCopy copySelectedClips(Store& store,const RangeSelection& selection,std::span<const std::int64_t> clips,
                            const edit_plan::Options& options) {
    if(clips.empty()) {
        RangeCopy result;result.error="Select clips to copy.";return result;
    }
    return copyRangeImpl(store,selection,options.referenceRate,ClipLaneScope::MainLane,{},clips,
                         options.policy.automationFollowsClips);
}
RangeCut prepareCutClips(Store& store,const RangeSelection& selection,std::span<const std::int64_t> clips,
                         const edit_plan::Options& options) {
    RangeCut result;
    try {
        Read read(store.db());result.copy=copySelectedClips(store,selection,clips,options);
        if(!result.copy.ok)throw std::runtime_error(result.copy.error);
        result.edit=edit_plan::prepareDelete(store,clips,options);
        for(auto& request:result.edit.requests)request.label="Cut Clips";
    } catch(const std::exception& exception){result.edit.error=exception.what();}
    return result;
}
RangeCut prepareCutRange(Store& store,const RangeSelection& selection,double referenceRate) {
    return prepareCutRange(store,selection,edit_plan::Options{referenceRate,{}});
}
RangeCut prepareCutRange(Store& store,const RangeSelection& selection,const edit_plan::Options& options) {
    RangeCut result;
    try {
        Read read(store.db());result.copy=copyRange(store,selection,options);
        if(!result.copy.ok)throw std::runtime_error(result.copy.error);
        result.edit=prepareDeleteRange(store,selection,options);
        for(auto& request:result.edit.requests)request.label="Cut Material";
    } catch(const std::exception& exception){result.edit.ok=false;result.edit.error=exception.what();}
    return result;
}
PreparedEdit prepareDeleteRange(Store& store,const RangeSelection& selection,double referenceRate,std::int64_t reserveClipId) {
    return prepareDeleteRange(store,selection,edit_plan::Options{referenceRate,{}},reserveClipId);
}
PreparedEdit prepareDeleteRange(Store& store,const RangeSelection& selection,const edit_plan::Options& options,std::int64_t reserveClipId) {
    PreparedEdit result;
    try {
        validRange(selection);Read read(store.db());CopyIds ids(store.db());ids.reserve("clips",reserveClipId);
        const auto clock=selection.begin.base==0?edit_plan::PlacementClock::Ticks:edit_plan::PlacementClock::Nanoseconds;
        const auto scope=edit_plan::materialScope(selection.tracks,clock,{selection.begin.value,selection.end.value});
        edit_plan::detail::PlacementBatch batch;
        for(const auto& lane:scope.targets) {
            batch.clear.push_back({lane,scope.bounds});
            if(options.policy.automationFollowsClips)
                batch.envelopes.push_back({lane.track,selection.begin,selection.end,Payload::array(),true});
        }
        result=edit_plan::detail::prepareCaptured(store,scope,std::move(batch),options,ids,"Delete Material");
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
MidiConsolidation prepareMidiConsolidation(Store& store, const RangeSelection& selection,
    std::span<const std::int64_t> picked, const edit_plan::Options& options) {
    MidiConsolidation result;
    try {
        validRange(selection);
        constexpr std::int64_t tickLimit = std::int64_t{1} << 50;
        if (selection.tracks.size() != 1 || selection.begin.base != 0 || selection.end.value > tickLimit)
            throw std::runtime_error("Consolidate currently needs a musical time range on one MIDI track.");
        const auto trackId = selection.tracks.front();
        auto& db = store.db();
        Read read(db);
        SQLite::Statement track(db, "SELECT kind FROM tracks WHERE id=?");
        track.bind(1, trackId);
        if (!track.executeStep() || (track.getColumn(0).getString() != "midi" &&
                                     track.getColumn(0).getString() != "instrument"))
            throw std::runtime_error("Consolidate currently supports MIDI tracks only.");
        CopyIds ids(db);
        const auto output = ids.next("clips");
        struct PositionedNote {
            notes::Record record;
            notes::NoteValues values;
        };
        struct CapturedClip {
            std::vector<PositionedNote> notes;
            Payload expression;
            Payload variations;
        };
        std::vector<CapturedClip> sources;
        std::set<std::uint64_t> reservedNoteIds;
        Payload commonProgram, commonScale, commonMemory, commonGroove;
        std::string name;
        OpContext context{store,db};
        edit::TimeMap time(db);
        SQLite::Statement clips(db, "SELECT id FROM clips WHERE track_id=? AND lane_id IS NULL" +
                                        engine::excludeSlotClips(db, "clips.id") + " ORDER BY pos_ticks,id");
        clips.bind(1, trackId);
        while (clips.executeStep()) {
            const auto id = clips.getColumn(0).getInt64();
            const auto row = *edit::row(db, "clips", id);
            const int base = static_cast<int>(detail::signedInteger(row.at("time_base")));
            const auto first = detail::signedInteger(row.at(base == 0 ? "pos_ticks" : "pos_ns"));
            const auto end = coordinate(selection.end, base, time);
            if (first >= end)
                continue;
            const auto length = detail::signedInteger(row.at(base == 0 ? "length_ticks" : "length_ns"));
            const auto last = edit::addTime(first, length);
            const auto begin = coordinate(selection.begin, base, time);
            if (last <= begin)
                continue;
            if (!picked.empty() && std::find(picked.begin(), picked.end(), id) == picked.end())
                throw std::runtime_error("Consolidate would cover an unselected clip.");
            if (base != 0 || length <= 0 || first < begin || last > end || row.at("kind") != "midi")
                throw std::runtime_error("Consolidate currently needs whole MIDI clips on the musical timeline.");
            const auto offset = detail::signedInteger(row.at("content_offset_ticks"));
            if (offset < -tickLimit || offset > tickLimit)
                throw std::runtime_error("MIDI clip source offset is outside the supported timeline.");
            const auto finish = edit::addTime(offset, length);
            if (detail::signedInteger(row.at("loop_enabled")) != 0) {
                const auto loopStart = detail::signedInteger(row.at("loop_start_ticks"));
                const auto& loopLength = row.at("loop_len_ticks");
                if (loopLength.is_null() || loopStart < 0 || loopStart > offset ||
                    finish > edit::addTime(loopStart, detail::signedInteger(loopLength)))
                    throw std::runtime_error("Consolidate cannot yet assign note IDs to repeated MIDI notes.");
            }
            auto image = captureDeleted(context, id);
            auto& sourceChildren = image.at("children");
            if (detail::signedInteger(row.at("muted")) != 0 || !row.at("alias_of").is_null() ||
                !image.at("alias_links").empty() || !sourceChildren.at("automation_data").empty() ||
                !sourceChildren.at("automation_segment_ranges").empty() || !sourceChildren.at("audio_clips").empty() ||
                !sourceChildren.at("clip_playback_details").empty() ||
                !sourceChildren.at("clip_warp_fade_domains").empty())
                throw std::runtime_error("Consolidate cannot yet combine muted, linked or specially configured clips.");
            // SC-362: ordinary MIDI clips now have a scale. Preserve a shared scale only.
            auto scale = sourceChildren.at("clip_properties");
            if (!scale.empty()) {
                auto& properties = scale.front();
                if (!properties.at("end_marker_ticks").is_null() || !properties.at("signature_numerator").is_null())
                    throw std::runtime_error("Consolidate cannot yet combine specially configured clips.");
                // Scale off leaves an otherwise empty row. Its memory lives in extensions.
                if (properties.at("scale_root").is_null())
                    scale.clear();
                else
                    properties["clip_id"] = output;
            }
            if (sources.empty())
                commonScale = std::move(scale);
            else if (commonScale != scale)
                throw std::runtime_error("Consolidate cannot combine clips with different scales.");
            // captureDeleted includes only the clip's advisory scale memory here.
            // Compare the choices without source row IDs or ownership.
            auto memory = sourceChildren.value("extensions", Payload::array());
            if (!memory.empty()) {
                memory.front()["scope_id"] = output;
                memory.front().erase("id");
            }
            if (sources.empty())
                commonMemory = std::move(memory);
            else if (commonMemory != memory)
                commonMemory.clear();
            // SC-56: a consolidated clip can send only one set of selectors.
            // Compare the optional rows under their destination ID, including
            // each NULL and the absence of a row when all three are unset.
            auto program = sourceChildren.value("midi_clip_programs", Payload::array());
            if (!program.empty()) program.front()["clip_id"] = output;
            if (sources.empty())
                commonProgram = std::move(program);
            else if (commonProgram != program)
                throw std::runtime_error("Consolidate cannot combine clips with different Bank, Sub-Bank or Program settings.");
            auto groove = sourceChildren.value("clip_grooves", Payload::array());
            if (!groove.empty()) groove.front()["clip_id"] = output;
            if (sources.empty())
                commonGroove = std::move(groove);
            else if (commonGroove != groove)
                throw std::runtime_error("Consolidate cannot combine MIDI clips with different grooves.");
            if (sources.empty())
                name = row.at("name").get<std::string>();
            auto& captured = sources.emplace_back();
            const auto& streams = sourceChildren.at("event_streams");
            if (streams.size() > 1 || (streams.size() == 1 && (streams[0].at("stream_kind") != "notes" ||
                !streams[0].at("channel").is_null() || !streams[0].at("controller").is_null())))
                throw std::runtime_error("Consolidate cannot yet merge MIDI controller or other event streams.");
            std::set<std::uint64_t> allSourceIds;
            std::set<std::uint64_t> keptSourceIds;
            if (!streams.empty()) {
                const auto& raw = streams[0].at("data").get_binary();
                std::string error;
                auto source = notes::detail::decodeNotes(std::as_bytes(std::span(raw.data(), raw.size())), error);
                if (!source)
                    throw std::runtime_error(error);
                if (notes::detail::streamVersion(*source) != 1 || !source->trailer.empty() ||
                    notes::detail::recordStride(*source) != notes::detail::notePrefixBytes)
                    throw std::runtime_error("Consolidate cannot merge extended MIDI note streams without losing data.");
                captured.notes.reserve(source->records.size());
                for (auto& record : source->records) {
                    auto note = notes::values(record, error);
                    if (!note)
                        throw std::runtime_error(error);
                    allSourceIds.insert(note->id);
                    const bool beforeWindow = note->start < offset &&
                        static_cast<std::uint64_t>(note->duration) <=
                            static_cast<std::uint64_t>(offset) - static_cast<std::uint64_t>(note->start);
                    if (beforeWindow || note->start >= finish)
                        continue;
                    if (note->start < offset || note->duration > finish - note->start)
                        throw std::runtime_error("Consolidate cannot yet trim notes at a source boundary.");
                    keptSourceIds.insert(note->id);
                    reservedNoteIds.insert(note->id);
                    note->start = (first - begin) + (note->start - offset);
                    captured.notes.push_back({std::move(record), *note});
                }
            }
            captured.expression = Payload::array();
            for (auto& expression : sourceChildren.at("note_expression")) {
                const auto noteId = notes::detail::expressionNoteId(detail::signedInteger(expression.at("note_id")));
                if (!allSourceIds.contains(noteId))
                    throw std::runtime_error("Consolidate found expression without its source note.");
                if (keptSourceIds.contains(noteId))
                    captured.expression.push_back(std::move(expression));
            }
            auto variations = sourceChildren.value("note_variations", Payload::array());
            captured.variations = Payload::array();
            for (auto& rowValue : variations) {
                const auto noteId = notes::detail::expressionNoteId(detail::signedInteger(rowValue.at("note_id")));
                if (!allSourceIds.contains(noteId))
                    throw std::runtime_error("Consolidate found a variation without its source note.");
                if (keptSourceIds.contains(noteId))
                    captured.variations.push_back(std::move(rowValue));
            }
        }
        if (sources.size() < 2 || (!picked.empty() && sources.size() != picked.size()))
            throw std::runtime_error("Select at least two whole MIDI clips on the same track.");

        auto children = Payload::object();
        auto expressions = Payload::array();
        if (!commonScale.empty())
            children["clip_properties"] = std::move(commonScale);
        if (!commonMemory.empty()) {
            commonMemory.front()["id"] = ids.next("extensions");
            children["extensions"] = std::move(commonMemory);
        }
        if (!commonProgram.empty())
            children["midi_clip_programs"] = std::move(commonProgram);
        if (!commonGroove.empty())
            children["clip_grooves"] = std::move(commonGroove);
        notes::Diff noteDiff;
        // Reserve every source ID before assigning any replacement. A note in
        // a later clip keeps its ID even if it is an early allocation candidate.
        std::set<std::uint64_t> seenNoteIds;
        std::int64_t nextGroup = 1;
        std::uint64_t nextNoteId = 1;
        for (auto& source : sources) {
            std::map<std::uint64_t, std::uint64_t> remapped;
            for (auto& note : source.notes) {
                if (!seenNoteIds.insert(note.values.id).second) {
                    while (!reservedNoteIds.insert(nextNoteId).second) {
                        if (nextNoteId == std::numeric_limits<std::uint64_t>::max())
                            throw std::runtime_error("Consolidate ran out of MIDI note IDs.");
                        ++nextNoteId;
                    }
                    remapped.emplace(note.values.id, nextNoteId);
                    note.values.id = nextNoteId;
                }
                std::string error;
                auto placed = notes::withValues(note.record, note.values, error);
                if (!placed)
                    throw std::runtime_error(error);
                noteDiff.added.push_back(std::move(*placed));
            }
            for (auto& expression : source.expression) {
                const auto original = notes::detail::expressionNoteId(detail::signedInteger(expression.at("note_id")));
                if (const auto found = remapped.find(original); found != remapped.end())
                    expression["note_id"] = notes::detail::expressionSqlId(found->second);
                expression["id"] = ids.next("note_expression");
                expression["clip_id"] = output;
                expressions.push_back(std::move(expression));
            }
            // Group numbers are local to one source, even for literal copies.
            std::map<std::int64_t,std::int64_t> groups;
            for (auto& variation : source.variations) {
                const auto original = notes::detail::expressionNoteId(detail::signedInteger(variation.at("note_id")));
                if (const auto found = remapped.find(original); found != remapped.end())
                    variation["note_id"] = notes::detail::expressionSqlId(found->second);
                if (!variation.at("group_id").is_null()) {
                    const auto [it, inserted] = groups.emplace(detail::signedInteger(variation.at("group_id")),nextGroup);
                    if (inserted) ++nextGroup;
                    variation["group_id"] = it->second;
                }
                variation["id"] = ids.next("note_variations");
                variation["clip_id"] = output;
                children["note_variations"].push_back(std::move(variation));
            }
        }
        if (!expressions.empty())
            children["note_expression"] = std::move(expressions);
        if (!noteDiff.added.empty()) {
            const auto combined = notes::detail::planRecords(notes::detail::emptyNotes(), noteDiff);
            if (!combined.ok || !combined.changed)
                throw std::runtime_error(combined.error);
            std::vector<std::uint8_t> bytes;
            bytes.reserve(combined.bytes.size());
            for (const auto byte : combined.bytes)
                bytes.push_back(std::to_integer<std::uint8_t>(byte));
            children["event_streams"] = Payload::array({edit::defaultRow(db, "event_streams", {
                {"id",ids.next("event_streams")},{"clip_id",output},{"stream_kind","notes"},
                {"data",Payload::binary(std::move(bytes))},
            })});
        }
        const auto begin = selection.begin.value, end = selection.end.value;
        auto row = edit::defaultRow(db, "clips", {{"id",output},{"track_id",trackId},{"kind","midi"},
            {"name",name.empty() ? std::string("Consolidated MIDI") : std::move(name)},
            {"time_base",0},{"pos_ticks",begin},{"length_ticks",end-begin}});
        edit_plan::detail::PlacementBatch batch;
        batch.incoming.push_back({{"id",output},{"row",std::move(row)},{"children",std::move(children)},
                                  {"alias_links",Payload::array()}});
        const auto scope = edit_plan::materialScope(selection.tracks, edit_plan::PlacementClock::Ticks, {begin,end});
        result.edit = edit_plan::detail::prepareCaptured(store, scope, std::move(batch), options, ids, "Consolidate");
        if (result.edit.ok)
            result.clip = output;
    } catch (const std::exception& error) {
        result.edit.error = error.what();
    }
    return result;
}
PreparedEdit prepareAudioDropReplacement(Store& store,std::int64_t track,TimePoint begin,TimePoint end,
                                         const edit_plan::Options& options,std::int64_t lastIncomingId) {
    PreparedEdit result;
    try {
        if(options.policy.deleteOverlaps && begin.value!=end.value) {
            const RangeSelection range{{track},begin,end};
            validRange(range);
            Read read(store.db());
            const edit::TimeMap time(store.db());
            const auto first=coordinate(begin,1,time),last=coordinate(end,1,time);
            SQLite::Statement clips(store.db(),
                "SELECT time_base,COALESCE(pos_ticks,pos_ns),COALESCE(length_ticks,length_ns) "
                "FROM clips WHERE track_id=? AND lane_id IS NULL" + engine::excludeSlotClips(store.db(), "clips.id"));
            clips.bind(1,track);
            while(clips.executeStep()) {
                const auto base=clips.getColumn(0).getInt();
                const auto start=clips.getColumn(1).getInt64();
                const auto physical=[&](std::int64_t value){
                    return base==1?static_cast<long double>(value):std::round(static_cast<long double>(time.seconds(value))*1e9L);
                };
                if(physical(start)>=static_cast<long double>(last))continue;
                const auto length=clips.getColumn(2);
                if(length.isNull() || (length.getInt64()>0 &&
                    physical(edit::addTime(start,length.getInt64()))>static_cast<long double>(first))) {
                    // Only an actual overlap invokes the planner. Other
                    // imports keep their usual policy and admission path.
                    return prepareDeleteRange(store,range,options,lastIncomingId);
                }
            }
        }
        result.ok=true;
    } catch(const std::exception& error) {result.error=error.what();}
    return result;
}
PreparedEdit preparePasteRange(Store& store,const RangeCopy& copy,const std::vector<std::int64_t>& tracks,
                                TimePoint at,double referenceRate,bool insertTime,bool edgeFades) {
    if(!insertTime){edit_plan::Options options{referenceRate,{}};options.policy.edgeFades=edgeFades;return preparePasteRange(store,copy,tracks,at,options);}
    PreparedEdit result;
    try {
        if(!copy.ok)throw std::runtime_error(copy.error);
        if(!copy.clearsRange)throw std::runtime_error("Paste Time requires a time selection, not picked clips");
        validRange(copy.selection);validRate(referenceRate);Read read(store.db());expectedHead(store,result);
        if(copy.sourceFile!=filename(store))throw std::runtime_error("range clipboard belongs to a different project");
        if(tracks.size()!=copy.selection.tracks.size())throw std::runtime_error("paste needs one destination for each copied track");
        edit::TimeMap time(store.db());edit::RowEdits plan(store.db());CopyIds ids(store.db());
        const auto begin=coordinate(at,copy.selection.begin.base,time);
        const auto span=copy.selection.end.value-copy.selection.begin.value;
        RangeSelection destination{tracks,{copy.selection.begin.base,begin},{copy.selection.begin.base,edit::addTime(begin,span)}};
        validRange(destination);std::vector<OpRequest> fades; // SC-537: measured when the plan is complete
        if(insertTime) {
            if(copy.selection.begin.base!=0)throw std::runtime_error("Paste Time requires a musical time selection");
            const auto insertion=prepareInsertion(store,begin,span,referenceRate,std::nullopt,false,edgeFades);
            if(!insertion.ok)throw std::runtime_error(insertion.error);
            for(const auto& request:insertion.requests)if(request.opType=="clip.setFades")fades.push_back(request);
            else for(const auto& change:request.payload.at("changes")) {
                const auto table=change.at("table").get<std::string>();const auto id=detail::signedInteger(change.at("id"));
                plan.set(table,id,change.at("after").is_null()?std::optional<Payload>{}:std::optional<Payload>{change.at("after")});
                if(!change.at("after").is_null() && std::string(edit::rowSpec(table).key)=="id")ids.reserve(table,id);
            }
        } else eraseRange(store,plan,ids,destination,time,referenceRate,ClipLaneScope::MainLane);
        // Range clipping can assign an identity above every stored clip.
        // Reserve those clipboard identities as well as live/insertion ids.
        for(const auto& image:copy.images)ids.reserve("clips",detail::signedInteger(image.at("id")));
        for(const auto& original:copy.images) {
            verifyMediaKeys(store,original);
            auto image=cloneForPaste(store.db(),original,ids.next("clips"),ids,false,result.notice);
            const auto index=original.at("trackIndex").get<std::size_t>();
            if(index>=tracks.size())throw std::runtime_error("clipboard track offset is invalid");
            auto& core=image["row"];const int base=static_cast<int>(detail::signedInteger(core.at("time_base")));
            const char* position=base==0?"pos_ticks":"pos_ns";
            core[position]=edit::addTime(coordinate(at,base,time),detail::signedInteger(core.at(position)));
            core["track_id"]=tracks[index];core["lane_id"]=nullptr; // source comp lanes do not belong to a destination track
            createImage(plan,image);
            if(edgeFades)edit_plan::detail::appendEdgeFades(fades,core,original.value("cutIn",false),original.value("cutOut",false),time,"");
        }
        packet(store,result,"arranger.splice",insertTime?"Paste Time":"Paste Material",0,plan);
        for(auto& fade:fades)fade.label="Paste Time";
        appendPlannedFades(store.db(),plan,fades,result.requests);
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
namespace {
PreparedEdit prepareRangePlacement(Store& store,const RangeCopy& copy,const std::vector<std::int64_t>& tracks,
                                   TimePoint at,const edit_plan::Options& options,bool move,
                                   const char* placementLabel=nullptr,const edit::TimeMap* compClock=nullptr) {
    PreparedEdit result;
    try {
        if(!copy.ok)throw std::runtime_error(copy.error);
        validRange(copy.selection);validRate(options.referenceRate);Read read(store.db());
        if(copy.sourceFile!=filename(store))throw std::runtime_error("range clipboard belongs to a different project");
        if(tracks.size()!=copy.selection.tracks.size())throw std::runtime_error("paste needs one destination for each copied track");
        std::optional<edit::TimeMap> storedClock;
        if(!compClock)storedClock.emplace(store.db());
        const auto& time=compClock?*compClock:*storedClock;
        CopyIds ids(store.db());
        const auto base=copy.selection.begin.base;
        const auto begin=coordinate(at,base,time),end=edit::addTime(begin,copy.selection.end.value-copy.selection.begin.value);
        RangeSelection destination{tracks,{base,begin},{base,end}};validRange(destination);
        std::set<std::int64_t> scopeTracks;
        edit_plan::detail::PlacementBatch batch;
        if(copy.clearsRange) {
            scopeTracks.insert(tracks.begin(),tracks.end());
            batch.sourceTracks=copy.selection.tracks;
        }
        const auto beginNs=coordinate({base,begin},1,time),endNs=coordinate({base,end},1,time);
        const auto sourceBeginNs=coordinate(copy.selection.begin,1,time),sourceEndNs=coordinate(copy.selection.end,1,time);
        if(endNs<=beginNs || sourceEndNs<=sourceBeginNs)throw std::runtime_error("range paste span collapses in physical time");
        // A linear image can extend past the musical range at a faster tempo.
        // Admit each complete image. Only a time selection clears the gaps.
        auto scopeBegin=std::min(beginNs,sourceBeginNs),scopeEnd=std::max(endNs,sourceEndNs);
        // Clear source envelopes before placing destinations, which may overlap them.
        if(move)
            for(const auto track:copy.selection.tracks) {
                batch.clear.push_back({{track,std::nullopt},{sourceBeginNs,sourceEndNs}});
                if(options.policy.automationFollowsClips)
                    batch.envelopes.push_back({track,copy.selection.begin,copy.selection.end,Payload::array()});
            }
        if(copy.clearsRange) {
            for(std::size_t index=0;index<tracks.size();++index) {
                batch.clear.push_back({{tracks[index],std::nullopt},{beginNs,endNs}});
                if(index<copy.envelopes.size())
                    batch.envelopes.push_back({tracks[index],{base,begin},{base,end},copy.envelopes[index]});
            }
        }
        for(const auto& image:copy.images)ids.reserve("clips",detail::signedInteger(image.at("id")));
        std::string notice;
        for(std::size_t imageIndex=0;imageIndex<copy.images.size();++imageIndex) {
            const auto& original=copy.images[imageIndex];
            verifyMediaKeys(store,original);
            auto image=cloneForPaste(store.db(),original,ids.next("clips"),ids,false,notice,
                                     move ? ClonePurpose::SplitPiece : ClonePurpose::Independent);
            const auto index=original.at("trackIndex").get<std::size_t>();
            if(index>=tracks.size())throw std::runtime_error("clipboard track offset is invalid");
            auto& row=image["row"];const auto native=static_cast<int>(detail::signedInteger(row.at("time_base")));
            const char* position=native==0?"pos_ticks":"pos_ns";
            row[position]=edit::addTime(coordinate(at,native,time),detail::signedInteger(row.at(position)));
            if(options.policy.edgeFades)edit_plan::detail::writeEdgeFades(image,original.value("cutIn",false),original.value("cutOut",false),time);
            const auto first=detail::signedInteger(row.at(position));
            const auto last=edit::addTime(first,detail::signedInteger(row.at(native==0?"length_ticks":"length_ns")));
            scopeBegin=std::min(scopeBegin,coordinate({native,first},1,time));
            scopeEnd=std::max(scopeEnd,coordinate({native,last},1,time));
            if(!copy.clearsRange) {
                scopeTracks.insert(tracks[index]);
                batch.sourceTracks.push_back(copy.selection.tracks[index]);
                if(imageIndex<copy.clipEnvelopes.size())
                    batch.envelopes.push_back({tracks[index],{native,first},{native,last},copy.clipEnvelopes[imageIndex]});
            }
            row["track_id"]=tracks[index];row["lane_id"]=nullptr;batch.incoming.push_back(std::move(image));
        }
        for(const auto track:batch.sourceTracks)
            if(detail::captureRow(store.db(),"tracks","id",track))scopeTracks.insert(track);
        const std::vector<std::int64_t> literals(scopeTracks.begin(),scopeTracks.end());
        const auto scope=edit_plan::materialScope(literals,edit_plan::PlacementClock::Nanoseconds,{scopeBegin,scopeEnd});
        const char* label=placementLabel?placementLabel:(move?"Move Material":"Paste Material");
        result=edit_plan::detail::prepareCaptured(store,scope,std::move(batch),options,ids,label,compClock);
        result.notice=std::move(notice);
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
} // namespace
PreparedEdit preparePasteRange(Store& store,const RangeCopy& copy,const std::vector<std::int64_t>& tracks,
                                TimePoint at,const edit_plan::Options& options) {
    return prepareRangePlacement(store,copy,tracks,at,options,false);
}
PreparedEdit prepareMoveRange(Store& store,const RangeSelection& selection,TimePoint at,const edit_plan::Options& options) {
    PreparedEdit result;
    try {
        validRange(selection);validRate(options.referenceRate);Read read(store.db());
        const edit::TimeMap time(store.db());
        if(coordinate(at,selection.begin.base,time)!=selection.begin.value) {
            auto copy=copyRangeImpl(store,selection,options.referenceRate,ClipLaneScope::MainLane,{}, {},
                                    false,RangeCapture::Move);
            if(!copy.ok)throw std::runtime_error(copy.error);
            if(!copy.images.empty()) {
                if(options.policy.automationFollowsClips)
                    captureRangeEnvelopes(store,copy,time,options.referenceRate);
                return prepareRangePlacement(store,copy,selection.tracks,at,options,true);
            }
        }
        result.sourceFile=filename(store);result.ok=true;
    } catch(const std::exception& exception){result.error=exception.what();}
    return result;
}
PreparedEdit prepareTakeToMain(Store& store,std::int64_t track,std::int64_t lane,TimePoint begin,TimePoint end,
                               double referenceRate,bool edgeFades) {
    try {
        Read read(store.db());
        const auto row = edit::row(store.db(), "lanes", lane);
        if (!row || row->at("kind") != "take" || row->at("track_id") != track)
            throw std::runtime_error("the take lane is no longer on this track");
        const auto trackRow = detail::captureRow(store.db(), "tracks", "id", track);
        if (!trackRow)
            throw std::runtime_error("the take lane's track no longer exists");
        const auto trackKind = trackRow->at("kind").get<std::string>();
        if(begin.base==end.base && begin.value>end.value)std::swap(begin,end);
        const RangeSelection selection{{track}, begin, end};
        const edit::TimeMap clock(store.db(),edit::TimeMap::Prelude::Playback);
        const auto copy = copyRangeImpl(store,selection,referenceRate,ClipLaneScope::OneTake,lane,{},false,
                                       RangeCapture::Clipboard,&clock);
        if (!copy.ok)
            throw std::runtime_error(copy.error);
        if (copy.images.empty())
            throw std::runtime_error("the selected take range has no clips");
        for (const auto& image : copy.images) {
            const auto clipKind = image.at("row").at("kind").get<std::string>();
            if ((trackKind == "audio" && clipKind != "audio") ||
                ((trackKind == "midi" || trackKind == "instrument") && clipKind != "midi"))
                throw std::runtime_error("the take clip does not match the track kind");
        }
        edit_plan::Options options{referenceRate, {}};
        options.policy.automationFollowsClips = false;
        options.policy.edgeFades = edgeFades;
        return prepareRangePlacement(store,copy,selection.tracks,begin,options,false,
                                     "Copy Selection to Main Lane",&clock);
    } catch (const std::exception& error) {
        PreparedEdit refused;
        refused.error = error.what();
        return refused;
    }
}
PreparedEdit prepareChooseTake(Store& store,std::int64_t takeClip,double referenceRate,bool edgeFades) {
    try {
        Read read(store.db());
        const auto row=edit::row(store.db(),"clips",takeClip);
        if(!row || row->at("lane_id").is_null() || row->at("kind")!="audio")
            throw std::runtime_error("choose an audio clip on a take lane");
        const int base=static_cast<int>(detail::signedInteger(row->at("time_base")));
        const auto begin=detail::signedInteger(row->at(base==0?"pos_ticks":"pos_ns"));
        const auto end=edit::addTime(begin,detail::signedInteger(row->at(base==0?"length_ticks":"length_ns")));
        const auto track=detail::signedInteger(row->at("track_id"));
        const auto lane=detail::signedInteger(row->at("lane_id"));
        const edit_plan::EditScope scope{base==0?edit_plan::PlacementClock::Ticks:edit_plan::PlacementClock::Nanoseconds,
            {{track,std::nullopt},{track,lane}},{begin,end},edit_plan::Domains::Clips};
        edit_plan::Options options{referenceRate,{}};
        options.policy.edgeFades=edgeFades;
        return edit_plan::prepareCompTake(store,scope,takeClip,options);
    } catch(const std::exception& error) {
        PreparedEdit refused;
        refused.error=error.what();
        return refused;
    }
}
PreparedEdit prepareDuplicateRange(Store& store,const RangeSelection& selection,const edit_plan::Options& options) {
    try {
        Read read(store.db());const auto copy=copyRange(store,selection,options);
        auto result=preparePasteRange(store,copy,selection.tracks,selection.end,options);
        if(result.ok && !result.requests.empty())result.requests[0].label="Duplicate Material";
        return result;
    } catch(const std::exception& exception){PreparedEdit result;result.error=exception.what();return result;}
}
PreparedEdit prepareDuplicateRange(Store& store,const RangeSelection& selection,double referenceRate,bool insertTime) {
    if(!insertTime)return prepareDuplicateRange(store,selection,edit_plan::Options{referenceRate,{}});
    try {
        Read read(store.db());const auto copy=copyRangeImpl(store,selection,referenceRate,ClipLaneScope::MainLane);
        auto result=preparePasteRange(store,copy,selection.tracks,selection.end,referenceRate,insertTime);
        if(result.ok && !result.requests.empty())result.requests[0].label=insertTime?"Duplicate Time":"Duplicate Material";
        return result;
    } catch(const std::exception& exception){PreparedEdit result;result.error=exception.what();return result;}
}
namespace {
Payload mapImage(Store& store,const char* table,const Payload& row,bool exists=true) {
    Payload result={{"table",table},{"row",row},{"tuning",nullptr},{"degrees",Payload::array()}};
    if(std::string(table)!="key_map" || !exists)return result;
    const auto id=detail::signedInteger(row.at("id"));
    if(auto tuning=edit::row(store.db(),"key_map_tunings",id)) {
        result["tuning"]=*tuning;
        SQLite::Statement degrees(store.db(),"SELECT degree FROM key_map_degrees WHERE key_map_id=? ORDER BY degree");degrees.bind(1,id);
        while(degrees.executeStep())result["degrees"].push_back(*edit::rowKey(store.db(),"key_map_degrees",{{"key_map_id",id},{"degree",degrees.getColumn(0).getInt64()}}));
    }
    return result;
}
Payload mapContext(Store& store,const char* table,std::int64_t position) {
    SQLite::Statement context(store.db(),"SELECT id FROM "+std::string(table)+" WHERE pos_ticks<=? ORDER BY pos_ticks DESC,id DESC LIMIT 1");context.bind(1,position);
    if(context.executeStep())return mapImage(store,table,*edit::row(store.db(),table,context.getColumn(0).getInt64()));
    Payload defaults={{"id",1},{"pos_ticks",0}};
    if(std::string(table)=="tempo_map")defaults["bpm"]=120.0;
    else if(std::string(table)=="time_signature_map"){defaults["numerator"]=4;defaults["denominator"]=4;}
    else defaults["root"]=0;
    return mapImage(store,table,edit::defaultRow(store.db(),table,defaults),false);
}
Payload tuningKey(Store& store,std::int64_t id) {
    auto row=detail::captureRow(store.db(),"tuning_systems","id",id);
    if(!row)throw std::runtime_error("copied time has a missing tuning");
    Payload key={{"row",*row},{"degrees",Payload::array()}};
    SQLite::Statement degrees(store.db(),"SELECT degree FROM tuning_degrees WHERE tuning_id=? ORDER BY degree");degrees.bind(1,id);
    while(degrees.executeStep())key["degrees"].push_back(*detail::captureRowKey(store.db(),"tuning_degrees",{{"tuning_id",id},{"degree",degrees.getColumn(0).getInt64()}}));
    return key;
}
void clearKeyBinding(Store& store,edit::RowEdits& plan,std::int64_t id) {
    SQLite::Statement degrees(store.db(),"SELECT degree FROM key_map_degrees WHERE key_map_id=?");degrees.bind(1,id);
    while(degrees.executeStep())plan.setKey("key_map_degrees",{{"key_map_id",id},{"degree",degrees.getColumn(0).getInt64()}},std::nullopt);
    if(plan.current("key_map_tunings",id))plan.set("key_map_tunings",id,std::nullopt);
}
void placeMap(edit::RowEdits& plan,const Payload& image,std::int64_t id,std::int64_t position) {
    const auto table=image.at("table").get<std::string>();auto row=image.at("row");row["id"]=id;row["pos_ticks"]=position;
    plan.set(table,id,row);
    if(table=="key_map" && !image.at("tuning").is_null()) {
        auto binding=image.at("tuning");binding["key_map_id"]=id;plan.set("key_map_tunings",id,binding);
        for(auto degree:image.at("degrees")) {
            degree["key_map_id"]=id;plan.setKey("key_map_degrees",{{"key_map_id",id},{"degree",degree.at("degree")}},degree);
        }
    }
}
void mergePrepared(edit::RowEdits& plan,CopyIds& ids,const PreparedEdit& prepared,std::vector<OpRequest>& fades) {
    if(!prepared.ok)throw std::runtime_error(prepared.error);
    for(const auto& request:prepared.requests) {
        if(request.opType=="clip.setFades"){fades.push_back(request);continue;} // SC-537: measured when the plan is complete
        for(const auto& change:request.payload.at("changes")) {
            const auto table=change.at("table").get<std::string>();const auto& key=change.at("id");const auto& value=change.at("after");
            const std::optional<Payload> after=value.is_null()?std::optional<Payload>{}:std::optional<Payload>{value};
            if(key.is_object())plan.setKey(table,key,after);else plan.set(table,detail::signedInteger(key),after);
            if(after && std::string(edit::rowSpec(table).key)=="id")ids.reserve(table,detail::signedInteger(after->at("id")));
        }
    }
}
}
TimeCopy copyTime(Store& store,std::int64_t beginTicks,std::int64_t endTicks,double referenceRate) {
    TimeCopy result;
    try {
        validRate(referenceRate);if(beginTicks<0 || endTicks<=beginTicks)throw std::runtime_error("Copy Time needs ordered nonnegative endpoints");
        Read read(store.db());auto& db=store.db();edit::TimeMap time(db);
        const auto beginNs=time.nanos(beginTicks),endNs=time.nanos(endTicks);
        result.ticks=endTicks-beginTicks;result.nanos=endNs-beginNs;result.referenceRate=referenceRate;
        if(result.nanos<=0)throw std::runtime_error("Copy Time is shorter than a nanosecond");
        std::vector<std::int64_t> tracks;
        SQLite::Statement rows(db,"SELECT id FROM tracks ORDER BY id");while(rows.executeStep())tracks.push_back(rows.getColumn(0).getInt64());
        if(!tracks.empty())result.material=copyRangeImpl(store,{tracks,{0,beginTicks},{0,endTicks}},referenceRate,ClipLaneScope::AllLanes);
        else {result.material.ok=true;result.material.sourceFile=filename(store);result.material.selection={{},{0,beginTicks},{0,endTicks}};}
        if(!result.material.ok)throw std::runtime_error(result.material.error);
        auto& timeline=result.timeline;timeline={{"maps",Payload::array()},{"tuningKeys",Payload::array()},{"markers",Payload::array()},{"sections",Payload::array()},{"tracks",Payload::array()}};
        for(const auto id:tracks) {
            const auto row=detail::captureRow(db,"tracks","id",id);timeline["tracks"].push_back({{"id",id},{"kind",row->at("kind")}});
        }
        std::set<std::int64_t> tunings;
        auto appendMap=[&](Payload image,std::int64_t position) {
            image["row"]["pos_ticks"]=position;
            if(!image.at("tuning").is_null())tunings.insert(detail::signedInteger(image.at("tuning").at("tuning_id")));
            timeline["maps"].push_back(std::move(image));
        };
        {
            const auto tempoRows=readTempoRows(db);
            auto emitTempoImage=[&](const Payload& baseRow,double bpm,int curve,double tension,std::int64_t relative) {
                auto row=baseRow;
                row["bpm"]=bpm;row["curve"]=curve;row["tension"]=tension;
                appendMap(mapImage(store,"tempo_map",row),relative);
            };
            const auto atOrAfterBegin=std::lower_bound(tempoRows.begin(),tempoRows.end(),beginTicks,
                [](const TempoRow& entry,std::int64_t pos){return entry.pos<pos;});
            const bool exactBegin=atOrAfterBegin!=tempoRows.end() && atOrAfterBegin->pos==beginTicks;
            const auto firstStartIt=exactBegin?atOrAfterBegin:
                atOrAfterBegin!=tempoRows.begin()?atOrAfterBegin-1:tempoRows.end();
            if(firstStartIt!=tempoRows.end() && firstStartIt+1!=tempoRows.end() &&
               isTempoRamp(*firstStartIt,*(firstStartIt+1))) {
                const auto& srcLeft=*firstStartIt;
                const auto& srcRight=*(firstStartIt+1);
                const auto pieceEnd=std::min(srcRight.pos,endTicks);
                for(const auto& piece:tempoRampPieces(srcLeft,srcRight,beginTicks,pieceEnd))
                    emitTempoImage(srcLeft.row,piece.bpm,piece.curve,piece.tension,piece.pos-beginTicks);
            } else {
                appendMap(mapContext(store,"tempo_map",beginTicks),0);
            }
            for(std::size_t i=0;i<tempoRows.size();++i) {
                const auto& entry=tempoRows[i];
                if(entry.pos<=beginTicks || entry.pos>=endTicks)continue;
                if(i+1<tempoRows.size() && isTempoRamp(entry,tempoRows[i+1]) && tempoRows[i+1].pos>endTicks) {
                    for(const auto& piece:tempoRampPieces(entry,tempoRows[i+1],entry.pos,endTicks))
                        emitTempoImage(entry.row,piece.bpm,piece.curve,piece.tension,piece.pos-beginTicks);
                } else {
                    appendMap(mapImage(store,"tempo_map",entry.row),entry.pos-beginTicks);
                }
            }
            const auto endRight=std::lower_bound(tempoRows.begin(),tempoRows.end(),endTicks,
                [](const TempoRow& entry,std::int64_t pos){return entry.pos<pos;});
            if(endRight!=tempoRows.begin() && endRight!=tempoRows.end() &&
               isTempoRamp(*(endRight-1),*endRight)) {
                timeline["tempoEndBpm"]=time.bpmBefore(endTicks);
                timeline["tempoLastBpm"]=time.bpmAt(endTicks-1);
            }
        }
        for(const char* table:{"time_signature_map","key_map"}) {
            appendMap(mapContext(store,table,beginTicks),0);
            SQLite::Statement points(db,"SELECT id FROM "+std::string(table)+" WHERE pos_ticks>? AND pos_ticks<? ORDER BY pos_ticks,id");points.bind(1,beginTicks);points.bind(2,endTicks);
            while(points.executeStep()) {
                auto image=mapImage(store,table,*edit::row(db,table,points.getColumn(0).getInt64()));
                const auto position=detail::signedInteger(image.at("row").at("pos_ticks"));appendMap(std::move(image),position-beginTicks);
            }
        }
        for(const auto id:tunings)timeline["tuningKeys"].push_back(tuningKey(store,id));
        SQLite::Statement markers(db,"SELECT id FROM markers ORDER BY id");
        while(markers.executeStep()) {
            const auto id=markers.getColumn(0).getInt64();auto row=*edit::row(db,"markers",id);
            const auto base=detail::signedInteger(row.at("time_base"));if(base!=0 && base!=1)throw std::runtime_error("copied marker has an unknown clock");
            const char* position=base==0?"pos_ticks":"pos_ns";const char* length=base==0?"length_ticks":"length_ns";
            const auto begin=base==0?beginTicks:beginNs,end=base==0?endTicks:endNs,first=detail::signedInteger(row.at(position));
            if(first<0)throw std::runtime_error("copied marker needs nonnegative placement");
            if(row.at(length).is_null()){if(first<begin || first>=end)continue;row[position]=first-begin;}
            else {
                const auto extent=detail::signedInteger(row.at(length));if(extent<0)throw std::runtime_error("copied marker needs a nonnegative span");
                const auto last=edit::addTime(first,extent);if(last<=begin || first>=end)continue;
                const auto clipped=std::max(first,begin);row[position]=clipped-begin;row[length]=std::min(last,end)-clipped;
            }
            std::optional<Payload> details;if(db.tableExists("marker_details"))details=edit::row(db,"marker_details",id);
            timeline["markers"].push_back({{"row",row},{"details",details.value_or(Payload{})}});
        }
        SQLite::Statement sections(db,"SELECT id FROM arranger_sections WHERE start_ticks<? AND end_ticks>? ORDER BY start_ticks,id");sections.bind(1,endTicks);sections.bind(2,beginTicks);
        while(sections.executeStep()) {
            auto row=*edit::row(db,"arranger_sections",sections.getColumn(0).getInt64());
            row["start_ticks"]=std::max(beginTicks,detail::signedInteger(row.at("start_ticks")))-beginTicks;
            row["end_ticks"]=std::min(endTicks,detail::signedInteger(row.at("end_ticks")))-beginTicks;timeline["sections"].push_back(std::move(row));
        }
        timeline["automation"]=edit::copyAutomationTime(store,time,beginTicks,endTicks,beginNs,endNs,referenceRate);
        result.ok=true;
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
TimeCut prepareCutTime(Store& store,std::int64_t beginTicks,std::int64_t endTicks,double referenceRate,bool edgeFades) {
    TimeCut result;
    try {
        Read read(store.db());result.copy=copyTime(store,beginTicks,endTicks,referenceRate);
        if(!result.copy.ok)throw std::runtime_error(result.copy.error);
        edit_plan::Options options{referenceRate,{}};options.policy.edgeFades=edgeFades;
        result.edit=prepareDeleteTime(store,beginTicks,endTicks,options);
        for(auto& request:result.edit.requests)request.label="Cut Time";
    } catch(const std::exception& exception){result.edit.ok=false;result.edit.error=exception.what();}
    return result;
}
PreparedEdit preparePasteTime(Store& store,const TimeCopy& copy,std::int64_t atTicks,double referenceRate,bool edgeFades) {
    PreparedEdit result;
    try {
        if(!copy.ok)throw std::runtime_error(copy.error);
        validRate(referenceRate);
        if(atTicks<0 || copy.ticks<=0 || copy.nanos<=0 || referenceRate!=copy.referenceRate)
            throw std::runtime_error("Paste Time needs a valid span and the clipboard's reference render rate");
        const auto endTicks=edit::addTime(atTicks,copy.ticks);
        Read read(store.db());expectedHead(store,result);auto& db=store.db();
        if(copy.material.sourceFile!=filename(store))throw std::runtime_error("time clipboard belongs to a different project");
        for(const auto& track:copy.timeline.at("tracks")) {
            const auto current=detail::captureRow(db,"tracks","id",detail::signedInteger(track.at("id")));
            if(!current || current->at("kind")!=track.at("kind"))throw std::runtime_error("time clipboard track no longer has its captured kind");
        }
        for(const auto& key:copy.timeline.at("tuningKeys"))
            if(tuningKey(store,detail::signedInteger(key.at("row").at("id")))!=key)throw std::runtime_error("time clipboard tuning identity changed");
        edit::TimeMap time(db);const auto atNs=time.nanos(atTicks);(void)edit::addTime(atNs,copy.nanos);
        edit::RowEdits plan(db);CopyIds ids(db);std::vector<OpRequest> fades;
        mergePrepared(plan,ids,prepareInsertion(store,atTicks,copy.ticks,referenceRate,copy.nanos,false,edgeFades),fades);
        std::vector<Payload> filterClips;
        for(const auto& image:copy.material.images)ids.reserve("clips",detail::signedInteger(image.at("id")));
        // Time edits return to their original tracks. If a copied take lane
        // has gone away, its material must not be pasted over the main lane.
        SQLite::Statement hasLane(db,"SELECT 1 FROM lanes WHERE id=? AND track_id=? AND kind='take'");
        for(const auto& original:copy.material.images) {
            const auto track=original.at("trackIndex").get<std::size_t>();if(track>=copy.material.selection.tracks.size())throw std::runtime_error("clipboard track index differs");
            const auto trackId=copy.material.selection.tracks[track];
            const auto& lane=original.at("row").at("lane_id");
            if(!lane.is_null()) {
                hasLane.reset();
                hasLane.bind(1,detail::signedInteger(lane));hasLane.bind(2,trackId);
                if(!hasLane.executeStep())continue;
            }
            verifyMediaKeys(store,original);
            auto image=cloneForPaste(db,original,ids.next("clips"),ids,false,result.notice);auto& core=image["row"];
            const auto base=detail::signedInteger(core.at("time_base"));if(base!=0 && base!=1)throw std::runtime_error("copied clip has an unknown clock");
            const char* position=base==0?"pos_ticks":"pos_ns";
            core[position]=edit::addTime(base==0?atTicks:atNs,detail::signedInteger(core.at(position)));
            core["track_id"]=trackId;core["lane_id"]=lane;createImage(plan,image);
            if(edgeFades)edit_plan::detail::appendEdgeFades(fades,core,original.value("cutIn",false),original.value("cutOut",false),time,"");
            if (image.contains("filterScales")) {
                edit::stageFilterClip(store,plan,ids,image,false);
                filterClips.push_back(std::move(image));
            }
        }
        {
            const auto originalTempo=readTempoRows(db);
            const auto destRight=std::lower_bound(originalTempo.begin(),originalTempo.end(),atTicks,
                [](const TempoRow& entry,std::int64_t pos){return entry.pos<pos;});
            const bool destHasIncomingRamp=atTicks>0 && destRight!=originalTempo.begin() &&
                destRight!=originalTempo.end() && isTempoRamp(*(destRight-1),*destRight);
            const double destAtBpm=destHasIncomingRamp?time.bpmBefore(atTicks):0.0;
            const auto plannedTempo=readTempoRows(db,&plan);
            const auto plannedAt=[&](std::int64_t pos)->const TempoRow* {
                for(const auto& entry:plannedTempo)if(entry.pos==pos)return &entry;
                return nullptr;
            };
            std::int64_t lastPlacedPos=atTicks,lastPlacedId=0;
            for(const auto& image:copy.timeline.at("maps"))if(image.at("table")=="tempo_map") {
                const auto relative=detail::signedInteger(image.at("row").at("pos_ticks"));
                if(relative<0 || relative>=copy.ticks)throw std::runtime_error("copied map point exceeds the clipboard span");
                const auto pos=edit::addTime(atTicks,relative);
                if(relative==0 && destHasIncomingRamp && image.at("row").at("bpm").get<double>()!=destAtBpm) {
                    const TempoRow* prevPlanned=nullptr;
                    for(const auto& entry:plannedTempo)
                        if(entry.pos<atTicks)prevPlanned=&entry;
                    if(prevPlanned && atTicks-1>prevPlanned->pos) {
                        const auto capId=ids.next("tempo_map");
                        plan.set("tempo_map",capId,makeTempoRow(db,capId,atTicks-1,time.bpmAt(atTicks-1),0,0.0));
                    } else if(prevPlanned) {
                        auto flat=prevPlanned->row;
                        flat["curve"]=0;flat["tension"]=0.0;
                        plan.set("tempo_map",prevPlanned->id,flat);
                    }
                }
                const auto* existing=plannedAt(pos);
                const auto id=existing?existing->id:ids.next("tempo_map");
                placeMap(plan,image,id,pos);
                if(pos>=lastPlacedPos){lastPlacedPos=pos;lastPlacedId=id;}
            }
            double destAfterBpm=120.0;
            if(const auto* atEnd=plannedAt(endTicks)) {
                destAfterBpm=atEnd->bpm;
            } else {
                const auto target=mapContext(store,"tempo_map",atTicks);
                placeMap(plan,target,ids.next("tempo_map"),endTicks);
                destAfterBpm=target.at("row").at("bpm").get<double>();
            }
            if(copy.timeline.contains("tempoEndBpm")) {
                const double copiedEndBpm=copy.timeline.at("tempoEndBpm").get<double>();
                if(copiedEndBpm!=destAfterBpm) {
                    if(endTicks-1>lastPlacedPos) {
                        const auto capId=ids.next("tempo_map");
                        const auto lastBpm=copy.timeline.at("tempoLastBpm").get<double>();
                        plan.set("tempo_map",capId,makeTempoRow(db,capId,endTicks-1,lastBpm,0,0.0));
                    } else if(lastPlacedId!=0) {
                        if(auto lastRow=plan.current("tempo_map",lastPlacedId)) {
                            (*lastRow)["curve"]=0;(*lastRow)["tension"]=0.0;
                            plan.set("tempo_map",lastPlacedId,*lastRow);
                        }
                    }
                }
            }
        }
        for(const char* table:{"time_signature_map","key_map"}) {
            const auto target=mapContext(store,table,atTicks);bool restored=false;
            // A real boundary event (except the protected root) moved to the
            // far join. Its original binding already restores the destination.
            SQLite::Statement boundary(db,"SELECT id FROM "+std::string(table)+" WHERE pos_ticks=? AND pos_ticks<>0");boundary.bind(1,atTicks);restored=boundary.executeStep();
            for(const auto& image:copy.timeline.at("maps"))if(image.at("table")==table) {
                const auto relative=detail::signedInteger(image.at("row").at("pos_ticks"));
                if(relative<0 || relative>=copy.ticks)throw std::runtime_error("copied map point exceeds the clipboard span");
                std::optional<std::int64_t> id;
                if(atTicks==0 && relative==0) {
                    SQLite::Statement root(db,"SELECT id FROM "+std::string(table)+" WHERE pos_ticks=0");
                    if(root.executeStep())id=root.getColumn(0).getInt64();
                }
                if(!id)id=ids.next(table);else if(std::string(table)=="key_map")clearKeyBinding(store,plan,*id);
                placeMap(plan,image,*id,edit::addTime(atTicks,relative));
            }
            if(!restored)placeMap(plan,target,ids.next(table),endTicks);
        }
        for(const auto& marker:copy.timeline.at("markers")) {
            const auto id=ids.next("markers");auto row=marker.at("row");
            const auto base=detail::signedInteger(row.at("time_base"));
            const char* position=base==0?"pos_ticks":"pos_ns";row["id"]=id;
            row[position]=edit::addTime(base==0?atTicks:atNs,detail::signedInteger(row.at(position)));plan.set("markers",id,row);
            if(!marker.at("details").is_null()){auto details=marker.at("details");details["marker_id"]=id;plan.set("marker_details",id,details);}
        }
        for(auto row:copy.timeline.at("sections")) {
            const auto id=ids.next("arranger_sections");row["id"]=id;
            row["start_ticks"]=edit::addTime(atTicks,detail::signedInteger(row.at("start_ticks")));
            row["end_ticks"]=edit::addTime(atTicks,detail::signedInteger(row.at("end_ticks")));plan.set("arranger_sections",id,row);
        }
        edit::pasteAutomationTime(store,plan,ids,copy.timeline.at("automation"),atTicks,copy.ticks,atNs,copy.nanos,referenceRate);
        for (const auto& image : filterClips) edit::stageFilterClip(store,plan,ids,image,true);
        if(auto project=plan.current("project",1);project && detail::signedInteger(project->at("length_ticks"))>0 &&
           detail::signedInteger(project->at("length_ticks"))<endTicks) {
            (*project)["length_ticks"]=endTicks;plan.set("project",1,project);
        }
        packet(store,result,"arranger.splice","Paste Time",0,plan);
        for(auto& fade:fades)fade.label="Paste Time";
        appendPlannedFades(db,plan,fades,result.requests);
    } catch(const std::exception& exception){result.ok=false;result.error=exception.what();}
    return result;
}
PreparedEdit prepareDuplicateTime(Store& store,std::int64_t beginTicks,std::int64_t endTicks,double referenceRate,bool edgeFades,bool lockEnvelopes) {
    try {
        Read read(store.db());auto copy=copyTime(store,beginTicks,endTicks,referenceRate);
        // SC-556: insertion already shifts global envelopes and holds the value at the cut.
        // Leave that hold intact while duplicating the clips and their own envelopes.
        if(copy.ok && lockEnvelopes)copy.timeline.at("automation").clear();
        auto result=preparePasteTime(store,copy,endTicks,referenceRate,edgeFades);
        for(auto& request:result.requests)request.label="Duplicate Time";
        return result;
    } catch(const std::exception& exception){PreparedEdit result;result.error=exception.what();return result;}
}

CommitResult commitPrepared(Store& store,const PreparedEdit& prepared,Actor actor) {
    CommitResult result;
    if(!prepared.ok){result.error=prepared.error;return result;}
    if(filename(store)!=prepared.sourceFile){result.error="project changed after edit preparation";result.stale=true;return result;}
    if(prepared.requests.empty()){result.ok=true;return result;}
    if(prepared.importedFile) {
        MaterialEdit material;
        material.edit=prepared;
        material.files.push_back(std::move(material.edit.importedFile));
        return commitMaterial(store,material,actor);
    }
    auto requests=prepared.requests;for(auto& request:requests)request.actor=actor;
    return OpJournal(store).commit(requests,prepared.options);
}
} // namespace adi::clip_edit

namespace adi::edit_plan::detail {
void freezeImage(Store& store,Payload& image,const edit::TimeMap& time,double rate) {
    // An alias without local audio follows its source's captured playback.
    // Splitting/resize still requires explicit alias resolution.
    if(!image.at("row").at("alias_of").is_null() && image.at("children").at("audio_clips").empty())return;
    clip_edit::freezeAudio(store,image,time,rate);
}
void retainImageDetails(edit::RowEdits& plan,const Payload& image) {clip_edit::retainDetails(plan,image);}
void appendEdgeFades(std::vector<OpRequest>& fades,const Payload& row,bool in,bool out,const edit::TimeMap& time,const char* label) {
    // #892's import rule (ADR-0283 d9): 4 ms, at most half the piece, within what its kept other fade leaves.
    if(row.at("kind")!="audio" || (!in && !out))return;
    const bool musical=row.at("time_base")==0;
    const auto first=adi::detail::signedInteger(row.at(musical?"pos_ticks":"pos_ns"));
    const auto last=edit::addTime(first,adi::detail::signedInteger(row.at(musical?"length_ticks":"length_ns")));
    const auto beginNs=musical?time.nanos(first):first,endNs=musical?time.nanos(last):last;
    const auto beginTick=musical?first:time.ticks(first),span=(musical?last:time.ticks(last))-beginTick;
    const auto fadeNs=std::min<std::int64_t>((endNs-beginNs)/2,4'000'000);
    const auto fit=[](std::int64_t ticks,std::int64_t limit){return std::max<std::int64_t>(0,std::min(ticks,limit));};
    const auto kept=[&](const char* column){return adi::detail::signedInteger(row.at(column));};
    const auto fadeIn=in?fit(time.ticks(edit::addTime(beginNs,fadeNs))-beginTick,span-(out?0:kept("fade_out_ticks"))):0;
    const auto fadeOut=out?fit(beginTick+span-time.ticks(endNs-fadeNs),span-(in?fadeIn:kept("fade_in_ticks"))):0;
    OpRequest request;request.opType="clip.setFades";request.payload={{"id",row.at("id")}};request.label=label;
    for(const auto& [side,ticks]:{std::pair{"in",fadeIn},std::pair{"out",fadeOut}})if(ticks>0)
        request.payload[side]={{"ticks",ticks},{"curve",static_cast<int>(engine::CurveShape::SCurve)},
                               {"tension",nullptr},{"shape",Payload::array()}};
    if(request.payload.size()==1)return;
    request.targetKind="clip";request.targetId=adi::detail::signedInteger(row.at("id"));
    fades.push_back(std::move(request));
}
void writeEdgeFades(Payload& image,bool in,bool out,const edit::TimeMap& time) {
    // A new clip holds the fade in its own rows, cleared as clip.setFades clears that side.
    std::vector<OpRequest> fades;
    appendEdgeFades(fades,image.at("row"),in,out,time,"");
    if(fades.empty())return;
    auto& children=image.at("children");
    const auto clear=[&](const char* table,const std::vector<std::string>& columns) {
        if(children.contains(table))for(auto& child:children.at(table))for(const auto& column:columns)child[column]=nullptr;
    };
    for(const std::string side:{"in","out"})if(fades.front().payload.contains(side)) {
        const auto& fade=fades.front().payload.at(side);
        image.at("row")["fade_"+side+"_ticks"]=fade.at("ticks");image.at("row")["fade_"+side+"_curve"]=fade.at("curve");
        clear("clip_playback_details",{side+"_begin_ns",side+"_end_ns",side+"_tension"});
        clear("clip_warp_fade_domains",{side+"_begin_ticks",side+"_end_ticks"});
        clear("clip_fade_shapes",{side+"_shape"});
    }
    if(children.contains("clip_fade_shapes") && !children.at("clip_fade_shapes").empty() &&
       children.at("clip_fade_shapes")[0].at("in_shape").is_null() && children.at("clip_fade_shapes")[0].at("out_shape").is_null())
        children["clip_fade_shapes"]=Payload::array();
}
void trimFrozenImage(Payload& image,std::int64_t begin,std::int64_t end,const edit::TimeMap& time,double rate) {
    const auto base=static_cast<int>(adi::detail::signedInteger(image.at("row").at("time_base")));
    const char* position=base==0?"pos_ticks":"pos_ns";
    const char* length=base==0?"length_ticks":"length_ns";
    const auto first=adi::detail::signedInteger(image.at("row").at(position));
    const auto last=edit::addTime(first,adi::detail::signedInteger(image.at("row").at(length)));
    if(begin<first || end>last || begin>=end)throw std::runtime_error("placement cut collapsed in the native clock");
    // Cut the right edge first so the left-cut offset always starts from the
    // original captured source. Neither call freezes the changed visible span.
    if(end<last)clip_edit::keepLeft(image,clip_edit::calculateImageCut(image,{base,end},time,rate));
    if(begin>first)clip_edit::keepRight(image,clip_edit::calculateImageCut(image,{base,begin},time,rate));
}
void resizeFrozenEnd(Payload& image,std::int64_t end,const edit::TimeMap& time,double rate) {
    auto& row=image["row"];
    if(!row.at("alias_of").is_null())throw std::runtime_error("end resize needs alias resolution");
    if(row.at("kind")!="audio" && row.at("kind")!="midi")throw std::runtime_error("this clip kind has no end-resize playback");
    const auto base=static_cast<int>(adi::detail::signedInteger(row.at("time_base")));
    const char* position=base==0?"pos_ticks":"pos_ns";
    const char* length=base==0?"length_ticks":"length_ns";
    const auto first=adi::detail::signedInteger(row.at(position));
    if(end<=first)throw std::runtime_error("end resize must follow the anchored start");
    const auto origin=clip_edit::originTicks(row,time),lastTick=base==0?end:time.ticks(end);
    if(lastTick<origin)throw std::runtime_error("end resize has an invalid musical span");
    const auto ticks=lastTick-origin;
    const bool activeIn=adi::detail::signedInteger(row.at("fade_in_ticks"))>0;
    const bool activeOut=adi::detail::signedInteger(row.at("fade_out_ticks"))>0;
    for(const char* fade:{"fade_in_ticks","fade_out_ticks"}) {
        const auto value=adi::detail::signedInteger(row.at(fade));
        if(value<0)throw std::runtime_error("end resize needs valid fades");
        row[fade]=std::min(value,ticks);
    }
    row[length]=end-first;
    if(auto* clock=clip_edit::playback(image);clock && !clock->at("content_offset_ns").is_null()) {
        const auto offset=clip_edit::sample(static_cast<double>(adi::detail::signedInteger(clock->at("content_offset_ns")))*1e-9,rate);
        const auto samples=clip_edit::sample(clip_edit::endSeconds(row,time),rate)-clip_edit::sample(clip_edit::startSeconds(row,time),rate);
        if(samples<0)throw std::runtime_error("end resize has an invalid source span");
        for(const auto& pair:{std::pair{"in_begin_ns","in_end_ns"},std::pair{"out_begin_ns","out_end_ns"}}) {
            const bool outgoing=std::string_view(pair.first)=="out_begin_ns";
            // Split survivors retain source domains with zero visible handles.
            // An anchored resize must not turn those into newly authored fades.
            if(outgoing?!activeOut:!activeIn)continue;
            if(clock->at(pair.first).is_null() || clock->at(pair.second).is_null())continue;
            const auto a=clip_edit::sample(static_cast<double>(adi::detail::signedInteger(clock->at(pair.first)))*1e-9,rate);
            const auto b=clip_edit::sample(static_cast<double>(adi::detail::signedInteger(clock->at(pair.second)))*1e-9,rate);
            if(b<a)throw std::runtime_error("end resize needs ordered fade domains");
            const auto available=outgoing?samples:std::max<std::int64_t>(0,edit::addTime(offset,samples)-a);
            const auto count=std::min(b-a,available);
            const auto finish=outgoing?edit::addTime(offset,samples):edit::addTime(a,count);
            if(count==0){(*clock)[pair.first]=nullptr;(*clock)[pair.second]=nullptr;continue;}
            (*clock)[pair.first]=clip_edit::sampleNanos(finish-count,rate);
            (*clock)[pair.second]=clip_edit::sampleNanos(finish,rate);
        }
    }
    auto& warped=image["children"]["clip_warp_fade_domains"];
    if(!warped.empty()) {
        auto& domain=warped[0];const auto offset=adi::detail::signedInteger(row.at("content_offset_ticks"));
        for(const auto& pair:{std::pair{"in_begin_ticks","in_end_ticks"},std::pair{"out_begin_ticks","out_end_ticks"}}) {
            const bool outgoing=std::string_view(pair.first)=="out_begin_ticks";
            if(outgoing?!activeOut:!activeIn)continue;
            if(domain.at(pair.first).is_null() || domain.at(pair.second).is_null())continue;
            const auto a=adi::detail::signedInteger(domain.at(pair.first)),b=adi::detail::signedInteger(domain.at(pair.second));
            if(b<a)throw std::runtime_error("end resize needs ordered warped fade domains");
            const auto available=outgoing?ticks:std::max<std::int64_t>(0,edit::addTime(offset,ticks)-a);
            const auto count=std::min(b-a,available);
            const auto finish=outgoing?edit::addTime(offset,ticks):edit::addTime(a,count);
            if(count==0){domain[pair.first]=nullptr;domain[pair.second]=nullptr;continue;}
            domain[pair.first]=finish-count;domain[pair.second]=finish;
        }
    }
}
void trimFrozenStart(Payload& image,std::int64_t begin,const edit::TimeMap& time,double rate) {
    auto& row=image["row"];
    if(!row.at("alias_of").is_null())throw std::runtime_error("left trim needs alias resolution");
    const bool audio=row.at("kind")=="audio";
    if(!audio && row.at("kind")!="midi")throw std::runtime_error("this clip kind has no left-trim playback");
    const auto base=static_cast<int>(adi::detail::signedInteger(row.at("time_base")));
    const char* position=base==0?"pos_ticks":"pos_ns";
    const char* length=base==0?"length_ticks":"length_ns";
    const auto first=adi::detail::signedInteger(row.at(position));
    const auto end=edit::addTime(first,adi::detail::signedInteger(row.at(length)));
    if(begin<0 || begin>=end)throw std::runtime_error("left trim must not pass the anchored end");
    const auto oldOrigin=clip_edit::originTicks(row,time);
    const auto oldOffset=adi::detail::signedInteger(row.at("content_offset_ticks"));
    constexpr std::int64_t limit=std::int64_t{1}<<50;
    if(oldOffset < -limit || oldOffset > limit)throw std::runtime_error("left trim source offset outside supported range");
    auto tickAt=[&](std::int64_t value){return base==0?value:time.ticks(value);};
    auto sampleAt=[&](std::int64_t value){return clip_edit::sample(base==0?time.seconds(value):static_cast<double>(value)*1e-9,rate);};
    auto* clock=clip_edit::playback(image);
    const auto& sources=image.at("children").at("audio_clips");
    const bool warpSource=audio && !sources.empty() && sources.front().at("warp_enabled")!=0;
    const bool physical=audio && !warpSource && clock && !clock->at("content_offset_ns").is_null();
    std::int64_t oldSample=0,sourceSample=0;
    if(physical) {
        oldSample=sampleAt(first);
        sourceSample=clip_edit::sample(static_cast<double>(adi::detail::signedInteger(clock->at("content_offset_ns")))*1e-9,rate);
    } else if(audio && oldOffset<0)throw std::runtime_error("audio left trim needs a nonnegative source clock");
    // A clip already at source zero has no earlier material: keep its begin,
    // so prepareTrim restores the original image as a true no-op.
    if(physical && sourceSample==0 && begin<first)begin=first;
    if(audio && begin<first) {
        // Find the first representable native position at or after source zero.
        // Binary search keeps directed conversion independent of tempo and of
        // tick/ns rounding at a sample boundary. The old begin is admissible.
        auto sourceAt=[&](std::int64_t value){return physical?(base==0?time.nanos(value):value):tickAt(value);};
        const auto lower=physical?std::min(sourceAt(first),clip_edit::sampleNanos(std::max<std::int64_t>(0,oldSample-sourceSample),rate)):oldOrigin-oldOffset;
        if(sourceAt(begin)<lower) {
            auto high=first;
            while(begin<high) {
                const auto middle=begin+(high-begin)/2;
                if(sourceAt(middle)<lower)begin=middle+1;else high=middle;
            }
        }
    }
    const auto origin=tickAt(begin),last=tickAt(end);
    if(last<origin)throw std::runtime_error("left trim has an invalid musical span");
    auto offset=edit::addTime(oldOffset,origin-oldOrigin);
    if(offset < -limit || offset > limit || (audio && !physical && offset<0))
        throw std::runtime_error("left trim source offset outside supported range");
    // An unlooped MIDI or warped clip must keep Start before its End marker.
    // Unwarped audio plays from its physical pins instead.
    auto& children=image.at("children");
    if(!audio && row.at("loop_enabled")!=0 && !row.at("loop_len_ticks").is_null()) {
        const auto loopStart=adi::detail::signedInteger(row.at("loop_start_ticks"));
        const auto loopLen=adi::detail::signedInteger(row.at("loop_len_ticks"));
        if(loopStart>=0 && loopLen>0) {
            const auto loopEnd=edit::addTime(loopStart,loopLen);
            offset=clip_edit::wrapCut(offset,loopStart,loopEnd);
            if(children.contains("clip_properties") && !children.at("clip_properties").empty()) {
                auto& marker=children.at("clip_properties").front().at("end_marker_ticks");
                if(!marker.is_null() && adi::detail::signedInteger(marker)<=offset)
                    marker=loopEnd;
            }
        }
    }
    if((!audio || warpSource) && row.at("loop_enabled")==0 && children.contains("clip_properties") &&
       !children.at("clip_properties").empty() && !children.at("clip_properties")[0].at("end_marker_ticks").is_null() &&
       offset>=adi::detail::signedInteger(children.at("clip_properties")[0].at("end_marker_ticks")))
        throw std::runtime_error("left trim must not pass the clip End marker");
    const auto ticks=last-origin;
    const bool activeIn=adi::detail::signedInteger(row.at("fade_in_ticks"))>0;
    const bool activeOut=adi::detail::signedInteger(row.at("fade_out_ticks"))>0;
    for(const char* fade:{"fade_in_ticks","fade_out_ticks"}) {
        const auto value=adi::detail::signedInteger(row.at(fade));
        if(value<0)throw std::runtime_error("left trim needs valid fades");
        row[fade]=std::min(value,ticks);
    }
    row[position]=begin;row[length]=end-begin;row["content_offset_ticks"]=offset;
    clip_edit::advanceUnlinkedModulation(image,origin-oldOrigin);
    auto retarget=[&](Payload& domain,const char* firstKey,const char* lastKey,
                      std::int64_t sourceBegin,std::int64_t sourceEnd,bool incoming) {
        if(incoming?!activeIn:!activeOut)return;
        if(domain.at(firstKey).is_null() || domain.at(lastKey).is_null())return;
        const auto a=adi::detail::signedInteger(domain.at(firstKey));
        const auto b=adi::detail::signedInteger(domain.at(lastKey));
        if(a<0 || b<a)throw std::runtime_error("left trim needs ordered fade domains");
        const auto start=incoming?sourceBegin:std::max(a,sourceBegin);
        const auto finish=incoming?edit::addTime(start,std::min(b-a,sourceEnd-sourceBegin)):std::min(b,sourceEnd);
        if(finish<=start){domain[firstKey]=nullptr;domain[lastKey]=nullptr;return;}
        domain[firstKey]=start;domain[lastKey]=finish;
    };
    if(physical) {
        const auto next=edit::addTime(sourceSample,sampleAt(begin)-oldSample);
        const auto finish=edit::addTime(next,sampleAt(end)-sampleAt(begin));
        if(next<0 || finish<next)throw std::runtime_error("audio left trim precedes source zero");
        // Operate in samples, then pin representable ns once per boundary.
        Payload domains=Payload::object();
        for(const char* key:{"in_begin_ns","in_end_ns","out_begin_ns","out_end_ns"}) {
            if(std::string_view(key).starts_with("in_")?!activeIn:!activeOut)continue;
            domains[key]=clock->at(key).is_null()?Payload(nullptr):Payload(clip_edit::sample(static_cast<double>(adi::detail::signedInteger(clock->at(key)))*1e-9,rate));
        }
        retarget(domains,"in_begin_ns","in_end_ns",next,finish,true);
        retarget(domains,"out_begin_ns","out_end_ns",next,finish,false);
        for(const char* key:{"in_begin_ns","in_end_ns","out_begin_ns","out_end_ns"}) {
            if(!domains.contains(key))continue;
            (*clock)[key]=domains.at(key).is_null()?Payload(nullptr):Payload(clip_edit::sampleNanos(adi::detail::signedInteger(domains.at(key)),rate));
        }
        (*clock)["content_offset_ns"]=clip_edit::sampleNanos(next,rate);
    }
    auto& warped=image["children"]["clip_warp_fade_domains"];
    if(warpSource && !warped.empty()) {
        const auto finish=edit::addTime(offset,ticks);
        retarget(warped[0],"in_begin_ticks","in_end_ticks",offset,finish,true);
        retarget(warped[0],"out_begin_ticks","out_end_ticks",offset,finish,false);
    }
}
} // namespace adi::edit_plan::detail
