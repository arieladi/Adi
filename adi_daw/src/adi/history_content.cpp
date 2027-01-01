// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/history_content.hpp"
#include "adi/history_compaction.hpp"
#include "adi/media/blake3.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
namespace adi::history_detail {
namespace {
std::string contentHash(const std::vector<std::byte>& bytes) {
    const auto hash=media::blake3Bytes(bytes);
    if(!hash)throw std::runtime_error("cannot hash checkpoint content");
    return hash.hex;
}
std::vector<std::byte> objectBytes(SQLite::Database& db,const char* table,const std::string& hash) {
    SQLite::Statement query(db,"SELECT data FROM "+std::string(table)+" WHERE hash=?");query.bind(1,hash);
    if(!query.executeStep())throw std::runtime_error("missing checkpoint content object: "+hash);
    const auto column=query.getColumn(0);std::vector<std::byte> bytes;
    if(column.getBytes()>0){const auto* data=static_cast<const std::byte*>(column.getBlob());bytes.assign(data,data+column.getBytes());}
    if(contentHash(bytes)!=hash)throw std::runtime_error("checkpoint content hash mismatch: "+hash);
    return bytes;
}
std::string intern(SQLite::Database& db,const char* table,const Payload& value) {
    const auto bytes=encodePayload(value);
    if(bytes.size()>static_cast<std::size_t>(std::numeric_limits<int>::max()))throw std::runtime_error("checkpoint object exceeds SQLite blob limit");
    const auto hash=contentHash(bytes);
    SQLite::Statement insert(db,"INSERT OR IGNORE INTO "+std::string(table)+"(hash,data) VALUES(?,?)");insert.bind(1,hash);insert.bind(2,bytes.data(),static_cast<int>(bytes.size()));insert.exec();
    // Existing objects are immutable: never accept tampering or a collision.
    if(objectBytes(db,table,hash)!=bytes)throw std::runtime_error("checkpoint content collision");
    return hash;
}
Payload decodeObject(SQLite::Database& db,const char* table,const std::string& hash) {
    std::string error;auto value=decodeFromLog(objectBytes(db,table,hash),error);
    if(!value)throw std::runtime_error("invalid checkpoint content: "+error);
    return std::move(*value);
}
std::string keptRedoKey(std::int64_t branch) {
    return "history.kept_redo." + std::to_string(branch);
}
std::string pendingRedoKey(std::int64_t tip) {
    return "history.pending_redo." + std::to_string(tip);
}
std::optional<std::string> redoStateHash(SQLite::Database& db, const std::string& key) {
    SQLite::Statement row(db, "SELECT value FROM adi_meta WHERE key=?");
    row.bind(1, key);
    if (row.executeStep()) return row.getColumn(0).getString();
    return {};
}
bool removeRedoHash(SQLite::Database& db, const std::string& key) {
    SQLite::Statement erase(db, "DELETE FROM adi_meta WHERE key=?");
    erase.bind(1, key);
    return erase.exec() != 0;
}
template<class Work>
bool optionalRedoUpdate(SQLite::Database& db, Work&& work) {
    bool active = false;
    try {
        db.exec("SAVEPOINT adi_pending_redo");
        active = true;
        work();
        db.exec("RELEASE adi_pending_redo");
        return true;
    } catch (const std::exception&) {
        if (active) {
            db.exec("ROLLBACK TO adi_pending_redo");
            db.exec("RELEASE adi_pending_redo");
        }
        return false;
    }
}
struct RestoreReferences {
    std::int64_t seq;
    std::string forward, inverse;
};
std::vector<RestoreReferences> restoreReferences(SQLite::Database& db) {
    SQLite::Statement rows(db, "SELECT seq,payload,inverse FROM ops WHERE op_type=?");
    rows.bind(1, std::string(kRestoreRedoOp));
    const auto hashOf = [](const SQLite::Column& field) {
        const auto* data = static_cast<const std::byte*>(field.getBlob());
        if (!data || field.getBytes() == 0)
            throw std::runtime_error("missing recorded restore state");
        std::string error;
        const auto payload = decodeFromLog({data, data + field.getBytes()}, error);
        if (!payload)
            throw std::runtime_error("invalid recorded restore state: " + error);
        return payload->at("state_hash").get<std::string>();
    };
    std::vector<RestoreReferences> out;
    while (rows.executeStep())
        out.push_back({rows.getColumn(0).getInt64(), hashOf(rows.getColumn(1)), hashOf(rows.getColumn(2))});
    return out;
}
void visitKeptRedoStates(SQLite::Database& db, const std::function<bool(Payload&)>& visitor, bool write) {
    std::map<std::string, std::string> visited;
    const auto visit = [&](const std::string& oldHash) -> const std::string& {
        auto [entry, fresh] = visited.try_emplace(oldHash, oldHash);
        if (fresh) {
            auto state = readCheckpointContent(db, oldHash);
            if (visitor(state) && write)
                entry->second = storeCheckpointContent(db, state);
        }
        return entry->second;
    };
    std::vector<std::pair<std::string, std::string>> kept;
    {
        SQLite::Statement rows(db, "SELECT m.key,m.value FROM op_branches b JOIN adi_meta m "
                                   "ON m.key='history.kept_redo.'||b.id UNION ALL "
                                   "SELECT m.key,m.value FROM ops o JOIN adi_meta m "
                                   "ON m.key='history.pending_redo.'||o.seq WHERE o.op_type<>'history.root'");
        while (rows.executeStep())
            kept.emplace_back(rows.getColumn(0).getString(), rows.getColumn(1).getString());
    }
    for (const auto& [key, oldHash] : kept) {
        const auto& hash = visit(oldHash);
        if (hash == oldHash)
            continue;
        SQLite::Statement writeHash(db, "UPDATE adi_meta SET value=? WHERE key=?");
        writeHash.bind(1, hash);
        writeHash.bind(2, key);
        writeHash.exec();
    }
    for (const auto& edge : restoreReferences(db)) {
        const auto& forward = visit(edge.forward);
        const auto& inverse = visit(edge.inverse);
        if (forward == edge.forward && inverse == edge.inverse)
            continue;
        const auto forwardBytes = encodePayload({{"state_hash", forward}});
        const auto inverseBytes = encodePayload({{"state_hash", inverse}});
        SQLite::Statement rewrite(db, "UPDATE ops SET payload=?,inverse=? WHERE seq=?");
        rewrite.bind(1, forwardBytes.data(), static_cast<int>(forwardBytes.size()));
        rewrite.bind(2, inverseBytes.data(), static_cast<int>(inverseBytes.size()));
        rewrite.bind(3, edge.seq);
        rewrite.exec();
    }
}
}
std::string storeCheckpointContent(SQLite::Database& db,const Payload& state) {
    if(state.at("format")!=1)throw std::runtime_error("unsupported checkpoint content format");
    Payload manifest={{"format",1},{"schema_major",state.at("schema_major")},
        {"schema_minor",state.at("schema_minor")},{"tables",Payload::array()}};
    if (const auto range = state.find("loop_range"); range != state.end())
        manifest["loop_range"] = *range;
    for(const auto& table:state.at("tables")){
        std::vector<std::string> hashes;
        for(const auto& row:table.at("rows")){
            if(!row.is_array() || row.size()!=table.at("columns").size())throw std::runtime_error("invalid checkpoint row shape");
            hashes.push_back(intern(db,"history_state_rows",row));
        }
        std::sort(hashes.begin(),hashes.end());
        manifest["tables"].push_back({{"name",table.at("name")},{"columns",table.at("columns")},{"row_hashes",hashes}});
    }
    std::sort(manifest["tables"].begin(),manifest["tables"].end(),[](const auto& a,const auto& b){return a.at("name").template get<std::string>()<b.at("name").template get<std::string>();});
    return intern(db,"history_state_manifests",manifest);
}
Payload readCheckpointContent(SQLite::Database& db,const std::string& hash) {
    const auto manifest=decodeObject(db,"history_state_manifests",hash);
    if(manifest.at("format")!=1)throw std::runtime_error("unsupported checkpoint manifest format");
    Payload result={{"format",1},{"schema_major",manifest.at("schema_major")},
        {"schema_minor",manifest.at("schema_minor")},{"tables",Payload::array()}};
    if (const auto range = manifest.find("loop_range"); range != manifest.end())
        result["loop_range"] = *range;
    for(const auto& table:manifest.at("tables")){
        Payload rows=Payload::array();
        for(const auto& rowHash:table.at("row_hashes")){
            auto row=decodeObject(db,"history_state_rows",rowHash.template get<std::string>());
            if(!row.is_array() || row.size()!=table.at("columns").size())throw std::runtime_error("invalid checkpoint content row shape");
            rows.push_back(std::move(row));
        }
        result["tables"].push_back({{"name",table.at("name")},{"columns",table.at("columns")},{"rows",std::move(rows)}});
    }
    return result;
}
std::optional<std::string> keptRedoStateHash(SQLite::Database& db, std::int64_t branch) {
    return redoStateHash(db, keptRedoKey(branch));
}
bool hasPendingRedoTip(SQLite::Database& db, std::int64_t tip) {
    return redoStateHash(db, pendingRedoKey(tip)).has_value();
}
std::optional<PendingRedoTip> capturePendingRedoTip(Store& store, std::optional<std::int64_t> tip, bool atTip) {
    if (!tip) return {};
    auto& db = store.db();
    if (hasPendingRedoTip(db, *tip)) return {};
    try {
        if (atTip)
            return PendingRedoTip{*tip, checkpointState(store), std::nullopt};
        SQLite::Statement kept(db,
            "SELECT m.value FROM op_branches b JOIN adi_meta m ON m.key='history.kept_redo.' || b.id "
            "JOIN history_state_manifests h ON h.hash=m.value "
            "WHERE b.is_current=0 AND b.head_seq=? LIMIT 1");
        kept.bind(1, *tip);
        if (kept.executeStep())
            return PendingRedoTip{*tip, Payload{}, kept.getColumn(0).getString()};
        return PendingRedoTip{*tip, checkpointAt(store, *tip), std::nullopt};
    } catch (const std::exception&) {
        return {};
    }
}
void recordPendingRedoTip(SQLite::Database& db, const std::optional<PendingRedoTip>& tip) {
    if (!tip) return;
    optionalRedoUpdate(db, [&] {
        const auto hash = tip->stateHash ? *tip->stateHash : storeCheckpointContent(db, tip->state);
        SQLite::Statement record(db, "INSERT INTO adi_meta(key,value) VALUES(?,?) "
                                     "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
        record.bind(1, pendingRedoKey(tip->seq));
        record.bind(2, hash);
        record.exec();
    });
}
void finishPendingRedoTip(SQLite::Database& db, std::int64_t tip) {
    if (removeRedoHash(db, pendingRedoKey(tip)))
        optionalRedoUpdate(db, [&] { pruneCheckpointContent(db, [] {}); });
}
// A successful Undo already records the departing leaf and its state.
// Follow that leaf only when it still belongs to the requested line.
std::optional<std::int64_t> activeRedoTip(SQLite::Database& db) {
    SQLite::Statement tip(db,
        "SELECT o.seq FROM adi_meta m CROSS JOIN ops o ON o.seq=CAST(substr(m.key,length('history.pending_redo.')+1) AS INTEGER) "
        "WHERE m.key GLOB 'history.pending_redo.*' AND m.key='history.pending_redo.' || o.seq "
        "AND o.tags<>'ephemeral' AND o.op_type<>'history.root' AND NOT EXISTS("
        "SELECT 1 FROM ops c WHERE c.parent_seq=o.seq AND c.tags<>'ephemeral' AND c.op_type<>'history.root') "
        "ORDER BY o.seq DESC LIMIT 1");
    if (!tip.executeStep()) return std::nullopt;
    return tip.getColumn(0).getInt64();
}
namespace {
using Point = std::optional<std::int64_t>;
Point toward(SQLite::Database& db, Point head, Point leaf) {
    if (!leaf || head == leaf) return {};
    // UNION bounds the traversal on a damaged parent cycle. A stored root
    // is not a child of the pre-compaction null head.
    SQLite::Statement child(db,
        "WITH RECURSIVE path(seq,parent) AS ("
        "SELECT seq,parent_seq FROM ops WHERE seq=?1 AND tags<>'ephemeral' AND op_type<>'history.root' "
        "UNION SELECT o.seq,o.parent_seq FROM ops o JOIN path p ON o.seq=p.parent "
        "WHERE o.tags<>'ephemeral' AND o.op_type<>'history.root') "
        "SELECT seq FROM path WHERE parent IS ?2 LIMIT 1");
    child.bind(1, *leaf);
    if (head) child.bind(2, *head);
    else child.bind(2);
    if (!child.executeStep()) return {};
    return child.getColumn(0).getInt64();
}
Point newestChild(SQLite::Database& db, Point head) {
    SQLite::Statement child(db, "SELECT seq FROM ops WHERE parent_seq IS ? AND tags<>'ephemeral' "
                               "AND op_type<>'history.root' ORDER BY seq DESC LIMIT 1");
    if (head) child.bind(1, *head);
    else child.bind(1);
    if (!child.executeStep()) return {};
    return child.getColumn(0).getInt64();
}
} // namespace
bool isAncestorOf(SQLite::Database& db, Point ancestor, Point descendant) {
    return ancestor == descendant || toward(db, ancestor, descendant).has_value();
}
Point redoChildOf(SQLite::Database& db, Point head) {
    const auto newest = newestChild(db, head);
    if (!newest) return {};
    if (const auto child = toward(db, head, activeRedoTip(db))) return child;
    return newest;
}
Point redoTipOf(SQLite::Database& db, Point from) {
    auto next = newestChild(db, from);
    if (!next) return from;
    if (const auto tip = activeRedoTip(db); tip && isAncestorOf(db, from, tip)) return tip;
    auto remaining = db.execAndGet("SELECT COUNT(*) FROM ops").getInt64();
    while (next) {
        if (remaining-- == 0) throw std::runtime_error("the redo chain loops");
        from = next;
        next = newestChild(db, from);
    }
    return from;
}
std::int64_t keepRedoState(Store& store, std::int64_t tip, std::string_view name, std::int64_t nowUtc) {
    auto& db = store.db();
    const auto pendingKey = pendingRedoKey(tip);
    auto hash = redoStateHash(db, pendingKey);
    if (!hash) {
        // A line already open before upgrading may have no before-image. Try
        // to recover it in isolation; unrelated edits must still be allowed.
        if (!optionalRedoUpdate(db, [&] { hash = storeCheckpointContent(db, checkpointAt(store, tip)); }))
            hash.reset();
    }
    std::int64_t branch = 0;
    {
        SQLite::Statement held(db, "SELECT b.id,m.value FROM op_branches b LEFT JOIN adi_meta m "
                                   "ON m.key='history.kept_redo.'||b.id WHERE b.is_current=0 AND b.head_seq=? "
                                   "ORDER BY b.id");
        held.bind(1, tip);
        while (held.executeStep()) {
            const auto candidate = held.getColumn(0).getInt64();
            if (held.getColumn(1).isNull()) {
                if (branch == 0) branch = candidate;
            } else if (!hash || held.getColumn(1).getString() == *hash) {
                removeRedoHash(db, pendingKey);
                return candidate;
            }
        }
    }
    if (branch == 0) {
        SQLite::Statement keep(db, "INSERT INTO op_branches(name,head_seq,created_utc,is_current,created_by) "
                                   "VALUES(?,?,?,0,'system')");
        keep.bind(1, std::string(name));
        keep.bind(2, tip);
        keep.bind(3, nowUtc);
        keep.exec();
        branch = db.getLastInsertRowid();
    }
    if (hash) {
        SQLite::Statement record(db, "INSERT INTO adi_meta(key,value) VALUES(?,?)");
        record.bind(1, keptRedoKey(branch));
        record.bind(2, *hash);
        record.exec();
        removeRedoHash(db, pendingKey);
    }
    return branch;
}
std::set<std::string> historyRestoreStateHashes(SQLite::Database& db) {
    std::set<std::string> hashes;
    for (const auto& edge : restoreReferences(db)) {
        hashes.insert(edge.forward);
        hashes.insert(edge.inverse);
    }
    return hashes;
}
void copyHistoryRestoreState(SQLite::Database& source, SQLite::Database& target, const std::string& hash) {
    if (storeCheckpointContent(target, readCheckpointContent(source, hash)) != hash)
        throw std::runtime_error("recorded restore hash changed during copy");
}
void visitCheckpointState(SQLite::Database& db,const std::function<bool(Payload&)>& visitor,bool write) {
    const auto exists=[&](const char* table){SQLite::Statement query(db,"SELECT 1 FROM main.sqlite_master WHERE type='table' AND name=?");query.bind(1,table);return query.executeStep();};
    if (exists("history_state_manifests") && exists("history_state_rows"))
        visitKeptRedoStates(db, visitor, write);
    if (exists("history_roots") &&
        db.execAndGet("SELECT count(*) FROM history_roots").getInt64() != 0) {
        std::map<std::string, std::vector<std::int64_t>> roots;
        {
            SQLite::Statement rows(db, "SELECT seq,state_hash FROM history_roots ORDER BY seq");
            while (rows.executeStep())
                roots[rows.getColumn(1).getString()].push_back(rows.getColumn(0).getInt64());
        }
        for (const auto &[oldHash, seqs] : roots) {
            auto saved = readCheckpointContent(db, oldHash);
            if (!visitor(saved) || !write)
                continue;
            const auto hash = storeCheckpointContent(db, saved);
            const auto payload = encodePayload({{"state_hash", hash}});
            for (const auto seq : seqs) {
                SQLite::Statement mapping(db, "UPDATE history_roots SET state_hash=? WHERE seq=?");
                mapping.bind(1, hash);
                mapping.bind(2, seq);
                mapping.exec();
                SQLite::Statement metadata(
                    db, "UPDATE ops SET payload=? WHERE seq=? AND op_type='history.root'");
                metadata.bind(1, payload.data(), static_cast<int>(payload.size()));
                metadata.bind(2, seq);
                if (metadata.exec() != 1)
                    throw std::runtime_error("missing stored baseline during relocation");
            }
        }
        if (write) {
            SQLite::Statement current(db, "SELECT r.state_hash FROM history_checkpoint c JOIN "
                                          "history_roots r ON r.seq=c.base_seq WHERE c.id=1");
            if (!current.executeStep())
                throw std::runtime_error("missing stored current checkpoint during relocation");
            const auto hash = current.getColumn(0).getString();
            const auto bytes = encodePayload(readCheckpointContent(db, hash));
            if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
                throw std::runtime_error("relocated checkpoint exceeds SQLite blob limit");
            SQLite::Statement image(db, "UPDATE history_checkpoint SET state=? WHERE id=1");
            image.bind(1, bytes.data(), static_cast<int>(bytes.size()));
            image.exec();
            SQLite::Statement link(db,
                                   "UPDATE history_checkpoint_content SET state_hash=? WHERE id=1");
            link.bind(1, hash);
            link.exec();
        }
        return;
    }
    if(!exists("history_checkpoint"))return;
    std::optional<Payload> state;
    {SQLite::Statement row(db,"SELECT state FROM history_checkpoint WHERE id=1");if(row.executeStep()){
        const auto column=row.getColumn(0);std::vector<std::byte> bytes;
        if(column.getBytes()>0){const auto* data=static_cast<const std::byte*>(column.getBlob());bytes.assign(data,data+column.getBytes());}
        std::string error;state=decodeFromLog(bytes,error);if(!state)throw std::runtime_error("invalid checkpoint during relocation: "+error);
    }}
    if(!state || !visitor(*state) || !write)return;
    const auto bytes=encodePayload(*state);if(bytes.size()>static_cast<std::size_t>(std::numeric_limits<int>::max()))throw std::runtime_error("relocated checkpoint exceeds SQLite blob limit");
    SQLite::Statement update(db,"UPDATE history_checkpoint SET state=? WHERE id=1");update.bind(1,bytes.data(),static_cast<int>(bytes.size()));update.exec();
    if(exists("history_checkpoint_content")){
        const auto hash=storeCheckpointContent(db,*state);SQLite::Statement link(db,"INSERT INTO history_checkpoint_content(id,state_hash) VALUES(1,?) ON CONFLICT(id) DO UPDATE SET state_hash=excluded.state_hash");link.bind(1,hash);link.exec();
    }
}
void pruneCheckpointContent(SQLite::Database& db, const std::function<void()>& checkCancellation) {
    const auto restoreHashes = historyRestoreStateHashes(db);
    db.exec("DELETE FROM adi_meta AS m WHERE key GLOB 'history.pending_redo.*' AND NOT EXISTS "
            "(SELECT 1 FROM ops o WHERE o.seq=CAST(substr(m.key,length('history.pending_redo.')+1) AS INTEGER) "
            "AND o.op_type<>'history.root')");
    {
        SQLite::Statement manifests(db, "SELECT hash FROM history_state_manifests AS m WHERE NOT EXISTS "
                                       "(SELECT 1 FROM history_roots WHERE state_hash=m.hash) AND NOT EXISTS "
                                       "(SELECT 1 FROM history_checkpoint_content WHERE state_hash=m.hash) AND NOT EXISTS "
                                       "(SELECT 1 FROM op_branches b JOIN adi_meta a ON "
                                       "a.key='history.kept_redo.'||b.id WHERE a.value=m.hash) AND NOT EXISTS "
                                       "(SELECT 1 FROM adi_meta a WHERE a.key GLOB 'history.pending_redo.*' AND a.value=m.hash)");
        std::vector<std::string> unused;
        while (manifests.executeStep()) {
            checkCancellation();
            auto hash = manifests.getColumn(0).getString();
            if (!restoreHashes.contains(hash)) unused.push_back(std::move(hash));
        }
        SQLite::Statement remove(db, "DELETE FROM history_state_manifests WHERE hash=?");
        for (const auto& hash : unused) {
            checkCancellation();
            remove.reset();
            remove.bind(1, hash);
            remove.exec();
        }
    }
    std::set<std::string> needed;
    {
        SQLite::Statement manifests(db, "SELECT hash FROM history_state_manifests");
        while (manifests.executeStep()) {
            checkCancellation();
            const auto manifest = decodeObject(db, "history_state_manifests", manifests.getColumn(0).getString());
            for (const auto& table : manifest.at("tables"))
                for (const auto& hash : table.at("row_hashes"))
                    needed.insert(hash.get<std::string>());
        }
    }
    std::vector<std::string> obsolete;
    {
        SQLite::Statement rows(db, "SELECT hash FROM history_state_rows");
        while (rows.executeStep()) {
            checkCancellation();
            auto hash = rows.getColumn(0).getString();
            if (!needed.contains(hash)) obsolete.push_back(std::move(hash));
        }
    }
    SQLite::Statement remove(db, "DELETE FROM history_state_rows WHERE hash=?");
    for (const auto& hash : obsolete) {
        checkCancellation();
        remove.reset();
        remove.bind(1, hash);
        remove.exec();
    }
}
} // namespace adi::history_detail
