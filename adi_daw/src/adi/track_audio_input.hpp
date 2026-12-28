// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ops.hpp"
#include "adi/store_rows.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace adi {

[[nodiscard]] bool hasTrackAudioInputStorage(const Store&);
[[nodiscard]] bool supportsTrackAudioInputSource(std::string_view kind) noexcept;
[[nodiscard]] std::optional<engine::Tap> trackAudioTapFromKey(std::string_view key) noexcept;
[[nodiscard]] const char* trackAudioTapLabel(engine::Tap) noexcept;
[[nodiscard]] OpRequest setTrackAudioInput(std::int64_t destination, std::optional<rows::TrackAudioInput>);
[[nodiscard]] std::span<const OpDescriptor> trackAudioInputOps();

/// True when the song holds at least one Audio From route.
[[nodiscard]] bool storesTrackAudioInputs(const Store&);

/// Guards an op against closing a feedback loop through an Audio From route
/// (`engine::GraphPlan::cycleWithInputs`). Made before the op writes, it reads
/// which tracks are already on such a loop; `refuseAdded` after the write
/// throws when the write put another track on one (`engine::addsLoopTrack`).
/// So a loop already stored never blocks an unrelated edit, the edit that
/// clears it stays possible, and a second loop elsewhere is still refused. An
/// inactive guard (replay, or an op that cannot reach a loop) reads nothing.
class AudioLoopGuard {
public:
    AudioLoopGuard(const Store&, bool active);
    void refuseAdded(const char* error) const;

private:
    const Store& store_;
    bool active_;
    std::vector<std::int64_t> before_;
};

/// For a commit that stored the song's first Audio From route, so that no
/// `AudioLoopGuard` was made before it: throws `error` when a track is now on
/// a loop through an Audio From. Such a loop cannot have been there before.
/// A loop of the plan's own (`cycle`) is left as the ops left it.
void refuseFirstAudioLoop(const Store&, const char* error);

/// True when giving `receiver` an Audio From `source` would put a track on a
/// feedback loop that `loopsBefore` (the song's `GraphPlan::loopTracks`) does
/// not hold: the test `routing.setTrackAudioInput` makes. Every tap counts the
/// same there, so a menu asks once for each source. `model` is changed for the
/// test and given back as it was.
[[nodiscard]] bool audioInputAddsLoop(rows::Model& model, std::span<const std::int64_t> loopsBefore,
                                      std::int64_t receiver, std::int64_t source);

} // namespace adi
