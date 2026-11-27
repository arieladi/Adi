// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/midi_output_route.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace adi::ui {
using MidiOutputPort = std::pair<std::string, std::string>; // settings identifier, endpoint name

using MidiOutputRoute = TrackMidiOutput;

inline const MidiOutputPort *resolveMidiOutput(std::span<const MidiOutputPort> ports,
                                               const MidiOutputRoute &route) noexcept {
    const auto exact = std::find_if(ports.begin(), ports.end(), [&](const auto &port) { return port.first == route.port; });
    return exact == ports.end() ? nullptr : &*exact;
}
} // namespace adi::ui
