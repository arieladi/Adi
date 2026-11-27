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
Payload encode(const std::optional<TrackMidiOutput>& route) {
    return route ? Payload{{"port", route->port}, {"name", route->name}, {"channel", route->channel}} : Payload(nullptr);
}
std::optional<TrackMidiOutput> decode(const Payload& payload) {
    const auto route = payload.find("route");
    if (route == payload.end() || route->is_null())
        return {};
    if (!route->is_object() || route->size() != 3)
        throw std::runtime_error("MIDI To needs an output port, saved name and channel.");
    const auto channel = detail::signedInteger(route->at("channel"));
    if (channel < 1 || channel > 16)
        throw std::runtime_error("MIDI To channel must be between 1 and 16.");
    TrackMidiOutput result{route->at("port").get<std::string>(),
                           route->at("name").get<std::string>(), static_cast<int>(channel)};
    if (!isPort(result.port) || result.name.find('\0') != std::string::npos)
        throw std::runtime_error("MIDI To needs an output port identifier and a valid saved name.");
    return result;
}
TrackMidiOutput readRoute(SQLite::Statement& query, int column) {
    return {query.getColumn(column).getString(), query.getColumn(column + 1).getString(),
            query.getColumn(column + 2).getInt()};
}
bool inverse(OpContext& context, const Payload& payload, Payload& undo, std::string& error) {
    try {
        const auto track = detail::signedInteger(payload.at("id"));
        requireMidiTrack(context, track);
        SQLite::Statement existing(context.db, "SELECT port_id,port_name,channel FROM track_midi_outputs WHERE track_id=?");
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
            SQLite::Statement update(context.db,
                "INSERT INTO track_midi_outputs(track_id,port_id,port_name,channel) VALUES(?,?,?,?) "
                "ON CONFLICT(track_id) DO UPDATE SET port_id=excluded.port_id,port_name=excluded.port_name,channel=excluded.channel");
            update.bind(1, track);
            update.bind(2, route->port);
            update.bind(3, route->name);
            update.bind(4, route->channel);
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
    SQLite::Statement rows(const_cast<SQLite::Database&>(store.db()),
        "SELECT m.track_id,m.port_id,m.port_name,m.channel FROM track_midi_outputs m "
        "JOIN tracks t ON t.id=m.track_id WHERE t.kind IN ('midi','instrument') ORDER BY m.track_id");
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
