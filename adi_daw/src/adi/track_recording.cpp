// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/track_recording.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <stdexcept>
namespace adi {
namespace {
constexpr const char* table="track_recording_options";
constexpr const char* tripletTable="track_record_quantize_triplets";
constexpr std::string_view manualArmPrefix = "record.trackArm.";
bool gridValid(std::string_view grid){return trackRecordingGridTicks(grid) != 0;}
// SC-562: a triplet Settings default is its straight base plus `triplets` (ADR-0286 d5).
struct TripletDefault{std::string_view token,grid,triplets;};
constexpr std::array<TripletDefault,4> tripletDefaults{{{"1/8T","1/8","only"},{"1/8+1/8T","1/8","with"},{"1/16T","1/16","only"},{"1/16+1/16T","1/16","with"}}};
const TripletDefault* tripletDefault(std::string_view choice) {
    const auto found=std::ranges::find(tripletDefaults,choice,&TripletDefault::token);
    return found==tripletDefaults.end()?nullptr:&*found;
}
std::int64_t trackId(const Payload& payload){return detail::signedInteger(payload.at("id"));}
void ensureTrack(SQLite::Database& db,std::int64_t id) {
    SQLite::Statement found(db,"SELECT 1 FROM tracks WHERE id=?");found.bind(1,id);
    if(!found.executeStep())throw std::runtime_error("recording options need an existing track");
}
bool inverse(OpContext& context,const Payload& payload,Payload& result,std::string& error) {
    try {
        const auto id=trackId(payload);ensureTrack(context.db,id);result={{"id",id}};
        const auto row=detail::captureRow(context.db,table,"track_id",id);if(row)result["row"]=*row;
        const auto triplets=context.db.tableExists(tripletTable)?detail::captureRow(context.db,tripletTable,"track_id",id):std::nullopt;
        result["triplets"]=triplets?*triplets:Payload(nullptr);
        return true;
    }catch(const std::exception& exception){error=exception.what();return false;}
}
bool restore(OpContext& context,const Payload& payload,std::string& error) {
    try {
        const auto id=trackId(payload);ensureTrack(context.db,id);
        if(!payload.contains("row")||payload.at("row").is_null()) {
            SQLite::Statement erase(context.db,"DELETE FROM track_recording_options WHERE track_id=?");erase.bind(1,id);erase.exec();
        } else {
            const auto& row=payload.at("row");if(detail::signedInteger(row.at("track_id"))!=id)throw std::runtime_error("recording options identity differs");
            const bool exists=detail::captureRow(context.db,table,"track_id",id).has_value();
            detail::restoreRow(context.db,table,row,exists?"track_id":"");
        }
        // Absent (a pre-1.32 inverse) leaves the triplet row alone; null restores absence.
        if(!payload.contains("triplets"))return true;
        const auto& tripletRow=payload.at("triplets");
        if(tripletRow.is_null()) {
            if(context.db.tableExists(tripletTable)) {
                SQLite::Statement erase(context.db,"DELETE FROM track_record_quantize_triplets WHERE track_id=?");erase.bind(1,id);erase.exec();
            }
            return true;
        }
        if(detail::signedInteger(tripletRow.at("track_id"))!=id)throw std::runtime_error("record quantize triplets identity differs");
        const bool tripletExists=detail::captureRow(context.db,tripletTable,"track_id",id).has_value();
        detail::restoreRow(context.db,tripletTable,tripletRow,tripletExists?"track_id":"");return true;
    }catch(const std::exception& exception){error=exception.what();return false;}
}
bool update(OpContext& context,const Payload& payload,std::string& error,int field) {
    try {
        const auto id=trackId(payload);ensureTrack(context.db,id);
        // Validate before creating even the optional defaults row.
        std::optional<std::string> grid;
        if(field<2 && payload.contains("grid")&&!payload.at("grid").is_null()) {
            grid=payload.at("grid").get<std::string>();if(!gridValid(*grid))throw std::runtime_error("quantize grid must be 1/4, 1/8, 1/16 or 1/32");
        }
        // SC-562: Rec-Q's triplet part follows grid; absent or "none" means the straight grid.
        const bool tripletStorage=field==0&&context.db.tableExists(tripletTable);
        std::optional<std::string> triplets;
        if(field==0 && payload.contains("triplets")&&!payload.at("triplets").is_null()) {
            const auto value=payload.at("triplets").get<std::string>();
            if(!grid)throw std::runtime_error("Record Quantization triplets need a grid.");
            if(value!="none"&&value!="only"&&value!="with")throw std::runtime_error("Record Quantization triplets must be none, only or with.");
            if(value!="none") {
                if(*grid!="1/8"&&*grid!="1/16")throw std::runtime_error("Record Quantization triplets need a grid of 1/8 or 1/16.");
                if(!tripletStorage)throw std::runtime_error("Record Quantization triplet storage is unavailable.");
                triplets=value=="only"?*grid+"T":*grid+"+"+*grid+"T";
            }
        }
        std::optional<double> forgiveness;
        if(field==1 && payload.contains("forgivenessMs")&&!payload.at("forgivenessMs").is_null()) {
            forgiveness=payload.at("forgivenessMs").get<double>();
            if(!std::isfinite(*forgiveness)||*forgiveness<0||*forgiveness>1000)throw std::runtime_error("Play-Q forgiveness must be 0 through 1000 ms");
        }
        SQLite::Statement add(context.db,"INSERT OR IGNORE INTO track_recording_options(track_id) VALUES(?)");add.bind(1,id);add.exec();
        const auto& on=payload.at("on");if(!on.is_boolean())throw std::runtime_error("recording switch must be boolean");
        const char* column=field==0?"record_enabled":field==1?"play_enabled":"keep_monitoring_latency";
        SQLite::Statement toggle(context.db,std::string("UPDATE track_recording_options SET ")+column+"=? WHERE track_id=?");
        toggle.bind(1,on.get<bool>()?1:0);toggle.bind(2,id);toggle.exec();
        if(grid) {
            SQLite::Statement value(context.db,std::string("UPDATE track_recording_options SET ")+(field==0?"record_grid":"play_grid")+"=? WHERE track_id=?");
            value.bind(1,*grid);value.bind(2,id);value.exec();
        }
        if(grid&&tripletStorage) {
            SQLite::Statement write(context.db,triplets?"INSERT OR REPLACE INTO track_record_quantize_triplets(track_id,grid) VALUES(?,?)":
                "DELETE FROM track_record_quantize_triplets WHERE track_id=?");
            write.bind(1,id);if(triplets)write.bind(2,*triplets);write.exec();
        }
        if(forgiveness) {
            SQLite::Statement value(context.db,"UPDATE track_recording_options SET play_forgiveness_ms=? WHERE track_id=?");value.bind(1,*forgiveness);value.bind(2,id);value.exec();
        }
        return true;
    }catch(const std::exception& exception){error=exception.what();return false;}
}
bool record(OpContext& context,const Payload& payload,std::string& error){return update(context,payload,error,0);}
bool play(OpContext& context,const Payload& payload,std::string& error){return update(context,payload,error,1);}
bool monitor(OpContext& context,const Payload& payload,std::string& error){return update(context,payload,error,2);}
bool manualArm(OpContext &context, const Payload &payload, std::string &error) {
    try {
        const auto id = trackId(payload);
        const bool armed = payload.at("armed").get<bool>();
        SQLite::Statement track(context.db, "SELECT kind,record_armed,frozen FROM tracks WHERE id=?");
        track.bind(1, id);
        if (!track.executeStep())
            throw std::runtime_error("Arming needs an existing track.");
        const auto kind = track.getColumn(0).getString();
        if (kind != "audio" && kind != "midi" && kind != "instrument")
            throw std::runtime_error("Only audio and MIDI tracks can be armed.");
        if (armed) {
            if (track.getColumn(2).getInt() != 0)
                throw std::runtime_error("A frozen track cannot be armed.");
            for (const auto &[root, members] : freeze::groups(context.db)) {
                (void)root;
                for (const auto &member : members)
                    if (member.id == id)
                        throw std::runtime_error("A track in a frozen group cannot be armed.");
            }
        }
        const bool authoredArm = track.getColumn(1).getInt() != 0;
        const auto key = manualTrackArmKey(id);
        if (armed == authoredArm) {
            SQLite::Statement erase(context.db, "DELETE FROM session_state WHERE key=?");
            erase.bind(1, key);
            erase.exec();
        } else {
            SQLite::Statement write(context.db, "INSERT INTO session_state(key,value) VALUES(?,?) "
                                                "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
            write.bind(1, key);
            // Only an override differs from the authored value. A structural arm
            // change takes effect until Undo restores that authored value.
            write.bind(2, armed ? "true" : "false");
            write.exec();
        }
        return true;
    } catch (const std::exception &exception) {
        error = exception.what();
        return false;
    }
}
bool clearTrackArmOverrides(OpContext &context, const Payload &payload, std::string &error) {
    try {
        const auto track = trackId(payload);
        const bool armed = payload.at("armed").get<bool>();
        const bool exclusive = payload.value("exclusive", false);
        auto overrides = readManualTrackArms(context.db);
        std::erase_if(overrides, [&](const auto &entry) {
            const auto &[id, arm] = entry;
            return (id != track && !exclusive) || arm.armed == (id == track && armed);
        });
        if (overrides.empty()) return true;

        const auto groups = freeze::groups(context.db);
        SQLite::Statement current(context.db,
                                  "SELECT record_armed FROM tracks WHERE id=? AND frozen=0 "
                                  "AND kind IN ('audio','midi','instrument')");
        SQLite::Statement erase(context.db, "DELETE FROM session_state WHERE key=?");
        for (const auto &[id, arm] : overrides) {
            current.bind(1, id);
            const bool active = current.executeStep() && (current.getColumn(0).getInt() != 0) == arm.authoredArm;
            current.reset();
            if (!active || std::ranges::any_of(groups, [id](const auto &group) {
                    return std::ranges::any_of(group.second, [id](const auto &member) { return member.id == id; });
                }))
                continue;
            // Keep dormant preferences so Undo of the structural change can reveal them again.
            erase.bind(1, manualTrackArmKey(id));
            erase.exec();
            erase.reset();
        }
        return true;
    } catch (const std::exception &exception) {
        error = exception.what();
        return false;
    }
}
constexpr std::array<Field,4> recordFields={{{"id",FieldType::Int},{"on",FieldType::Bool},{"grid",FieldType::Text,false},{"triplets",FieldType::Text,false}}};
constexpr std::array<Field,4> playFields={{{"id",FieldType::Int},{"on",FieldType::Bool},{"grid",FieldType::Text,false},{"forgivenessMs",FieldType::Real,false}}};
constexpr std::array<Field,2> monitorFields={{{"id",FieldType::Int},{"on",FieldType::Bool}}};
constexpr std::array<Field,3> restoreFields={{{"id",FieldType::Int},{"row",FieldType::Object,false},{"triplets",FieldType::Object,false}}};
constexpr std::array<Field, 2> armFields{{{"id", FieldType::Int}, {"armed", FieldType::Bool}}};
constexpr std::array<Field, 3> clearArmFields{{{"id", FieldType::Int}, {"armed", FieldType::Bool},
                                                {"exclusive", FieldType::Bool, false}}};
const std::array<OpDescriptor,6> ops={{
 {"session.setTrackArm", "Set a track's manual Arm switch", Scope::Session, EngineImpact::GraphRebuild,
  armFields, false, true, manualArm, nullptr, {}},
 {"session.clearTrackArmOverrides", "Clear active Arm overrides after a structural edit", Scope::Session,
  EngineImpact::GraphRebuild, clearArmFields, false, true, clearTrackArmOverrides, nullptr, {}},
 {"track.setRecordQuantize","Set a track's record quantization",Scope::Edit,EngineImpact::Snapshot,recordFields,false,false,record,inverse,"track.restoreRecording"},
 {"track.setPlayQuantize","Set a track's live quantization",Scope::Edit,EngineImpact::Snapshot,playFields,false,false,play,inverse,"track.restoreRecording"},
 {"track.setKeepMonitoringLatency","Keep monitoring latency in this track's recording",Scope::Edit,EngineImpact::Snapshot,monitorFields,false,false,monitor,inverse,"track.restoreRecording"},
 {"track.restoreRecording","Restore captured track recording options",Scope::Edit,EngineImpact::Snapshot,restoreFields,false,false,restore,inverse,{}}
}};
}
std::string manualTrackArmKey(std::int64_t track) {
    return std::string(manualArmPrefix) + std::to_string(track);
}
ManualTrackArms readManualTrackArms(SQLite::Database &db) {
    ManualTrackArms result;
    SQLite::Statement rows(db, "SELECT key,value FROM session_state WHERE key GLOB ? AND value IN ('true','false')");
    rows.bind(1, std::string(manualArmPrefix) + "*");
    while (rows.executeStep()) {
        const auto key = rows.getColumn(0).getString();
        const auto *end = key.data() + key.size();
        std::int64_t id = 0;
        const auto parsed = std::from_chars(key.data() + manualArmPrefix.size(), end, id);
        if (parsed.ec != std::errc{} || parsed.ptr != end || id <= 0) continue;
        const bool armed = rows.getColumn(1).getString() == "true";
        result.emplace(id, ManualTrackArm{armed, !armed});
    }
    return result;
}
bool resolveTrackArm(const ManualTrackArms &arms, std::int64_t track, bool authoredArm) noexcept {
    const auto found = arms.find(track);
    return found != arms.end() && found->second.authoredArm == authoredArm ? found->second.armed : authoredArm;
}
void discardManualTrackArms(SQLite::Database &db) {
    SQLite::Statement erase(db, "DELETE FROM session_state WHERE key GLOB ?");
    erase.bind(1, std::string(manualArmPrefix) + "*");
    erase.exec();
}
std::int64_t trackRecordingGridTicks(std::string_view grid) noexcept {
    constexpr std::array<std::string_view, 4> grids{"1/4", "1/8", "1/16", "1/32"};
    for (std::size_t index = 0; index < grids.size(); ++index)
        if (grid == grids[index])
            return textproj::kPPQ >> index;
    return 0;
}
RecordQuantizeGrids recordQuantizeGrids(const TrackRecordingOptions& options) noexcept {
    if(!options.recordEnabled)return {};
    const auto& token=options.recordTriplets;
    if(token=="1/8T")return {textproj::kPPQ/3,0};
    if(token=="1/8+1/8T")return {textproj::kPPQ/2,textproj::kPPQ/3};
    if(token=="1/16T")return {textproj::kPPQ/6,0};
    if(token=="1/16+1/16T")return {textproj::kPPQ/4,textproj::kPPQ/6};
    return {trackRecordingGridTicks(options.recordGrid),0};
}
std::optional<std::int64_t> recordQuantizeMove(std::int64_t songTick,std::int64_t backRoom,std::int64_t forwardRoom,
                                               RecordQuantizeGrids lines) noexcept {
    std::int64_t back=songTick%lines.grid,forward=lines.grid-back;
    if(lines.alternate>0) {
        const auto alternateBack=songTick%lines.alternate;
        back=std::min(back,alternateBack);forward=std::min(forward,lines.alternate-alternateBack);
    }
    if(back==0)return 0;
    // Keep the full note and its expression inside the recorded interval.
    const bool canMoveBack=back<=backRoom,canMoveForward=forward<=forwardRoom;
    if(!canMoveBack&&!canMoveForward)return std::nullopt;
    return canMoveBack&&(!canMoveForward||back<forward)?-back:forward;
}
std::span<const OpDescriptor> trackRecordingOps(){return ops;}
std::map<std::int64_t,TrackRecordingOptions> readTrackRecordingOptions(const Store& store) {
    auto& db=const_cast<SQLite::Database&>(store.db());std::map<std::int64_t,TrackRecordingOptions> result;
    if(db.execAndGet("SELECT count(*) FROM sqlite_master WHERE type='table' AND name='track_recording_options'").getInt()==0)return result;
    SQLite::Statement rows(db,trackRecordingOptionsQuery(store));
    while(rows.executeStep()) {
        TrackRecordingOptions options;if(!rows.getColumn(7).isNull())options.recordTriplets=rows.getColumn(7).getString();options.recordEnabled=rows.getColumn(1).getInt()!=0;options.recordGrid=rows.getColumn(2).getString();
        options.playEnabled=rows.getColumn(3).getInt()!=0;options.playGrid=rows.getColumn(4).getString();options.playForgivenessMs=rows.getColumn(5).getDouble();
        options.keepMonitoringLatency=rows.getColumn(6).getInt()!=0;result.emplace(rows.getColumn(0).getInt64(),std::move(options));
    }
    return result;
}
const char* trackRecordingOptionsQuery(const Store& store) {
    // A triplet row counts only while its base matches record_grid (ADR-0286 d5).
    return hasRecordQuantizeTripletStorage(store)
        ? "SELECT o.track_id,o.record_enabled,o.record_grid,o.play_enabled,o.play_grid,o.play_forgiveness_ms,o.keep_monitoring_latency,t.grid "
          "FROM track_recording_options o LEFT JOIN track_record_quantize_triplets t ON t.track_id=o.track_id "
          "AND t.grid IN (o.record_grid||'T',o.record_grid||'+'||o.record_grid||'T') ORDER BY o.track_id"
        : "SELECT track_id,record_enabled,record_grid,play_enabled,play_grid,play_forgiveness_ms,keep_monitoring_latency,NULL "
          "FROM track_recording_options ORDER BY track_id";
}
bool hasRecordQuantizeTripletStorage(const Store& store){return store.db().tableExists(tripletTable);}
std::string recordQuantizeChoice(const TrackRecordingOptions& options) {
    if(!options.recordEnabled)return "off";
    return options.recordTriplets.empty()?options.recordGrid:options.recordTriplets;
}
std::string recordQuantizeDefaultFor(const Store& store,std::string_view choice) {
    const auto* triplet=tripletDefault(choice);
    return std::string(triplet&&!hasRecordQuantizeTripletStorage(store)?triplet->grid:choice);
}
std::vector<OpRequest> trackRecordingDefaults(std::int64_t id,std::string_view choice,bool keep) {
    const auto* triplet=tripletDefault(choice);
    if(choice!="off"&&!triplet&&!gridValid(choice))throw std::runtime_error("unknown record quantize default");
    std::vector<OpRequest> requests;
    OpRequest record;record.opType="track.setRecordQuantize";record.payload={{"id",id},{"on",choice!="off"}};
    if(choice!="off")record.payload["grid"]=triplet?triplet->grid:choice;
    if(triplet)record.payload["triplets"]=triplet->triplets;
    record.label="Add track";record.targetKind="track";record.targetId=id;requests.push_back(std::move(record));
    OpRequest monitor;monitor.opType="track.setKeepMonitoringLatency";monitor.payload={{"id",id},{"on",keep}};
    monitor.label="Add track";monitor.targetKind="track";monitor.targetId=id;requests.push_back(std::move(monitor));return requests;
}
}
