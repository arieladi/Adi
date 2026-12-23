// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <map>

namespace SQLite { class Database; }

namespace adi {

// SC-305. Shared by a song's windows. A file worker takes a value copy so
// changes made after Save As starts cannot leak into its private snapshot.
class RackAutoSelect {
public:
    explicit RackAutoSelect(SQLite::Database& db);
    bool enabled(std::int64_t device, bool drum) const {
        const auto it = switches_.find(device);
        return it == switches_.end() ? drum : it->second;
    }
    void set(std::int64_t device, bool value) { switches_[device] = value; }
    // Reads rows that later ops added, such as a copied rack. Known switches win.
    void merge(SQLite::Database& db);
    bool empty() const { return switches_.empty(); }
    void write(SQLite::Database& db) const;

private:
    std::map<std::int64_t, bool> switches_;
};

} // namespace adi
