// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/edit_rows.hpp"
#include <set>
#include <vector>

namespace adi::edit {
// One read transaction only. Share metadata across captures, while checking
// each proposed removal independently against the actual referencing rows.
struct CaptureSchema {
    struct ForeignKey {
        std::string table;
        std::vector<std::string> from, to;
    };
    explicit CaptureSchema(SQLite::Database&);
    // For a range capture only, while the same read transaction remains open.
    void checkClipLinks(SQLite::Database&);
    bool noAliases = false;
    bool noClipData = false;
    std::set<std::string, std::less<>> present;
    std::map<std::string, std::vector<ForeignKey>, std::less<>> effects;
};
bool validateCapture(OpContext&, const Payload&, std::string&, const CaptureSchema*);
}

namespace adi::clip_edit {
[[nodiscard]] Payload captureDeleted(OpContext&, std::int64_t, const edit::CaptureSchema*);
}
