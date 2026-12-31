// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/audio/decode.hpp"
#include <sqlite3.h>
#include <cstring>
namespace adi::test {
// A reused media row is fetched between import and the second decode. Evict
// only after import has relinquished its pin, so both paths run on cold PCM.
struct EvictOnMediaRow {
    audio::DecodeCache* cache;
    bool* evicted;
};
inline int evictCacheOnMediaRow(unsigned kind, void* opaque, void*, void* sql) noexcept {
    auto& state = *static_cast<EvictOnMediaRow*>(opaque);
    if (kind != SQLITE_TRACE_STMT || !sql || *state.evicted ||
        !std::strstr(static_cast<const char*>(sql), "FROM media_files WHERE id="))
        return 0;
    try {
        if (state.cache->entries().empty()) return 0;
        const auto saved = state.cache->limits();
        state.cache->setLimits({0, 0});
        state.cache->trim();
        state.cache->setLimits(saved);
        *state.evicted = state.cache->entries().empty();
    } catch (...) {
        // The eviction assertion will fail. Never throw through SQLite.
    }
    return 0;
}
} // namespace adi::test
