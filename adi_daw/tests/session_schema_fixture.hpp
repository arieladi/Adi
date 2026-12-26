// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace adi::test {

// Since schema 1.25 every project holds Session View's tables, so no test
// installs them by hand any more. This writes the marker the first occupied
// slot writes, for fixtures that put rows straight into clip_slots.
inline void seedSessionMarker(SQLite::Database& db) {
    SQLite::Statement insert(db, "INSERT INTO extensions(ns,key,criticality,min_reader) "
                                 "VALUES('org.adidaw.session','clip_slots','essential',?)");
    insert.bind(1, kSessionSchemaUserVersion);
    insert.exec();
}

} // namespace adi::test
