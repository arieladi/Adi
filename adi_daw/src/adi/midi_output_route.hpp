// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/mpe_output.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace adi { class Store; }

namespace adi::rows {
struct MidiTrackOutput {
    std::int64_t destination = 0;
    int channel = 1;
    bool operator==(const MidiTrackOutput&) const = default;
};

struct MidiOutput {
    std::string port; // the direction-qualified identifier in MIDI Settings
    int channel = 1;
    std::optional<engine::MpeOutputZone> mpeZone{};
    bool operator==(const MidiOutput&) const = default;
};

// A hardware-out row stores its port and channel as tagged CBOR in channel_map.
// Minor 1.28 adds an optional paired zone and member count.
bool midiMpeRoutingAvailable(const Store&);
std::optional<MidiOutput> decodeMidiOutput(std::span<const std::byte>, bool allowMpe = true);
} // namespace adi::rows
