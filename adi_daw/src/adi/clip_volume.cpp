// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/clip_volume.hpp"

#include "adi/clip_image.hpp"
#include "adi/clip_volume_schema_sql.hpp"
#include "adi/engine/curves.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace adi::clip_volume {
namespace {
constexpr auto bezier = static_cast<std::uint8_t>(engine::CurveShape::Bezier);
constexpr std::array sliceFields{
    Field{"begin", FieldType::Real, true, "Start fraction on the original segment", {}, 0.0, 1.0},
    Field{"end", FieldType::Real, true, "End fraction on the original segment", {}, 0.0, 1.0},
    Field{"first", FieldType::Real, true, "Original starting dB", {}, kMinDb, kMaxDb},
    Field{"last", FieldType::Real, true, "Original ending dB", {}, kMinDb, kMaxDb},
};
constexpr std::array pointFields{
    Field{"frame", FieldType::Real, true, "Absolute forward frame in the original audio file", {}, 0.0},
    Field{"db", FieldType::Real, true, "Gain in dB", {}, kMinDb, kMaxDb},
    Field{"tension", FieldType::Real, true, "Outgoing Bezier tension", {}, -1.0, 1.0},
    Field{"slice", FieldType::Object, false, "Original curve behind a subdivided segment",
          {}, {}, {}, {}, {}, sliceFields},
};
constexpr std::array fields{
    Field{"id", FieldType::Int, true, "Audio clip id", {}, 1.0},
    Field{"points", FieldType::Array, true, "Source-frame ordered volume points",
          {}, {}, {}, {}, {}, pointFields},
};

double segment(const Point& left, const Point& right, double fraction) noexcept {
    if (left.curveSlice) {
        const auto& slice = *left.curveSlice;
        const engine::CurveSlice shape{slice.begin, slice.end, slice.sourceFirst, slice.sourceLast};
        return engine::curveSliceValue(left.db, right.db, fraction, bezier, left.tension, &shape);
    }
    return engine::curveValue(left.db, right.db, fraction, bezier, left.tension);
}

std::size_t firstAtOrAfter(std::span<const Point> points, double frame) noexcept {
    std::size_t start = 0, end = points.size();
    while (start < end) {
        const auto mid = start + (end - start) / 2;
        if (points.data()[mid].sourceFrame < frame)
            start = mid + 1;
        else
            end = mid;
    }
    return start;
}

bool inRange(double value, double lower, double upper) {
    return std::isfinite(value) && value >= lower && value <= upper;
}

Envelope parsePoints(const Payload& input) {
    if (!input.is_array())
        throw std::runtime_error("clip volume points must be an array");
    Envelope points;
    points.reserve(input.size());
    for (const auto& encoded : input) {
        Point point{encoded.at("frame").get<double>(), encoded.at("db").get<double>(),
                    encoded.at("tension").get<double>(), std::nullopt};
        if (!std::isfinite(point.sourceFrame) || point.sourceFrame < 0 ||
            (!points.empty() && point.sourceFrame <= points.back().sourceFrame) ||
            !inRange(point.db, kMinDb, kMaxDb) || !inRange(point.tension, -1.0, 1.0))
            throw std::runtime_error("clip volume points need increasing finite frames, valid dB and tension");
        if (const auto encodedSlice = encoded.find("slice");
            encodedSlice != encoded.end() && !encodedSlice->is_null()) {
            CurveSlice slice{encodedSlice->at("begin").get<double>(), encodedSlice->at("end").get<double>(),
                             encodedSlice->at("first").get<double>(), encodedSlice->at("last").get<double>()};
            if (!inRange(slice.begin, 0, 1) || !inRange(slice.end, 0, 1) || slice.begin >= slice.end ||
                !inRange(slice.sourceFirst, kMinDb, kMaxDb) || !inRange(slice.sourceLast, kMinDb, kMaxDb))
                throw std::runtime_error("invalid clip volume curve slice");
            point.curveSlice = slice;
        }
        points.push_back(point);
    }
    for (std::size_t index = 0; index < points.size(); ++index) {
        const auto& point = points[index];
        if (!point.curveSlice)
            continue;
        const auto& slice = *point.curveSlice;
        const auto original = [&](double fraction) {
            return engine::curveValue(slice.sourceFirst, slice.sourceLast, fraction, bezier, point.tension);
        };
        // A subdivision keeps the original continuous curve and its endpoints.
        if (index + 1 == points.size() || std::abs(point.db - original(slice.begin)) > 1e-9 ||
            std::abs(points[index + 1].db - original(slice.end)) > 1e-9)
            throw std::runtime_error("clip volume curve slice differs from its endpoints");
    }
    return points;
}

Payload pointArray(std::span<const Point> points) {
    auto value = Payload::array();
    for (const auto& point : points) {
        Payload entry{{"frame", point.sourceFrame}, {"db", point.db}, {"tension", point.tension}};
        if (point.curveSlice) {
            const auto& slice = *point.curveSlice;
            entry["slice"] = {{"begin", slice.begin}, {"end", slice.end},
                              {"first", slice.sourceFirst}, {"last", slice.sourceLast}};
        }
        value.push_back(std::move(entry));
    }
    return value;
}

std::vector<std::byte> encode(std::span<const Point> points) {
    auto bytes = encodePayload({{"version", 1}, {"points", pointArray(points)}});
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("clip volume record exceeds the SQLite blob size limit");
    return bytes;
}

Envelope decode(std::span<const std::byte> bytes) {
    if (bytes.empty())
        throw std::runtime_error("empty clip volume record");
    std::string error;
    const auto record = decodeFromLog(bytes, error);
    if (!record)
        throw std::runtime_error("invalid clip volume record: " + error);
    if (record->at("version") != 1)
        throw std::runtime_error("unsupported clip volume record version");
    auto points = parsePoints(record->at("points"));
    if (points.empty())
        throw std::runtime_error("empty authored clip volume envelope");
    return points;
}

Envelope decodeRow(const Payload& row) {
    return decode(std::as_bytes(std::span(row.at("data").get_binary())));
}

Envelope decodeColumn(const SQLite::Column& column) {
    return decode({static_cast<const std::byte*>(column.getBlob()), static_cast<std::size_t>(column.getBytes())});
}

} // namespace

bool subdivide(Envelope& points, double frame) {
    if (points.empty() || !std::isfinite(frame) || frame < 0)
        return false;
    const auto index = firstAtOrAfter(points, frame);
    if (index < points.size() && points[index].sourceFrame == frame)
        return false;

    Point knot{frame, decibels(points, frame), 0.0, std::nullopt};
    if (index > 0 && index < points.size()) {
        auto& left = points[index - 1];
        const auto& right = points[index];
        const double fraction = (frame - left.sourceFrame) / (right.sourceFrame - left.sourceFrame);
        auto shape = left.curveSlice.value_or(CurveSlice{0, 1, left.db, right.db});
        const double cut = shape.begin + (shape.end - shape.begin) * fraction;
        if (cut <= shape.begin || cut >= shape.end)
            return false;
        knot.tension = left.tension;
        knot.curveSlice = CurveSlice{cut, shape.end, shape.sourceFirst, shape.sourceLast};
        shape.end = cut;
        left.curveSlice = shape;
    }
    points.insert(points.begin() + static_cast<Envelope::difference_type>(index), knot);
    return true;
}

namespace {
std::int64_t target(OpContext& context, const Payload& payload) {
    const auto id = detail::signedInteger(payload.at("id"));
    SQLite::Statement selected(context.db, "SELECT kind FROM clips WHERE id=?");
    selected.bind(1, id);
    if (!selected.executeStep() || selected.getColumn(0).getString() != "audio")
        throw std::runtime_error("clip volume needs an existing audio clip");
    if (!clip_edit::tablePresent(context.db, kTable))
        throw std::runtime_error("this project schema does not support clip volume envelopes");
    return id;
}

bool apply(OpContext& context, const Payload& payload, std::string& error) {
    try {
        const auto id = target(context, payload);
        const auto points = parsePoints(payload.at("points"));
        if (points.empty()) {
            SQLite::Statement erase(context.db, "DELETE FROM clip_volume_envelopes WHERE clip_id=?");
            erase.bind(1, id);
            erase.exec();
        } else {
            const auto bytes = encode(points);
            SQLite::Statement write(context.db,
                "INSERT INTO clip_volume_envelopes(clip_id,data) VALUES(?,?) "
                "ON CONFLICT(clip_id) DO UPDATE SET data=excluded.data");
            write.bind(1, id);
            write.bind(2, bytes.data(), static_cast<int>(bytes.size()));
            write.exec();
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool inverse(OpContext& context, const Payload& payload, Payload& result, std::string& error) {
    try {
        const auto id = target(context, payload);
        result = {{"id", id}, {"points", pointArray(read(context.store, id))}};
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}
} // namespace

Envelope read(const Store& store, std::int64_t clipId) {
    auto& db = const_cast<SQLite::Database&>(store.db());
    if (!clip_edit::tablePresent(db, kTable))
        return {};
    SQLite::Statement row(db, "SELECT data FROM clip_volume_envelopes WHERE clip_id=?");
    row.bind(1, clipId);
    return row.executeStep() ? decodeColumn(row.getColumn(0)) : Envelope{};
}

std::map<std::int64_t, Envelope> readProject(const Store& store) {
    std::map<std::int64_t, Envelope> result;
    auto& db = const_cast<SQLite::Database&>(store.db());
    if (!clip_edit::tablePresent(db, kTable))
        return result;
    SQLite::Statement rows(db, "SELECT clip_id,data FROM clip_volume_envelopes ORDER BY clip_id");
    while (rows.executeStep())
        result.emplace(rows.getColumn(0).getInt64(), decodeColumn(rows.getColumn(1)));
    return result;
}

double decibels(std::span<const Point> points, double sourceFrame) noexcept {
    if (points.empty() || !std::isfinite(sourceFrame))
        return 0.0;
    const auto index = firstAtOrAfter(points, sourceFrame);
    const auto* const data = points.data();
    if (index == 0)
        return data[0].db;
    if (index == points.size())
        return data[index - 1].db;
    const auto& left = data[index - 1];
    const auto& right = data[index];
    return segment(left, right, (sourceFrame - left.sourceFrame) / (right.sourceFrame - left.sourceFrame));
}

double gain(std::span<const Point> points, double sourceFrame) noexcept {
    const double db = decibels(points, sourceFrame);
    if (db == 0.0)
        return 1.0;
    return db <= kMinDb ? 0.0 : std::pow(10.0, db / 20.0);
}

Envelope moveLevel(std::span<const Point> points, double deltaDb, double initialFrame) {
    if (!std::isfinite(deltaDb) || !std::isfinite(initialFrame) || initialFrame < 0)
        throw std::runtime_error("clip volume level move needs a finite dB delta and valid source start");
    Envelope result(points.begin(), points.end());
    if (deltaDb == 0.0)
        return result;
    if (result.empty())
        return {{initialFrame, std::clamp(deltaDb, kMinDb, kMaxDb)}};
    deltaDb = std::clamp(deltaDb, kMinDb - kMaxDb, kMaxDb - kMinDb);
    for (auto& point : result)
        point.db = std::clamp(point.db + deltaDb, kMinDb, kMaxDb);
    for (std::size_t index = 0; index + 1 < result.size(); ++index) {
        auto& point = result[index];
        if (!point.curveSlice || (point.db == points[index].db && result[index + 1].db == points[index + 1].db))
            continue;
        auto& slice = *point.curveSlice;
        slice.sourceFirst += deltaDb;
        slice.sourceLast += deltaDb;
        // A clipped original prototype cannot describe the translated
        // endpoints. Keep the bend tension on the new, limited endpoints.
        if (!inRange(slice.sourceFirst, kMinDb, kMaxDb) || !inRange(slice.sourceLast, kMinDb, kMaxDb))
            point.curveSlice.reset();
    }
    return result;
}

CopyResult copy(std::span<const Point> points, CopyWindow source, CopyWindow destination, CopyMode mode) {
    const auto valid = [](CopyWindow window) {
        return std::isfinite(window.firstFrame) && std::isfinite(window.lastFrame) &&
            window.firstFrame >= 0 && window.lastFrame >= 0 && window.firstFrame != window.lastFrame &&
            std::isfinite(window.framesPerSecond) && window.framesPerSecond > 0;
    };
    if (!valid(source) || !valid(destination))
        throw std::runtime_error("copy clip volume needs two valid source windows");
    CopyResult result;
    if (points.empty()) return result;

    const auto sourceDuration = std::abs(source.lastFrame - source.firstFrame) / source.framesPerSecond;
    const auto destinationDuration = std::abs(destination.lastFrame - destination.firstFrame) / destination.framesPerSecond;
    if (!std::isfinite(sourceDuration) || sourceDuration <= 0 ||
        !std::isfinite(destinationDuration) || destinationDuration <= 0)
        throw std::runtime_error("clip volume copy window exceeds timing precision");
    const bool fit = mode == CopyMode::FitToClip;
    const double sourceEnd = fit || sourceDuration <= destinationDuration ? source.lastFrame
        : std::lerp(source.firstFrame, source.lastFrame, destinationDuration / sourceDuration);
    const double destinationEnd = fit || destinationDuration <= sourceDuration ? destination.lastFrame
        : std::lerp(destination.firstFrame, destination.lastFrame, sourceDuration / destinationDuration);
    const auto [first, last] = std::minmax(source.firstFrame, sourceEnd);
    const auto [visibleFirst, visibleLast] = std::minmax(source.firstFrame, source.lastFrame);
    if (first == last || destination.firstFrame == destinationEnd)
        throw std::runtime_error("clip volume copy window is below source-frame precision");
    for (const auto& point : points) {
        if (point.sourceFrame >= visibleFirst && point.sourceFrame <= visibleLast &&
            (point.sourceFrame < first || point.sourceFrame > last))
            ++result.droppedPoints;
    }

    // Slice the boundary segments before clipping so a retained bend has
    // the same shape even when a trim or the destination cuts through it.
    Envelope sliced(points.begin(), points.end());
    (void)subdivide(sliced, first);
    (void)subdivide(sliced, last);
    const auto firstIndex = firstAtOrAfter(sliced, first);
    const auto lastIndex = firstAtOrAfter(sliced, last);
    if (lastIndex >= sliced.size() || sliced[firstIndex].sourceFrame != first || sliced[lastIndex].sourceFrame != last)
        throw std::runtime_error("clip volume copy boundary is below curve precision");
    const auto* knots = sliced.data();
    result.points.assign(knots + firstIndex, knots + lastIndex + 1);

    const bool reflect = (source.firstFrame < sourceEnd) != (destination.firstFrame < destinationEnd);
    for (auto& point : result.points) {
        const auto position = (point.sourceFrame - source.firstFrame) / (sourceEnd - source.firstFrame);
        point.sourceFrame = std::lerp(destination.firstFrame, destinationEnd, position);
    }
    if (reflect) {
        // Outgoing shape belongs to the segment's other endpoint after a
        // reflection. The Bezier control flips through its midpoint.
        for (auto index = result.points.size() - 1; index > 0; --index) {
            auto& newSegment = result.points[index];
            const auto& oldSegment = result.points[index - 1];
            newSegment.tension = -oldSegment.tension;
            if (oldSegment.curveSlice) {
                const auto& slice = *oldSegment.curveSlice;
                newSegment.curveSlice = CurveSlice{1 - slice.end, 1 - slice.begin, slice.sourceLast, slice.sourceFirst};
            } else {
                newSegment.curveSlice.reset();
            }
        }
        std::reverse(result.points.begin(), result.points.end());
    }
    result.points.back().tension = 0;
    result.points.back().curveSlice.reset();
    for (std::size_t index = 1; index < result.points.size(); ++index) {
        if (result.points[index - 1].sourceFrame >= result.points[index].sourceFrame)
            throw std::runtime_error("clip volume copy collapses points on the destination");
    }
    return result;
}

OpRequest set(std::int64_t clipId, std::span<const Point> points) {
    OpRequest request;
    request.opType = "clip.setVolumeEnvelope";
    request.payload = {{"id", clipId}, {"points", pointArray(points)}};
    request.label = "Edit Clip Volume Envelope";
    request.targetKind = "clip";
    request.targetId = clipId;
    return request;
}

const OpDescriptor& operation() {
    static constexpr OpDescriptor descriptor{
        "clip.setVolumeEnvelope", "Set the authored volume envelope of an audio clip",
        Scope::Edit, EngineImpact::Snapshot, fields, false, false, apply, inverse, {}};
    return descriptor;
}

bool isKnownTrigger(std::string_view name, std::string_view sql) noexcept {
    if (name != "clip_volume_mark_essential" && name != "clip_volume_unmark_essential")
        return false;
    constexpr std::string_view prefix = "CREATE TRIGGER ";
    const auto position = kClipVolumeSchemaSql.find(name);
    if (position == std::string_view::npos || position < prefix.size())
        return false;
    const auto start = position - prefix.size();
    const auto end = kClipVolumeSchemaSql.find("END;", position);
    return end != std::string_view::npos && sql == kClipVolumeSchemaSql.substr(start, end + 3 - start);
}

void subdivideRow(Payload& row, double sourceFrame) {
    auto points = decodeRow(row);
    if (subdivide(points, sourceFrame)) {
        const auto bytes = encode(points);
        const auto* start = reinterpret_cast<const std::uint8_t*>(bytes.data());
        row["data"] = Payload::binary(std::vector<std::uint8_t>(start, start + bytes.size()));
    }
}

bool isSubdivision(const Payload& before, const Payload& after) {
    const auto original = decodeRow(before);
    const auto result = decodeRow(after);
    if (result.size() != original.size() + 1)
        return false;
    std::size_t added = 0;
    while (added < original.size() && original[added].sourceFrame == result[added].sourceFrame)
        ++added;
    auto expected = original;
    return subdivide(expected, result[added].sourceFrame) && expected == result;
}

} // namespace adi::clip_volume
