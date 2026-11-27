// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/track_audio_output.hpp"

#include "adi/engine/plan.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>

namespace adi {
namespace {
const rows::Track *trackFor(const rows::Model &model, std::int64_t id) {
    const auto found = std::find_if(model.tracks.begin(), model.tracks.end(), [id](const auto &track) {
        return track.id == id;
    });
    return found == model.tracks.end() ? nullptr : &*found;
}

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
        if (!track || id == destination || (!(isAudioDestination(*track) && track->kind != "master") &&
            track->kind != "instrument" && track->kind != "midi"))
            throw std::runtime_error("These tracks cannot be connected as audio outputs.");
        if (track->kind == "return" && track->parentId) {
            const auto *group = trackFor(model, *track->parentId);
            if (group && group->kind == "group" && group->id != destination)
                throw std::runtime_error("A grouped return's output goes to its group.");
        }
    }
}
} // namespace

TrackAudioOutputEdit prepareTrackAudioOutput(const Store &store, std::span<const std::int64_t> sources,
                                           std::int64_t destination) {
    TrackAudioOutputEdit edit;
    try {
        const std::set<std::int64_t> selected(sources.begin(), sources.end());
        if (selected.empty() || selected.size() != sources.size())
            throw std::runtime_error("Select distinct tracks to route.");
        edit.candidate = rows::readModel(store);
        validateSources(edit.candidate, selected, destination);
        const auto before = engine::planGraph(edit.candidate);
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
            if (outputOf(before, source) == destination)
                continue;
            changed.push_back(source);
            if (active)
                remove.insert(active->id);
        }
        if (changed.empty()) {
            edit.ok = true;
            return edit;
        }
        constexpr const char *label = "Change Audio To";
        for (const auto id : remove) {
            OpRequest request;
            request.opType = "routing.disconnect";
            request.payload = {{"id", id}};
            request.label = label;
            edit.requests.push_back(std::move(request));
        }
        std::erase_if(edit.candidate.routing, [&](const auto &route) { return remove.contains(route.id); });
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
            request.label = label;
            edit.requests.push_back(std::move(request));
        }
        const auto after = engine::planGraph(edit.candidate);
        if (after.cycle || std::any_of(changed.begin(), changed.end(), [&](const auto id) {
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
