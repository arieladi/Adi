// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/track_audio_input.hpp"

#include "adi/row_capture.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <stdexcept>

namespace adi {
namespace {
struct AudioTap {
    engine::Tap tap;
    std::string_view key;
    const char* label;
};
constexpr std::array<AudioTap, 3> audioTaps{{
    {engine::Tap::PreFx, "pre_fx", "Pre FX"},
    {engine::Tap::PostFx, "post_fx", "Post FX"},
    {engine::Tap::PostMixer, "post_mixer", "Post Mixer"},
}};
constexpr std::array<std::string_view, 3> tapKeys{audioTaps[0].key, audioTaps[1].key, audioTaps[2].key};
constexpr std::string_view opName = "routing.setTrackAudioInput";

const AudioTap* findTap(engine::Tap tap) noexcept {
    for (const auto& entry : audioTaps)
        if (entry.tap == tap) return &entry;
    return nullptr;
}

const AudioTap* findTap(std::string_view key) noexcept {
    for (const auto& entry : audioTaps)
        if (entry.key == key) return &entry;
    return nullptr;
}

std::string trackKind(const SQLite::Database& db, std::int64_t id) {
    SQLite::Statement track(db, "SELECT kind FROM tracks WHERE id=?");
    track.bind(1, id);
    return track.executeStep() ? track.getColumn(0).getString() : std::string{};
}

void checkDestination(const OpContext& context, std::int64_t destination) {
    if (!hasTrackInputStorage(context.store))
        throw std::runtime_error("Track input routing storage is unavailable");
    if (destination <= 0 || trackKind(context.db, destination) != "audio")
        throw std::runtime_error("An audio input route needs an audio destination track");
}

bool apply(OpContext& context, const Payload& payload, std::string& error) {
    try {
        const auto destination = detail::signedInteger(payload.at("id"));
        checkDestination(context, destination);
        if (!payload.contains("source") && !payload.contains("tap")) {
            SQLite::Statement erase(context.db, "DELETE FROM track_inputs WHERE track_id=?");
            erase.bind(1, destination);
            erase.exec();
            return true;
        }

        if (!payload.contains("source") || !payload.contains("tap"))
            throw std::runtime_error("An audio input route needs both a source and a tap");
        const auto source = detail::signedInteger(payload.at("source"));
        const auto tap = payload.at("tap").get<std::string>();
        if (!findTap(tap))
            throw std::runtime_error("An audio input tap must be Pre FX, Post FX or Post Mixer");
        const auto sourceKind = trackKind(context.db, source);
        if (source <= 0 || source == destination || sourceKind.empty() || sourceKind == "master" || sourceKind == "vca")
            throw std::runtime_error("An audio input route needs a different source track with audio output");

        SQLite::Statement write(context.db, "INSERT INTO track_inputs(track_id,source_track_id,tap) VALUES(?,?,?) "
                                             "ON CONFLICT(track_id) DO UPDATE SET "
                                             "source_track_id=excluded.source_track_id,tap=excluded.tap");
        write.bind(1, destination);
        write.bind(2, source);
        write.bind(3, tap);
        write.exec();
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool inverse(OpContext& context, const Payload& payload, Payload& result, std::string& error) {
    try {
        const auto destination = detail::signedInteger(payload.at("id"));
        checkDestination(context, destination);
        result = {{"id", destination}};
        SQLite::Statement query(context.db, "SELECT source_track_id,tap FROM track_inputs WHERE track_id=?");
        query.bind(1, destination);
        if (query.executeStep()) {
            const auto tap = query.getColumn(1).getString();
            if (!findTap(tap))
                throw std::runtime_error("An existing MIDI input route cannot be edited as audio");
            result["source"] = query.getColumn(0).getInt64();
            result["tap"] = tap;
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

constexpr std::array<Field, 3> fields{{
    {"id", FieldType::Int, true, "Audio destination track"},
    {"source", FieldType::Int, false, "Source track, absent when clearing"},
    {"tap", FieldType::Text, false, "Audio tap, absent when clearing", tapKeys},
}};
const std::array<OpDescriptor, 1> descriptors{{
    {opName, "Choose a track's Audio From source and tap", Scope::Edit, EngineImpact::GraphRebuild,
     fields, false, false, apply, inverse, ""},
}};
} // namespace

bool hasTrackInputStorage(const Store& store) {
    return store.db().tableExists("track_inputs");
}

std::vector<engine::TrackInputRoute> readTrackAudioInputs(const Store& store) {
    std::vector<engine::TrackInputRoute> result;
    if (!hasTrackInputStorage(store)) return result;
    SQLite::Statement query(store.db(), "SELECT track_id,source_track_id,tap FROM track_inputs ORDER BY track_id");
    while (query.executeStep())
        if (const auto* tap = findTap(query.getColumn(2).getString()))
            result.push_back({query.getColumn(0).getInt64(), query.getColumn(1).getInt64(), tap->tap});
    return result;
}

const char* trackAudioTapLabel(engine::Tap tap) noexcept {
    const auto* entry = findTap(tap);
    return entry ? entry->label : "";
}

OpRequest setTrackAudioInput(std::int64_t destination, std::optional<engine::TrackInputRoute> route) {
    OpRequest request;
    request.opType = opName;
    request.label = "Set Audio From";
    request.targetKind = "track";
    request.targetId = destination;
    request.payload = {{"id", destination}};
    if (route) {
        const auto* tap = findTap(route->tap);
        if (route->destinationTrack != destination || !tap)
            throw std::invalid_argument("The audio route needs a matching destination and a supported audio tap");
        request.payload["source"] = route->sourceTrack;
        request.payload["tap"] = tap->key;
    }
    return request;
}

std::span<const OpDescriptor> trackAudioInputOps() { return descriptors; }

} // namespace adi
