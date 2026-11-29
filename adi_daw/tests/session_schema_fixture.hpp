// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

namespace adi::test {

inline void seedSessionMarker(SQLite::Database& db) {
    SQLite::Statement insert(db, "INSERT INTO extensions(ns,key,criticality,min_reader) "
                                 "VALUES('org.adidaw.session','clip_slots','essential',?)");
    insert.bind(1, kSessionSchemaUserVersion);
    insert.exec();
}

} // namespace adi::test
