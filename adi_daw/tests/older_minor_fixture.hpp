// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <stdexcept>
#include <string>
#include <vector>

namespace adi::test {

/// Give a current project file the shape of an older minor: drop what each
/// later minor added, named by the migration table. Triggers go first, since
/// 1.25's Session triggers sit on the older clips table and would outlive
/// their own tables; then tables, newest first, so a table goes before the
/// one it references. Indexes go with their tables. The rows a step writes
/// go too: 1.30's essential marker org.adidaw.clip-warp/settings and 1.31's
/// org.adidaw.track-routing/audio_io.
inline void dropObjectsAddedAfter(SQLite::Database& db, int minor) {
    if (minor < kTrackRoutingSchemaUserVersion % 1000)
        db.exec("DELETE FROM extensions WHERE ns='org.adidaw.track-routing' AND key='audio_io' "
                "AND scope_kind='project' AND scope_id IS NULL");
    if (minor < kClipBeatOriginSchemaUserVersion % 1000)
        db.exec("DELETE FROM extensions WHERE ns='org.adidaw.clip-warp' AND key='settings' "
                "AND scope_kind='project' AND scope_id IS NULL");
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

/// Give an open song the shape and the version stamp of 1.`minor`, as that
/// minor saved it. The next Store::open for writing upgrades it again.
inline void reshapeAsMinor(SQLite::Database& db, int minor) {
    dropObjectsAddedAfter(db, minor);
    db.exec("PRAGMA user_version=" + std::to_string(kSchemaMajor * 1000 + minor));
    db.exec("UPDATE adi_meta SET value='" + std::to_string(minor) + "' WHERE key='schema_minor'");
}

/// Upgrade an open song that reshapeAsMinor() gave the shape of 1.`minor`,
/// in place, by the same migration Store::open runs.
inline void upgradeInPlace(SQLite::Database& db, int minor) {
    std::string why;
    if (!migrateToCurrent(db, minor, why))
        throw std::runtime_error("could not upgrade the 1." + std::to_string(minor) + " fixture: " + why);
}

} // namespace adi::test
