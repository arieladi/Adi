// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ops.hpp"
#include "adi/store_rows.hpp"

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
/// whether the song already holds such a loop; `refuseAdded` after the write
/// throws only when the write closed a new one. So a loop already stored never
/// blocks an unrelated edit, and the edit that clears it stays possible. An
/// inactive guard (replay, or an op that cannot reach a loop) reads nothing.
class AudioLoopGuard {
public:
    AudioLoopGuard(const Store&, bool active);
    void refuseAdded(const char* error) const;

private:
    const Store& store_;
    bool active_;
    bool before_;
};

} // namespace adi
