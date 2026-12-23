// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Reading JSON and CBOR that came from a file or from outside. The library decodes CBOR by calling itself
// for every nested list, and copies, compares and writes any document the same way, with no limit: a
// crafted song of a few hundred kilobytes ends the program with a stack overflow, which no handler
// catches. These readers count the nesting first, without recursion, and refuse a document that is too deep
// exactly as the library refuses damaged text.
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace adi::json_reader {
using Json = nlohmann::json;

/// ADI's own deepest document is a track default of racks inside racks: 32 racks deep, where writing and
/// reading both stop, it has 167 levels (tests/test_device_presets.cpp measures it).
/// Decoding 256 levels takes under 192 KB of stack in a release build and 640 KB in an MSVC Debug one.
inline constexpr std::size_t kMaximumDepth = 256;

/// The deepest nesting of `[` and `{` outside strings, or limit + 1 as soon as it is deeper than `limit`.
[[nodiscard]] inline std::size_t textDepth(std::string_view text, std::size_t limit = kMaximumDepth) noexcept {
    std::size_t depth = 0, deepest = 0;
    bool inString = false, escaped = false;
    for (const char c : text) {
        if (inString) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '[' || c == '{') {
            deepest = std::max(deepest, ++depth);
            if (deepest > limit) return limit + 1;
        } else if ((c == ']' || c == '}') && depth > 0) {
            --depth;
        }
    }
    return deepest;
}

/// The same for CBOR. A string in pieces counts as a level too: the library reads its pieces by calling
/// itself. Stops at the first byte the library refuses, so what it would go on to read is always counted.
[[nodiscard]] inline std::size_t cborDepth(std::span<const std::uint8_t> bytes, std::size_t limit = kMaximumDepth) {
    constexpr auto untilBreak = std::numeric_limits<std::uint64_t>::max();
    std::vector<std::uint64_t> left; // the items each open list, map or string in pieces still expects
    std::size_t at = 0, deepest = 0;
    while (at < bytes.size()) {
        const unsigned first = bytes[at++];
        if (first == 0xFF) {
            if (left.empty() || left.back() != untilBreak) return deepest;
            left.pop_back();
        } else {
            const unsigned major = first >> 5u, size = first & 31u;
            const std::uint64_t remaining = bytes.size() - at;
            std::uint64_t value = size;
            if (size >= 24 && size <= 27) {
                const std::size_t width = std::size_t{1} << (size - 24u);
                if (width > remaining) return deepest;
                value = 0;
                for (std::size_t i = 0; i < width; ++i) value = (value << 8u) | bytes[at++];
            } else if (size > 27 && size != 31) {
                return deepest;
            }
            const bool pieces = size == 31, text = major == 2 || major == 3, list = major == 4 || major == 5;
            if (major == 6 || (pieces && !text && !list)) return deepest; // tags are refused
            if (list || (text && pieces)) {
                deepest = std::max(deepest, left.size() + 1);
                if (deepest > limit) return limit + 1;
                // More items than there are bytes can never be completed; clamped, the count cannot wrap.
                const auto items = std::min<std::uint64_t>(value, bytes.size()) * (major == 5 ? 2u : 1u);
                if (pieces || items > 0) {
                    left.push_back(pieces ? untilBreak : items);
                    continue;
                }
            } else if (text) {
                if (value > bytes.size() - at) return deepest;
                at += static_cast<std::size_t>(value);
            }
        }
        // An item has ended, and with it every list it was the last item of.
        while (!left.empty() && left.back() != untilBreak && --left.back() == 0) left.pop_back();
        if (left.empty()) return deepest;
    }
    return deepest;
}

[[nodiscard]] inline Json::parse_error tooDeep(std::size_t limit) {
    return Json::parse_error::create(101, std::size_t{0},
                                     "nested deeper than " + std::to_string(limit) + " levels", nullptr);
}

/// Throws Json::parse_error for damaged text and for text nested deeper than `limit`.
[[nodiscard]] inline Json parse(std::string_view text, std::size_t limit = kMaximumDepth) {
    if (textDepth(text, limit) > limit) throw tooDeep(limit);
    return Json::parse(text.data(), text.data() + text.size());
}

/// The same without exceptions: a discarded value instead.
[[nodiscard]] inline Json parseOrDiscard(std::string_view text, std::size_t limit = kMaximumDepth) {
    if (textDepth(text, limit) > limit) return Json(Json::value_t::discarded);
    return Json::parse(text.data(), text.data() + text.size(), nullptr, false);
}

/// Throws Json::parse_error for damaged bytes and for bytes nested deeper than `limit`.
[[nodiscard]] inline Json fromCbor(std::span<const std::uint8_t> bytes, std::size_t limit = kMaximumDepth) {
    if (cborDepth(bytes, limit) > limit) throw tooDeep(limit);
    return Json::from_cbor(bytes.data(), bytes.data() + bytes.size());
}
[[nodiscard]] inline Json fromCbor(std::span<const std::byte> bytes, std::size_t limit = kMaximumDepth) {
    return fromCbor(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()), limit);
}

[[nodiscard]] inline std::string readAll(std::istream& stream) {
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

} // namespace adi::json_reader
