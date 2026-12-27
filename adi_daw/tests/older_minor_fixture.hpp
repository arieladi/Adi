// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <string>
#include <vector>

namespace adi::test {

/// Give a current project file the shape of an older minor: drop what each
/// later minor added, named by the migration table. Triggers go first, since
/// 1.25's Session triggers sit on the older clips table and would outlive
/// their own tables; then tables, newest first, so a table goes before the
/// one it references. Indexes go with their tables.
inline void dropObjectsAddedAfter(SQLite::Database& db, int minor) {
    std::vector<std::string> triggers;
    for (const auto& step : migrationSteps()) {
        if (step.toMinor <= minor)
            continue;
        for (const auto& name : step.objects) {
            SQLite::Statement type(db, "SELECT 1 FROM main.sqlite_master WHERE type='trigger' AND name=?");
            type.bind(1, name);
            if (type.executeStep())
                triggers.push_back(name);
        }
    }
    for (const auto& name : triggers)
        db.exec("DROP TRIGGER \"" + name + "\"");
    const auto tables = tablesAddedAfter(minor);
    for (auto table = tables.rbegin(); table != tables.rend(); ++table)
        db.exec("DROP TABLE \"" + *table + "\"");
}

} // namespace adi::test
