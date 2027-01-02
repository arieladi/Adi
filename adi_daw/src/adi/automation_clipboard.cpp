// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/automation_clipboard.hpp"
#include "adi/automation_splice_store.hpp"
#include "adi/blob.hpp"
#include "adi/engine/curves.hpp"
#include "adi/engine/mixer.hpp"
#include "adi/engine/session.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/auto_filter_scale.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace adi::edit {
namespace {
struct Envelope {
    StreamHeader header{};
    std::vector<AutomationPoint> points;
    std::vector<std::uint8_t> trailer;
    std::map<std::size_t,Payload> ranges;
};
Envelope decode(const Payload& row,int base) {
    const auto& bytes=row.at("data").get_binary();
    StreamReader<AutomationPoint> reader({reinterpret_cast<const std::byte*>(bytes.data()),bytes.size()},FourCC::Automation);
    if(!reader.ok() || reader.header().rec_size!=sizeof(AutomationPoint) ||
       (reader.header().flags & ~(StreamFlags::SortedByTime|StreamFlags::TimeIsNanos))!=0 ||
       ((reader.header().flags & StreamFlags::TimeIsNanos)!=0)!=(base==1))
        throw std::runtime_error("time clipboard needs the current automation record layout and declared clock");
    Envelope result;result.header=reader.header();
    for(std::uint32_t index=0;index<reader.count();++index) {
        const auto point=*reader.at(index);
        if(point.time<0 || (!result.points.empty() && point.time<result.points.back().time) ||
           point.curve>5 || point.reserved || !std::isfinite(point.value) || !std::isfinite(point.tension))
            throw std::runtime_error("time clipboard needs valid sorted automation");
        result.points.push_back(point);
    }
    const auto end=sizeof(StreamHeader)+result.points.size()*sizeof(AutomationPoint);
    result.trailer.assign(bytes.begin()+static_cast<std::ptrdiff_t>(end),bytes.end());return result;
}
Payload encoded(const Envelope& envelope) {
    if(envelope.points.size()>std::numeric_limits<std::uint32_t>::max())throw std::runtime_error("automation record count exhausted");
    auto header=envelope.header;header.count=static_cast<std::uint32_t>(envelope.points.size());
    std::vector<std::uint8_t> bytes(sizeof header+envelope.points.size()*sizeof(AutomationPoint));
    std::memcpy(bytes.data(),&header,sizeof header);
    for(std::size_t index=0;index<envelope.points.size();++index)
        std::memcpy(bytes.data()+sizeof header+index*sizeof(AutomationPoint),&envelope.points[index],sizeof(AutomationPoint));
    bytes.insert(bytes.end(),envelope.trailer.begin(),envelope.trailer.end());return Payload::binary(std::move(bytes));
}
void addRange(Envelope& envelope,Payload row) {
    const auto index=detail::signedInteger(row.at("record_index"));
    const double lo=row.at("progress_begin"),hi=row.at("progress_end"),first=row.at("source_first"),last=row.at("source_last");
    if(index<0 || static_cast<std::uint64_t>(index)>=envelope.points.size() ||
       !row.at("clip_id").is_null() || !std::isfinite(lo) || !std::isfinite(hi) ||
       !std::isfinite(first) || !std::isfinite(last) || lo<0 || hi>1 || lo>=hi ||
       !envelope.ranges.emplace(static_cast<std::size_t>(index),std::move(row)).second)
        throw std::runtime_error("time clipboard has an invalid automation curve range");
}
engine::CurveSlice sliceAt(const Envelope& envelope,std::size_t index) {
    engine::CurveSlice slice{0,1,envelope.points[index].value,envelope.points[index+1].value};
    if(const auto found=envelope.ranges.find(index);found!=envelope.ranges.end()) {
        const auto& row=found->second;slice={row.at("progress_begin"),row.at("progress_end"),row.at("source_first"),row.at("source_last")};
    }
    return slice;
}
std::int64_t sampleAt(const TimeMap& time,int base,std::int64_t position,double rate) {
    const double value=(base==0?time.seconds(position):static_cast<double>(position)*1e-9)*rate;
    if(!std::isfinite(value) || value<0 || value>0x1p50)throw std::runtime_error("automation clipboard time exceeds sample precision");
    return static_cast<std::int64_t>(std::llround(value));
}
Envelope cutEnvelope(SQLite::Database& db, const Payload& lane, const TimeMap& time,
                     std::int64_t begin, std::int64_t end, double rate, const Envelope& original,
                     const Payload& dataId) {
    const int base = lane.at("time_base").get<int>();
    const auto& points=original.points;
    Envelope copied;copied.header=original.header;copied.trailer=original.trailer;
    auto fraction=[&](std::size_t index,std::int64_t position) {
        const auto first=sampleAt(time,base,points[index].time,rate),last=sampleAt(time,base,points[index+1].time,rate),at=sampleAt(time,base,position,rate);
        if(last<=first || at<first || at>last)throw std::runtime_error("time clipboard boundary is below automation sample precision");
        return time.automationPhase(base, first, last, at, rate);
    };
    auto value=[&](std::int64_t position,bool incoming) {
        if(points.empty())return lane.at("default_value").get<double>();
        const auto found=incoming?std::lower_bound(points.begin(),points.end(),position,[](const auto& point,auto at){return point.time<at;}):
            std::upper_bound(points.begin(),points.end(),position,[](auto at,const auto& point){return at<point.time;});
        if(found==points.begin())return points.front().value;
        if(found==points.end())return points.back().value;
        const auto index=static_cast<std::size_t>(found-points.begin()-1);const auto slice=sliceAt(original,index);
        return engine::curveSliceValue(points[index].value,points[index+1].value,fraction(index,position),points[index].curve,
                                       points[index].tension,&slice,automation::laneFloor(lane));
    };
    // Build each retained outgoing segment from its original domain.
    auto append=[&](AutomationPoint point,std::optional<std::size_t> source,std::int64_t originalStart,std::int64_t originalEnd) {
        const auto index=copied.points.size();copied.points.push_back(point);
        if(!source || *source+1>=points.size() || originalEnd<=originalStart)return;
        const auto old=original.ranges.find(*source);const auto slice=sliceAt(original,*source);
        const auto lo=originalStart==points[*source].time?slice.begin:slice.begin+(slice.end-slice.begin)*fraction(*source,originalStart);
        const auto hi=originalEnd==points[*source+1].time?slice.end:slice.begin+(slice.end-slice.begin)*fraction(*source,originalEnd);
        if(old==original.ranges.end() && points[*source].curve<=1)return;
        if(!std::isfinite(lo) || !std::isfinite(hi) || lo>=hi)throw std::runtime_error("time clipboard boundary is below curve progress precision");
        auto range=old==original.ranges.end()?defaultRow(db,"automation_segment_ranges",{{"id",1},{"data_id",dataId},{"record_index",0},{"progress_begin",lo},{"progress_end",hi},{"source_first",slice.sourceFirst},{"source_last",slice.sourceLast}}):old->second;
        range["record_index"]=static_cast<std::int64_t>(index);range["progress_begin"]=lo;range["progress_end"]=hi;copied.ranges[index]=std::move(range);
    };
    const auto first=static_cast<std::size_t>(std::lower_bound(points.begin(),points.end(),begin,[](const auto& point,auto at){return point.time<at;})-points.begin());
    const bool exact=first<points.size() && points[first].time==begin;
    if(!exact) {
        AutomationPoint point{};point.value=value(begin,false);point.curve=0;
        std::optional<std::size_t> source;
        if(first>0 && first<points.size()){source=first-1;point.curve=points[*source].curve;point.tension=points[*source].tension;}
        append(point,source,begin,first<points.size()?std::min(end,points[first].time):end);
    }
    for(std::size_t index=first;index<points.size() && points[index].time<end;++index) {
        auto point=points[index];point.time-=begin;
        append(point,index,points[index].time,index+1<points.size()?std::min(end,points[index+1].time):end);
    }
    AutomationPoint last{};last.time=end-begin;last.value=value(end,true);last.curve=0;copied.points.push_back(last);
    return copied;
}
Payload copyLane(SQLite::Database& db,const Payload& lane,const TimeMap& time,
                 std::int64_t begin,std::int64_t end,double rate,bool includeEmpty) {
    const auto laneId=detail::signedInteger(lane.at("id"));
    const auto base=static_cast<int>(detail::signedInteger(lane.at("time_base")));
    if(base!=0 && base!=1)throw std::runtime_error("automation clipboard has an unknown clock");
    if(!includeEmpty && end<=begin)return {};
    std::optional<Payload> row;Envelope original;
    SQLite::Statement data(db,"SELECT id FROM automation_data WHERE lane_id=? AND clip_id IS NULL");data.bind(1,laneId);
    if(data.executeStep()) {
        row=*detail::captureRow(db,"automation_data","id",data.getColumn(0).getInt64());original=decode(*row,base);
        SQLite::Statement ranges(db,"SELECT id FROM automation_segment_ranges WHERE data_id=? ORDER BY record_index");ranges.bind(1,data.getColumn(0).getInt64());
        while(ranges.executeStep())addRange(original,*detail::captureRow(db,"automation_segment_ranges","id",ranges.getColumn(0).getInt64()));
    } else {
        original.header.fourcc=static_cast<std::uint32_t>(FourCC::Automation);original.header.version=1;
        original.header.rec_size=sizeof(AutomationPoint);original.header.flags=StreamFlags::SortedByTime|(base==1?StreamFlags::TimeIsNanos:0);
    }
    if(!includeEmpty && original.points.empty())return {};
    const auto copied = cutEnvelope(db,lane,time,begin,end,rate,original,row ? row->at("id") : Payload{});
    Payload ranges=Payload::array();for(const auto& [index,range]:copied.ranges){(void)index;ranges.push_back(range);}
    Payload result{{"lane",lane},{"row",row.value_or(Payload{})},{"data",encoded(copied)},{"ranges",std::move(ranges)}};
    if (filter_scale::isType(db, lane)) result["filterSteps"] = filter_scale::expanded(db,laneId) ? 11 : 10;
    return result;
}

struct AutomationOwner {
    std::string kind;
    std::int64_t id;
    std::string address;
};
std::vector<AutomationOwner> trackOwners(SQLite::Database& db,std::int64_t track,bool portable=false) {
    std::vector<AutomationOwner> owners{{"track",track,""}};
    // The device's position, plug-in and rack kind together identify the
    // corresponding control on another track. The ID wins on the same track.
    SQLite::Statement devices(db,
        "WITH RECURSIVE owned(id,address,visited) AS ("
        "SELECT d.id,printf('%lld/%lld/%Q/%Q',c.ord,d.ord,CASE WHEN ?2 THEN p.format||':'||p.uid ELSE d.plugin_ref_id END,d.rack_kind),"
        "printf('/%lld/',d.id) FROM devices d JOIN device_chains c ON c.id=d.chain_id "
        "LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE c.track_id=?1 "
        "UNION ALL SELECT d.id,o.address||printf('/%lld/%lld/%Q/%Q',c.ord,d.ord,CASE WHEN ?2 THEN p.format||':'||p.uid ELSE d.plugin_ref_id END,d.rack_kind),"
        "o.visited||printf('%lld/',d.id) FROM devices d JOIN device_chains c ON c.id=d.chain_id "
        "LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id JOIN owned o ON c.parent_device_id=o.id "
        "WHERE instr(o.visited,printf('/%lld/',d.id))=0) "
        "SELECT id,address FROM owned ORDER BY id");
    devices.bind(1,track);devices.bind(2,portable?1:0);
    while(devices.executeStep())
        owners.push_back({"device",devices.getColumn(0).getInt64(),devices.getColumn(1).getString()});
    SQLite::Statement sends(db,portable?
        "SELECT r.id,printf('%s/%Q/%lld',r.dst_kind,t.name,r.ord) FROM routing r JOIN tracks t ON t.id=r.dst_id "
        "WHERE r.src_kind='track' AND r.src_id=? AND r.kind='send' AND r.dst_kind='track' ORDER BY r.id":
        "SELECT id,printf('%s/%lld/%lld',dst_kind,dst_id,ord) FROM routing "
        "WHERE src_kind='track' AND src_id=? AND kind='send' ORDER BY id");
    sends.bind(1,track);
    while(sends.executeStep())
        owners.push_back({"routing",sends.getColumn(0).getInt64(),sends.getColumn(1).getString()});
    return owners;
}
std::vector<Payload> ownerLanes(SQLite::Database& db,const AutomationOwner& owner) {
    SQLite::Statement query(db,"SELECT * FROM automation_lanes WHERE owner_kind=? AND owner_id=? ORDER BY id");
    query.bind(1,owner.kind);query.bind(2,owner.id);
    std::vector<Payload> lanes;
    while(query.executeStep())lanes.push_back(detail::captureQueryRow(query));
    return lanes;
}
std::int64_t nativePosition(clip_edit::TimePoint point,int base,const TimeMap& time) {
    return point.base==base?point.value:(base==0?time.ticks(point.value):time.nanos(point.value));
}
using GlobalLanes = std::set<std::int64_t>;
bool hasGlobalEnvelope(SQLite::Database& db,const GlobalLanes& staged,std::int64_t lane) {
    if (staged.contains(lane)) return true;
    SQLite::Statement query(db,"SELECT 1 FROM automation_data WHERE lane_id=? AND clip_id IS NULL");
    query.bind(1,lane);
    return query.executeStep();
}
bool sameControl(const Payload& a,const Payload& b) {
    return a.at("param_ref")==b.at("param_ref") && a.at("value_domain")==b.at("value_domain") &&
        a.at("unit")==b.at("unit");
}
double destinationDefault(SQLite::Database& db,const AutomationOwner& owner,const Payload& lane) {
    const auto ref=lane.at("param_ref").get<std::string>();
    double value=lane.at("default_value");
    if(owner.kind=="track") {
        SQLite::Statement strip(db,
            "SELECT CASE ? WHEN 'volume' THEN coalesce(s.volume_db,0)"
            " WHEN 'pan' THEN coalesce(s.pan,0) WHEN 'mute' THEN t.muted"
            " WHEN 'panLeft' THEN coalesce(p.pan_left,-1) WHEN 'panRight' THEN coalesce(p.pan_right,1) END"
            " FROM tracks t LEFT JOIN mixer_strip s ON s.track_id=t.id"
            " LEFT JOIN mixer_pan_settings p ON p.track_id=t.id WHERE t.id=?");
        strip.bind(1,ref);strip.bind(2,owner.id);
        if(strip.executeStep() && !strip.getColumn(0).isNull())value=strip.getColumn(0).getDouble();
    } else if(owner.kind=="routing" && ref=="gain_db") {
        SQLite::Statement send(db,"SELECT gain_db FROM routing WHERE id=?");
        send.bind(1,owner.id);
        if(send.executeStep())value=send.getColumn(0).getDouble();
    } else if(owner.kind=="device") {
        SQLite::Statement parameters(db,
            "SELECT pp.param_id,pp.normalized_value,pp.real_value,coalesce(pr.format,'') FROM plugin_params pp"
            " JOIN devices d ON d.id=pp.device_id LEFT JOIN plugin_refs pr ON pr.id=d.plugin_ref_id"
            " WHERE pp.device_id=?");
        parameters.bind(1,owner.id);
        while(parameters.executeStep()) {
            const auto parameter=engine::automationParamRef(parameters.getColumn(3).getString(),parameters.getColumn(0).getString());
            if(parameter!=ref)continue;
            const auto column=parameters.getColumn(lane.at("value_domain")=="real"?2:1);
            if(!column.isNull())value=column.getDouble();
            if (filter_scale::isType(db,lane)) {
                const auto ordinal = parameters.getColumn(2);
                value = ordinal.isNull() ? filter_scale::current(value) : ordinal.getDouble() / 10;
            }
            break;
        }
    }
    if(!lane.at("min_value").is_null())value=std::max(value,lane.at("min_value").get<double>());
    if(!lane.at("max_value").is_null())value=std::min(value,lane.at("max_value").get<double>());
    return value;
}
double pastedValue(double value,const Payload& source,const Payload& destination) {
    // The manual allows unrelated parameter targets. Preserve literal values
    // for the same unit and map bounded controls through normalized travel
    // when the units differ.
    constexpr bool kMapBetweenControlRanges=true;
    const auto inverted=[](const Payload& lane) {
        return lane.at("owner_kind")=="track" && lane.at("param_ref")=="mute";
    };
    const auto bounds=[](const Payload& lane) {
        const double low=lane.at("min_value").is_null()?0:lane.at("min_value").get<double>();
        const double high=lane.at("max_value").is_null()?1:lane.at("max_value").get<double>();
        const bool known=lane.at("value_domain")=="normalized" ||
            (lane.at("owner_kind")=="track" && lane.at("param_ref")=="mute") ||
            (lane.at("owner_kind")=="device" && lane.at("param_ref")=="enabled") ||
            (!lane.at("min_value").is_null() && !lane.at("max_value").is_null());
        return std::tuple(low,high,known);
    };
    const auto [fromLow,fromHigh,fromKnown]=bounds(source);
    const auto [toLow,toHigh,toKnown]=bounds(destination);
    const bool flip=inverted(source)!=inverted(destination);
    if(kMapBetweenControlRanges && fromKnown && toKnown && fromLow<fromHigh && toLow<toHigh &&
       (flip || source.at("value_domain")!=destination.at("value_domain") || source.at("unit")!=destination.at("unit"))) {
        auto position=std::clamp((value-fromLow)/(fromHigh-fromLow),0.0,1.0);
        if(flip)position=1.0-position;
        value=toLow+(toHigh-toLow)*position;
    }
    if(!destination.at("min_value").is_null())value=std::max(value,toLow);
    if(!destination.at("max_value").is_null())value=std::min(value,toHigh);
    return value;
}

bool placeLane(Store& store,RowEdits& rows,clip_edit::CopyIds& ids,const TimeMap& time,
               const GlobalLanes& staged,const Payload& lane,const Payload* source,clip_edit::TimePoint first,
               clip_edit::TimePoint last,double rate,bool crossParameter=false,
               automation::ClipMove move=automation::ClipMove::None,bool deleteRange=false) {
    const auto base=static_cast<int>(detail::signedInteger(lane.at("time_base")));
    const auto begin=nativePosition(first,base,time),end=nativePosition(last,base,time);
    if(begin>=end || (!deleteRange && sampleAt(time,base,begin,rate)==sampleAt(time,base,end,rate)))return false;
    const auto laneId=detail::signedInteger(lane.at("id"));
    std::vector<automation::NativeSpliceKnot> incoming;
    if(source) {
        const auto sourceBase=static_cast<int>(detail::signedInteger(source->at("lane").at("time_base")));
        auto envelope=decode({{"data",source->at("data")}},sourceBase);
        if(envelope.points.size()<2 || envelope.points.front().time!=0 || envelope.points.back().time<=0)
            throw std::runtime_error("automation clipboard does not cover a positive span");
        for(const auto& range:source->at("ranges"))addRange(envelope,range);
        const auto length=envelope.points.back().time;
        for(std::size_t i=0;i<envelope.points.size();++i) {
            // At a step on the clip start only the inside value travels.
            if(move!=automation::ClipMove::None && i+1<envelope.points.size() && envelope.points[i+1].time==0)
                continue;
            auto point=envelope.points[i];
            if(i+1==envelope.points.size())point.time=end;
            else if(length==end-begin)point.time=addTime(begin,point.time);
            else point.time=addTime(begin,static_cast<std::int64_t>(std::llround(
                static_cast<long double>(point.time)/static_cast<long double>(length)*
                static_cast<long double>(end-begin))));
            const auto found=envelope.ranges.find(i);
            auto slice=found==envelope.ranges.end()?std::nullopt:std::optional<engine::CurveSlice>(sliceAt(envelope,i));
            if(crossParameter) {
                const auto& sourceLane=source->at("lane");
                point.value=pastedValue(point.value,sourceLane,lane);
                if(slice) {
                    slice->sourceFirst=pastedValue(slice->sourceFirst,sourceLane,lane);
                    slice->sourceLast=pastedValue(slice->sourceLast,sourceLane,lane);
                }
            }
            incoming.push_back({point,slice});
        }
    } else {
        if(!hasGlobalEnvelope(store.db(),staged,laneId))return false;
        if(deleteRange) {
            automation::stageEnvelopeDelete(store,rows,ids,time,laneId,begin,end,rate);
            return true;
        }
        AutomationPoint guard{};guard.value=lane.at("default_value");guard.time=begin;
        incoming.push_back({guard,{}});
        guard.time=end;incoming.push_back({guard,{}});
    }
    if (source && filter_scale::isType(store.db(),lane)) {
        const int steps = source->value("filterSteps", 11);
        const bool marked = filter_scale::expanded(store.db(),laneId,&rows);
        if (steps == 10 && marked)
            automation::mapFilterKnots(incoming, filter_scale::current);
        if (steps == 11 && !marked)
            automation::stageFilterKnots(store,rows,ids,laneId,incoming);
    }
    automation::stageEnvelopeSplice(store,rows,ids,time,laneId,begin,end,incoming,rate,nullptr,
                                    automation::kSplicePointBudget,move);
    return true;
}
} // namespace

void stageClipAutomation(Store& store, RowEdits& rows, clip_edit::CopyIds& ids, const TimeMap& time,
                         const TimeMap& sourceTime, const Payload& children, ClipEnvelopeRun run, double rate) {
    const auto owners = trackOwners(store.db(), run.track);
    for (const auto& data : children.at("automation_data")) {
        const auto laneId = detail::signedInteger(data.at("lane_id"));
        const auto lane = detail::captureRow(store.db(), "automation_lanes", "id", laneId);
        if (!lane || std::ranges::none_of(owners, [&](const auto& owner) {
                return lane->at("owner_kind") == owner.kind && lane->at("owner_id") == owner.id;
            })) throw std::runtime_error("Session envelope does not belong to the performed track");
        const int base = lane->at("time_base").get<int>();
        auto original = decode(data, base);
        for (auto range : children.at("automation_segment_ranges")) {
            if (range.at("data_id") != data.at("id")) continue;
            range["clip_id"] = nullptr;
            addRange(original, std::move(range));
        }
        if (original.points.empty()) continue;
        const auto native = [base](const TimeMap& clock, std::int64_t tick) {
            return base == 0 ? tick : clock.nanos(tick);
        };
        // Cut each played pass in the clip clock. Keep both values at a wrap,
        // then splice once so the outside guards belong to the whole run.
        std::vector<automation::NativeSpliceKnot> incoming;
        const auto runBegin = native(time, run.begin);
        const auto runEnd = native(time, run.end);
        auto phase = run.sourceTick;
        for (auto at = run.begin; at < run.end;) {
            auto count = run.end - at;
            if (run.loopEnd > 0) count = std::min(count, run.loopEnd - phase);
            if (count <= 0) throw std::runtime_error("invalid Session envelope loop phase");
            const auto from = native(sourceTime, phase), to = native(sourceTime, addTime(phase, count));
            const auto begin = native(time, at), end = native(time, at + count);
            if (to <= from || sampleAt(time, base, end, rate) <= sampleAt(time, base, begin, rate)) {
                if (at + count == run.end && !incoming.empty() && to >= from && end >= begin) {
                    incoming.back().point.time = end;
                    break;
                }
                if (incoming.empty() && at + count < run.end && run.loopEnd > 0 &&
                    sampleAt(time, base, runEnd, rate) > sampleAt(time, base, runBegin, rate) &&
                    sampleAt(time, base, native(time, addTime(at + count, run.loopEnd - run.loopBegin)), rate) >
                        sampleAt(time, base, end, rate)) {
                    at += count;
                    phase = run.loopBegin;
                    continue;
                }
                throw std::runtime_error("Session envelope pass is shorter than one sample");
            }
            const auto cut = cutEnvelope(store.db(), *lane, sourceTime, from, to, rate, original, data.at("id"));
            if (cut.points.size() > automation::kSplicePointBudget - incoming.size())
                throw std::runtime_error("Session envelope exceeds the automation splice budget");
            const bool firstPass = incoming.empty();
            for (std::size_t i = 0; i < cut.points.size(); ++i) {
                auto point = cut.points[i];
                if (base == 1 && i + 1 < cut.points.size()) {
                    // Follow the played beat offset across scene tempo changes.
                    // Keep sub-tick nanoseconds when the clocks agree.
                    const auto ticks = sourceTime.ticks(addTime(from, point.time)) - phase;
                    const auto elapsed = time.duration(at, ticks);
                    if (elapsed != sourceTime.duration(phase, ticks)) point.time = elapsed;
                }
                point.time = i + 1 == cut.points.size()
                    ? end
                    : (firstPass && point.time == 0 ? runBegin : std::min(end, addTime(begin, point.time)));
                const auto slice = cut.ranges.contains(i) ? std::optional{sliceAt(cut, i)} : std::nullopt;
                incoming.push_back({point, slice});
            }
            at += count;
            phase = run.loopBegin;
        }
        automation::stageEnvelopeSplice(store, rows, ids, time, laneId, runBegin, runEnd, incoming, rate);
    }
}

namespace {
struct RangeRead {
    std::optional<SQLite::Transaction> transaction;
    explicit RangeRead(SQLite::Database& db) {
        if(sqlite3_get_autocommit(db.getHandle())!=0)
            transaction.emplace(db,SQLite::TransactionBehavior::DEFERRED);
    }
};
void validateAutomationRange(std::span<const automation::LaneSpec> targets,std::int64_t first,
                             std::int64_t last,double rate) {
    if(first<0 || last<=first || !std::isfinite(rate) || rate<=0 || rate>768000 || targets.empty())
        throw std::runtime_error("automation edit needs selected lanes and a positive time range");
    std::set<std::tuple<std::string,std::int64_t,std::string>> unique;
    for(const auto& target:targets)
        if(!unique.emplace(target.ownerKind,target.ownerId,target.paramRef).second)
            throw std::runtime_error("automation edit cannot address a lane twice");
}
std::optional<Payload> rangeLane(SQLite::Database& db,const automation::LaneSpec& target) {
    const char* owner=nullptr;
    if(target.ownerKind=="track")owner="SELECT 1 FROM tracks WHERE id=?";
    else if(target.ownerKind=="device")owner="SELECT 1 FROM devices WHERE id=?";
    else if(target.ownerKind=="routing")owner="SELECT 1 FROM routing WHERE id=? AND kind='send'";
    if(!owner)throw std::runtime_error("automation range needs an Arrangement control");
    SQLite::Statement present(db,owner);present.bind(1,target.ownerId);
    if(!present.executeStep())throw std::runtime_error("the selected automation control is gone");
    SQLite::Statement query(db,"SELECT * FROM automation_lanes WHERE owner_kind=? AND owner_id=?"
                               " AND param_ref=? AND value_domain=? AND (?=0 OR id=?) ORDER BY enabled DESC,id LIMIT 1");
    query.bind(1,target.ownerKind);query.bind(2,target.ownerId);
    query.bind(3,target.paramRef);query.bind(4,target.valueDomain);
    query.bind(5,target.id);query.bind(6,target.id);
    if(query.executeStep())return detail::captureQueryRow(query);
    if(target.id)throw std::runtime_error("the selected automation lane changed");
    return std::nullopt;
}
Payload newRangeLane(SQLite::Database& db,const automation::LaneSpec& target,std::int64_t id) {
    const Payload low=target.minValue?Payload(*target.minValue):Payload(nullptr);
    const Payload high=target.maxValue?Payload(*target.maxValue):Payload(nullptr);
    return defaultRow(db,"automation_lanes",
        {{"id",id},{"owner_kind",target.ownerKind},{"owner_id",target.ownerId},{"param_ref",target.paramRef},
         {"param_name",target.paramName},{"time_base",target.timeBase},{"value_domain",target.valueDomain},
         {"unit",target.unit},{"default_value",target.defaultValue},{"min_value",low},{"max_value",high}});
}
void stageNewLane(SQLite::Database& db, RowEdits& rows, clip_edit::CopyIds& ids, Payload& lane) {
    const auto id = detail::signedInteger(lane.at("id"));
    if (filter_scale::isType(db,lane)) {
        const double value = lane.at("default_value");
        if (value >= .95) filter_scale::markNew(db,rows,id,ids.next("extensions"));
        else lane["default_value"] = filter_scale::previous(value);
    }
    rows.set("automation_lanes",id,lane);
}
Payload flatEnvelope(Payload lane,std::int64_t length) {
    Envelope copied;copied.header={static_cast<std::uint32_t>(FourCC::Automation),
        1,sizeof(AutomationPoint),0,StreamFlags::SortedByTime};
    AutomationPoint point{};point.value=lane.at("default_value");
    copied.points.push_back(point);point.time=length;copied.points.push_back(point);
    return {{"lane",std::move(lane)},{"data",encoded(copied)},{"ranges",Payload::array()}};
}

clip_edit::PreparedEdit prepareLaneRange(Store& store,std::span<const automation::LaneSpec> targets,
        std::int64_t begin,std::int64_t end,double rate,const AutomationRangeCopy* copy) {
    clip_edit::PreparedEdit result;
    try {
        auto& db=store.db();RangeRead read(db);
        validateAutomationRange(targets,begin,end,rate);
        if(copy && copy->envelopes.size()!=targets.size())
            throw std::runtime_error("Select one destination for each copied automation lane.");
        const auto* filename=sqlite3_db_filename(db.getHandle(),"main");
        if(!filename)throw std::runtime_error("automation edit needs a project connection");
        result.sourceFile=filename;
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        const TimeMap time(db);
        clip_edit::CopyIds ids(db);RowEdits rows(db);
        for(std::size_t i=0;i<targets.size();++i) {
            auto lane=rangeLane(db,targets[i]);
            if(!lane && !copy)continue;
            const auto* source=copy?&copy->envelopes[i]:nullptr;
            if(lane)placeLane(store,rows,ids,time,{},*lane,source,{0,begin},{0,end},rate,copy!=nullptr,automation::ClipMove::None,!copy);
            else {
                const auto id=ids.next("automation_lanes");
                lane=newRangeLane(db,targets[i],id);
                stageNewLane(db,rows,ids,*lane);
                if(!placeLane(store,rows,ids,time,{},*lane,source,{0,begin},{0,end},rate,true))
                    rows.set("automation_lanes",id,std::nullopt);
            }
        }
        auto changes=rows.changes();
        if(!changes.empty()) {
            OpRequest request;request.opType="arranger.splice";request.label=copy?"Paste Automation":"Delete Automation";
            request.payload={{"id",0},{"changes",std::move(changes)}};
            result.requests.push_back(std::move(request));
        }
        result.ok=true;
    } catch(const std::exception& exception) {result.error=exception.what();}
    return result;
}
} // namespace

AutomationRangeCopy copyAutomationRange(Store& store,std::span<const automation::LaneSpec> targets,
        std::int64_t begin,std::int64_t end,double rate) {
    AutomationRangeCopy result;
    try {
        auto& db=store.db();RangeRead read(db);
        validateAutomationRange(targets,begin,end,rate);
        const TimeMap time(db);
        result.ticks=end-begin;
        for(const auto& target:targets) {
            if(const auto lane=rangeLane(db,target)) {
                const int base=lane->at("time_base");
                const auto first=nativePosition({0,begin},base,time),last=nativePosition({0,end},base,time);
                if(first>=last)throw std::runtime_error("automation selection is too short for the lane clock");
                result.envelopes.push_back(copyLane(db,*lane,time,first,last,rate,true));
            } else {
                auto flat=target;flat.timeBase=0;
                result.envelopes.push_back(flatEnvelope(newRangeLane(db,flat,1),result.ticks));
            }
        }
        result.ok=true;
    } catch(const std::exception& exception) {result.error=exception.what();}
    return result;
}

automation::PreparedEnvelopeSplice prepareAutomationTransform(Store& store,std::int64_t laneId,
    const AutomationTransform& transform,double rate,std::string_view label,
    std::optional<Payload> selection) {
    try {
        const auto [sourceBegin,sourceEnd,destinationBegin,destinationEnd,values,pushLater]=transform;
        if(sourceBegin<0 || sourceEnd<=sourceBegin || destinationBegin<0 || destinationEnd<=destinationBegin ||
           !std::isfinite(rate) || rate<=0 || rate>768000)
            throw std::runtime_error("automation transform needs positive time spans and a supported rate");
        if(values) {
            const auto& map=*values;
            if(!std::isfinite(map.maximum-map.minimum) ||
               !std::isfinite(map.leftMinimum) || !std::isfinite(map.leftMaximum) ||
               !std::isfinite(map.rightMinimum) || !std::isfinite(map.rightMaximum) ||
               !(map.minimum<map.maximum) || map.leftMinimum>map.leftMaximum ||
               map.rightMinimum>map.rightMaximum)
                throw std::runtime_error("automation transform has invalid value bounds");
        }
        // Edges given as fader heights leave the lane alone at 0 and 1.
        const auto bottom=values && values->faderHeights ? 0. : values ? values->minimum : 0.;
        const auto top=values && values->faderHeights ? 1. : values ? values->maximum : 1.;
        const bool transformValues=values &&
            (values->leftMinimum!=bottom || values->rightMinimum!=bottom ||
             values->leftMaximum!=top || values->rightMaximum!=top);
        if(!transformValues && sourceBegin==destinationBegin && sourceEnd==destinationEnd)
            return {true,{},{}};

        auto& db=store.db();
        RangeRead read(db);
        const auto lane=detail::captureRow(db,"automation_lanes","id",laneId);
        if(!lane || lane->at("time_base")!=0 || lane->at("owner_kind")=="clip")
            throw std::runtime_error("automation transform needs a musical Arrangement lane");
        // SC-513: a fader's lane is drawn on the fader's scale, so its values
        // move by height on that scale; every other lane's linearly.
        const bool fader=automation::laneFloor(*lane)!=engine::kNoFloor;
        if(values && values->faderHeights && !fader)
            throw std::runtime_error("automation transform by fader height needs a fader's lane");
        if(transformValues && fader && !(engine::meterDepth(values->maximum)<1))
            throw std::runtime_error("automation transform needs a fader lane's top above its foot");
        const TimeMap time(db);
        if(sampleAt(time,0,sourceBegin,rate)==sampleAt(time,0,sourceEnd,rate) ||
           sampleAt(time,0,destinationBegin,rate)==sampleAt(time,0,destinationEnd,rate))
            throw std::runtime_error("automation transform is shorter than one sample");
        const auto copy=copyLane(db,*lane,time,sourceBegin,sourceEnd,rate,false);
        if(copy.is_null())return {true,{},{}};
        auto envelope=decode({{"data",copy.at("data")}},0);
        for(const auto& range:copy.at("ranges"))addRange(envelope,range);
        const bool typeMenu = transformValues && copy.value("filterSteps",0) == 10;
        if (typeMenu)
            for (auto& point : envelope.points) point.value = filter_scale::current(point.value);
        const auto length=sourceEnd-sourceBegin;
        if(envelope.points.size()<2 || envelope.points.front().time!=0 || envelope.points.back().time!=length)
            throw std::runtime_error("automation transform does not cover the selected span");

        const auto minimum=lane->at("min_value").is_null() ? -std::numeric_limits<double>::infinity()
                                                            : lane->at("min_value").get<double>();
        const auto maximum=lane->at("max_value").is_null() ? std::numeric_limits<double>::infinity()
                                                            : lane->at("max_value").get<double>();
        // The four edges as heights of a fader's lane, bottom and top at each end.
        std::array<double,4> heights{0,1,0,1};
        if(transformValues && fader) {
            const auto& map=*values;
            heights={map.leftMinimum,map.leftMaximum,map.rightMinimum,map.rightMaximum};
            if(!map.faderHeights)
                for(auto& edge:heights)edge=engine::faderHeight(edge,map.maximum);
        }
        auto transformedValue=[&](double original,double phase) {
            if(!transformValues)return original;
            const auto& map=*values;
            if(fader) {
                const auto low=std::lerp(heights[0],heights[2],phase);
                const auto high=std::lerp(heights[1],heights[3],phase);
                const auto level=std::clamp(engine::faderHeight(original,map.maximum),0.,1.);
                const auto height=std::lerp(low,high,level);
                // A value the gesture leaves at the lane's foot or top keeps
                // its stored value: silence and every quiet value under the
                // meter's last mark share the foot.
                if((level<=0 && height<=0) || (level>=1 && height>=1))
                    return std::clamp(original,minimum,maximum);
                // A value the gesture takes down to the foot is written as
                // the fader's bottom stop writes it: silence, not the -70 dB
                // the foot is drawn and played at (SPEC §6.3.3).
                if(height<=0)
                    return std::clamp(engine::kSilenceDb,minimum,maximum);
                return std::clamp(engine::faderHeightValue(std::min(height,1.),map.maximum),minimum,maximum);
            }
            const auto low=std::lerp(map.leftMinimum,map.rightMinimum,phase);
            const auto high=std::lerp(map.leftMaximum,map.rightMaximum,phase);
            const auto level=std::clamp((original-map.minimum)/(map.maximum-map.minimum),0.,1.);
            auto result=std::clamp(std::lerp(low,high,level),map.minimum,map.maximum);
            // A mixer silence value can be below its displayed floor. Keep
            // that value if the gesture leaves it at the same visual bound.
            if((original<map.minimum && result==map.minimum) ||
               (original>map.maximum && result==map.maximum))
                result=original;
            return std::clamp(result,minimum,maximum);
        };

        std::vector<automation::NativeSpliceKnot> incoming;
        incoming.reserve(envelope.points.size()+2);
        const auto destinationLength=destinationEnd-destinationBegin;
        for(std::size_t i=0;i<envelope.points.size();++i) {
            auto point=envelope.points[i];
            const auto phase=static_cast<long double>(point.time)/static_cast<long double>(length);
            if(destinationLength==length) {
                point.time=destinationBegin+point.time;
            } else {
                const auto scaled=std::round(phase*static_cast<long double>(destinationLength));
                // Assign the endpoint literally to avoid a signed cast at the
                // int64 boundary on platforms where long double equals double.
                point.time=scaled>=static_cast<long double>(destinationLength)
                    ? destinationEnd : destinationBegin+static_cast<std::int64_t>(scaled);
            }
            point.value=transformedValue(point.value,static_cast<double>(phase));
            point.point_id=0;
            const auto slice=envelope.ranges.contains(i)
                ? std::optional<engine::CurveSlice>(sliceAt(envelope,i)) : std::nullopt;
            incoming.push_back({point,slice});
        }
        if(transformValues) {
            const auto playedFloor=automation::laneFloor(*lane);
            for(std::size_t i=0;i+1<incoming.size();++i) {
                auto& outgoing=incoming[i];
                if(!outgoing.slice)continue;
                auto& slice=*outgoing.slice;
                const auto first=engine::curveShape(outgoing.point.curve,slice.begin,outgoing.point.tension);
                const auto last=engine::curveShape(outgoing.point.curve,slice.end,outgoing.point.tension);
                if(!(first<last)) {
                    // Held segments need no sliced value axis after scaling.
                    outgoing.slice.reset();
                    continue;
                }
                if(fader) {
                    const auto from=engine::meterDepth(outgoing.point.value);
                    const auto to=engine::meterDepth(incoming[i+1].point.value);
                    if(from==to) {
                        // Knots at one depth (the quiet range under the
                        // meter's last mark, or the top) play a slice in dB,
                        // from the floor in place of a lower knot when the
                        // other is above it (SPEC §6.3.3). Fit there, so a
                        // slice whose knots stay put plays its bend as before.
                        const auto foot=automation::laneFloor(*lane);
                        auto played=outgoing.point.value,reached=incoming[i+1].point.value;
                        if((played>foot)!=(reached>foot)) {
                            played=std::max(played,foot);
                            reached=std::max(reached,foot);
                        }
                        const auto difference=(reached-played)/(last-first);
                        auto sourceFirst=played-difference*first,sourceLast=sourceFirst+difference;
                        // A fit that starts or ends on the floor comes back a
                        // rounding error away from it.
                        constexpr double onFloor=1e-9;
                        if(std::abs(sourceFirst-foot)<=onFloor)sourceFirst=foot;
                        if(std::abs(sourceLast-foot)<=onFloor)sourceLast=foot;
                        // Only a pair at one depth that the lift to the floor
                        // leaves alone, and that the lane can store, plays the
                        // fitted line; otherwise the segment keeps its shape
                        // between its two knots, as between two depths.
                        if(engine::meterDepth(sourceFirst)!=engine::meterDepth(sourceLast) ||
                           ((sourceFirst>foot)!=(sourceLast>foot) && std::min(sourceFirst,sourceLast)!=foot) ||
                           sourceFirst<minimum || sourceFirst>maximum || sourceLast<minimum || sourceLast>maximum) {
                            outgoing.slice.reset();
                            continue;
                        }
                        slice.sourceFirst=sourceFirst;
                        slice.sourceLast=sourceLast;
                        continue;
                    }
                    // Between two depths a fader's lane plays a slice in meter
                    // depth (engine::curveSliceValue), so the bend is fitted
                    // there (SC-513): solving in dB would leave the slice a
                    // step away from its knots. A fit whose ends fall outside
                    // depth 0..1 (above the scale's top or under its last
                    // mark) has no stored values: clamped ones would miss the
                    // knots, so the segment keeps its shape between its two
                    // knots instead.
                    const auto slope=(to-from)/(last-first);
                    const auto firstDepth=from-slope*first,lastDepth=firstDepth+slope;
                    constexpr double slack=1e-9;
                    const auto playable=[&](double depth) { return depth>=-slack && depth<=1+slack; };
                    const auto sourceFirst=engine::meterLevel(std::clamp(firstDepth,0.,1.));
                    const auto sourceLast=engine::meterLevel(std::clamp(lastDepth,0.,1.));
                    if(!playable(firstDepth) || !playable(lastDepth) ||
                       sourceFirst<minimum || sourceFirst>maximum || sourceLast<minimum || sourceLast>maximum) {
                        outgoing.slice.reset();
                        continue;
                    }
                    slice.sourceFirst=sourceFirst;
                    slice.sourceLast=sourceLast;
                    continue;
                }
                // Preserve the normalized bend over the retained source domain,
                // fitting its two values to the transformed adjacent knots as
                // every reader plays them (SPEC §6.3.3): between a knot on a
                // fader's floor and one above it, the segment runs from the floor.
                auto from=outgoing.point.value,to=incoming[i+1].point.value;
                if((from>playedFloor)!=(to>playedFloor)) {
                    from=std::max(from,playedFloor);
                    to=std::max(to,playedFloor);
                }
                const auto difference=(to-from)/(last-first);
                // Each source value from its own knot, so a slice ending at the
                // segment's end (last==1) or starting at its start (first==0)
                // keeps that knot's value exactly, the floor included.
                auto sourceFirst=from-difference*first;
                auto sourceLast=to+difference*(1-last);
                // Readers lift a source value under the floor to the floor when
                // the other is above it. Only a pair that the lift leaves alone
                // (to rounding) plays the fitted line; otherwise the segment
                // keeps its shape between the two knots without a slice.
                if((sourceFirst>playedFloor)!=(sourceLast>playedFloor)) {
                    auto& lower=sourceFirst<sourceLast?sourceFirst:sourceLast;
                    const auto tolerance=1e-9*std::max({1.,std::abs(from),std::abs(to)});
                    if(!(std::abs(lower-playedFloor)<=tolerance)) {
                        outgoing.slice.reset();
                        continue;
                    }
                    lower=playedFloor;
                }
                slice.sourceFirst=sourceFirst;
                slice.sourceLast=sourceLast;
            }
        }

        auto begin=std::min(sourceBegin,destinationBegin);
        auto end=std::max(sourceEnd,destinationEnd);
        std::optional<std::int64_t> beginsAt, endsAt;
        // SC-552: with pushLater the envelope after the source span follows
        // its end, its curves kept, and nothing after it is cut.
        const auto original=decode(copy.at("row"),0);
        const auto lastTime=original.points.back().time;
        // SC-772: Shift on the left handle translates the preceding envelope.
        // A range that reaches past song zero is cut at zero on its original curve.
        if(pushLater && destinationBegin!=sourceBegin && original.points.front().time<=sourceBegin) {
            const auto shift=destinationBegin-sourceBegin;
            const auto first=std::max(original.points.front().time,-shift);
            begin=std::min(original.points.front().time,first+shift);
            if(first<sourceBegin && sampleAt(time,0,first,rate)<sampleAt(time,0,sourceBegin,rate)) {
                const auto prefix=copyLane(db,*lane,time,first,sourceBegin,rate,false);
                auto before=decode({{"data",prefix.at("data")}},0);
                for(const auto& range:prefix.at("ranges"))addRange(before,range);
                std::vector<automation::NativeSpliceKnot> earlier;
                earlier.reserve(before.points.size());
                const auto joined=incoming.front().point.value;
                for(std::size_t i=0;i<before.points.size();++i) {
                    auto point=before.points[i];
                    point.time+=first+shift;
                    point.point_id=0;
                    if(typeMenu)point.value=filter_scale::current(point.value);
                    if(i+1==before.points.size() &&
                       std::abs(point.value-joined)<=1e-9*std::max(1.,std::abs(joined)))break;
                    auto slice=before.ranges.contains(i)
                        ? std::optional<engine::CurveSlice>(sliceAt(before,i)) : std::nullopt;
                    if(typeMenu && slice) {
                        slice->sourceFirst=filter_scale::current(slice->sourceFirst);
                        slice->sourceLast=filter_scale::current(slice->sourceLast);
                    }
                    earlier.push_back({point,slice});
                }
                incoming.insert(incoming.begin(),earlier.begin(),earlier.end());
            }
            beginsAt=incoming.front().point.time;
        }
        if(pushLater && destinationEnd!=sourceEnd && lastTime>sourceEnd) {
            const auto tail=copyLane(db,*lane,time,sourceEnd,lastTime+1,rate,false);
            auto after=decode({{"data",tail.at("data")}},0);
            for(const auto& range:tail.at("ranges"))addRange(after,range);
            after.points.pop_back();
            if (typeMenu) {
                for (auto& point : after.points) point.value = filter_scale::current(point.value);
                for (auto& entry : after.ranges)
                    for (const auto* side : {"source_first","source_last"})
                        entry.second[side] = filter_scale::current(entry.second.at(side).get<double>());
            }
            // The tail's first knot carries its outgoing curve, so it takes
            // the place of the span's last knot unless the two make a step.
            const auto joined=incoming.back().point.value;
            if(std::abs(after.points.front().value-joined)<=1e-9*std::max(1.,std::abs(joined)))
                incoming.pop_back();
            for(std::size_t i=0;i<after.points.size();++i) {
                auto point=after.points[i];
                point.time+=destinationEnd;
                point.point_id=0;
                const auto slice=after.ranges.contains(i)
                    ? std::optional<engine::CurveSlice>(sliceAt(after,i)) : std::nullopt;
                incoming.push_back({point,slice});
            }
            end=lastTime+std::max<std::int64_t>(0,destinationEnd-sourceEnd);
            // Pulled in, the envelope ends at its moved last knot: nothing stays where it used to end.
            endsAt=lastTime+(destinationEnd-sourceEnd);
        }
        if(begin<incoming.front().point.time) {
            AutomationPoint hold{};
            hold.time=begin;
            hold.value=incoming.front().point.value;
            incoming.insert(incoming.begin(),automation::NativeSpliceKnot{hold,{}});
        }
        if(end>incoming.back().point.time) {
            AutomationPoint hold{};
            hold.time=end;
            hold.value=incoming.back().point.value;
            incoming.push_back({hold,{}});
        }
        return automation::prepareEnvelopeSplice(store,laneId,begin,end,incoming,rate,
            automation::kSplicePointBudget,label,std::move(selection),endsAt,typeMenu,beginsAt);
    } catch(const std::exception& error) {
        return {false,error.what(),{}};
    }
}

clip_edit::PreparedEdit prepareDeleteAutomationRange(Store& store,std::span<const automation::LaneSpec> targets,
        std::int64_t begin,std::int64_t end,double rate) {
    return prepareLaneRange(store,targets,begin,end,rate,nullptr);
}

clip_edit::PreparedEdit preparePasteAutomationRange(Store& store,const AutomationRangeCopy& copy,
        std::span<const automation::LaneSpec> targets,std::int64_t at,double rate) {
    clip_edit::PreparedEdit result;
    if(!copy.ok){result.error=copy.error;return result;}
    try {
        return prepareLaneRange(store,targets,at,addTime(at,copy.ticks),rate,&copy);
    } catch(const std::exception& exception) {result.error=exception.what();return result;}
}

Payload copyAutomationTime(Store& store,const TimeMap& time,std::int64_t beginTicks,std::int64_t endTicks,
                           std::int64_t beginNanos,std::int64_t endNanos,double rate) {
    Payload result=Payload::array();auto& db=store.db();
    SQLite::Statement lanes(db,"SELECT * FROM automation_lanes ORDER BY id");
    while(lanes.executeStep()) {
        const auto lane=detail::captureQueryRow(lanes);
        const auto base=detail::signedInteger(lane.at("time_base"));
        auto copied=copyLane(db,lane,time,base==0?beginTicks:beginNanos,base==0?endTicks:endNanos,rate,true);
        if(!copied.is_null())result.push_back(std::move(copied));
    }
    return result;
}

// Only a single-clip copy can leave its project. Keep the clip's own streams
// intact, but take the control identities with them, never just the row IDs.
void captureClipTargets(Store& store,Payload& image) {
    auto& lanes=image["clipTargets"];lanes=Payload::array();
    for(const auto& data:image.at("children").at("automation_data")) {
        const auto id=detail::signedInteger(data.at("lane_id"));
        if(auto lane=detail::captureRow(store.db(),"automation_lanes","id",id)) {
            if(lane->at("owner_kind")=="clip" && lane->at("owner_id")!=image.at("id"))continue;
            if (filter_scale::isType(store.db(), *lane))
                image["filterScales"][std::to_string(id)] = filter_scale::expanded(store.db(),id);
            lanes.push_back(*lane);
        }
    }
    auto& addresses=image["addresses"];addresses=Payload::array();
    for(const auto& owner:trackOwners(store.db(),detail::signedInteger(image.at("row").at("track_id")),true))
        addresses.push_back({{"kind",owner.kind},{"id",owner.id},{"address",owner.address}});
}
bool remapClipTargets(Store& store,Payload& image,Payload& envelopes,clip_edit::CopyIds& ids) {
    const auto track=detail::signedInteger(image.at("row").at("track_id"));
    const auto owners=trackOwners(store.db(),track,true);
    const auto target=[&](const Payload& lane)->const AutomationOwner* {
        const AutomationOwner* match=nullptr;
        for(const auto& address:image.at("addresses")) {
            if(lane.at("owner_kind")!=address.at("kind") || lane.at("owner_id")!=address.at("id"))continue;
            for(const auto& owner:owners) {
                if(address.at("kind")!=owner.kind || address.at("address")!=owner.address)continue;
                if(match)return nullptr;
                match=&owner;
            }
        }
        return match;
    };
    bool omitted=false;
    for(auto it=envelopes.begin();it!=envelopes.end();) {
        auto& lane=it->at("lane");
        if(const auto* owner=target(lane)) {
            lane["owner_id"]=owner->id;
            (*it)["track"]=track;
            ++it;
        } else {it=envelopes.erase(it);omitted=true;}
    }
    std::map<std::int64_t,std::int64_t> lanes;
    for(auto lane:image.at("clipTargets")) {
        const auto key=detail::signedInteger(lane.at("id"));
        if(lanes.contains(key))continue;
        if(lane.at("owner_kind")=="clip")lane["owner_id"]=image.at("id");
        else {
            const auto* owner=target(lane);
            if(!owner)continue;
            const auto existing=ownerLanes(store.db(),*owner);
            const auto found=std::find_if(existing.begin(),existing.end(),[&](const auto& row){
                return row.at("param_ref")==lane.at("param_ref");
            });
            if(found!=existing.end()) {
                if(sameControl(lane,*found) && lane.at("time_base")==found->at("time_base"))
                    lanes[key]=detail::signedInteger(found->at("id"));
                continue;
            }
            lane["owner_id"]=owner->id;
            if (image.contains("filterScales") && image.at("filterScales").contains(std::to_string(key)) &&
                !image.at("filterScales").at(std::to_string(key)).get<bool>())
                lane["default_value"] = filter_scale::current(lane.at("default_value"));
            lane["default_value"]=destinationDefault(store.db(),*owner,lane);
        }
        lane["id"]=lanes[key]=ids.next("automation_lanes");
        if(!image.contains("owned_lanes"))
            image["owned_lanes"]={{"automation_lanes",Payload::array()},{"automation_data",Payload::array()},
                                  {"automation_segment_ranges",Payload::array()}};
        image["owned_lanes"]["automation_lanes"].push_back(std::move(lane));
    }
    if (image.contains("filterScales")) {
        Payload mapped = Payload::object();
        for (const auto& [key,id] : lanes) {
            const auto name = std::to_string(key);
            if (image.at("filterScales").contains(name))
                mapped[std::to_string(id)] = image.at("filterScales").at(name);
        }
        image["filterScales"] = std::move(mapped);
    }
    auto& children=image.at("children");
    auto& streams=children.at("automation_data");
    std::set<std::int64_t> dropped;
    for(auto it=streams.begin();it!=streams.end();) {
        const auto lane=lanes.find(detail::signedInteger(it->at("lane_id")));
        if(lane!=lanes.end()) {(*it)["lane_id"]=lane->second;++it;}
        else {
            dropped.insert(detail::signedInteger(it->at("id")));
            it=streams.erase(it);
        }
    }
    auto& ranges=children.at("automation_segment_ranges");
    for(auto it=ranges.begin();it!=ranges.end();)
        if(dropped.contains(detail::signedInteger(it->at("data_id"))))it=ranges.erase(it);
        else ++it;
    return omitted || !dropped.empty();
}

// Clip envelopes arrive independently of the Arrangement automation lock.
// Promote before placing global envelopes. Convert the copied bytes once
// the global edit has also had its chance to introduce the eleventh choice.
void stageFilterClip(Store& store, RowEdits& rows, clip_edit::CopyIds& ids, const Payload& image, bool finish) {
    const auto& scales = image.at("filterScales");
    if (!finish && image.contains("owned_lanes"))
        for (auto lane : image.at("owned_lanes").at("automation_lanes"))
            if (scales.contains(std::to_string(detail::signedInteger(lane.at("id")))))
                stageNewLane(store.db(),rows,ids,lane);
    const auto& children = image.at("children");
    for (const auto& data : children.at("automation_data")) {
        const auto id = detail::signedInteger(data.at("lane_id"));
        const auto key = std::to_string(id);
        if (!scales.contains(key)) continue;
        const auto lane = rows.current("automation_lanes",id);
        if (!lane || !filter_scale::isType(store.db(), *lane)) throw std::runtime_error("The copied Type lane changed.");
        const bool source = scales.at(key), target = filter_scale::expanded(store.db(),id,&rows);
        if (!finish) {
            if (!source || target) continue;
            auto stream = decode(data,lane->at("time_base").get<int>());
            const auto& ranges = children.at("automation_segment_ranges");
            const bool pointNeedsEleven = std::any_of(stream.points.begin(),stream.points.end(),
                                                      [](const auto& point) { return point.value >= .95; });
            const bool rangeNeedsEleven = std::any_of(ranges.begin(),ranges.end(),[&](const Payload& range) {
                return range.at("data_id") == data.at("id") &&
                       (range.at("source_first").get<double>() >= .95 ||
                        range.at("source_last").get<double>() >= .95);
            });
            if (pointNeedsEleven || rangeNeedsEleven)
                filter_scale::promote(store.db(),rows,id,ids.next("extensions"));
            continue;
        }
        if (source == target) {
            if (source) {
                rows.set("automation_data",detail::signedInteger(data.at("id")),data);
                for (const auto& range : children.at("automation_segment_ranges")) {
                    if (range.at("data_id") != data.at("id")) continue;
                    rows.set("automation_segment_ranges",detail::signedInteger(range.at("id")),range);
                }
            }
            continue;
        }
        auto stream = decode(data,lane->at("time_base").get<int>());
        const auto convert = source ? filter_scale::previous : filter_scale::current;
        for (auto& point : stream.points) point.value = convert(point.value);
        auto copy = data;
        copy["data"] = encoded(stream);
        rows.set("automation_data",detail::signedInteger(data.at("id")),copy);
        for (auto range : children.at("automation_segment_ranges")) {
            if (range.at("data_id") != data.at("id")) continue;
            for (const auto* side : {"source_first","source_last"})
                range[side] = convert(range.at(side).get<double>());
            rows.set("automation_segment_ranges",detail::signedInteger(range.at("id")),range);
        }
    }
}

Payload copyAutomationMaterial(Store& store,const TimeMap& time,std::int64_t track,
                               clip_edit::TimePoint first,clip_edit::TimePoint last,double rate) {
    Payload result=Payload::array();
    for(const auto& owner:trackOwners(store.db(),track)) {
        for(const auto& lane:ownerLanes(store.db(),owner)) {
            const auto base=static_cast<int>(detail::signedInteger(lane.at("time_base")));
            auto copy=copyLane(store.db(),lane,time,nativePosition(first,base,time),nativePosition(last,base,time),rate,false);
            if(copy.is_null())continue;
            copy["track"]=track;copy["address"]=owner.address;
            result.push_back(std::move(copy));
        }
    }
    return result;
}

void placeAutomationMaterial(Store& store,RowEdits& rows,clip_edit::CopyIds& ids,const TimeMap& time,
                             std::int64_t track,clip_edit::TimePoint first,clip_edit::TimePoint last,
                             const Payload& copied,double rate,automation::ClipMove move,bool deleteRange) {
    const auto owners=trackOwners(store.db(),track);
    // Snapshot just the new controls and global stream identities. Later
    // placements in this call must not change the initial owner matching.
    GlobalLanes staged;
    rows.visitChanges("automation_data", [&](const Payload&,const Payload&,const Payload& row) {
        if (!row.is_null() && row.at("clip_id").is_null())
            staged.insert(detail::signedInteger(row.at("lane_id")));
    });
    std::vector<Payload> added;
    rows.visitChanges("automation_lanes", [&](const Payload&,const Payload& before,const Payload& lane) {
        if (before.is_null() && !lane.is_null()) added.push_back(lane);
    });
    for(const auto& owner:owners) {
        auto lanes=ownerLanes(store.db(),owner);
        for(const auto& lane:added)
            if(lane.at("owner_kind")==owner.kind && lane.at("owner_id")==owner.id)lanes.push_back(lane);
        std::vector<const Payload*> matching;
        for(const auto& envelope:copied) {
            const auto& source=envelope.at("lane");
            if(source.at("owner_kind")!=owner.kind)continue;
            if(envelope.at("track")==track) {
                if(source.at("owner_id")!=owner.id)continue;
            } else {
                if(envelope.at("address")!=owner.address)continue;
                const auto count=std::count_if(owners.begin(),owners.end(),[&](const auto& candidate) {
                    return candidate.kind==owner.kind && candidate.address==owner.address;
                });
                if(count!=1)continue;
            }
            matching.push_back(&envelope);
        }
        for(const auto& lane:lanes) {
            const auto source=std::find_if(matching.begin(),matching.end(),[&](const auto* envelope) {
                return sameControl(lane,envelope->at("lane"));
            });
            placeLane(store,rows,ids,time,staged,lane,source==matching.end()?nullptr:*source,first,last,rate,false,move,deleteRange);
        }
        for(const auto* envelope:matching) {
            auto lane=envelope->at("lane");
            if(std::any_of(lanes.begin(),lanes.end(),[&](const auto& target) {
                return lane.at("param_ref")==target.at("param_ref");
            }))continue;
            const auto id=ids.next("automation_lanes");
            lane["id"]=id;lane["owner_id"]=owner.id;lane["visible"]=0;
            if (envelope->value("filterSteps",0) == 10)
                lane["default_value"] = filter_scale::current(lane.at("default_value"));
            lane["default_value"]=destinationDefault(store.db(),owner,lane);
            stageNewLane(store.db(),rows,ids,lane);
            if(placeLane(store,rows,ids,time,staged,lane,envelope,first,last,rate))
                lanes.push_back(std::move(lane));
            else rows.set("automation_lanes",id,std::nullopt);
        }
    }
}

static bool sameTimeLaneContract(const Payload& a, const Payload& b) {
    for (const char* column : {"id", "owner_kind", "owner_id", "param_ref", "time_base",
                               "value_domain", "unit", "min_value", "max_value"})
        if (a.at(column) != b.at(column)) return false;
    return true;
}

void pasteAutomationTime(Store& store,RowEdits& plan,clip_edit::CopyIds& ids,const Payload& clipboard,
                        std::int64_t atTicks,std::int64_t ticks,std::int64_t atNanos,
                        std::int64_t nanos,double rate) {
    (void)rate;auto& db=store.db();
    for(const auto& item:clipboard) {
        const auto& capturedLane=item.at("lane");const auto laneId=detail::signedInteger(capturedLane.at("id"));
        auto lane=plan.current("automation_lanes",laneId);
        const int steps = item.value("filterSteps",0);
        const bool changed = steps != 0 && lane && filter_scale::isType(db,*lane) &&
                             (steps == 11) != filter_scale::expanded(db,laneId,&plan);
        if(!lane || !sameTimeLaneContract(*lane,capturedLane))throw std::runtime_error("automation clipboard lane changed its owner or contract");
        const int base=static_cast<int>(detail::signedInteger(lane->at("time_base")));
        if(base!=0 && base!=1)throw std::runtime_error("automation clipboard has an unknown clock");
        const auto at=base==0?atTicks:atNanos,span=base==0?ticks:nanos,end=addTime(at,span);
        Payload copiedRow={{"data",item.at("data")}};Envelope copied=decode(copiedRow,base);
        if(copied.points.empty() || copied.points.front().time!=0 || copied.points.back().time!=span)
            throw std::runtime_error("automation clipboard does not cover its full time span");
        for(const auto& range:item.at("ranges"))addRange(copied,range);
        if (changed) {
            const bool pointNeedsEleven = std::any_of(copied.points.begin(),copied.points.end(),
                                                      [](const auto& point) { return point.value >= .95; });
            const bool rangeNeedsEleven = std::any_of(copied.ranges.begin(),copied.ranges.end(),
                                                      [](const auto& entry) {
                                                          const Payload& range = entry.second;
                                                          return range.at("source_first").get<double>() >= .95 ||
                                                                 range.at("source_last").get<double>() >= .95;
                                                      });
            if (steps == 11 && (pointNeedsEleven || rangeNeedsEleven)) {
                filter_scale::promote(db,plan,laneId,ids.next("extensions"));
                lane = plan.current("automation_lanes",laneId);
            } else {
                const auto convert = steps == 10 ? filter_scale::current : filter_scale::previous;
                for (auto& point : copied.points) point.value = convert(point.value);
                for (auto& entry : copied.ranges)
                    for (const auto* side : {"source_first","source_last"})
                        entry.second[side] = convert(entry.second.at(side).get<double>());
            }
        }
        std::optional<Payload> current;std::int64_t dataId=0;
        SQLite::Statement stored(db,"SELECT id FROM automation_data WHERE lane_id=? AND clip_id IS NULL");stored.bind(1,laneId);
        if(stored.executeStep()){dataId=stored.getColumn(0).getInt64();current=plan.current("automation_data",dataId);}
        Envelope target;Payload row;
        if(current) {
            row=*current;target=decode(row,base);std::set<std::int64_t> rangeIds;
            SQLite::Statement ranges(db,"SELECT id FROM automation_segment_ranges WHERE data_id=?");ranges.bind(1,dataId);
            while(ranges.executeStep())rangeIds.insert(ranges.getColumn(0).getInt64());
            for(const auto& change:plan.changes())if(change.at("table")=="automation_segment_ranges") {
                const auto& before=change.at("before");const auto& after=change.at("after");
                if((!before.is_null() && before.at("data_id")==dataId) || (!after.is_null() && after.at("data_id")==dataId))
                    rangeIds.insert(detail::signedInteger(change.at("id")));
            }
            for(const auto key:rangeIds)if(auto range=plan.current("automation_segment_ranges",key);range && range->at("data_id")==dataId)addRange(target,*range);
        } else {
            dataId=ids.next("automation_data");
            if(!item.at("row").is_null()) {
                row=item.at("row");row["id"]=dataId;row["lane_id"]=laneId;row["clip_id"]=nullptr;
            } else row=defaultRow(db,"automation_data",{{"id",dataId},{"lane_id",laneId},{"data",item.at("data")}});
            target.header=copied.header;target.trailer=copied.trailer;
        }
        std::set<std::uint64_t> used;
        for(const auto& point:target.points)used.insert(point.point_id);
        std::uint64_t nextId=1;
        auto freshId=[&]() {
            while(used.contains(nextId)){if(nextId==std::numeric_limits<std::uint64_t>::max())throw std::runtime_error("automation point ids exhausted");++nextId;}
            const auto result=nextId;used.insert(result);return result;
        };
        Envelope output;output.header=target.header;output.trailer=target.trailer;
        auto append=[&](const Envelope& source,std::size_t index,AutomationPoint point,bool clone) {
            const auto destination=output.points.size();if(clone)point.point_id=freshId();output.points.push_back(point);
            if(const auto found=source.ranges.find(index);found!=source.ranges.end()) {
                auto range=found->second;
                if(clone)range["id"]=ids.next("automation_segment_ranges");
                range["data_id"]=dataId;range["record_index"]=static_cast<std::int64_t>(destination);range["clip_id"]=nullptr;
                output.ranges[destination]=std::move(range);
            }
        };
        for(std::size_t index=0;index<target.points.size() && target.points[index].time<=at;++index)
            append(target,index,target.points[index],false);
        const auto lastPrefix=output.points.size();
        if(target.points.empty()) {
            AutomationPoint guard{};guard.time=at;guard.value=lane->at("default_value");guard.point_id=freshId();output.points.push_back(guard);
        }
        for(std::size_t index=0;index<copied.points.size();++index) {
            auto point=copied.points[index];point.time=addTime(at,point.time);append(copied,index,point,true);
        }
        const auto suffix=static_cast<std::size_t>(std::lower_bound(target.points.begin(),target.points.end(),end,[](const auto& point,auto position){return point.time<position;})-target.points.begin());
        if(suffix==target.points.size() || target.points[suffix].time!=end) {
            // Insert Silence emits only one guard before the first or after
            // the last point. Restore that held target value at the far join.
            AutomationPoint guard{};guard.time=end;guard.curve=0;guard.point_id=freshId();
            guard.value=target.points.empty()?lane->at("default_value").get<double>():
                lastPrefix?target.points[lastPrefix-1].value:target.points.front().value;
            output.points.push_back(guard);
        }
        for(std::size_t index=suffix;index<target.points.size();++index)append(target,index,target.points[index],false);
        row["data"]=encoded(output);plan.set("automation_data",dataId,row);
        std::set<std::int64_t> retained;
        for(const auto& [index,range]:output.ranges){(void)index;const auto key=detail::signedInteger(range.at("id"));retained.insert(key);plan.set("automation_segment_ranges",key,range);}
        for(const auto& [index,range]:target.ranges){(void)index;const auto key=detail::signedInteger(range.at("id"));if(!retained.contains(key))plan.set("automation_segment_ranges",key,std::nullopt);}
    }
}

}
