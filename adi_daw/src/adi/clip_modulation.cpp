// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/clip_modulation.hpp"
#include "adi/row_capture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace adi::clip_mod {
namespace {
Lane control(std::string_view name) {
    const auto found=std::find(names.begin(),names.end(),name);
    if(found==names.end())throw std::runtime_error("unknown clip envelope");
    return static_cast<Lane>(found-names.begin());
}
void validate(Lane lane,const Envelope& e) {
    if(e.start<0 || e.end<=e.start || e.loopStart<0 || e.length<=0 ||
       e.loopStart>std::numeric_limits<std::int64_t>::max()-e.length ||
       e.points.empty() || e.points.size()>1000000)
        throw std::runtime_error("invalid clip envelope region or point count");
    std::int64_t last=-1;
    std::set<std::uint64_t> ids;
    for(const auto& p:e.points) {
        if(p.time<last || !(p.value>=low[lane] && p.value<=high[lane]) || p.curve>1 ||
           p.flags || p.reserved || p.tension!=0 || !ids.insert(p.point_id).second)
            throw std::runtime_error("invalid clip envelope point");
        last=p.time;
    }
}
}
double Envelope::time(double local,double elapsed) const noexcept {
    if(linked)return local;
    const auto pos=static_cast<double>(start)+elapsed;
    const auto begin=static_cast<double>(loopStart),span=static_cast<double>(length);
    if(loop && pos>=begin+span)return begin+std::fmod(pos-begin,span);
    return loop?pos:std::min(pos,static_cast<double>(end));
}
double Envelope::at(double tick) const noexcept {
    const auto right=std::upper_bound(points.begin(),points.end(),tick,
        [](double t,const auto& p){return t<static_cast<double>(p.time);});
    if(right==points.begin())return points.front().value;
    const auto& left=right[-1];
    if(right==points.end() || !left.curve)return left.value;
    return std::lerp(left.value,right->value,(tick-static_cast<double>(left.time))/
                     static_cast<double>(right->time-left.time));
}
std::map<std::int64_t,Lanes> read(const SQLite::Database& db,std::optional<std::int64_t> clip) {
    std::map<std::int64_t,Lanes> result;
    if(!db.tableExists("clip_modulation"))return result;
    SQLite::Statement row(db,std::string("SELECT clip_id,id,lane,domain,linked,loop_enabled,start_ticks,"
        "end_ticks,loop_start_ticks,loop_len_ticks,data FROM clip_modulation")+(clip?" WHERE clip_id=?":""));
    if(clip)row.bind(1,*clip);
    while(row.executeStep()) {
        const auto lane=control(row.getColumn(2).getString());
        auto& e=result[row.getColumn(0).getInt64()][lane];
        e.id=row.getColumn(1).getInt64();
        e.linked=row.getColumn(4).getInt()!=0;e.loop=row.getColumn(5).getInt()!=0;
        e.start=row.getColumn(6).getInt64();e.end=row.getColumn(7).getInt64();
        e.loopStart=row.getColumn(8).getInt64();e.length=row.getColumn(9).getInt64();
        const auto blob=row.getColumn(10);
        const auto size=static_cast<std::size_t>(blob.getBytes());
        StreamReader<AutomationPoint> reader({static_cast<const std::byte*>(blob.getBlob()),size},FourCC::Automation);
        auto points=reader.all(1000000);
        if(row.getColumn(3).getString()!=domains[lane] || !points || reader.version()!=1 ||
           reader.header().flags!=StreamFlags::SortedByTime || reader.hasUnknownTail() ||
           size!=sizeof(StreamHeader)+points->size()*sizeof(AutomationPoint))
            throw std::runtime_error("unsupported clip modulation stream");
        e.points=std::move(*points);
        validate(lane,e);
    }
    return result;
}
Payload edit(std::int64_t clip,Lane lane,const Envelope& e) {
    Payload values=Payload::object();
    if(!e.points.empty()) {
        values={{"linked",e.linked},{"loop",e.loop},{"start",e.start},{"end",e.end},
                {"loopStart",e.loopStart},{"length",e.length},{"points",Payload::array()}};
        if(e.id)values["row"]=e.id;
        for(const auto& p:e.points)values["points"].push_back({p.time,p.value,p.curve,p.point_id});
    }
    return {{"id",clip},{"lane",names[lane]},{"envelope",std::move(values)}};
}
namespace {
bool inverse(OpContext& context,const Payload& request,Payload& result,std::string& error) {
    try {
        const auto id=detail::signedInteger(request.at("id"));
        const auto lane=control(request.at("lane").get<std::string>());
        result=edit(id,lane,read(context.db,id)[id][lane]);
        return true;
    } catch(const std::exception& ex){error=ex.what();return false;}
}
bool apply(OpContext& context,const Payload& request,std::string& error) {
    try {
        const auto id=detail::signedInteger(request.at("id"));
        const auto lane=control(request.at("lane").get<std::string>());
        const auto& values=request.at("envelope");
        if(values.empty()) {
            SQLite::Statement clear(context.db,"DELETE FROM clip_modulation WHERE clip_id=? AND lane=?");
            clear.bind(1,id);clear.bind(2,names[lane]);clear.exec();return true;
        }
        Envelope e;
        if(values.contains("row"))e.id=detail::signedInteger(values.at("row"));
        e.linked=values.at("linked").get<bool>();e.loop=values.at("loop").get<bool>();
        e.start=detail::signedInteger(values.at("start"));e.end=detail::signedInteger(values.at("end"));
        e.loopStart=detail::signedInteger(values.at("loopStart"));e.length=detail::signedInteger(values.at("length"));
        const auto& points=values.at("points");
        if(!points.is_array() || points.size()>1000000)throw std::runtime_error("invalid envelope data");
        for(const auto& p:points) {
            if(!p.is_array() || p.size()!=4 || !(p[2]==0 || p[2]==1) || !p[3].is_number_integer() || p[3]<0)
                throw std::runtime_error("invalid clip envelope record");
            e.points.push_back({detail::signedInteger(p[0]),p[1].get<double>(),0,p[2].get<std::uint8_t>(),
                                0,0,p[3].get<std::uint64_t>()});
        }
        validate(lane,e);
        const auto data=writeStream<AutomationPoint>(FourCC::Automation,e.points);
        SQLite::Statement save(context.db,"INSERT INTO clip_modulation(clip_id,lane,domain,data,linked,loop_enabled,"
            "start_ticks,end_ticks,loop_start_ticks,loop_len_ticks,id) VALUES(?,?,?,?,?,?,?,?,?,?,?) "
            "ON CONFLICT(clip_id,lane) DO UPDATE SET data=excluded.data,linked=excluded.linked,"
            "loop_enabled=excluded.loop_enabled,start_ticks=excluded.start_ticks,end_ticks=excluded.end_ticks,"
            "loop_start_ticks=excluded.loop_start_ticks,loop_len_ticks=excluded.loop_len_ticks");
        save.bind(1,id);save.bind(2,names[lane]);save.bind(3,domains[lane]);
        save.bind(4,data.data(),static_cast<int>(data.size()));save.bind(5,e.linked?1:0);save.bind(6,e.loop?1:0);
        save.bind(7,e.start);save.bind(8,e.end);save.bind(9,e.loopStart);save.bind(10,e.length);
        if(e.id)save.bind(11,e.id);else save.bind(11);
        save.exec();return true;
    } catch(const std::exception& ex){error=ex.what();return false;}
}
}
const OpDescriptor& operation() {
    static constexpr std::array<Field,3> fields={{{"id",FieldType::Int},{"lane",FieldType::Text},{"envelope",FieldType::Object}}};
    static const OpDescriptor op={"audioClip.setEnvelope","Set clip envelope",Scope::Edit,EngineImpact::GraphRebuild,
                                  fields,false,false,apply,inverse,""};
    return op;
}
}
