// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ops.hpp"
#include "adi/store_rows.hpp"

namespace adi {

struct TrackAudioOutputEdit {
    bool ok = false;
    std::string error;
    std::vector<OpRequest> requests;
    rows::Model candidate; // the owner can also validate device-level dependencies
};

[[nodiscard]] TrackAudioOutputEdit prepareTrackAudioOutput(const Store &,
    std::span<const std::int64_t> sources, std::int64_t destination);

} // namespace adi
