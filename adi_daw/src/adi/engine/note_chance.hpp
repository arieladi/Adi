// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/note_variation.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace adi::engine {
// Index the draw by pass, not by callback. A chase, a retry or a different
// block size must not give a group's later members a second roll.
struct NoteChance {
    NoteVariation variation{};
    std::int64_t probability = 10000, iteration = 0;
    std::size_t rank = 0, members = 1;
    bool operator==(const NoteChance&) const = default;

    static std::uint64_t mix(std::uint64_t x) noexcept {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }
    bool attack(std::uint64_t pass, std::uint64_t id, double& velocity) const noexcept {
        if (probability == 10000 && !variation.playOne && variation.deviation == 0) return true;
        const auto base = mix(pass ^ mix(static_cast<std::uint64_t>(iteration)));
        const auto key = variation.group ? mix(static_cast<std::uint64_t>(variation.group)) : id;
        const auto roll = mix(base ^ key);
        if (static_cast<std::int64_t>(roll % 10000) >= probability) return false;
        if (variation.playOne && mix(roll) % members != rank) return false;
        const int d = std::clamp(variation.deviation, -126, 126);
        if (d != 0) {
            const auto width = static_cast<std::uint64_t>(d < 0 ? -d : d) + 1;
            const auto delta = static_cast<double>(mix(base + mix(id)) % width);
            velocity = std::clamp(velocity + (d < 0 ? -delta : delta) / 127.0, 1.0 / 127.0, 1.0);
        }
        return true;
    }
};
}
