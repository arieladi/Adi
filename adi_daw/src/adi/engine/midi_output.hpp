// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/mpe_output.hpp"

#include <array>
#include <optional>
#include <cstddef>
#include <cstdint>

namespace adi::engine {

struct MidiOutputDestination {
    std::int64_t trackId = 0;
    std::uint64_t routeToken = 0;
    std::optional<MpeOutputZone> mpeZone{};
    friend bool operator==(const MidiOutputDestination &, const MidiOutputDestination &) = default;
};

struct MidiOutputEvent {
    std::uint64_t routeToken = 0;
    std::int64_t sample = -1; // absolute physical stream sample, if available
    std::int32_t offset = 0;  // within the graph slice
    std::array<std::uint8_t, 3> bytes{};
    std::uint8_t size = 0;
    bool mpeConfiguration = false;
};

struct MidiOutputDrain {
    std::size_t count = 0;
    bool release = false; // release held outputs before sending returned events
};

} // namespace adi::engine
