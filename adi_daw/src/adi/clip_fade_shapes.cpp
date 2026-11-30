// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/clip_fade_shapes.hpp"

#include "adi/clip_fade_shapes_schema_sql.hpp"
#include "adi/clip_image.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <limits>
#include <stdexcept>

namespace adi::clip_fade_shapes {
namespace {
engine::FadeShape decode(const SQLite::Column& cell) {
    if (cell.isNull()) return {};
    const auto bytes = std::span(static_cast<const std::byte*>(cell.getBlob()),
                                 static_cast<std::size_t>(cell.getBytes()));
    if (bytes.empty()) throw std::runtime_error("empty manual fade shape record");
    std::string error;
    const auto record = decodeFromLog(bytes, error);
    if (!record) throw std::runtime_error("invalid manual fade shape record: " + error);
    if (record->at("version") != 1) throw std::runtime_error("unsupported manual fade shape version");
    auto shape = parse(record->at("points"));
    if (shape.empty()) throw std::runtime_error("manual fade shape record has no endpoints");
    return shape;
}

void bindShape(SQLite::Statement& update, int index, const engine::FadeShape& shape) {
    if (shape.empty()) {
        update.bind(index);
        return;
    }
    const auto bytes = encodePayload({{"version", 1}, {"points", payload(shape)}});
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("manual fade shape exceeds the SQLite blob size limit");
    update.bind(index, bytes.data(), static_cast<int>(bytes.size()));
}
} // namespace

Payload payload(std::span<const engine::FadeShapePoint> points) {
    auto result = Payload::array();
    for (const auto& point : points)
        result.push_back({{"position", point.position}, {"gain", point.gain}, {"tension", point.tension}});
    return result;
}

engine::FadeShape parse(const Payload& value) {
    if (!value.is_array()) throw std::runtime_error("manual fade shape needs an array of points");
    if (value.empty()) return {};
    engine::FadeShape result;
    result.reserve(value.size());
    for (const auto& encoded : value) {
        if (!encoded.is_object() || encoded.size() != 3 ||
            !encoded.at("position").is_number() || !encoded.at("gain").is_number() ||
            !encoded.at("tension").is_number())
            throw std::runtime_error("manual fade shape points need position, gain and tension");
        result.push_back({encoded.at("position").get<double>(), encoded.at("gain").get<double>(),
                          encoded.at("tension").get<double>()});
    }
    validate(result);
    return result;
}

void validate(std::span<const engine::FadeShapePoint> points) {
    if (points.empty()) return;
    double previous = -1;
    for (const auto& point : points) {
        if (!(point.position >= 0 && point.position <= 1 && point.gain >= 0 && point.gain <= 1 &&
              point.tension >= -1 && point.tension <= 1) || point.position <= previous)
            throw std::runtime_error("manual fade shape needs increasing finite positions, gain and tension in range");
        previous = point.position;
    }
    if (points.size() < 2 || points.front().position != 0 || points.front().gain != 0 ||
        points.back().position != 1 || points.back().gain != 1 || points.back().tension != 0)
        throw std::runtime_error("manual fade shape needs fixed silence and unity endpoints");
}

Sides read(const SQLite::Database& db, std::int64_t clipId) {
    if (!clip_edit::tablePresent(db, kTable)) return {};
    SQLite::Statement row(db, "SELECT in_shape,out_shape FROM clip_fade_shapes WHERE clip_id=?");
    row.bind(1, clipId);
    return row.executeStep() ? Sides{decode(row.getColumn(0)), decode(row.getColumn(1))} : Sides{};
}

std::map<std::int64_t, Sides> readProject(const SQLite::Database& db) {
    std::map<std::int64_t, Sides> result;
    if (!clip_edit::tablePresent(db, kTable)) return result;
    SQLite::Statement rows(db, "SELECT clip_id,in_shape,out_shape FROM clip_fade_shapes ORDER BY clip_id");
    while (rows.executeStep())
        result.emplace(rows.getColumn(0).getInt64(), Sides{decode(rows.getColumn(1)), decode(rows.getColumn(2))});
    return result;
}

void write(SQLite::Database& db, std::int64_t clipId, const Sides& shapes) {
    if (!clip_edit::tablePresent(db, kTable))
        throw std::runtime_error("this project schema does not support manual fade shape points");
    if (shapes[0].empty() && shapes[1].empty()) {
        SQLite::Statement remove(db, "DELETE FROM clip_fade_shapes WHERE clip_id=?");
        remove.bind(1, clipId);
        remove.exec();
        return;
    }
    SQLite::Statement update(db, "INSERT INTO clip_fade_shapes(clip_id,in_shape,out_shape) VALUES(?,?,?) "
        "ON CONFLICT(clip_id) DO UPDATE SET in_shape=excluded.in_shape,out_shape=excluded.out_shape");
    update.bind(1, clipId);
    bindShape(update, 2, shapes[0]);
    bindShape(update, 3, shapes[1]);
    update.exec();
}

bool isKnownTrigger(std::string_view name, std::string_view sql) noexcept {
    if (name != "clip_fade_shapes_mark_essential" && name != "clip_fade_shapes_unmark_essential") return false;
    constexpr std::string_view prefix = "CREATE TRIGGER ";
    const auto position = kClipFadeShapesSchemaSql.find(name);
    if (position == std::string_view::npos || position < prefix.size()) return false;
    const auto start = position - prefix.size();
    const auto finish = kClipFadeShapesSchemaSql.find("END;", position);
    return finish != std::string_view::npos && sql == kClipFadeShapesSchemaSql.substr(start, finish + 3 - start);
}
} // namespace adi::clip_fade_shapes
