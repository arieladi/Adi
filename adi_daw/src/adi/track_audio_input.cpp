// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/track_audio_input.hpp"

#include "adi/engine/plan.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace adi {
namespace {
struct AudioTap {
    engine::Tap tap;
    std::string_view key;
    const char* label;
};
constexpr std::array<AudioTap, 4> audioTaps{{
    {engine::Tap::PreFx, "pre_fx", "Pre FX"},
    {engine::Tap::PostFx, "post_fx", "Post FX"},
    {engine::Tap::PostMixer, "post_mixer", "Post Mixer"},
    {engine::Tap::PluginOutput, "plugin_output", "Plug-in Output"},
}};
constexpr std::array<std::string_view, 4> tapKeys{audioTaps[0].key, audioTaps[1].key, audioTaps[2].key, audioTaps[3].key};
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
    if (!hasTrackAudioInputStorage(context.store))
        throw std::runtime_error("Track input routing storage is unavailable");
    if (destination <= 0 || trackKind(context.db, destination) != "audio")
        throw std::runtime_error("An audio input route needs an audio destination track");
}

bool apply(OpContext& context, const Payload& payload, std::string& error) {
    try {
        const auto destination = detail::signedInteger(payload.at("id"));
        checkDestination(context, destination);
        const bool plugin = payload.value("tap", "") == "plugin_output";
        if (plugin != payload.contains("device") || plugin != payload.contains("output"))
            throw std::runtime_error("A plug-in output needs both the source device and output");
        if (!payload.contains("source") && !payload.contains("tap")) {
            SQLite::Statement erase(context.db, "DELETE FROM track_inputs WHERE track_id=?");
            erase.bind(1, destination);
            erase.exec();
            return true;
        }

        if (!payload.contains("source") || !payload.contains("tap"))
            throw std::runtime_error("An audio input route needs both a source and a tap");
        // The window asks the session first. An agent's call reaches only the
        // op, so the op refuses a loop by the same plan the MIDI To op uses.
        const AudioLoopGuard loops(context.store, !context.replay);
        const auto source = detail::signedInteger(payload.at("source"));
        const auto tap = payload.at("tap").get<std::string>();
        if (!findTap(tap))
            throw std::runtime_error("An audio input tap must be Pre FX, Post FX, Post Mixer or a plug-in output");
        if (source <= 0 || source == destination || !supportsTrackAudioInputSource(trackKind(context.db, source)))
            throw std::runtime_error("An audio input route needs a different source track with audio output");

        SQLite::Statement write(context.db, plugin
            ? "INSERT OR REPLACE INTO track_inputs(track_id,source_track_id,tap,source_device_id,output_index) VALUES(?,?,?,?,?)"
            : "INSERT OR REPLACE INTO track_inputs(track_id,source_track_id,tap) VALUES(?,?,?)");
        if (plugin) {
            const auto device = detail::signedInteger(payload.at("device"));
            const auto output = detail::signedInteger(payload.at("output"));
            SQLite::Statement owner(context.db,
                "SELECT p.format FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                "JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE d.id=? AND c.track_id=?");
            owner.bind(1, device);
            owner.bind(2, source);
            if (device <= 0 || !owner.executeStep())
                throw std::runtime_error("Choose a device on the source track");
            const auto format = owner.getColumn(0).getString();
            if (output < 0 || (format == "clap" ? output >= 4294967295LL :
                               format != "vst3" || output == 0 || output >= 64))
                throw std::runtime_error("Invalid plug-in output");
            write.bind(4, device);
            write.bind(5, output);
        }
        write.bind(1, destination);
        write.bind(2, source);
        write.bind(3, tap);
        write.exec();
        loops.refuseAdded("This Audio From source would create a feedback loop.");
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
        SQLite::Statement query(context.db, "SELECT * FROM track_inputs WHERE track_id=?");
        query.bind(1, destination);
        if (query.executeStep()) {
            result["source"] = query.getColumn("source_track_id").getInt64();
            result["tap"] = query.getColumn("tap").getString();
            if (result["tap"] == "plugin_output") {
                result["device"] = query.getColumn("source_device_id").getInt64();
                result["output"] = query.getColumn("output_index").getInt64();
            }
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

constexpr std::array<Field, 5> fields{{
    {"id", FieldType::Int, true, "Audio destination track"},
    {"source", FieldType::Int, false, "Source track, absent when clearing"},
    {"tap", FieldType::Text, false, "Audio tap, absent when clearing", tapKeys},
    {"device", FieldType::Int, false, "Source device instance"},
    {"output", FieldType::Int, false, "VST3 output bus index or CLAP output port ID"},
}};
const std::array<OpDescriptor, 1> descriptors{{
    {opName, "Choose a track's Audio From source and tap", Scope::Edit, EngineImpact::GraphRebuild,
     fields, false, false, apply, inverse, ""},
}};
} // namespace

bool hasTrackAudioInputStorage(const Store& store) {
    return store.db().tableExists("track_inputs");
}

bool storesTrackAudioInputs(const Store& store) {
    if (!hasTrackAudioInputStorage(store)) return false;
    SQLite::Statement any(store.db(), "SELECT 1 FROM track_inputs LIMIT 1");
    return any.executeStep();
}

AudioLoopGuard::AudioLoopGuard(const Store& store, bool active) : store_(store), active_(active) {
    if (active_) before_ = engine::planGraph(rows::readModel(store_)).loopTracks;
}

void AudioLoopGuard::refuseAdded(const char* error) const {
    if (active_ && engine::addsLoopTrack(before_, engine::planGraph(rows::readModel(store_))))
        throw std::runtime_error(error);
}

namespace {
std::vector<std::int64_t> added(std::span<const std::int64_t> before, const engine::GraphPlan& after) {
    std::vector<std::int64_t> tracks;
    for (const auto track : after.loopTracks)
        if (std::ranges::find(before, track) == before.end()) tracks.push_back(track);
    return tracks;
}
} // namespace

std::vector<std::int64_t> AudioLoopGuard::addedLoopTracks() const {
    if (!active_) return {};
    return added(before_, engine::planGraph(rows::readModel(store_)));
}

std::vector<std::int64_t> firstAudioLoopTracks(const Store& store) {
    auto model = rows::readModel(store);
    const auto after = engine::planGraph(model);
    if (after.loopTracks.empty()) return {};
    for (auto& track : model.tracks) track.audioInput.reset();
    return added(engine::planGraph(model).loopTracks, after);
}

void refuseFirstAudioLoop(const Store& store, const char* error) {
    if (!firstAudioLoopTracks(store).empty()) throw std::runtime_error(error);
}

bool movesAudioEdges(std::string_view op) {
    return op.starts_with("routing.") || op == "track.create" || op == "track.delete" || op == "track.setParent" ||
           op == "device.insert" || op == "device.remove" || op == "device.move" || op == "chain.create" ||
           op == "chain.delete" || op == "chain.setDrum" || op == "chain.setDrumSend";
}

namespace {
/// A track's output back to Normal restores its edge into its group or the
/// Main. Unlike a removed route, that can close a loop with no Audio From in
/// it (the track's own main route, bypassed until now), so the batch is asked
/// even in a song with no Audio From.
bool restoresTrackOutput(const OpRequest& request) {
    if (request.opType != "routing.setTrackAudioOutputMode") return false;
    const auto mode = request.payload.find("mode");
    return mode != request.payload.end() && mode->is_string() && mode->get<std::string>() == "normal";
}
} // namespace

CommitLoopCheck::CommitLoopCheck(const Store& store, std::span<const OpRequest> requests,
                                 std::span<const OpDescriptor* const> descs)
    : store_(store) {
    asks_ = hasTrackAudioInputStorage(store_) &&
            std::ranges::any_of(descs, [](const OpDescriptor* d) { return !d->ephemeral && movesAudioEdges(d->name); });
    // A song with no Audio From yet is asked at the end, only if the batch
    // stored one, or switched a track's output back to Normal.
    if (asks_ && (storesTrackAudioInputs(store_) || std::ranges::any_of(requests, restoresTrackOutput)))
        loops_.emplace(store_, true);
}

void CommitLoopCheck::applied(std::string_view opType, OpContext& context) {
    if (context.loopRefusal)
        refusals_.push_back({std::string(opType) + ": " + context.loopRefusal, context.loopRefusalTrack});
    context.loopRefusal = nullptr;
    context.loopRefusalTrack = 0;
}

void CommitLoopCheck::refuseAdded() const {
    if (!asks_) return;
    const auto tracks = loops_ ? loops_->addedLoopTracks()
                        : storesTrackAudioInputs(store_) ? firstAudioLoopTracks(store_)
                                                         : std::vector<std::int64_t>{};
    if (tracks.empty()) return;
    // An op's sentence names what it did. Another op may have closed the loop,
    // so the sentence is kept only when the track it touched is on the loop.
    for (const auto& refusal : refusals_)
        if (std::ranges::find(tracks, refusal.track) != tracks.end()) throw std::runtime_error(refusal.sentence);
    throw std::runtime_error("This edit would create a feedback loop.");
}

bool audioInputAddsLoop(rows::Model& model, std::span<const std::int64_t> loopsBefore, std::int64_t receiver,
                        std::int64_t source) {
    const auto track = std::ranges::find(model.tracks, receiver, &rows::Track::id);
    if (track == model.tracks.end()) return false;
    const auto kept = track->audioInput;
    track->audioInput = rows::TrackAudioInput{source, engine::Tap::PostFx};
    const bool adds = engine::addsLoopTrack(loopsBefore, engine::planGraph(model));
    track->audioInput = kept;
    return adds;
}

bool supportsTrackAudioInputSource(std::string_view kind) noexcept {
    return kind == "audio" || kind == "midi" || kind == "instrument" || kind == "group" || kind == "return";
}

std::optional<engine::Tap> trackAudioTapFromKey(std::string_view key) noexcept {
    if (const auto* entry = findTap(key))
        return entry->tap;
    return std::nullopt;
}

const char* trackAudioTapLabel(engine::Tap tap) noexcept {
    const auto* entry = findTap(tap);
    return entry ? entry->label : "";
}

OpRequest setTrackAudioInput(std::int64_t destination, std::optional<rows::TrackAudioInput> route) {
    OpRequest request;
    request.opType = opName;
    request.label = "Change \"Routing\"";
    request.targetKind = "track";
    request.targetId = destination;
    request.payload = {{"id", destination}};
    if (route) {
        const auto* tap = findTap(route->tap);
        if (!tap)
            throw std::invalid_argument("An audio input route needs a supported audio tap");
        request.payload["source"] = route->sourceTrack;
        request.payload["tap"] = tap->key;
        if (route->tap == engine::Tap::PluginOutput) {
            request.payload["device"] = route->sourceDevice;
            request.payload["output"] = route->outputIndex;
        }
    }
    return request;
}

std::span<const OpDescriptor> trackAudioInputOps() { return descriptors; }

} // namespace adi
