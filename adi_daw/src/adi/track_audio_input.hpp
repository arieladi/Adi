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

} // namespace adi
