// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/automation_lanes.hpp"
#include "adi/json_reader.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/edit_rows.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"
#include "adi/blob.hpp"
#include "adi/automation_range_rows.hpp"
#include "adi/device_param_ref.hpp"
#include "adi/row_capture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <climits>
#include <cstddef>
#include <iterator>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <vector>

namespace adi::filter_scale {
namespace {
constexpr double lowCutDefault = 0.2593837501278812; // log(120 / 20) / log(20000 / 20)
bool needsModeMarker(SQLite::Database& db) {
    // Mirror rows supersede the last state stream, as in Session::restoreState.
    SQLite::Statement filters(db, R"sql(
        SELECT t.real_value, f.normalized_value, b.data, t.param_id,
               EXISTS(SELECT 1 FROM automation_lanes WHERE owner_kind='device'
                      AND owner_id=d.id AND param_ref='43'),
               EXISTS(SELECT 1 FROM macro_mappings WHERE target_device_id=d.id AND target_param_ref='43')
        FROM plugin_refs r JOIN devices d ON d.plugin_ref_id=r.id
        LEFT JOIN plugin_params t ON t.device_id=d.id AND t.param_id='1'
        LEFT JOIN plugin_params f ON f.device_id=d.id AND f.param_id='43'
        LEFT JOIN plugin_state s ON s.device_id=d.id AND s.stream_role='state'
        LEFT JOIN state_blobs b ON b.hash_blake3=s.state_hash
        WHERE r.format='internal' AND r.uid='org.adidaw.builtin.auto-filter'
    )sql");
    while (filters.executeStep()) {
        const bool type = !filters.isColumnNull(3), low = !filters.isColumnNull(1);
        if (filters.getColumn(0).getDouble() == 10. ||
            (low && std::abs(filters.getColumn(1).getDouble() - lowCutDefault) > 1.e-6) ||
            filters.getColumn(4).getInt() || filters.getColumn(5).getInt()) return true;
        if ((type && low) || filters.isColumnNull(2)) continue;
        const auto data = filters.getColumn(2);
        const auto* begin = static_cast<const std::uint8_t*>(data.getBlob());
        if (!begin || !data.getBytes()) continue;
        try {
            const auto state = json_reader::fromCbor(std::span(begin, static_cast<std::size_t>(data.getBytes())));
            const auto& params = state.at("params");
            if (!params.contains("43")) continue;
            if ((!type && params.value("1", 0.) >= .95) ||
                (!low && std::abs(params.at("43").get<double>() - lowCutDefault) > 1.e-6)) return true;
        } catch (const Payload::exception&) {
            // The host cannot load an invalid preset.
        }
    }
    return false;
}
} // namespace

bool apply(const OpDescriptor& op, OpContext& context, const Payload& payload, std::string& error) {
    if (!op.apply(context, payload, error)) return false;
    const auto name = op.name;
    if (name != "arranger.splice" && !name.starts_with("device.") && !name.starts_with("chain.") &&
        !name.starts_with("rack.") && name != "track.create" && name != "track.delete" &&
        name != "automation.createLane" && name != "automation.deleteLane" && name != "automation.restoreLane")
        return true;
    if (name == "device.setParam" && payload.at("param") != "1" && payload.at("param") != "43") return true;
    try {
        auto& db = context.db;
        if (!db.execAndGet("SELECT EXISTS(SELECT 1 FROM plugin_refs WHERE format='internal' "
                           "AND uid='org.adidaw.builtin.auto-filter')").getInt()) return true;
        if (name == "automation.deleteLane" || name == "automation.restoreLane" || name == "arranger.splice")
            db.exec("DELETE FROM extensions WHERE ns='org.adidaw.builtin.auto-filter' AND key='type_11' "
                    "AND scope_kind='automation_lane' AND NOT EXISTS(SELECT 1 FROM automation_lanes WHERE id=extensions.scope_id)");
        if (needsModeMarker(db))
            db.exec("INSERT OR IGNORE INTO extensions(ns,key,criticality) "
                    "VALUES('org.adidaw.builtin.auto-filter','low_high','essential')");
        else
            db.exec("DELETE FROM extensions WHERE ns='org.adidaw.builtin.auto-filter' AND key='low_high' "
                    "AND scope_kind='project' AND scope_id IS NULL");
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}

bool isType(SQLite::Database& db, const Payload& lane) {
    if (lane.is_null() || lane.at("owner_kind") != "device" || lane.at("param_ref") != "1") return false;
    SQLite::Statement query(db, "SELECT 1 FROM devices d JOIN plugin_refs r ON r.id=d.plugin_ref_id "
                                "WHERE d.id=? AND r.format='internal' AND r.uid='org.adidaw.builtin.auto-filter'");
    query.bind(1, detail::signedInteger(lane.at("owner_id")));
    return query.executeStep();
}
bool isMarker(const Payload& row) {
    return row.is_object() && row.at("ns") == "org.adidaw.builtin.auto-filter" && row.at("key") == "type_11" &&
           row.at("scope_kind") == "automation_lane" && row.at("scope_id").is_number_integer() &&
           row.at("criticality") == "essential" && row.at("min_reader") == 0 && row.at("data").is_null();
}
std::optional<Payload> marker(SQLite::Database& db, std::int64_t lane) {
    SQLite::Statement query(db, "SELECT * FROM extensions WHERE ns='org.adidaw.builtin.auto-filter' AND key='type_11' "
                                "AND scope_kind='automation_lane' AND scope_id=?");
    query.bind(1, lane);
    if (!query.executeStep()) return {};
    return detail::captureQueryRow(query);
}
bool expanded(SQLite::Database& db, std::int64_t lane, const edit::RowEdits* plan) {
    if (plan) {
        bool stagedAdd = false;
        bool stagedRemove = false;
        plan->visitChanges("extensions", [&](const Payload&, const Payload& before, const Payload& after) {
            if (isMarker(after) && after.at("scope_id") == lane)
                stagedAdd = true;
            else if (isMarker(before) && before.at("scope_id") == lane)
                stagedRemove = true;
        });
        if (stagedAdd) return true;
        if (stagedRemove) return false;
    }
    return marker(db, lane).has_value();
}
double previous(double position) { return std::round(position * 10) / 9; }
double current(double position) { return std::round(position * 9) / 10; }

void promote(SQLite::Database& db, edit::RowEdits& rows, std::int64_t id, std::int64_t extension) {
    auto lane = rows.current("automation_lanes", id);
    if (!lane || !isType(db, *lane)) throw std::runtime_error("The Auto Filter Type lane is missing.");
    if (expanded(db, id, &rows)) return;
    (*lane)["default_value"] = current(lane->at("default_value").get<double>());
    rows.set("automation_lanes", id, *lane);
    // Keep point identities, curve bytes, record tails and the stream header.
    // Include streams and ranges staged in `rows` alongside stored ones.
    std::set<std::int64_t> dataIds;
    SQLite::Statement streams(db, "SELECT id FROM automation_data WHERE lane_id=?");
    streams.bind(1, id);
    while (streams.executeStep()) dataIds.insert(streams.getColumn(0).getInt64());
    rows.visitChanges("automation_data", [&](const Payload& key, const Payload&, const Payload& after) {
        if (!after.is_null() && detail::signedInteger(after.at("lane_id")) == id)
            dataIds.insert(detail::signedInteger(key.at("id")));
    });
    for (const auto dataId : dataIds) {
        auto data = rows.current("automation_data", dataId);
        if (!data || detail::signedInteger(data->at("lane_id")) != id) continue;
        auto& bytes = data->at("data").get_binary();
        const StreamReader<AutomationPoint> reader(std::as_bytes(std::span(bytes)), FourCC::Automation);
        if (!reader.ok() || reader.header().rec_size < sizeof(AutomationPoint))
            throw std::runtime_error("The Auto Filter Type envelope is unreadable.");
        for (std::uint32_t i = 0; i < reader.count(); ++i) {
            const auto point = reader.at(i);
            if (!point || !std::isfinite(point->value)) throw std::runtime_error("Invalid Auto Filter Type point.");
            const double next = current(point->value);
            const auto offset = sizeof(StreamHeader) + static_cast<std::size_t>(i) * reader.header().rec_size;
            std::memcpy(bytes.data() + offset + offsetof(AutomationPoint, value), &next, sizeof next);
        }
        rows.set("automation_data", dataId, *data);
        std::set<std::int64_t> rangeIds;
        for (const auto& range : automation::range_rows::capture(db, dataId))
            rangeIds.insert(detail::signedInteger(range.at("id")));
        rows.visitChanges("automation_segment_ranges", [&](const Payload& key, const Payload&, const Payload& after) {
            if (!after.is_null() && detail::signedInteger(after.at("data_id")) == dataId)
                rangeIds.insert(detail::signedInteger(key.at("id")));
        });
        for (const auto rangeId : rangeIds) {
            auto slice = rows.current("automation_segment_ranges", rangeId);
            if (!slice || detail::signedInteger(slice->at("data_id")) != dataId) continue;
            for (const auto* edge : {"source_first", "source_last"})
                (*slice)[edge] = current(slice->at(edge).get<double>());
            rows.set("automation_segment_ranges", rangeId, *slice);
        }
    }
    markNew(db, rows, id, extension);
}

void markNew(SQLite::Database& db, edit::RowEdits& rows, std::int64_t id, std::int64_t extension) {
    rows.set("extensions", extension, edit::defaultRow(db, "extensions",
        {{"id",extension},{"ns","org.adidaw.builtin.auto-filter"},{"key","type_11"},
         {"scope_kind","automation_lane"},{"scope_id",id},{"criticality","essential"}}));
}

// Prepare authored menu edits before journalling. Replays always contain
// storage values and the captured promotion in the very same undo step.
void prepare(Store& store, std::vector<OpRequest>& requests) {
    auto& db = store.db();
    std::map<std::int64_t, std::vector<Payload*>> positions;
    std::map<std::int64_t, Payload*> created;
    for (auto& r : requests) {
        auto& p = r.payload;
        if (r.opType == "automation.createLane") {
            auto& row = p.at("row");
            if (isType(db, row)) {
                const auto lane = detail::signedInteger(row.at("id"));
                created[lane] = &row;
                positions.try_emplace(lane);
            }
        } else if (r.opType == "automation.setDefaultValue") {
            positions[detail::signedInteger(p.at("id"))].push_back(&p.at("value"));
        } else if (r.opType == "automation.writePoints" || r.opType == "automation.movePoints") {
            const auto lane = detail::signedInteger(p.at("lane"));
            for (auto& point : p.at("points")) {
                if (!point.contains("value")) continue;
                auto& value = point.at("value");
                if (value.is_number()) positions[lane].push_back(&value);
            }
        }
    }
    if (positions.empty()) return;
    RowIds ids(db);
    std::vector<OpRequest> promotions, newMarkers;
    for (const auto& [id, values] : positions) {
        const auto found = created.find(id);
        const bool fresh = found != created.end();
        if (!fresh) {
            const auto lane = detail::captureRow(db, "automation_lanes", "id", id);
            if (!lane || !isType(db, *lane) || expanded(db, id)) continue;
        }
        const auto needsEleven = [](const Payload* value) { return value->get<double>() >= .95; };
        if (!std::any_of(values.begin(), values.end(), needsEleven) &&
            !(fresh && found->second->at("default_value").get<double>() >= .95)) {
            for (auto* value : values) *value = previous(value->get<double>());
            continue;
        }
        edit::RowEdits rows(db);
        const auto extension = ids.next("extensions");
        if (fresh) {
            markNew(db, rows, id, extension);
        } else {
            promote(db, rows, id, extension);
        }
        OpRequest change;
        change.opType = "arranger.splice";
        change.payload = {{"id",0},{"changes",rows.changes()}};
        change.label = requests.front().label;
        (fresh ? newMarkers : promotions).push_back(std::move(change));
        if (fresh) created.erase(id);
    }
    for (const auto& [id, lane] : created)
        (*lane)["default_value"] = previous(lane->at("default_value").get<double>());
    // A drag may delete points before moving the survivors. Promotion
    // captured the original bytes, so apply it before either operation.
    // New lanes must exist before their markers can be validated.
    requests.insert(requests.begin(), std::make_move_iterator(promotions.begin()), std::make_move_iterator(promotions.end()));
    requests.insert(requests.end(), std::make_move_iterator(newMarkers.begin()), std::make_move_iterator(newMarkers.end()));
}
} // namespace adi::filter_scale

namespace adi::automation {
namespace {
constexpr std::array columns{"id", "owner_kind", "owner_id", "param_ref", "param_name", "time_base",
    "value_domain", "unit", "default_value", "min_value", "max_value", "enabled", "visible", "height"};
std::int64_t number(const Payload& p) {
    if (!p.is_number_integer() || (p.is_number_unsigned() && p.get<std::uint64_t>() > INT64_MAX))
        throw std::runtime_error("automation: expected int64");
    return p.get<std::int64_t>();
}
void ownerExists(OpContext& c, const Payload& row) {
    const auto kind = row.at("owner_kind").get<std::string>();
    const char* table = kind=="track" ? "tracks" : kind=="device" ? "devices" : kind=="clip" ? "clips" :
        kind=="project" ? "project" : kind=="routing" ? "routing" : nullptr;
    if (!table) throw std::runtime_error("automation: unknown owner kind");
    SQLite::Statement q(c.db,std::string("SELECT 1 FROM ")+table+" WHERE id=?");
    q.bind(1,number(row.at("owner_id")));
    if (!q.executeStep()) throw std::runtime_error("automation: missing owner");
}
void validateRow(OpContext& c, const Payload& row) {
    if (!row.is_object() || row.size()!=columns.size()) throw std::runtime_error("automation: complete lane row required");
    for (const auto* col:columns) if (!row.contains(col)) throw std::runtime_error("automation: missing lane column");
    if (number(row.at("id"))<=0 || number(row.at("owner_id"))<=0 ||
        (number(row.at("time_base"))!=0 && number(row.at("time_base"))!=1) ||
        number(row.at("height"))<0) throw std::runtime_error("automation: invalid lane IDs, unit or height");
    for (const auto* col:{"owner_kind","param_ref","param_name","unit","value_domain"})
        if (!row.at(col).is_string()) throw std::runtime_error("automation: lane text required");
    const auto& paramRef=row.at("param_ref").get_ref<const std::string&>();
    if (paramRef.empty()) throw std::runtime_error("automation: empty parameter");
    // Replay can contain non-canonical device param_refs logged by earlier versions (ops.hpp).
    const auto& domain=row.at("value_domain").get_ref<const std::string&>();
    if (!c.replay && row.at("owner_kind").get_ref<const std::string&>()=="device") {
        if (paramRef == kDeviceActivatorParamRef) {
            if (domain != "enum")
                throw std::runtime_error("automation: Device Activator requires an enum lane");
        } else if (!isCanonicalDeviceParamRef(paramRef)) {
            throw std::runtime_error("automation: device param_ref must be a canonical decimal parameter id");
        }
    }
    if (domain!="normalized" && domain!="real" && domain!="enum") throw std::runtime_error("automation: unknown value domain");
    for (const auto* col:{"enabled","visible"})
        if (number(row.at(col))!=0 && number(row.at(col))!=1) throw std::runtime_error("automation: invalid lane switch");
    for (const auto* col:{"default_value","min_value","max_value"}) {
        const auto& v=row.at(col);
        if (v.is_null() && std::string_view(col)!="default_value") continue;
        if (!v.is_number() || !std::isfinite(v.get<double>())) throw std::runtime_error("automation: finite lane values required");
    }
    const double value=row.at("default_value").get<double>();
    if ((!row.at("min_value").is_null() && value<row.at("min_value").get<double>()) ||
        (!row.at("max_value").is_null() && value>row.at("max_value").get<double>()))
        throw std::runtime_error("automation: default outside lane bounds");
    ownerExists(c,row);
}
Payload rowAt(OpContext& c, std::int64_t id) {
    static const auto select = [] {
        std::string sql = "SELECT ";
        for (std::size_t i = 0; i < columns.size(); ++i) {
            if (i != 0) sql += ',';
            sql += columns[i];
        }
        return sql + " FROM automation_lanes WHERE id=?";
    }();
    SQLite::Statement q(c.db, select); q.bind(1,id);
    if (!q.executeStep()) return nullptr;
    Payload row=Payload::object(); int index=0;
    for (const auto* col:columns) {
        const auto value=q.getColumn(index++);
        if (value.isNull()) row[col]=nullptr;
        else if (value.isText()) row[col]=value.getString();
        else if (value.isFloat()) row[col]=value.getDouble();
        else row[col]=value.getInt64();
    }
    return row;
}
bool capture(OpContext& c,const Payload& p,Payload& inv,std::string& err) {
    try {
        const auto id=number(p.at("id"));
        if (id<=0) throw std::runtime_error("automation: positive lane ID required");
        inv={{"id",id},{"state",{{"row",rowAt(c,id)},{"data",Payload::array()}}}};
        if (const auto marker = filter_scale::marker(c.db, id)) inv["state"]["typeScale"] = *marker;
        SQLite::Statement q(c.db,"SELECT id,clip_id,data FROM automation_data WHERE lane_id=? ORDER BY id"); q.bind(1,id);
        while (q.executeStep()) {
            const auto col=q.getColumn(2); std::vector<std::uint8_t> b(static_cast<std::size_t>(col.getBytes()));
            if (!b.empty()) std::memcpy(b.data(),col.getBlob(),b.size());
            inv["state"]["data"].push_back({{"id",q.getColumn(0).getInt64()},
                {"clip",q.getColumn(1).isNull()?Payload(nullptr):Payload(q.getColumn(1).getInt64())},{"bytes",Payload::binary(std::move(b))},
                {"ranges",range_rows::capture(c.db,q.getColumn(0).getInt64())}});
        }
        return true;
    } catch (const std::exception& e) { err=e.what(); return false; }
}
void restoreStreams(OpContext& c, std::int64_t lane, const Payload& saved) {
    if (!saved.is_array()) throw std::runtime_error("automation: expected captured streams");
    std::map<std::int64_t, const Payload*> desired;
    for (const auto& stream : saved) {
        if (!desired.emplace(number(stream.at("id")), &stream).second)
            throw std::runtime_error("automation: duplicate captured data ID");
    }

    std::set<std::int64_t> retained;
    std::vector<std::int64_t> obsolete;
    {
        SQLite::Statement q(c.db, "SELECT id,clip_id FROM automation_data WHERE lane_id=? ORDER BY id");
        q.bind(1, lane);
        while (q.executeStep()) {
            const auto id = q.getColumn(0).getInt64();
            const auto clip = q.isColumnNull(1) ? Payload(nullptr) : Payload(q.getColumn(1).getInt64());
            const auto found = desired.find(id);
            if (found != desired.end() && found->second->at("clip") == clip)
                retained.insert(id);
            else
                obsolete.push_back(id);
        }
    }
    // Release obsolete addresses before inserting new streams into their slots.
    SQLite::Statement erase(c.db, "DELETE FROM automation_data WHERE id=?");
    for (const auto id : obsolete) {
        erase.bind(1, id);
        erase.exec();
        erase.reset();
    }

    for (const auto& stream : saved) {
        const auto id = number(stream.at("id"));
        const auto& clip = stream.at("clip");
        const auto& bytes = stream.at("bytes").get_binary();
        if (bytes.size() > INT_MAX) throw std::runtime_error("automation: stream too large");
        const bool update = retained.contains(id);
        SQLite::Statement write(c.db, update
            ? "UPDATE automation_data SET data=? WHERE id=?"
            : "INSERT INTO automation_data(data,id,lane_id,clip_id) VALUES(?,?,?,?)");
        write.bind(1, bytes.empty() ? static_cast<const void*>("") : bytes.data(),
                   static_cast<int>(bytes.size()));
        write.bind(2, id);
        if (!update) {
            write.bind(3, lane);
            if (clip.is_null()) write.bind(4); else write.bind(4, number(clip));
        }
        write.exec();
        range_rows::replace(c.db, id, clip, stream.value("ranges", Payload::array()));
    }
}
bool restore(OpContext& c,const Payload& p,std::string& err) {
    try {
        const auto id=number(p.at("id")); const auto& state=p.at("state"); const auto& row=state.at("row");
        if (!row.is_null() && number(row.at("id"))!=id) throw std::runtime_error("automation: restore ID mismatch");
        // Restoration preserves every stored scalar, even legacy metadata whose
        // domain/range a new creation would reject. SQLite still enforces types.
        if (row.is_null()) {
            if (!state.at("data").empty()) throw std::runtime_error("automation: absent lane with data");
            SQLite::Statement remove(c.db,"DELETE FROM automation_lanes WHERE id=?"); remove.bind(1,id); remove.exec();
            return true;
        }
        Payload known = Payload::object();
        for (const auto* column : columns) known[column] = row.at(column);
        detail::restoreRow(c.db, "automation_lanes", known, rowAt(c,id).is_null() ? "" : "id");
        restoreStreams(c, id, state.at("data"));
        if (state.contains("typeScale")) {
            const auto& scale = state.at("typeScale");
            if (!filter_scale::isMarker(scale) || scale.at("scope_id") != id || !filter_scale::isType(c.db, row))
                throw std::runtime_error("Invalid Auto Filter Type lane scale.");
            if (!filter_scale::expanded(c.db, id)) detail::restoreRow(c.db, "extensions", scale);
        } else if (const auto existing = filter_scale::marker(c.db, id)) {
            SQLite::Statement removeScale(c.db, "DELETE FROM extensions WHERE id=?");
            removeScale.bind(1, detail::signedInteger(existing->at("id")));
            removeScale.exec();
        }
        return true;
    } catch (const std::exception& e) { err=e.what(); return false; }
}
bool create(OpContext& c,const Payload& p,std::string& err) {
    try {
        const auto& row=p.at("row"); validateRow(c,row);
        if (number(row.at("id"))!=number(p.at("id"))) throw std::runtime_error("automation: creation ID mismatch");
        detail::restoreRow(c.db, "automation_lanes", row); return true;
    } catch (const std::exception& e) { err=e.what(); return false; }
}
bool removeLane(OpContext& c,const Payload& p,std::string& err) {
    try {
        SQLite::Statement q(c.db,"DELETE FROM automation_lanes WHERE id=?"); q.bind(1,number(p.at("id")));
        if (q.exec()!=1) throw std::runtime_error("automation: missing lane");
        return true;
    } catch (const std::exception& e) { err=e.what(); return false; }
}
bool clear(OpContext& c,const Payload& p,std::string& err) {
    try {
        const auto id=number(p.at("id")); if (rowAt(c,id).is_null()) throw std::runtime_error("automation: missing lane");
        SQLite::Statement q(c.db,"SELECT id,data FROM automation_data WHERE lane_id=?"); q.bind(1,id);
        while(q.executeStep()) {
            const auto col=q.getColumn(1); const auto* b=static_cast<const std::byte*>(col.getBlob());
            const std::span<const std::byte> bytes(b,static_cast<std::size_t>(col.getBytes()));
            const StreamReader<AutomationPoint> reader(bytes,FourCC::Automation);
            if (!reader.ok()) throw std::runtime_error("automation: unreadable stream cannot be cleared");
            auto h=reader.header(); const auto tail=sizeof h+static_cast<std::size_t>(h.count)*h.rec_size; h.count=0;
            std::vector<std::byte> out(sizeof h); std::memcpy(out.data(),&h,sizeof h);
            out.insert(out.end(),bytes.begin()+static_cast<std::ptrdiff_t>(tail),bytes.end());
            SQLite::Statement update(c.db,"UPDATE automation_data SET data=? WHERE id=?");
            update.bind(1,out.data(),static_cast<int>(out.size())); update.bind(2,q.getColumn(0).getInt64()); update.exec();
            range_rows::replace(c.db,q.getColumn(0).getInt64(),nullptr,Payload::array());
        }
        return true;
    } catch(const std::exception& e) { err=e.what(); return false; }
}
template<int field> bool scalar(OpContext& c,const Payload& p,std::string& err) {
    try {
        const auto id=number(p.at("id")); auto row=rowAt(c,id);
        if (row.is_null()) throw std::runtime_error("automation: missing lane");
        const auto* col=field==0?"enabled":field==1?"visible":"default_value";
        const double value=field==2?p.at("value").get<double>(): (p.at("value").get<bool>()?1.0:0.0);
        if (!std::isfinite(value) || (field==2 && ((!row.at("min_value").is_null() && value<row.at("min_value").get<double>()) ||
            (!row.at("max_value").is_null() && value>row.at("max_value").get<double>()))))
            throw std::runtime_error("automation: default outside lane bounds");
        SQLite::Statement q(c.db,std::string("UPDATE automation_lanes SET ")+col+"=? WHERE id=?");
        if constexpr(field==2) q.bind(1,value); else q.bind(1,value==0?0:1);
        q.bind(2,id); q.exec(); return true;
    } catch(const std::exception& e) { err=e.what(); return false; }
}
constexpr Field idFields[]={{"id",FieldType::Int}};
constexpr Field rowFields[]={{"id",FieldType::Int},{"row",FieldType::Object}};
constexpr Field stateFields[]={{"id",FieldType::Int},{"state",FieldType::Object}};
constexpr Field boolFields[]={{"id",FieldType::Int},{"value",FieldType::Bool}};
constexpr Field realFields[]={{"id",FieldType::Int},{"value",FieldType::Real}};
const OpDescriptor ops[]={
    {"automation.createLane","Create an explicitly addressed lane",Scope::Edit,EngineImpact::Snapshot,rowFields,false,false,create,capture,"automation.restoreLane"},
    {"automation.deleteLane","Delete a lane and its streams",Scope::Edit,EngineImpact::Snapshot,idFields,false,false,removeLane,capture,"automation.restoreLane"},
    {"automation.clearLane","Clear all arrangement and clip points",Scope::Edit,EngineImpact::Snapshot,idFields,false,false,clear,capture,"automation.restoreLane"},
    {"automation.setLaneEnabled","Enable lane playback",Scope::Edit,EngineImpact::Snapshot,boolFields,false,false,scalar<0>,capture,"automation.restoreLane"},
    {"automation.setLaneVisible","Show a lane",Scope::Edit,EngineImpact::None,boolFields,false,false,scalar<1>,capture,"automation.restoreLane"},
    {"automation.setDefaultValue","Set the lane default",Scope::Edit,EngineImpact::Snapshot,realFields,false,false,scalar<2>,capture,"automation.restoreLane"},
    {"automation.restoreLane","Restore captured lane and streams",Scope::Edit,EngineImpact::Snapshot,stateFields,false,false,restore,capture,""},
};
OpRequest request(const char* name,std::int64_t id) { OpRequest r; r.opType=name; r.payload={{"id",id}}; return r; }
} // namespace
OpRequest createLane(const LaneSpec& s) {
    auto r=request("automation.createLane",s.id);
    r.payload["row"]={{"id",s.id},{"owner_kind",s.ownerKind},{"owner_id",s.ownerId},{"param_ref",s.paramRef},
        {"param_name",s.paramName},{"time_base",s.timeBase},{"value_domain",s.valueDomain},{"unit",s.unit},
        {"default_value",s.defaultValue},{"min_value",s.minValue?Payload(*s.minValue):Payload(nullptr)},
        {"max_value",s.maxValue?Payload(*s.maxValue):Payload(nullptr)},{"enabled",s.enabled?1:0},{"visible",s.visible?1:0},{"height",s.height}};
    return r;
}
OpRequest deleteLane(std::int64_t id) { return request("automation.deleteLane",id); }
OpRequest clearLane(std::int64_t id) { return request("automation.clearLane",id); }
OpRequest setLaneEnabled(std::int64_t id,bool value) { auto r=request("automation.setLaneEnabled",id); r.payload["value"]=value; return r; }
OpRequest setLaneVisible(std::int64_t id,bool value) { auto r=request("automation.setLaneVisible",id); r.payload["value"]=value; return r; }
OpRequest setDefaultValue(std::int64_t id,double value) { auto r=request("automation.setDefaultValue",id); r.payload["value"]=value; return r; }
std::span<const OpDescriptor> laneDescriptors() { return ops; }
} // namespace adi::automation
