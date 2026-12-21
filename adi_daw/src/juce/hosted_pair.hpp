// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "juce/device_model.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace adi::device {
// Validate both ends before touching either the controller or its processor.
inline std::optional<std::array<std::size_t, 2>> hostedPairIndices(
    const std::vector<ParamDescriptor>& params, const DeviceInstance::ParameterPair& values) noexcept {
    if (values[0].first == values[1].first) return std::nullopt;
    std::array<std::size_t, 2> slots{};
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto& [id, value] = values[i];
        if (!std::isfinite(value) || value < 0.0 || value > 1.0) return std::nullopt;
        const auto at = std::find_if(params.begin(), params.end(), [&](const auto& p) { return p.id == id; });
        if (at == params.end() || !at->automatable || at->missing) return std::nullopt;
        slots[i] = static_cast<std::size_t>(at - params.begin());
    }
    return slots;
}
} // namespace adi::device
