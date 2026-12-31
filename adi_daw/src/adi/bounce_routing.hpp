// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/plan.hpp"
#include <algorithm>
#include <cstdint>

namespace adi {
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
