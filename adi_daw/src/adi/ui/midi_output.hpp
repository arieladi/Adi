// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace adi::ui {
using MidiOutputPort = std::pair<std::string, std::string>; // settings identifier, endpoint name

struct MidiOutputRoute {
    std::string port;
    std::string name;
    int channel = 1;
    bool operator==(const MidiOutputRoute &) const = default;
};

inline const MidiOutputPort *resolveMidiOutput(std::span<const MidiOutputPort> ports,
                                               const MidiOutputRoute &route) noexcept {
    const auto exact = std::find_if(ports.begin(), ports.end(), [&](const auto &port) { return port.first == route.port; });
    if (exact != ports.end())
        return &*exact;
    if (route.name.empty())
        return nullptr;
    const MidiOutputPort *unique = nullptr;
    for (const auto &port : ports) {
        if (port.second != route.name)
            continue;
        if (unique)
            return nullptr;
        unique = &port;
    }
    return unique;
}
} // namespace adi::ui
