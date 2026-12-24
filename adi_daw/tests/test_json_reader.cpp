// SPDX-License-Identifier: AGPL-3.0-or-later
// The one reader of JSON and CBOR that came from a file or from outside (adi/json_reader.hpp).
#include "adi/json_reader.hpp"

#include <cstdio>
#include <initializer_list>
#include <sstream>

namespace {
using namespace adi::json_reader;
using Bytes = std::vector<std::uint8_t>;
int checks = 0, failures = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
template <typename Read> bool refuses(const Read& read) {
    try {
        (void)read();
    } catch (const Json::parse_error&) {
        return true;
    }
    return false;
}
Json nested(std::size_t depth) {
    Json value = 1;
    for (std::size_t i = 0; i < depth; ++i) value = i % 2 == 0 ? Json{{"in", std::move(value)}} : Json::array({std::move(value)});
    return value;
}

void limits() {
    const auto deepest = nested(kMaximumDepth), deeper = nested(kMaximumDepth + 1);
    check(textDepth(deepest.dump()) == kMaximumDepth && cborDepth(Json::to_cbor(deepest)) == kMaximumDepth,
          "both counts agree with the document");
    // Copied, compared and written as well: whatever is let through must be safe in all of ADI.
    const auto text = parse(deepest.dump()), bytes = fromCbor(Json::to_cbor(deepest));
    const auto copy = bytes;
    check(text == deepest && copy == deepest && copy.dump() == deepest.dump(), "the deepest accepted document reads whole");
    check(refuses([&] { return parse(deeper.dump()); }) && parseOrDiscard(deeper.dump()).is_discarded() &&
              refuses([&] { return fromCbor(Json::to_cbor(deeper)); }),
          "one level more is refused as damaged text is");
    check(refuses([] { return parse("[[1]]", 1); }) && parse("[1]", 1) == Json::array({1}), "a caller may set a lower limit");
}

void endless() {
    constexpr std::size_t size = 4'000'000;
    for (const auto opener : std::initializer_list<std::uint8_t>{0x81, 0x9F, 0x5F, 0x7F, 0x9B})
        check(refuses([&] { return fromCbor(Bytes(size, opener)); }), "CBOR nested without end");
    Bytes maps;
    for (std::size_t i = 0; i < size / 3; ++i) maps.insert(maps.end(), {0xA1, 0x61, 0x61});
    check(refuses([&] { return fromCbor(maps); }), "CBOR maps nested without end");
    // A list or map that claims more items than there are bytes, so that a careless count wraps to none.
    for (const auto opener : std::initializer_list<std::uint8_t>{0x9B, 0xBB}) {
        Bytes claims;
        for (std::size_t i = 0; i < 100'000; ++i) {
            if (opener == 0xBB) claims.insert(claims.end(), {0xBB, 0x80, 0, 0, 0, 0, 0, 0, 0, 0x60});
            else claims.insert(claims.end(), {0x9B, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
        }
        check(cborDepth(claims) > kMaximumDepth && refuses([&] { return fromCbor(claims); }), "CBOR lists that claim too much");
    }
    check(parseOrDiscard(std::string(size, '[')).is_discarded() && refuses([] { return parse(std::string(size, '[')); }),
          "text nested without end");
}

void ordinary() {
    const Json document = {{"text", "[[[[\"{{\\"}, {"empty", Json::array()}, {"none", Json::object()}, {"n", nullptr},
                           {"numbers", {0, -1, 23, 24, -25, 255, 65536, 4294967296, 1.5, 1e300}}, {"on", true},
                           {"bytes", Json::binary(Bytes(70000, 0x9F))}, {"long", std::string(300, '[')}};
    check(fromCbor(Json::to_cbor(document)) == document && cborDepth(Json::to_cbor(document)) == 2,
          "strings and bytes are data, not nesting");
    auto written = document;
    written.erase("bytes");
    std::istringstream stream(written.dump(2));
    check(parse(readAll(stream)) == written && textDepth(written.dump()) == 2, "text with brackets in its strings");
    check(fromCbor(Bytes{0x9F, 0x01, 0xBF, 0x61, 0x61, 0x7F, 0x61, 0x62, 0x60, 0xFF, 0xFF, 0x80, 0xFF}) ==
              Json::parse(R"([1,{"a":"b"},[]])"),
          "lists, maps and strings without a length");
    std::vector<std::byte> bytes{std::byte{0x81}, std::byte{0x01}};
    check(fromCbor(bytes) == Json::array({1}), "bytes as the store keeps them");
}

void damaged() {
    for (const auto& bytes : {Bytes{}, Bytes{0xFF}, Bytes{0x81}, Bytes{0x9F}, Bytes{0x1C}, Bytes{0xC1, 0x01}, Bytes{0x62, 0x61},
                              Bytes{0x19, 0x01}, Bytes{0x01, 0x01}, Bytes{0xDF}, Bytes{0x5B, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}})
        check(refuses([&] { return fromCbor(bytes); }), "damaged CBOR is refused as before");
    for (const auto* text : {"", "[", "]", "{\"a\":[}", "\"[", "[1] 2"})
        check(refuses([&] { return parse(text); }) && parseOrDiscard(text).is_discarded(), "damaged text is refused as before");
}
} // namespace

int main() {
    try {
        limits();
        endless();
        ordinary();
        damaged();
    } catch (const std::exception& error) {
        std::printf("FAIL: %s\n", error.what());
        ++failures;
    }
    std::printf("JSON reader: %d checks, %d failures\n", checks, failures);
    return failures != 0 ? 1 : 0;
}
