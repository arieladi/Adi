// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "focus_scope.hpp"

namespace adi::ui {
struct FocusLagRequest {
    static constexpr std::size_t kFrames = 4096;
    // Identities witnessed when the owner selected the exact heard interval.
    std::array<FocusScopeBarSource, 2> sources;
    std::uint64_t transportRevision = 0;
    std::int64_t firstStamp = 0, heardEnd = 0;
    std::int32_t maxLagSamples = 0;
};

struct FocusLagPreview {
    std::int32_t lagSamples = 0; // positive when B is late
    double correlation = 0.;   // signed, independently of lag
};

[[nodiscard]] inline std::optional<FocusLagPreview>
focusFindLag(const FocusLagRequest &, const SharedAnalysis::Result &, const SharedAnalysis::Result &) noexcept {
    return {};
}
} // namespace adi::ui
