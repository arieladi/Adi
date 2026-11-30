// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/auto_fades.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <cmath>
#include <stdexcept>

namespace adi {
namespace {
constexpr std::string_view laws[]{"equalPower", "equalGain"};
constexpr Field settingsFields[]{
    {"fadeIn", FieldType::Bool, true},
    {"fadeOut", FieldType::Bool, true},
    {"crossfade", FieldType::Bool, true},
    {"inMilliseconds", FieldType::Real, true, "Fade-in length in milliseconds"},
    {"outMilliseconds", FieldType::Real, true, "Fade-out length in milliseconds"},
    {"law", FieldType::Text, true, "Gain law for automatic fades", laws}};
constexpr Field fields[]{
    {"track", FieldType::Int, false, "Track ID, omitted for the project setting", {}, 1.0},
    {.key = "settings", .type = FieldType::Object, .required = false,
     .description = "Explicit settings, omitted to use inherited defaults", .items = settingsFields}};

const char *lawName(AutoFadeLaw law) {
    switch (law) {
    case AutoFadeLaw::EqualPower: return "equalPower";
    case AutoFadeLaw::EqualGain: return "equalGain";
    }
    throw std::runtime_error("invalid Auto Fades law");
}

AutoFadeLaw readLaw(std::string_view name) {
    if (name == "equalPower") return AutoFadeLaw::EqualPower;
    if (name == "equalGain") return AutoFadeLaw::EqualGain;
    throw std::runtime_error("invalid Auto Fades law");
}

bool validDuration(double milliseconds) noexcept {
    return std::isfinite(milliseconds) && milliseconds > 0.0;
}

AutoFadeSettings readSettings(SQLite::Statement &row) {
    return {row.getColumn(1).getInt() != 0, row.getColumn(2).getInt() != 0, row.getColumn(3).getInt() != 0,
            row.getColumn(4).getDouble(), row.getColumn(5).getDouble(), readLaw(row.getColumn(6).getString())};
}

Payload settingsPayload(const AutoFadeSettings &settings) {
    return {{"fadeIn", settings.fadeIn}, {"fadeOut", settings.fadeOut}, {"crossfade", settings.crossfade},
            {"inMilliseconds", settings.inMilliseconds}, {"outMilliseconds", settings.outMilliseconds},
            {"law", lawName(settings.law)}};
}

std::int64_t scopeId(OpContext &context, const Payload &payload) {
    if (!context.db.tableExists("auto_fade_settings"))
        throw std::runtime_error("Auto Fades require the new project format");
    const auto track = payload.find("track");
    if (track == payload.end()) return 0;
    const auto id = detail::signedInteger(*track);
    if (id <= 0) throw std::runtime_error("invalid Auto Fades track");
    SQLite::Statement exists(context.db, "SELECT 1 FROM tracks WHERE id=?");
    exists.bind(1, id);
    if (!exists.executeStep()) throw std::runtime_error("the Auto Fades track is no longer in the project");
    return id;
}

bool applySettings(OpContext &context, const Payload &payload, std::string &error) {
    try {
        const auto id = scopeId(context, payload);
        const auto settings = payload.find("settings");
        if (settings == payload.end()) {
            SQLite::Statement clear(context.db, "DELETE FROM auto_fade_settings WHERE id=?");
            clear.bind(1, id);
            clear.exec();
            return true;
        }
        const auto inDuration = settings->at("inMilliseconds").get<double>();
        const auto outDuration = settings->at("outMilliseconds").get<double>();
        if (!validDuration(inDuration) || !validDuration(outDuration))
            throw std::runtime_error("Auto Fades lengths must be finite positive times");
        const auto law = readLaw(settings->at("law").get_ref<const std::string &>());
        SQLite::Statement write(context.db,
            "INSERT INTO auto_fade_settings(id,track_id,fade_in,fade_out,crossfade,in_milliseconds,out_milliseconds,law) "
            "VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET fade_in=excluded.fade_in, fade_out=excluded.fade_out, "
            "crossfade=excluded.crossfade,in_milliseconds=excluded.in_milliseconds,out_milliseconds=excluded.out_milliseconds,"
            "law=excluded.law");
        write.bind(1, id);
        if (id != 0) write.bind(2, id); else write.bind(2);
        write.bind(3, settings->at("fadeIn").get<bool>() ? 1 : 0);
        write.bind(4, settings->at("fadeOut").get<bool>() ? 1 : 0);
        write.bind(5, settings->at("crossfade").get<bool>() ? 1 : 0);
        write.bind(6, inDuration);
        write.bind(7, outDuration);
        write.bind(8, lawName(law));
        write.exec();
        return true;
    } catch (const std::exception &exception) {
        error = exception.what();
        return false;
    }
}

constexpr const char *selectRows =
    "SELECT id,fade_in,fade_out,crossfade,in_milliseconds,out_milliseconds,law FROM auto_fade_settings";

bool invertSettings(OpContext &context, const Payload &payload, Payload &inverse, std::string &error) {
    try {
        const auto id = scopeId(context, payload);
        inverse = Payload::object();
        if (id != 0) inverse["track"] = id;
        SQLite::Statement row(context.db, std::string(selectRows) + " WHERE id=?");
        row.bind(1, id);
        if (row.executeStep()) inverse["settings"] = settingsPayload(readSettings(row));
        return true;
    } catch (const std::exception &exception) {
        error = exception.what();
        return false;
    }
}
} // namespace

AutoFadeConfiguration readAutoFades(const Store &store) {
    AutoFadeConfiguration result;
    if (!store.db().tableExists("auto_fade_settings")) return result;
    SQLite::Statement rows(store.db(), selectRows);
    while (rows.executeStep()) {
        const auto id = rows.getColumn(0).getInt64();
        const auto settings = readSettings(rows);
        if (!validDuration(settings.inMilliseconds) || !validDuration(settings.outMilliseconds))
            throw std::runtime_error("Auto Fades contains an invalid duration");
        if (id == 0) result.project = settings;
        else result.tracks.emplace(id, settings);
    }
    return result;
}

OpRequest setAutoFades(std::optional<std::int64_t> track, std::optional<AutoFadeSettings> settings) {
    OpRequest request;
    request.opType = "arranger.setAutoFades";
    request.targetKind = track ? "track" : "project";
    request.targetId = track;
    request.label = "Set Auto Fades";
    request.payload = Payload::object();
    if (track) request.payload["track"] = *track;
    if (settings) request.payload["settings"] = settingsPayload(*settings);
    return request;
}

std::span<const OpDescriptor> autoFadeOps() {
    static constexpr OpDescriptor descriptors[]{
        {"arranger.setAutoFades", "Set project or track Auto Fades", Scope::Edit, EngineImpact::GraphRebuild,
         fields, false, false, applySettings, invertSettings, ""}};
    return descriptors;
}
} // namespace adi
