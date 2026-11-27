// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/midi_output_route.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <stdexcept>

namespace adi {
namespace {
constexpr auto table = "track_midi_outputs";

bool isPort(std::string_view port) noexcept {
    return port.starts_with("out:") && port.size() > 4 && port.find('\0') == std::string_view::npos;
}
void requireMidiTrack(OpContext& context, std::int64_t track) {
    if (!hasTrackMidiOutputStorage(context.store))
        throw std::runtime_error("Saved MIDI output routes require project schema 1.28.");
    SQLite::Statement query(context.db,
                            "SELECT 1 FROM tracks WHERE id=? AND kind IN ('midi','instrument')");
    query.bind(1, track);
    if (!query.executeStep())
        throw std::runtime_error("MIDI To requires an existing MIDI or instrument track.");
}
bool hasMpeColumns(SQLite::Database& db) {
    SQLite::Statement columns(db, "SELECT count(*) FROM pragma_table_info('track_midi_outputs') "
                                  "WHERE name IN ('mpe_upper','mpe_members')");
    return columns.executeStep() && columns.getColumn(0).getInt() == 2;
}
Payload encode(const std::optional<TrackMidiOutput>& route) {
    if (!route)
        return nullptr;
    Payload encoded{{"port", route->port}, {"name", route->name}, {"channel", route->channel}};
    if (route->mpeZone) {
        encoded["mpeUpper"] = route->mpeZone->upper;
        encoded["mpeMembers"] = route->mpeZone->memberCount;
    }
    return encoded;
}
std::optional<TrackMidiOutput> decode(const Payload& payload) {
    const auto route = payload.find("route");
    if (route == payload.end() || route->is_null())
        return {};
    if (!route->is_object() || (route->size() != 3 && route->size() != 5))
        throw std::runtime_error("MIDI To needs an output port, saved name and channel, and optionally an MPE zone.");
    const auto channel = detail::signedInteger(route->at("channel"));
    if (channel < 1 || channel > 16)
        throw std::runtime_error("MIDI To channel must be between 1 and 16.");
    TrackMidiOutput result{route->at("port").get<std::string>(),
                           route->at("name").get<std::string>(), static_cast<int>(channel)};
    if (!isPort(result.port) || result.name.find('\0') != std::string::npos)
        throw std::runtime_error("MIDI To needs an output port identifier and a valid saved name.");
    if (route->size() == 5) {
        const auto members = detail::signedInteger(route->at("mpeMembers"));
        const auto upper = route->at("mpeUpper").get<bool>();
        if (members < 1 || members > 15)
            throw std::runtime_error("The MPE zone needs between 1 and 15 member channels.");
        result.mpeZone = engine::MpeOutputZone{upper, static_cast<std::uint8_t>(members)};
    }
    return result;
}
TrackMidiOutput readRoute(SQLite::Statement& query, int column) {
    TrackMidiOutput route{query.getColumn(column).getString(), query.getColumn(column + 1).getString(),
                          query.getColumn(column + 2).getInt()};
    if (!query.getColumn(column + 3).isNull() && !query.getColumn(column + 4).isNull()) {
        const auto members = query.getColumn(column + 4).getInt();
        if (members >= 1 && members <= 15)
            route.mpeZone = engine::MpeOutputZone{query.getColumn(column + 3).getInt() == 1,
                                                 static_cast<std::uint8_t>(members)};
    }
    return route;
}
bool inverse(OpContext& context, const Payload& payload, Payload& undo, std::string& error) {
    try {
        const auto track = detail::signedInteger(payload.at("id"));
        requireMidiTrack(context, track);
        const auto* zone = hasMpeColumns(context.db) ? "mpe_upper,mpe_members" : "NULL,NULL";
        SQLite::Statement existing(context.db, std::string("SELECT port_id,port_name,channel,") + zone +
                                               " FROM track_midi_outputs WHERE track_id=?");
        existing.bind(1, track);
        const auto previous = existing.executeStep() ? std::optional(readRoute(existing, 0)) : std::nullopt;
        undo = {{"id", track}, {"route", encode(previous)}};
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}
bool apply(OpContext& context, const Payload& payload, std::string& error) {
    try {
        const auto track = detail::signedInteger(payload.at("id"));
        requireMidiTrack(context, track);
        if (const auto route = decode(payload)) {
            const bool withZone = hasMpeColumns(context.db);
            if (route->mpeZone && !withZone)
                throw std::runtime_error("This project schema cannot save an MPE output zone.");
            const auto* columns = withZone ? ",mpe_upper,mpe_members" : "";
            const auto* values = withZone ? ",?,?" : "";
            const auto* zone = withZone ? ",mpe_upper=excluded.mpe_upper,mpe_members=excluded.mpe_members" : "";
            SQLite::Statement update(context.db, std::string("INSERT INTO track_midi_outputs(track_id,port_id,port_name,channel") +
                columns + ") VALUES(?,?,?,?" + values + ") ON CONFLICT(track_id) DO UPDATE SET "
                "port_id=excluded.port_id,port_name=excluded.port_name,channel=excluded.channel" + zone);
            update.bind(1, track);
            update.bind(2, route->port);
            update.bind(3, route->name);
            update.bind(4, route->channel);
            if (route->mpeZone) {
                update.bind(5, route->mpeZone->upper ? 1 : 0);
                update.bind(6, static_cast<int>(route->mpeZone->memberCount));
            }
            update.exec();
        } else {
            SQLite::Statement clear(context.db, "DELETE FROM track_midi_outputs WHERE track_id=?");
            clear.bind(1, track);
            clear.exec();
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

constexpr std::array<Field, 2> fields{{{"id", FieldType::Int}, {"route", FieldType::Object, false}}};
const std::array<OpDescriptor, 1> ops{{
    {"track.setMidiOutput", "Set or clear a track's MIDI output port and channel", Scope::Edit,
     EngineImpact::GraphRebuild, fields, false, false, apply, inverse, "track.setMidiOutput"}
}};
} // namespace

bool hasTrackMidiOutputStorage(const Store& store) {
    return store.db().tableExists(table);
}
std::map<std::int64_t, TrackMidiOutput> readTrackMidiOutputs(const Store& store) {
    std::map<std::int64_t, TrackMidiOutput> result;
    if (!hasTrackMidiOutputStorage(store))
        return result;
    auto& db = const_cast<SQLite::Database&>(store.db());
    const auto* zone = hasMpeColumns(db) ? "m.mpe_upper,m.mpe_members" : "NULL,NULL";
    SQLite::Statement rows(db, std::string("SELECT m.track_id,m.port_id,m.port_name,m.channel,") + zone +
        " FROM track_midi_outputs m JOIN tracks t ON t.id=m.track_id "
        "WHERE t.kind IN ('midi','instrument') ORDER BY m.track_id");
    while (rows.executeStep())
        result.emplace(rows.getColumn(0).getInt64(), readRoute(rows, 1));
    return result;
}
OpRequest setTrackMidiOutput(std::int64_t track, std::optional<TrackMidiOutput> route) {
    OpRequest request;
    request.opType = "track.setMidiOutput";
    request.payload = {{"id", track}, {"route", encode(route)}};
    request.label = "Change MIDI To";
    request.targetKind = "track";
    request.targetId = track;
    return request;
}
std::span<const OpDescriptor> trackMidiOutputOps() { return ops; }

} // namespace adi
