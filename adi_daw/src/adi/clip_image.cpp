// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/clip_image.hpp"
#include "adi/edit_capture_schema.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_property_ops.hpp"
#include "adi/clip_volume.hpp"
#include "adi/row_capture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <stdexcept>

namespace adi::clip_edit {
namespace {
constexpr char pitchExtractions[]="clip_pitch_extractions";
constexpr std::array<ChildTable,21> children={{
    {"event_streams","id"},{"note_expression","id"},{"note_variations","id"},{"audio_clips","clip_id"},{"clip_modulation","id"},{"clip_grooves","clip_id"},
    {"automation_data","id"},{"automation_segment_ranges","id"},{"clip_properties","clip_id"},{"midi_clip_programs","clip_id"},{"clip_playback_details","clip_id"},{"clip_warp_fade_domains","clip_id"},{"clip_ram","clip_id"},
    {"object_info","id"},
    {"clip_warp_settings","clip_id"},{"clip_beat_origins","clip_id"},
    {"clip_pitch_edits","clip_id"},{pitchExtractions,"clip_id"},{clip_volume::kTable,"clip_id"},
    {clip_fade_shapes::kTable,"clip_id"},{"extensions","id","scope_id"}
}};
// Lanes the clip itself owns (owner_kind 'clip') name it through a polymorphic
// owner, which no foreign key removes. A deleted clip takes them, with their
// streams and segment ranges not already among its children, in this order of
// creation. The image carries them only when there are some, so every other
// image stays as it was.
constexpr std::array<const char*,3> ownedTables={"automation_lanes","automation_data","automation_segment_ranges"};
void ownedRows(SQLite::Database& db,std::int64_t id,Payload& image) {
    Payload lanes=Payload::array(),data=Payload::array(),ranges=Payload::array();
    SQLite::Statement owned(db,"SELECT id FROM automation_lanes WHERE owner_kind='clip' AND owner_id=? ORDER BY id");
    owned.bind(1,id);
    while(owned.executeStep()) {
        const auto lane=owned.getColumn(0).getInt64();
        lanes.push_back(*detail::captureRow(db,"automation_lanes","id",lane));
        SQLite::Statement streams(db,"SELECT id FROM automation_data WHERE lane_id=? AND (clip_id IS NULL OR clip_id<>?) ORDER BY id");
        streams.bind(1,lane);streams.bind(2,id);
        while(streams.executeStep()) {
            const auto stream=streams.getColumn(0).getInt64();
            data.push_back(*detail::captureRow(db,"automation_data","id",stream));
            SQLite::Statement trims(db,"SELECT id FROM automation_segment_ranges WHERE data_id=? AND (clip_id IS NULL OR clip_id<>?) ORDER BY id");
            trims.bind(1,stream);trims.bind(2,id);
            while(trims.executeStep())ranges.push_back(*detail::captureRow(db,"automation_segment_ranges","id",trims.getColumn(0).getInt64()));
        }
    }
    if(!lanes.empty())image["owned_lanes"]={{"automation_lanes",lanes},{"automation_data",data},{"automation_segment_ranges",ranges}};
}
// A MIDI mapping that targets the clip (target_kind 'clip') names it through a
// polymorphic target too. A deleted clip takes it, as a deleted track takes
// the mappings of its own clips (track_image.cpp). Carried only when there
// are some, under its own key, so every other image stays as it was.
void mappedRows(SQLite::Database& db,std::int64_t id,Payload& image) {
    Payload maps=Payload::array();
    SQLite::Statement mapped(db,"SELECT id FROM controller_maps WHERE target_kind='clip' AND target_id=? ORDER BY id");
    mapped.bind(1,id);
    while(mapped.executeStep())maps.push_back(*detail::captureRow(db,"controller_maps","id",mapped.getColumn(0).getInt64()));
    if(!maps.empty())image["controller_maps"]=std::move(maps);
}
}
std::span<const ChildTable> childTables(){return children;}
bool tablePresent(const SQLite::Database& db,const std::string& table) {
    SQLite::Statement st(db,"SELECT 1 FROM sqlite_master WHERE type IN ('table','view') AND name=? "
        "UNION ALL SELECT 1 FROM sqlite_temp_master WHERE type IN ('table','view') AND name=?");
    st.bind(1,table);st.bind(2,table);return st.executeStep();
}
void createImage(edit::RowEdits& plan,const Payload& image) {
    const auto id=detail::signedInteger(image.at("id"));
    if(detail::signedInteger(image.at("row").at("id"))!=id || plan.current("clips",id))
        throw std::runtime_error("new clip id is occupied or differs from its image");
    plan.set("clips",id,image.at("row"));
    for(const auto& child:children) {
        if(!image.at("children").contains(child.table))continue;
        for(const auto& row:image.at("children").at(child.table)) {
            if(detail::signedInteger(row.at(child.owner))!=id)throw std::runtime_error("child belongs to a different clip");
            const auto key=detail::signedInteger(row.at(child.key));
            if(plan.current(child.table,key))throw std::runtime_error("new clip child id is occupied");
            plan.set(child.table,key,row);
        }
    }
    if(image.contains("owned_lanes"))
        for(const auto* table:ownedTables)
            for(const auto& row:image.at("owned_lanes").at(table)) {
                const auto key=detail::signedInteger(row.at("id"));
                if(plan.current(table,key))throw std::runtime_error("the clip's own lane id is occupied");
                plan.set(table,key,row);
            }
    if(image.contains("controller_maps"))
        for(const auto& row:image.at("controller_maps")) {
            if(!row.at("target_kind").is_string() || row.at("target_kind").get_ref<const std::string&>()!="clip" ||
               detail::signedInteger(row.at("target_id"))!=id)
                throw std::runtime_error("a captured mapping targets a different clip");
            const auto key=detail::signedInteger(row.at("id"));
            if(plan.current("controller_maps",key))throw std::runtime_error("the clip's mapping id is occupied");
            plan.set("controller_maps",key,row);
        }
    if(image.contains("alias_links"))
        for(const auto& link:image.at("alias_links")) {
            auto alias=plan.current("clips",detail::signedInteger(link));
            if(!alias)throw std::runtime_error("captured alias is missing");
            if(!alias->at("alias_of").is_null() && detail::signedInteger(alias->at("alias_of"))!=id)
                throw std::runtime_error("captured alias changed after deletion");
            (*alias)["alias_of"]=id;plan.set("clips",detail::signedInteger(link),alias);
        }
}
void deleteImage(edit::RowEdits& plan,const Payload& image) {
    const auto id=detail::signedInteger(image.at("id"));
    for(const auto& child:children) {
        if(!image.at("children").contains(child.table))continue;
        for(const auto& row:image.at("children").at(child.table))
            plan.set(child.table,detail::signedInteger(row.at(child.key)),std::nullopt);
    }
    if(image.contains("owned_lanes"))
        for(const auto* table:ownedTables)
            for(const auto& row:image.at("owned_lanes").at(table))
                plan.set(table,detail::signedInteger(row.at("id")),std::nullopt);
    if(image.contains("controller_maps"))
        for(const auto& row:image.at("controller_maps"))
            plan.set("controller_maps",detail::signedInteger(row.at("id")),std::nullopt);
    if(image.contains("alias_links"))
        for(const auto& link:image.at("alias_links")) {
            const auto key=detail::signedInteger(link);if(key==id)continue;
            auto alias=plan.current("clips",key);if(!alias)throw std::runtime_error("captured alias is missing");
            (*alias)["alias_of"]=nullptr;plan.set("clips",key,alias);
        }
    plan.set("clips",id,std::nullopt);
}
static Payload captureImageImpl(OpContext& context,std::int64_t id,const edit::CaptureSchema* schema) {
    const auto has = [&](const char* table) {
        return schema ? schema->present.contains(table) : tablePresent(context.db,table);
    };
    const auto root=detail::captureRow(context.db,"clips","id",id);
    if(!root)throw std::runtime_error("no such clip");
    Payload result={{"id",id},{"row",*root},{"children",Payload::object()},{"alias_links",Payload::array()}};
    for(const auto& child:children) {
        const bool present=has(child.table);
        const std::string_view table=child.table;
        if(table=="extensions") {
            if(present)
                if(const auto scale=clip_properties::scaleMemoryRow(context.db,id); scale && clip_properties::isScaleMemoryRow(*scale))
                    result["children"][child.table]=Payload::array({*scale});
            continue;
        }
        if(table=="clip_ram" || table==clip_volume::kTable || table==clip_fade_shapes::kTable || table=="clip_warp_settings" || table=="clip_beat_origins" || table=="midi_clip_programs") {
            if(present)
                if(const auto shape=detail::captureRow(context.db,child.table,child.key,id))
                    result["children"][child.table]=Payload::array({*shape});
            continue;
        }
        if(!present && (table=="note_variations" || table=="object_info" || table=="clip_grooves" || table=="clip_modulation" || table=="clip_pitch_edits" || table==pitchExtractions))continue;
        auto& records=result["children"][child.table];records=Payload::array();
        if(!present || (schema && schema->noClipData && table=="automation_data"))continue;
        SQLite::Statement st(context.db,"SELECT "+std::string(child.key)+" FROM "+child.table+" WHERE clip_id=? ORDER BY "+child.key);
        st.bind(1,id);
        while(st.executeStep())records.push_back(*detail::captureRow(context.db,child.table,child.key,st.getColumn(0).getInt64()));
        if(table=="note_variations" && records.empty())result["children"].erase(child.table);
    }
    if (!schema || !schema->noAliases) {
        SQLite::Statement aliases(context.db,"SELECT id FROM clips WHERE alias_of=? ORDER BY id");aliases.bind(1,id);
        while(aliases.executeStep())result["alias_links"].push_back(aliases.getColumn(0).getInt64());
    }
    ownedRows(context.db,id,result);
    if (has("controller_maps")) mappedRows(context.db,id,result);
    return result;
}
Payload captureImage(OpContext& context,std::int64_t id) {
    return captureImageImpl(context,id,nullptr);
}
Payload captureDeleted(OpContext& context,std::int64_t id) {
    return captureDeleted(context,id,nullptr);
}
Payload captureDeleted(OpContext& context,std::int64_t id,const edit::CaptureSchema* schema) {
    auto result=captureImageImpl(context,id,schema);
    if (schema ? schema->present.contains("clip_slots") : tablePresent(context.db, "clip_slots")) {
        SQLite::Statement slot(context.db, "SELECT * FROM clip_slots WHERE clip_id=?");
        slot.bind(1, id);
        if (slot.executeStep()) {
            result["session_slot"] = detail::captureQueryRow(slot);
            if (const auto settings = detail::captureRow(context.db, "clip_launch", "clip_id", id))
                result["session_launch"] = *settings;
        }
    }
    // A slot owns its clip's launch rows. The delete handler explicitly
    // detaches those rows before applying the normal Arrangement row patch.
    if (!result.contains("session_slot")) {
        edit::RowEdits removal(context.db);deleteImage(removal,result);std::string error;
        if(!edit::validateCapture(context,{{"changes",removal.changes()}},error,schema))throw std::runtime_error(error);
    }
    return result;
}
void restoreDeleted(OpContext& context,const Payload& image) {
    edit::RowEdits insertion(context.db);createImage(insertion,image);std::string error;
    if(!edit::applyRows(context,{{"changes",insertion.changes()}},error))throw std::runtime_error(error);
    if (const auto slot = image.find("session_slot"); slot != image.end()) {
        const Payload key{{"track_id", slot->at("track_id")}, {"scene_id", slot->at("scene_id")}};
        const auto current = detail::captureRowKey(context.db, "clip_slots", key);
        auto expected = *slot;
        expected["clip_id"] = nullptr;
        if (current != expected || slot->at("clip_id") != image.at("id"))
            throw std::runtime_error("the Session slot changed after the clip was deleted");
        detail::updateRowKey(context.db, "clip_slots", *slot, key);
        if (const auto settings = image.find("session_launch"); settings != image.end()) {
            if (settings->at("clip_id") != image.at("id"))
                throw std::runtime_error("captured Session settings belong to a different clip");
            detail::restoreRow(context.db, "clip_launch", *settings);
        }
    }
}
void CopyIds::reserve(const std::string& table,std::int64_t id) {
    const auto& spec=edit::rowSpec(table);
    if(std::string(spec.key)!="id")throw std::runtime_error("child identity is its clip identity");
    ids_.reserve(table,id);
}
std::int64_t CopyIds::next(const std::string& table) {
    reserve(table,0);return ids_.next(table);
}

void detachPitchExtraction(Payload& image) {
    image.at("children").erase(pitchExtractions);
}
Payload cloneImage(const Payload& source,std::int64_t id,CopyIds& ids,ClonePurpose purpose,bool keepClipTargets) {
    if(id==detail::signedInteger(source.at("id")))throw std::runtime_error("a copy needs a new clip identity");
    ids.reserve("clips",id);
    auto result=source;result["id"]=id;result["row"]["id"]=id;result["alias_links"]=Payload::array();
    if(purpose==ClonePurpose::Independent)detachPitchExtraction(result);
    std::set<std::int64_t> droppedOwnedLanes;
    if(!(keepClipTargets && result.contains("clipTargets")) && result.contains("owned_lanes") &&
       result.at("owned_lanes").contains("automation_lanes")) {
        for(const auto& lane:result.at("owned_lanes").at("automation_lanes"))
            droppedOwnedLanes.insert(detail::signedInteger(lane.at("id")));
    }
    result.erase("owned_lanes"); // the lanes stay with the clip that owns them
    result.erase("controller_maps"); // and so do the mappings that target it
    if(!droppedOwnedLanes.empty()) {
        std::set<std::int64_t> droppedData;
        if(result.at("children").contains("automation_data")) {
            auto& streams=result["children"]["automation_data"];
            for(auto it=streams.begin();it!=streams.end();) {
                if(droppedOwnedLanes.contains(detail::signedInteger(it->at("lane_id")))) {
                    droppedData.insert(detail::signedInteger(it->at("id")));
                    it=streams.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if(!droppedData.empty() && result.at("children").contains("automation_segment_ranges")) {
            auto& ranges=result["children"]["automation_segment_ranges"];
            for(auto it=ranges.begin();it!=ranges.end();) {
                if(droppedData.contains(detail::signedInteger(it->at("data_id"))))
                    it=ranges.erase(it);
                else
                    ++it;
            }
        }
    }
    std::map<std::int64_t,std::int64_t> automationIds;
    for(const auto& child:children) {
        if(!result.at("children").contains(child.table))continue;
        for(auto& row:result["children"][child.table]) {
            row[child.owner]=id;
            if(std::string(child.key)=="id") {
                const auto before=detail::signedInteger(row.at("id"));row["id"]=ids.next(child.table);
                if(std::string(child.table)=="automation_data")automationIds[before]=detail::signedInteger(row.at("id"));
            }
            if(std::string(child.table)=="automation_segment_ranges")
                row["data_id"]=automationIds.at(detail::signedInteger(row.at("data_id")));
        }
    }
    return result;
}
} // namespace adi::clip_edit
