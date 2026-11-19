// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/mixer.hpp"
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

// The owner supplies the current selection, transport and tap witnesses. Both
// observations and the proposed operation must refer to that same basis.
[[nodiscard]] inline TrackEdit
planFocusAlignDelay(const engine::Snapshot &project, const FocusAlignCurrent &current,
                    const FocusAlignMeasurement &first, const FocusAlignMeasurement &second) {
    const auto &basis = current.basis;
    if (!basis.selectionEpoch || !current.transportRevision || current.freshFrom < 0 ||
        current.freshFrom > current.heardEnd || project.sampleRate <= 0 || basis.projectRate != project.sampleRate)
        return {};

    const auto endOf = [&](const FocusAlignMeasurement &measurement) -> std::optional<std::int64_t> {
        const auto &request = measurement.request;
        const auto end = focus_lag_detail::requestedEnd(request);
        if (!end || !measurement.preview || measurement.basis != basis || request.sources != current.sources ||
            request.transportRevision != current.transportRevision || request.firstStamp < current.freshFrom ||
            request.heardEnd > current.heardEnd || !focus_lag_detail::validRate(request, basis.deviceRate)) return {};
        const auto &preview = *measurement.preview;
        const auto strength = std::abs(preview.correlation);
        if (!std::isfinite(strength) || strength < focus_lag_detail::minimumCorrelation || strength > 1. ||
            preview.lagSamples <= -request.maxLagSamples || preview.lagSamples >= request.maxLagSamples) return {};
        return end;
    };
    const auto firstEnd = endOf(first), secondEnd = endOf(second);
    if (!firstEnd || !secondEnd || (*firstEnd > second.request.firstStamp && *secondEnd > first.request.firstStamp) ||
        first.preview->lagSamples != second.preview->lagSamples ||
        std::signbit(first.preview->correlation) != std::signbit(second.preview->correlation)) return {};

    for (const auto &source : current.sources)
        if (!focus_lag_detail::validSource(source, source.generation)) return {};
    const auto *main = project.findTrack(current.sources[0].source.track);
    const auto *recipient = project.findTrack(current.sources[1].source.track);
    if (!main || !recipient || main->delaySamples != basis.authoredDelays[0] ||
        recipient->delaySamples != basis.authoredDelays[1] || recipient->kind == "master" ||
        recipient->kind == "main" || recipient->kind == "reference" ||
        (recipient->role && *recipient->role == "reference")) return {};

    const auto limit = static_cast<std::int64_t>(engine::StripNode::kMaxDelaySeconds * project.sampleRate);
    if (recipient->delaySamples < -limit || recipient->delaySamples > limit) return {};
    const double observedMs = 1000. * first.preview->lagSamples / basis.deviceRate;
    const auto correction = trackDelaySamples(observedMs, project.sampleRate);
    const auto requestedDelay = recipient->delaySamples - correction;
    if (!correction || requestedDelay < -limit || requestedDelay > limit) return {};
    return setTrackDelay(project.tracks, project.sampleRate, recipient->id,
                         trackDelayMs(requestedDelay, project.sampleRate));
}
} // namespace adi::ui
