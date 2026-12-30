// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/groove.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/engine/warp_laps.hpp"
#include "adi/clip_commands.hpp"
namespace adi::engine { struct ClipDetails; struct AutomationLaneProgram; }
namespace adi::clip_edit {
struct GrooveHit { std::int64_t tick; std::uint8_t velocity; };
groove::Pattern extractGroove(const engine::ClipDetails&,std::int64_t length,std::span<const GrooveHit> hits={});
OpRequest grooveNotes(Store&,std::int64_t clip,std::int64_t stream,const groove::Pattern&);
std::vector<WarpMarker> grooveGrid(std::span<const WarpMarker>, std::int64_t base);
using AudioGrooveLaps = std::map<std::int64_t,engine::WarpLaps>;
AudioGrooveLaps projectAudioGrooves(rows::Model&, const groove::Pool&, const engine::AutomationLaneProgram*, double rate);
PreparedEdit prepareCommitGroove(Store&, std::int64_t clip, double referenceRate);
}
