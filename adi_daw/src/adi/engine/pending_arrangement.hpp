// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/media/pending_waveform.hpp"

namespace adi::engine {
// Private Arrangement placement while the import worker computes a source digest.
// The owning job retains this object to identify the preview when retiring it.
struct PendingArrangementClip {
    std::int64_t trackId = 0;
    std::int64_t clipId = 0;
    std::int64_t mediaId = 0;
    std::int64_t startNs = 0;
    media::PendingWaveform waveform;
    // A configured capture's shared admission also belongs to its playback
    // readers, including a generation the owner will reclaim after handoff.
    std::shared_ptr<const media::ProjectJobAdmission> admission{};
};
} // namespace adi::engine
