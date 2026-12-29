// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <map>
#include <set>

namespace SQLite { class Database; }

namespace adi {

// SC-305. Shared by a song's windows. A file worker takes a value copy so
// changes made after Save As starts cannot leak into its private snapshot.
// A song without the staged rack_auto_select table keeps the switches as main
// does: the set of racks that are on, in its window state; every other rack is off.
class RackAutoSelect {
public:
    using Switches = std::map<std::int64_t, bool>;
    explicit RackAutoSelect(SQLite::Database& db);
    bool enabled(std::int64_t device, bool drum) const {
        const auto it = switches_.find(device);
        return it == switches_.end() ? stored_ && drum : it->second;
    }
    // Whether the song has the rack_auto_select table, as of the last merge.
    bool stored() const { return stored_; }
    std::set<std::int64_t> enabledIds() const;
    void set(std::int64_t device, bool value) { switches_[device] = value; }
    // Reads rows that later ops added, such as a copied rack. Known switches win.
    void merge(SQLite::Database& db);
    bool empty() const { return switches_.empty(); }
    void write(SQLite::Database& db) const;

private:
    Switches switches_;
    bool stored_ = false;
};

} // namespace adi
