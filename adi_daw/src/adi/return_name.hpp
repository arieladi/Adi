// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace adi {
// SC-612, ADR-0247 d2. Count returns within their parent, in index and then id order.
// The mixer also uses these letters during paint, without allocating.
inline std::size_t returnLetterAt(std::size_t place, bool grouped, std::string_view group, std::array<char, 2>& out) {
    if (grouped) {
        out[0] = 'G';
        for (const char c : group)
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                out[0] = static_cast<char>(c >= 'a' ? c - 'a' + 'A' : c);
                break;
            }
    }
    out[grouped ? 1 : 0] = static_cast<char>('A' + place % 26);
    return grouped ? 2 : 1;
}

inline std::string returnTitle(std::size_t place, bool grouped, std::string_view group, std::string_view name) {
    std::array<char, 2> letters{};
    const auto count = returnLetterAt(place, grouped, group, letters);
    // Older songs stored the letter with the title. It can be stale after a move or deletion.
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    if (name.size() >= 2 && upper(name[0]) && name[1] == ' ')
        name.remove_prefix(2);
    else if (name.size() >= 3 && upper(name[0]) && upper(name[1]) && name[2] == ' ' &&
             ((grouped && name[0] == letters[0]) || name.substr(3) == "Return"))
        name.remove_prefix(3);
    return std::string(letters.data(), count) + " " + (name.empty() ? "Return" : std::string(name));
}
} // namespace adi
