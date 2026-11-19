// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "focus_lag.hpp"
#include "track_edits.hpp"

namespace adi::ui {
struct FocusAlignBasis {
    // The Focus owner changes this token when the main or recipient selection changes.
    std::uint64_t selectionEpoch = 0;
    double deviceRate = 0.;
    int projectRate = 0;
    std::array<std::int64_t, 2> authoredDelays{};
    bool operator==(const FocusAlignBasis &) const = default;
};

struct FocusAlignMeasurement {
    FocusLagRequest request;
    FocusAlignBasis basis;
    std::optional<FocusLagPreview> preview;
};

struct FocusAlignCurrent {
    FocusAlignBasis basis;
    std::array<FocusScopeBarSource, 2> sources{};
    std::uint64_t transportRevision = 0;
    std::int64_t freshFrom = 0, heardEnd = 0;
};

[[nodiscard]] inline TrackEdit
planFocusAlignDelay(const engine::Snapshot &, const FocusAlignCurrent &, const FocusAlignMeasurement &,
                    const FocusAlignMeasurement &) {
    return {};
}
} // namespace adi::ui
