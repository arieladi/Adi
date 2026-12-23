// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <nlohmann/json.hpp>
#include <array>
#include <stdexcept>
#include <string>

namespace adi::panel {
// IDs stay independent of control order. An empty slot means unassigned.
using Axes = std::array<std::string, 2>;

inline Axes readAxes(const nlohmann::json& encoded) {
    Axes result{};
    if (encoded.is_null()) return result;
    if (!encoded.is_array() || encoded.size() != 2)
        throw std::runtime_error("A plug-in X-Y field needs two axis choices");
    for (std::size_t i = 0; i < result.size(); ++i) {
        if (encoded[i].is_null()) continue;
        result[i] = encoded[i].get<std::string>();
        if (result[i].empty() || result[i].find('\0') != std::string::npos)
            throw std::runtime_error("Invalid plug-in axis parameter ID");
    }
    if (!result[0].empty() && result[0] == result[1])
        throw std::runtime_error("The plug-in axes must control different parameters");
    return result;
}

inline nlohmann::json encodeAxes(const Axes& axes) {
    if (axes == Axes{}) return nullptr;
    auto encoded = nlohmann::json::array({nullptr, nullptr});
    for (std::size_t i = 0; i < axes.size(); ++i)
        if (!axes[i].empty()) encoded[i] = axes[i];
    return encoded;
}
} // namespace adi::panel
