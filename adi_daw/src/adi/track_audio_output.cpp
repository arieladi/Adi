// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/track_audio_output.hpp"

#include "adi/engine/plan.hpp"
#include "adi/row_capture.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <set>
#include <stdexcept>

namespace adi {
namespace {
using rows::TrackAudioOutputMode;
constexpr std::string_view modeOp = "routing.setTrackAudioOutputMode";
constexpr const char* outputLabel = "Change Audio To";

auto *trackFor(auto &model, std::int64_t id) {
    const auto found = std::find_if(model.tracks.begin(), model.tracks.end(), [id](const auto &track) {
        return track.id == id;
    });
    return found == model.tracks.end() ? nullptr : &*found;
}

bool isAudioOutputTrack(std::string_view kind) {
    return kind == "audio" || kind == "group" || kind == "return" || kind == "instrument" || kind == "midi";
}

std::string_view modeKey(TrackAudioOutputMode mode) {
    const auto index = static_cast<std::size_t>(mode);
    if (index >= rows::kTrackAudioOutputModeKeys.size())
        throw std::runtime_error("Unknown audio output mode.");
    return rows::kTrackAudioOutputModeKeys[index];
}

std::set<std::int64_t> distinctSources(std::span<const std::int64_t> sources) {
    std::set<std::int64_t> selected(sources.begin(), sources.end());
    if (selected.empty() || selected.size() != sources.size())
        throw std::runtime_error("Select distinct tracks to route.");
    return selected;
}

OpRequest outputModeRequest(std::int64_t source, TrackAudioOutputMode mode) {
    OpRequest request;
    request.opType = modeOp;
    request.payload = {{"id", source}, {"mode", modeKey(mode)}};
    request.label = outputLabel;
    request.targetKind = "track";
    request.targetId = source;
    return request;
}

bool applyMode(OpContext& context, const Payload& payload, std::string& error) {
    try {
        if (!hasTrackAudioOutputStorage(context.store))
            throw std::runtime_error("Track output mode storage is unavailable.");
        const auto id = detail::signedInteger(payload.at("id"));
        const auto mode = payload.at("mode").get<std::string>();
        const auto& keys = rows::kTrackAudioOutputModeKeys;
        if (std::find(keys.begin(), keys.end(), mode) == keys.end())
            throw std::runtime_error("Unknown audio output mode.");

        SQLite::Statement track(context.db, "SELECT kind FROM tracks WHERE id=?");
        track.bind(1, id);
        if (id <= 0 || !track.executeStep() || !isAudioOutputTrack(track.getColumn(0).getString()))
            throw std::runtime_error("Choose a track with an audio output.");
        if (mode == keys.front()) {
            SQLite::Statement erase(context.db, "DELETE FROM track_outputs WHERE track_id=?");
            erase.bind(1, id);
            erase.exec();
        } else {
            SQLite::Statement write(context.db, "INSERT INTO track_outputs(track_id,mode) VALUES(?,?) "
                                                 "ON CONFLICT(track_id) DO UPDATE SET mode=excluded.mode");
            write.bind(1, id);
            write.bind(2, mode);
            write.exec();
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool inverseMode(OpContext& context, const Payload& payload, Payload& inverse, std::string& error) {
    try {
        if (!hasTrackAudioOutputStorage(context.store))
            throw std::runtime_error("Track output mode storage is unavailable.");
        const auto id = detail::signedInteger(payload.at("id"));
        SQLite::Statement row(context.db, "SELECT mode FROM track_outputs WHERE track_id=?");
        row.bind(1, id);
        inverse = {{"id", id}, {"mode", row.executeStep() ? row.getColumn(0).getString() : std::string(modeKey(TrackAudioOutputMode::Normal))}};
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

constexpr Field modeFields[]{
    {"id", FieldType::Int, true, "Source track"},
    {"mode", FieldType::Text, true, "Audio output mode", rows::kTrackAudioOutputModeKeys},
};
const OpDescriptor modeOps[]{
    {modeOp, "Choose a track's audio output mode", Scope::Edit, EngineImpact::GraphRebuild,
     modeFields, false, false, applyMode, inverseMode, ""},
};

std::int64_t outputOf(const engine::GraphPlan &plan, std::int64_t source) {
    const auto node = plan.indexOf(source);
    if (!node)
        return 0;
    const auto edge = std::find_if(plan.edges.begin(), plan.edges.end(), [&](const auto &entry) {
        return entry.from == *node && (entry.kind == "main" || entry.kind == "default");
    });
    return edge == plan.edges.end() ? 0 : plan.nodes[edge->to].trackId;
}

bool isAudioDestination(const rows::Track &track) {
    return track.kind == "audio" || track.kind == "group" || track.kind == "return" || track.kind == "master";
}

void validateSources(const rows::Model &model, const std::set<std::int64_t> &sources, std::int64_t destination) {
    const auto *target = trackFor(model, destination);
    if (!target || !isAudioDestination(*target))
        throw std::runtime_error("Choose a track that receives audio.");
    for (const auto id : sources) {
        const auto *track = trackFor(model, id);
        if (!track || id == destination || !isAudioOutputTrack(track->kind))
            throw std::runtime_error("These tracks cannot be connected as audio outputs.");
        if (track->kind == "return" && track->parentId) {
            const auto *group = trackFor(model, *track->parentId);
            if (group && group->kind == "group" && group->id != destination)
                throw std::runtime_error("A grouped return's output goes to its group.");
        }
    }
}
void validateNewPlanProblems(const engine::GraphPlan& before, const engine::GraphPlan& after) {
    if (after.cycle)
        throw std::runtime_error("This output would create a routing loop.");
    for (const auto& problem : after.problems)
        if (std::find(before.problems.begin(), before.problems.end(), problem) == before.problems.end())
            throw std::runtime_error(problem);
}
} // namespace

bool hasTrackAudioOutputStorage(const Store& store) { return store.db().tableExists("track_outputs"); }

const char* trackAudioOutputModeLabel(TrackAudioOutputMode mode) noexcept {
    switch (mode) {
    case TrackAudioOutputMode::Normal: return "";
    case TrackAudioOutputMode::SendsOnly: return "Sends Only";
    case TrackAudioOutputMode::NoOutput: return "No Output";
    }
    return "";
}

std::span<const OpDescriptor> trackAudioOutputOps() { return modeOps; }

TrackAudioOutputEdit prepareTrackAudioOutputMode(const Store &store, std::span<const std::int64_t> sources,
                                               TrackAudioOutputMode mode) {
    TrackAudioOutputEdit edit;
    try {
        const auto selected = distinctSources(sources);
        if (mode != TrackAudioOutputMode::Normal && !hasTrackAudioOutputStorage(store))
            throw std::runtime_error("Track output mode storage is unavailable.");
        edit.candidate = rows::readModel(store);
        const auto before = engine::planGraph(edit.candidate);
        for (const auto id : selected) {
            auto* track = trackFor(edit.candidate, id);
            if (id <= 0 || !track || !isAudioOutputTrack(track->kind))
                throw std::runtime_error("Choose a track with an audio output.");
            if (track->audioOutputMode == mode)
                continue;
            track->audioOutputMode = mode;
            edit.requests.push_back(outputModeRequest(id, mode));
        }
        if (!edit.requests.empty())
            validateNewPlanProblems(before, engine::planGraph(edit.candidate));
        edit.ok = true;
    } catch (const std::exception& error) {
        edit.requests.clear();
        edit.error = error.what();
    }
    return edit;
}

TrackAudioOutputEdit prepareTrackAudioOutput(const Store &store, std::span<const std::int64_t> sources,
                                           std::int64_t destination) {
    TrackAudioOutputEdit edit;
    try {
        const auto selected = distinctSources(sources);
        edit.candidate = rows::readModel(store);
        validateSources(edit.candidate, selected, destination);
        const auto before = engine::planGraph(edit.candidate);
        for (const auto source : selected) {
            auto& track = *trackFor(edit.candidate, source);
            if (track.audioOutputMode == TrackAudioOutputMode::Normal)
                continue;
            track.audioOutputMode = TrackAudioOutputMode::Normal;
            edit.requests.push_back(outputModeRequest(source, TrackAudioOutputMode::Normal));
        }
        std::optional<engine::GraphPlan> resumed;
        if (!edit.requests.empty())
            resumed = engine::planGraph(edit.candidate);
        const auto& current = resumed ? *resumed : before;
        std::vector<std::int64_t> changed;
        std::set<std::int64_t> remove;
        for (const auto source : selected) {
            const rows::Routing *active = nullptr;
            for (const auto &route : edit.candidate.routing) {
                if (!route.enabled || route.srcKind != "track" || route.srcId != source || route.kind != "main")
                    continue;
                if (active || route.dstKind != "track")
                    throw std::runtime_error("This track has an output the chooser cannot replace.");
                active = &route;
            }
            if (outputOf(current, source) == destination)
                continue;
            changed.push_back(source);
            if (active)
                remove.insert(active->id);
        }
        if (changed.empty() && edit.requests.empty()) {
            edit.ok = true;
            return edit;
        }
        for (const auto id : remove) {
            OpRequest request;
            request.opType = "routing.disconnect";
            request.payload = {{"id", id}};
            request.label = outputLabel;
            edit.requests.push_back(std::move(request));
        }
        std::erase_if(edit.candidate.routing, [&](const auto &route) { return remove.contains(route.id); });
        if (!changed.empty()) {
            const auto defaults = engine::planGraph(edit.candidate);
            RowIds ids(const_cast<SQLite::Database &>(store.db()));
            for (const auto source : changed) {
                if (outputOf(defaults, source) == destination)
                    continue;
                const auto id = ids.next("routing");
                rows::Routing route;
                route.id = id;
                route.srcKind = "track";
                route.srcId = source;
                route.dstKind = "track";
                route.dstId = destination;
                route.kind = "main";
                edit.candidate.routing.push_back(std::move(route));

                OpRequest request;
                request.opType = "routing.connect";
                request.payload = {{"id", id}, {"srcKind", "track"}, {"src", source},
                                   {"dstKind", "track"}, {"dst", destination}, {"kind", "main"}};
                request.label = outputLabel;
                edit.requests.push_back(std::move(request));
            }
        }
        const auto after = engine::planGraph(edit.candidate);
        if (resumed)
            validateNewPlanProblems(before, after);
        if (after.cycle || std::any_of(selected.begin(), selected.end(), [&](const auto id) {
                return outputOf(after, id) != destination;
            }))
            throw std::runtime_error("This output would create a routing loop.");
        for (const auto &edge : before.edges) {
            if (edge.routingId == 0 || (edge.kind != "send" && edge.keyDevice == 0))
                continue;
            if (std::none_of(after.edges.begin(), after.edges.end(), [&](const auto &candidate) {
                    return candidate.routingId == edge.routingId && candidate.kind == edge.kind;
                }))
                throw std::runtime_error("This output would interrupt an existing send or sidechain.");
        }
        edit.ok = true;
    } catch (const std::exception &error) {
        edit.requests.clear();
        edit.error = error.what();
    }
    return edit;
}

} // namespace adi
