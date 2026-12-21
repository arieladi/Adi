// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/blob.hpp"
#include "adi/ops.hpp"
#include "adi/textproj.hpp"
#include <map>

namespace adi::rows { struct Model; }
namespace adi::groove {
using Tick = std::int64_t;
struct Pattern {
    std::string name;
    Tick length = textproj::kPPQ, base = textproj::kPPQ / 4;
    double quantize = 0, timing = 100, random = 0, velocity = 0;
    std::vector<NoteRecord> notes;
    // A projection onto playback or Commit. Never mutate the source stream.
    void apply(Tick clip, std::uint64_t voice, Tick& start, Tick& level, double amount) const;
};
struct Pool {
    bool available = false;
    double amount = 100;
    std::map<Tick, Pattern> patterns;
    std::map<Tick, Tick> assignments;
    const Pattern* forClip(Tick clip) const;
    void projectMidi(rows::Model&, bool includeArrangement = true) const;
    Tick nextId() const;
};
// Negative chooser keys denote generated patterns. Stored IDs are positive.
const std::map<Tick, Pattern>& swings();
Pool read(const SQLite::Database&);
Payload edit(Tick id, const Pattern&);
const OpDescriptor& setPattern();
const OpDescriptor& assign();
const OpDescriptor& setAmount();
}
