// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <SQLiteCpp/SQLiteCpp.h>
#include <string_view>

namespace adi {
// SC-662, LIVE-READINGS-14-December-2026. One draw picks a cycle and its start.
// Main is at -1, the first return at -2. The four initial sources occupy 0..3.
inline int trackColourAt(int seed, int offset) {
    constexpr int cycles[][17] = {
        {22,3,2,19,18,6,20,7,17,16,1,4,5,21,10,9,23},
        {24,11,0,16,2,1,3,15,17,6,20,23,22,10,25,26,12},
        {14,1,4,19,18,20,21,6,17,16,3,2,0,25,10,12,26},
        {17,16,3,1,2,15,0,26,14,12,24,10,25,8,20,22,21},
        {21,7,22,8,10,9,24,23,25,11,12,0,26,2,1,16,3},
        {1,14,16,0,3,2,26,24,11,25,12,9,10,23,20,6,8},
        {19,4,2,17,1,3,18,6,5,21,20,8,7,10,9,11,25},
        {0,1,2,16,15,17,18,6,4,3,7,8,10,22,24,12,25}
    };
    return cycles[seed % 8][(seed / 8 % 17 + offset % 17 + 17) % 17];
}

inline const char* colourCounter(std::string_view kind) {
    if (kind == "return") return "track_colour_returns";
    if (kind == "midi" || kind == "audio" || kind == "instrument") return "track_colour_sources";
    return nullptr;
}

inline int existingTrackCount(SQLite::Database& db, std::string_view kind) {
    return db.execAndGet(kind == "return" ? "SELECT COUNT(*) FROM tracks WHERE kind='return'"
                                          : "SELECT COUNT(*) FROM tracks WHERE kind IN ('audio','midi','instrument')").getInt();
}

// Follow creation and its inverse, never ordinary deletion or restoration.
// Older songs without counters keep their colours and start from their existing track counts.
inline void stepTrackColour(SQLite::Database& db, std::string_view kind, int by) {
    if (const auto* key = colourCounter(kind)) {
        SQLite::Statement step(db, "UPDATE adi_meta SET value=value+? WHERE key=?");
        step.bind(1, by);
        step.bind(2, key);
        if (step.exec() == 0 && by > 0) {
            // First insertion into a pre-SC-662 song. The new track is already in the count.
            SQLite::Statement start(db, "INSERT INTO adi_meta(key,value) VALUES(?,?)");
            start.bind(1, key);
            start.bind(2, existingTrackCount(db, kind));
            start.exec();
        }
    }
}
} // namespace adi
