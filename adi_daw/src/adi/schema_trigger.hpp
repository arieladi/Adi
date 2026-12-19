// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/schema_sql.hpp" // generated from docs/format/schema.sql

#include <string_view>

namespace SQLite {
class Database;
}

namespace adi::detail {

/// True when `sql` is, byte for byte, the CREATE TRIGGER statement that the
/// released schema gives `name`. An operation that refuses unmodelled database
/// side effects uses it to let the format's own triggers through and nothing
/// that only borrows their names.
[[nodiscard]] inline bool matchesSchemaTrigger(std::string_view name, std::string_view sql) noexcept {
    constexpr std::string_view prefix = "CREATE TRIGGER ";
    constexpr auto none = std::string_view::npos;
    if (name.empty())
        return false;
    for (auto at = kSchemaSql.find(name); at != none; at = kSchemaSql.find(name, at + 1)) {
        // A comment may mention the name; only the statement that creates it counts.
        if (at < prefix.size() || kSchemaSql.substr(at - prefix.size(), prefix.size()) != prefix)
            continue;
        const auto after = at + name.size();
        if (after >= kSchemaSql.size() || (kSchemaSql[after] != '\n' && kSchemaSql[after] != ' '))
            continue;
        const auto start = at - prefix.size();
        const auto end = kSchemaSql.find("END;", after);
        return end != none && sql == kSchemaSql.substr(start, end + 3 - start);
    }
    return false;
}

[[nodiscard]] bool hasUntrustedViewsOrTriggers(SQLite::Database& db);

} // namespace adi::detail
