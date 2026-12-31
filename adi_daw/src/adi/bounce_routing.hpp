// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/plan.hpp"
#include <algorithm>
#include <cstdint>
#include <set>
#include <unordered_map>
#include <vector>

namespace adi {
// Walk only main outputs. A send or sidechain must not cause its source
// clips to be muted when the selected Group is bounced.
using MainFeeds = std::unordered_map<std::int64_t, std::vector<std::int64_t>>;
inline std::set<std::int64_t> bounceGroupSources(const MainFeeds &incoming, std::int64_t group) {
    std::vector<std::int64_t> todo{group};
    std::set<std::int64_t> members{group};
    while (!todo.empty()) {
        const auto target = todo.back();
        todo.pop_back();
        if (const auto found = incoming.find(target); found != incoming.end())
            for (const auto source : found->second)
                if (members.insert(source).second)
                    todo.push_back(source);
    }
    return members;
}
// Audio From is an input endpoint, separate from send and sidechain edges.
inline bool hasPreFxListener(const engine::GraphPlan &plan, std::int64_t track, bool removeDevices) {
    return std::ranges::any_of(plan.edges, [&](const auto &edge) {
        return edge.tap == engine::Tap::PreFx && edge.from < plan.nodes.size() &&
               plan.nodes[edge.from].trackId == track &&
               !(removeDevices && edge.keyDevice != 0 && edge.to < plan.nodes.size() &&
                 plan.nodes[edge.to].trackId == track);
    }) || std::ranges::any_of(plan.trackInputs, [&](const auto &input) {
        return input.second.sourceTrack == track && input.second.tap == engine::Tap::PreFx;
    });
}
} // namespace adi
