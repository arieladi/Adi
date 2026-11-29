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
};
} // namespace adi::engine
