// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/blob.hpp"
#include "adi/ops.hpp"
#include "adi/textproj.hpp"
#include <array>
#include <map>

namespace adi::rows { struct Model; }
namespace adi::groove {
using Tick = std::int64_t;
// Grid indices in the order offered by the Groove Pool.
struct Division { const char* label; Tick ticks; };
inline constexpr std::array<Division,6> divisions{{
    {"1/4",textproj::kPPQ},{"1/8",textproj::kPPQ/2},{"1/8T",textproj::kPPQ/3},
    {"1/16",textproj::kPPQ/4},{"1/16T",textproj::kPPQ/6},{"1/32",textproj::kPPQ/8}
}};
std::uint64_t newDraw() noexcept;
// Prepared on the owner. Rendering a new amount needs only arithmetic and
// never creates a random engine or touches the Groove Pool.
struct PreparedHit {
    double correction = 0, timing = 0, target = 0, velocity = 0;
    double radius = 0, onNoise = 0, offNoise = 0;
    void apply(Tick& start, Tick& level, double amount, Tick* duration = nullptr) const noexcept;
};
struct Pattern {
    std::string name;
    Tick length = textproj::kPPQ, base = textproj::kPPQ / 4;
    double quantize = 0, timing = 100, random = 0, velocity = 0;
    std::vector<NoteRecord> notes;
    [[nodiscard]] PreparedHit prepareHit(Tick clip, std::uint64_t voice, Tick start,
                                         std::uint64_t draw = 0) const;
    // A projection onto playback or Commit. Never mutate the source stream.
    void apply(Tick clip, std::uint64_t voice, Tick& start, Tick& level, double amount,
               Tick* duration = nullptr, std::uint64_t draw = 0) const;
};
struct Pool {
    bool available = false;
    double amount = 100;
    std::map<Tick, Pattern> patterns;
    std::map<Tick, Tick> assignments;
    const Pattern* forClip(Tick clip) const;
    Tick nextId() const;
};
// Negative chooser keys denote generated patterns. Stored IDs are positive.
const std::map<Tick, Pattern>& swings();
Pool read(const SQLite::Database&);
void validate(const Pattern&);
Payload edit(Tick id, const Pattern&);
const OpDescriptor& setPattern();
const OpDescriptor& assign();
const OpDescriptor& setAmount();
}
