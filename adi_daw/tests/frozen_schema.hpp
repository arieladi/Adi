// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/media/media_ops.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace adi::test {

inline SQLite::Database createFrozenProject(const std::filesystem::path& path, int minor) {
    const auto schema = std::filesystem::path(__FILE__).parent_path().parent_path() /
        "docs" / "format" / "history" / ("schema-1." + std::to_string(minor) + ".sql");
    std::ifstream input(schema, std::ios::binary);
    if (!input)
        throw std::runtime_error("could not open frozen schema " + media::pathUtf8(schema));
    const std::string ddl{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    SQLite::Database db(media::pathUtf8(path), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec("PRAGMA page_size=4096");
    db.exec(ddl);
    return db;
}

} // namespace adi::test
