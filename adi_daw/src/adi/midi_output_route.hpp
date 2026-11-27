// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/ops.hpp"
#include "adi/engine/mpe_output.hpp"

#include <map>
#include <optional>
#include <string>

namespace adi {

struct TrackMidiOutput {
    std::string port;
    std::string name;
    int channel = 1;
    std::optional<engine::MpeOutputZone> mpeZone{};
    friend bool operator==(const TrackMidiOutput&, const TrackMidiOutput&) = default;
};

[[nodiscard]] bool hasTrackMidiOutputStorage(const Store&);
[[nodiscard]] std::map<std::int64_t, TrackMidiOutput> readTrackMidiOutputs(const Store&);
[[nodiscard]] OpRequest setTrackMidiOutput(std::int64_t track, std::optional<TrackMidiOutput>);
[[nodiscard]] std::span<const OpDescriptor> trackMidiOutputOps();

} // namespace adi
