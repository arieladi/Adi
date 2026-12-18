// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "session_schema_fixture.hpp"
#include "adi/store_rows.hpp"

namespace adi::test {
inline void applyClipRamSchema(Store& store) {
    if (rows::clipRamAvailable(store)) return;
    auto& db = store.db();
    if (!db.tableExists("clip_launch")) applySessionSchema(db);
    std::ifstream in(sessionSchemaFixturePath().parent_path() / "pending" / "clip-ram-1.31.sql");
    if (!in) throw std::runtime_error("could not open the reserved clip RAM schema");
    db.exec(std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
}
} // namespace adi::test
