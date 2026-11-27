// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/session.hpp"
#include "adi/ops.hpp"

namespace adi {

[[nodiscard]] bool hasTrackInputStorage(const Store&);
[[nodiscard]] std::vector<engine::TrackInputRoute> readTrackAudioInputs(const Store&);
[[nodiscard]] const char* trackAudioTapLabel(engine::Tap) noexcept;
[[nodiscard]] OpRequest setTrackAudioInput(std::int64_t destination, std::optional<engine::TrackInputRoute>);
[[nodiscard]] std::span<const OpDescriptor> trackAudioInputOps();

} // namespace adi
