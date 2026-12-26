// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/store.hpp"
#include "adi/store_rows.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace adi::test {
// The staged clip RAM table (1.34) over the current schema, which has held
// clip_launch since 1.25.
inline void applyClipRamSchema(Store& store) {
    if (rows::clipRamAvailable(store)) return;
    auto& db = store.db();
    const auto file = std::filesystem::path(__FILE__).parent_path().parent_path() /
        "docs" / "format" / "pending" / "clip-ram-1.34.sql";
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("could not open the reserved clip RAM schema");
    db.exec(std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
}
} // namespace adi::test
