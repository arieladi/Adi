// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/warp.hpp"

namespace adi::media {
class AnalysisCache;
}

namespace adi::audio {

// Owning worker queue associated with one decode cache. The cache outlives
// the queue and all result leases returned by it.
class WarpRenderCache {
public:
    explicit WarpRenderCache(DecodeCache&);
    WarpRenderCache(DecodeCache&, media::AnalysisCache&);
    ~WarpRenderCache();

    [[nodiscard]] std::shared_ptr<const WarpTask> request(WarpRenderPlan,
        std::optional<WarpInputChannel> = {});
    // Uses the analysis cache supplied to this queue, when available.
    [[nodiscard]] std::shared_ptr<const WarpTask> request(WarpRenderPlan, WarpTimingSettings);

private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
};

} // namespace adi::audio
