// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <SQLiteCpp/SQLiteCpp.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace adi::test {
inline void applyClipModulation(SQLite::Database& db) {
    if (db.tableExists("clip_modulation")) return;
    std::ifstream in(std::filesystem::path(__FILE__).parent_path().parent_path() /
                     "docs/format/pending/clip-modulation-1.35.sql");
    if (!in) throw std::runtime_error("could not open the reserved clip envelope schema");
    db.exec(std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
}
}
