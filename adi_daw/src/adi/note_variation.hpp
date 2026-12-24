// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>

namespace SQLite { class Database; }
namespace adi {
struct NoteVariation {
    std::int64_t group = 0; // Local to the clip. Zero means ungrouped.
    int deviation = 0;
    bool playOne = false;
    bool operator==(const NoteVariation&) const = default;
};
using NoteVariations = std::map<std::uint64_t, NoteVariation>;
[[nodiscard]] NoteVariations readNoteVariations(const SQLite::Database&, std::int64_t clip);
}
