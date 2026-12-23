// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace adi::rack {

struct Zone {
    std::uint8_t low = 0, high = 127, lowFade = 0, highFade = 127;
    bool operator==(const Zone &) const = default;
};
enum class FadeLaw : std::uint8_t { Gain, Power, Inclusive };
enum class RackKind : std::uint8_t { Instrument, MidiEffect, AudioEffect, Drum };

// DEV-04. All Notes has no Receive key and always passes the incoming pitch.
struct DrumMapping {
    std::optional<std::int64_t> receive, play, choke;
    bool isReturn = false;
    bool operator==(const DrumMapping &) const = default;
};

struct Zones {
    // A SQL NULL is a present full-range Zone. An empty optional denotes
    // malformed persisted bytes, which cannot admit an applicable event.
    std::optional<Zone> key = Zone{}, velocity = Zone{}, selector = Zone{};
};

[[nodiscard]] constexpr std::optional<Zone> decodeZone(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() != 4)
        return {};
    const Zone zone{std::to_integer<std::uint8_t>(bytes[0]), std::to_integer<std::uint8_t>(bytes[1]),
                    std::to_integer<std::uint8_t>(bytes[2]), std::to_integer<std::uint8_t>(bytes[3])};
    if (zone.low > zone.lowFade || zone.lowFade > zone.highFade ||
        zone.highFade > zone.high || zone.high > 127)
        return {};
    return zone;
}

/// A missing return is outside the zone. Live 12 counts the edge as the
/// first step of a fade. Gain and Power keep their zero-based endpoints.
[[nodiscard]] inline std::optional<double> zoneWeight(std::optional<Zone> zone, int value,
                                                       FadeLaw law) noexcept {
    if (!zone || value < zone->low || value > zone->high)
        return {};
    const int first = law == FadeLaw::Inclusive ? 1 : 0;
    double weight = 1.0;
    if (value < zone->lowFade)
        weight = static_cast<double>(value - zone->low + first) / (zone->lowFade - zone->low + first);
    else if (value > zone->highFade)
        weight = static_cast<double>(zone->high - value + first) / (zone->high - zone->highFade + first);
    return law == FadeLaw::Power ? std::sqrt(weight) : weight;
}

/// A value outside the zone on a side that has a fade. The chain's output
/// ramps out there, while a hard edge lets the chain's tail decay.
[[nodiscard]] constexpr bool beyondFade(const std::optional<Zone> &zone, int value) noexcept {
    return zone && (value < zone->low ? zone->low < zone->lowFade
                                      : value > zone->high && zone->highFade < zone->high);
}

struct ZoneWeights {
    double key = 1, velocity = 1, selector = 1;
    [[nodiscard]] double combined() const noexcept { return key * velocity * selector; }
};

/// The three applicable factors are kept explicit for MIDI velocity and
/// output-gain consumers. Audio Effect Racks use only selector. Drum Rack's
/// separate note mapping decides admission for its pad chains.
[[nodiscard]] inline std::optional<ZoneWeights>
evaluateZones(const Zones &zones, RackKind kind, int key, int velocity,
              int selector, FadeLaw law) noexcept {
    if (kind == RackKind::Drum)
        return ZoneWeights{};
    const auto select = zoneWeight(zones.selector, selector, law);
    if (!select)
        return {};
    if (kind == RackKind::AudioEffect)
        return ZoneWeights{1, 1, *select};
    const auto byKey = zoneWeight(zones.key, key, law);
    const auto byVelocity = zoneWeight(zones.velocity, velocity, law);
    if (!byKey || !byVelocity)
        return {};
    return ZoneWeights{*byKey, *byVelocity, *select};
}

} // namespace adi::rack
