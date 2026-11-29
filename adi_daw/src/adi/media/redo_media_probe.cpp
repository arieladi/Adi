// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/redo_media_probe.hpp"
#include "adi/applied_batches.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/gesture_capture_detail.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <compare>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <utility>

namespace adi::media {
namespace {
namespace fs = std::filesystem;

struct Source {
    std::int64_t id;
    fs::path relative;
    fs::path hint;
    std::string originalName;
    std::string blake3;
    bool missing;
    friend auto operator<=>(const Source&, const Source&) = default;
};

// The source identity of each consumer matters even when the media pool is
// unchanged. A distinct clip can restore another use of an existing row.
using Edges = std::map<std::pair<int, std::int64_t>, Source>;

Edges mediaEdges(const SQLite::Database& db) {
    SQLite::Statement rows(db, R"sql(
        WITH uses(kind, owner, source) AS (
            SELECT 0, id, id FROM media_files
            UNION ALL SELECT 1, clip_id, media_id FROM audio_clips
            UNION ALL SELECT 2, id, freeze_media_id FROM tracks WHERE freeze_media_id IS NOT NULL
            UNION ALL SELECT 3, track_id, pre_media_id FROM frozen_renders
            UNION ALL SELECT 4, track_id, post_media_id FROM frozen_renders)
        SELECT uses.kind, uses.owner, m.id, m.rel_path, m.abs_path_hint, m.orig_name, m.hash_blake3, m.missing
        FROM uses JOIN media_files m ON m.id=uses.source WHERE m.embedded=0
    )sql");
    const auto path = [](const SQLite::Column& column) {
        return column.isNull() ? fs::path{} : pathFromUtf8(column.getString());
    };
    Edges result;
    while (rows.executeStep()) {
        const auto key = std::pair{rows.getColumn(0).getInt(), rows.getColumn(1).getInt64()};
        result.emplace(key, Source{rows.getColumn(2).getInt64(), path(rows.getColumn(3)), path(rows.getColumn(4)),
                                   rows.getColumn(5).getString(), rows.getColumn(6).getString(),
                                   rows.getColumn(7).getInt() != 0});
    }
    return result;
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Redo media probe cancelled");
}
} // namespace

RedoMediaProbe probeNextRedoMedia(Store& owner, std::stop_token stop) {
    RedoMediaProbe result;
    try {
        if (audio::onAudioThread || !appliedSource(owner).alive())
            throw std::runtime_error("Redo media probe requires a live Store owner");
        if (owner.schemaMajor() != kSchemaMajor || owner.schemaMinor() != kSchemaMinor)
            throw std::runtime_error("Redo media probe requires the current project schema");
        auto& source = owner.db();
        if (!sqlite3_get_autocommit(source.getHandle()) || sqlite3_txn_state(source.getHandle(), nullptr) != SQLITE_TXN_NONE)
            throw std::runtime_error("Redo media probe requires an idle project connection");
        checkStop(stop);
        const auto initialStamp = gesture::detail::storeWriteStamp(owner);
        if (!initialStamp) throw std::runtime_error("could not capture project revision for Redo media probe");
        fs::path folder;
        std::unique_ptr<Store> shadow;
        {
            SQLite::Transaction read(source, SQLite::TransactionBehavior::DEFERRED);
            History live(owner);
            result.ownerHead = live.head();
            const auto step = live.nextRedo();
            if (!step) return result;
            result.redoTransaction = step->txnId;
            folder = projectFolder(owner);
            StoreError error{};
            shadow = Store::createEmpty(":memory:", error);
            if (!shadow) throw std::runtime_error("could not create a private Redo media probe image");
            {
                SQLite::Backup backup(shadow->db(), source);
                int status = SQLITE_OK;
                while (status == SQLITE_OK) {
                    checkStop(stop);
                    status = backup.executeStep(128);
                }
                if (status != SQLITE_DONE) throw std::runtime_error("could not copy the Redo media probe revision");
            }
            read.commit();
        }
        const auto before = mediaEdges(shadow->db());
        History probe(*shadow);
        const auto replayed = probe.redo(History::StoredRestore::SessionReloadPrepared);
        if (!replayed.ok || replayed.txnId != result.redoTransaction)
            throw std::runtime_error(replayed.error.empty() ? "private Redo replay selected a different transaction" : replayed.error);
        const auto after = mediaEdges(shadow->db());
        std::set<Source> changed;
        for (const auto& [key, target] : after) {
            const auto previous = before.find(key);
            if (previous == before.end() || previous->second != target) changed.insert(target);
        }
        std::vector<RedoMediaFinding> findings;
        for (const auto& target : changed) {
            checkStop(stop);
            if (target.blake3.empty()) {
                findings.push_back({target.id, {}, {}, RedoMediaStatus::pending, "media hash is pending"});
                continue;
            }
            std::string detail;
            const auto path = resolveMedia(folder, target.relative, target.hint, target.originalName, target.blake3, detail, stop);
            checkStop(stop);
            if (path.empty() && detail.empty()) detail = "recorded media source is not available";
            findings.push_back({target.id, target.blake3, path,
                                path.empty() ? RedoMediaStatus::unavailable : RedoMediaStatus::matches, std::move(detail)});
        }
        if (gesture::detail::storeWriteStamp(owner) != initialStamp)
            throw std::runtime_error("project changed during the Redo media probe");
        result.sources = std::move(findings);
    } catch (const std::exception& error) {
        result.error = error.what();
    }
    return result;
}

} // namespace adi::media
