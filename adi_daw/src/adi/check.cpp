// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/check.hpp"

#include "adi/blob.hpp"
#include "adi/device_param_ref.hpp"
#include "adi/history_compaction.hpp"
#include "adi/history_roots.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/return_send_tap.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <map>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace adi {

const char* toString(Severity s) {
    switch (s) {
        case Severity::Error:   return "error";
        case Severity::Warning: return "warning";
        case Severity::Info:    return "info";
    }
    return "?";
}

namespace {

struct Ctx {
    SQLite::Database& db;
    CheckReport& r;

    void add(Severity sev, std::string code, std::string where, std::string detail) {
        if (sev == Severity::Error) ++r.errors;
        if (sev == Severity::Warning) ++r.warnings;
        r.findings.push_back({sev, std::move(code), std::move(where), std::move(detail)});
    }
    void ran() { ++r.checksRun; }
};

/// A polymorphic reference site: a (kind, id) pair whose target table is chosen
/// at runtime, which is exactly what a FOREIGN KEY cannot express.
struct PolyRef {
    const char* table;
    const char* idOfRow;    // how to name the offending row in a message
    const char* kindCol;
    const char* idCol;
    bool idNullable;
};

// Journal targets describe the edit at its historical position. Only live
// references belong here. The journal itself is checked in checkHistory.
const PolyRef kPolyRefs[] = {
    {"routing", "id", "src_kind", "src_id", false},
    {"routing", "id", "dst_kind", "dst_id", false},
    {"automation_lanes", "id", "owner_kind", "owner_id", false},
    {"ui_view", "id", "scope_kind", "scope_id", true},
    {"extensions", "id", "scope_kind", "scope_id", true},
    {"controller_maps", "id", "target_kind", "target_id", true},
};

/// kind -> table. Anything not here is either external hardware or a scope name
/// that does not denote a row at all.
const std::map<std::string, std::string> kKindToTable = {
    {"track", "tracks"},   {"device", "devices"}, {"clip", "clips"},
    {"routing", "routing"}, {"lane", "lanes"},    {"media", "media_files"},
};

/// Kinds that deliberately name something outside the database. A failed lookup
/// for one of these is NORMAL — the project opened on different hardware, or
/// the scope is a UI concept rather than a row (SPEC §6.7).
const std::set<std::string> kNotRows = {
    "hw_in", "hw_out",   // hardware port indices on the current audio device
    "project",           // the singleton; id is meaningless
    "editor",            // a UI surface, not a row
    "",                  // no target kind
};

// --- 1. what SQLite can tell us itself -----------------------------------------

void checkSqlite(Ctx& c) {
    c.ran();
    try {
        SQLite::Statement st(c.db, "PRAGMA integrity_check");
        while (st.executeStep()) {
            const auto v = st.getColumn(0).getString();
            if (v != "ok")
                c.add(Severity::Error, "sqlite.integrity", "database", v);
        }
    } catch (const std::exception& e) {
        c.add(Severity::Error, "sqlite.integrity", "database", e.what());
    }

    c.ran();
    try {
        SQLite::Statement st(c.db, "PRAGMA foreign_key_check");
        while (st.executeStep()) {
            c.add(Severity::Error, "sqlite.foreignKey",
                  st.getColumn(0).getString() + "#" + st.getColumn(1).getString(),
                  "row violates its foreign key into " + st.getColumn(2).getString());
        }
    } catch (const std::exception& e) {
        c.add(Severity::Error, "sqlite.foreignKey", "database", e.what());
    }
}

// --- 2. the polymorphic references ----------------------------------------------

void checkPolyRefs(Ctx& c) {
    for (const auto& ref : kPolyRefs) {
        c.ran();
        try {
            SQLite::Statement st(c.db, std::string("SELECT ") + ref.idOfRow + ", " +
                                           ref.kindCol + ", " + ref.idCol + " FROM " +
                                           ref.table);
            while (st.executeStep()) {
                const auto rowId = st.getColumn(0).getInt64();
                const auto kind = st.getColumn(1).getString();
                if (st.getColumn(2).isNull()) {
                    if (!ref.idNullable)
                        c.add(Severity::Error, "ref.nullId",
                              std::string(ref.table) + "#" + std::to_string(rowId),
                              std::string(ref.idCol) + " is NULL but not nullable");
                    continue;
                }
                const auto targetId = st.getColumn(2).getInt64();

                if (kNotRows.count(kind)) continue;   // external or not a row

                const auto it = kKindToTable.find(kind);
                if (it == kKindToTable.end()) {
                    // A kind we have never heard of. Not necessarily corruption
                    // -- a newer version may have added one -- so it is a
                    // warning, in line with how unknown data is treated
                    // everywhere else (ADR-0012).
                    c.add(Severity::Warning, "ref.unknownKind",
                          std::string(ref.table) + "#" + std::to_string(rowId) + "." +
                              ref.kindCol,
                          "'" + kind + "' names no table this build knows; cannot verify");
                    continue;
                }

                SQLite::Statement look(
                    c.db, "SELECT 1 FROM \"" + it->second + "\" WHERE " +
                              (it->second == "mixer_strip" ? "track_id" : "id") + " = ?");
                look.bind(1, targetId);
                if (!look.executeStep())
                    c.add(Severity::Error, "ref.dangling",
                          std::string(ref.table) + "#" + std::to_string(rowId) + "." +
                              ref.idCol,
                          "points at " + kind + " " + std::to_string(targetId) +
                              ", which does not exist");
            }
        } catch (const std::exception& e) {
            c.add(Severity::Error, "ref.checkFailed", ref.table, e.what());
        }
    }
}

// --- 3. inside the blobs ---------------------------------------------------------

/// Parses a blob's header the way any reader must, and reports what a reader
/// would hit. This is the only check in the file that opens a BLOB, and it is
/// the only one that can: to SQL these are opaque bytes.
template <typename Rec>
void verifyStream(Ctx& c, const std::vector<std::byte>& blob, FourCC cc,
                  const std::string& where) {
    StreamReader<Rec> r(blob, cc);
    if (!r.ok()) {
        c.add(Severity::Error, "blob.malformed", where, toString(r.error()));
        return;
    }
    // ADR-0023: rec_size must be a size some writer released. StreamReader
    // already rejects anything else, so reaching here means it is fine -- but
    // an unknown TAIL is worth surfacing, because it means this file was
    // written by something newer and a save from here must round-trip the bytes.
    if (r.hasUnknownTail())
        c.add(Severity::Info, "blob.newerVersion", where,
              "records are " + std::to_string(r.recSize()) + " bytes, wider than this "
              "build's " + std::to_string(sizeof(Rec)) + "; written by a newer version");
}

std::vector<std::byte> blobOf(const SQLite::Column& col) {
    if (col.isNull()) return {};
    const auto* p = static_cast<const std::byte*>(col.getBlob());
    return {p, p + col.getBytes()};
}

void checkBlobs(Ctx& c) {
    c.ran();
    try {
        SQLite::Statement st(c.db,
            "SELECT id, clip_id, stream_kind, data FROM event_streams");
        while (st.executeStep()) {
            const auto where = "event_streams#" + std::to_string(st.getColumn(0).getInt64());
            const auto kind = st.getColumn(2).getString();
            const auto data = blobOf(st.getColumn(3));
            if (kind == "notes")
                verifyStream<NoteRecord>(c, data, FourCC::Notes, where);
            else if (kind == "cc" || kind == "pitchbend" || kind == "aftertouch")
                verifyStream<AutomationPoint>(c, data, FourCC::Controller, where);
            // Other stream kinds have no record type yet; not an error.
        }
    } catch (const std::exception& e) {
        c.add(Severity::Error, "blob.checkFailed", "event_streams", e.what());
    }

    c.ran();
    try {
        SQLite::Statement st(c.db, "SELECT id, data FROM note_expression");
        while (st.executeStep())
            verifyStream<ExpressionPoint>(
                c, blobOf(st.getColumn(1)), FourCC::Expression,
                "note_expression#" + std::to_string(st.getColumn(0).getInt64()));
    } catch (const std::exception& e) {
        c.add(Severity::Error, "blob.checkFailed", "note_expression", e.what());
    }

    c.ran();
    try {
        SQLite::Statement st(c.db, "SELECT id, data FROM automation_data");
        while (st.executeStep())
            verifyStream<AutomationPoint>(
                c, blobOf(st.getColumn(1)), FourCC::Automation,
                "automation_data#" + std::to_string(st.getColumn(0).getInt64()));
    } catch (const std::exception& e) {
        c.add(Severity::Error, "blob.checkFailed", "automation_data", e.what());
    }
}

/// A note_expression row names a note by id INSIDE another blob. Nothing in SQL
/// can check that, and an orphan means a per-note pressure curve that will never
/// be heard and never be reported.
void checkNoteExpressionTargets(Ctx& c) {
    c.ran();
    try {
        std::map<std::int64_t, std::unordered_set<std::uint64_t>> notesByClip;
        {
            SQLite::Statement st(c.db,
                "SELECT clip_id, data FROM event_streams WHERE stream_kind = 'notes'");
            while (st.executeStep()) {
                const auto clip = st.getColumn(0).getInt64();
                // Named, not a temporary: the reader holds a span into it.
                const auto bytes = blobOf(st.getColumn(1));
                StreamReader<NoteRecord> r(bytes, FourCC::Notes);
                if (!r.ok()) continue;   // already reported by checkBlobs
                for (std::uint32_t i = 0; i < r.count(); ++i)
                    if (auto n = r.at(i)) notesByClip[clip].insert(n->note_id);
            }
        }
        SQLite::Statement st(c.db,
            "SELECT id, clip_id, note_id, dimension FROM note_expression");
        while (st.executeStep()) {
            const auto id = st.getColumn(0).getInt64();
            const auto clip = st.getColumn(1).getInt64();
            const auto note = static_cast<std::uint64_t>(st.getColumn(2).getInt64());
            const auto found = notesByClip.find(clip);
            if (found == notesByClip.end() || !found->second.count(note))
                c.add(Severity::Error, "expression.orphan",
                      "note_expression#" + std::to_string(id),
                      "expression for note " + std::to_string(note) + " in clip " +
                          std::to_string(clip) + ", which has no such note");
        }
    } catch (const std::exception& e) {
        c.add(Severity::Error, "expression.checkFailed", "note_expression", e.what());
    }
}

// --- 4. the history tree ----------------------------------------------------------

void checkHistory(Ctx& c) {
    c.ran();
    try {
        if (c.db.execAndGet("PRAGMA user_version").getInt() >= 1019) {
            SQLite::Statement checkpoint(
                c.db, "SELECT c.base_seq,c.state,o.seq,o.parent_seq,o.inverse FROM "
                      "history_checkpoint c LEFT JOIN ops o ON o.seq=c.base_seq WHERE c.id=1");
            if (checkpoint.executeStep()) {
                std::string error;
                const auto state = decodeFromLog(blobOf(checkpoint.getColumn(1)), error);
                if (checkpoint.getColumn(2).isNull() || !checkpoint.getColumn(3).isNull() ||
                    !checkpoint.getColumn(4).isNull() || !state || !state->is_object() ||
                    state->value("format", 0) != 1 || !state->contains("tables") ||
                    !state->at("tables").is_array())
                    c.add(Severity::Error, "history.checkpoint", "history_checkpoint",
                          "invalid retained root or checkpoint envelope");
            }
        }
    } catch (const std::exception &error) {
        c.add(Severity::Error, "history.checkpoint", "history_checkpoint", error.what());
    }

    c.ran();
    try {
        const int userVersion = c.db.execAndGet("PRAGMA user_version").getInt();
        if (userVersion >= 1021 &&
            history_detail::hasStoredRoots(c.db)) {
            SQLite::Statement unmapped(c.db,
                                       "SELECT o.seq FROM ops o LEFT JOIN history_roots r ON "
                                       "r.seq=o.seq WHERE (o.op_type='history.root')<>(r.seq IS "
                                       "NOT NULL) OR (r.seq IS NOT NULL AND o.tags='ephemeral')");
            if (unmapped.executeStep())
                throw std::runtime_error("history baseline mapping mismatch");
            SQLite::Statement roots(c.db, "SELECT seq,state_hash FROM history_roots");
            while (roots.executeStep()) {
                const auto seq = roots.getColumn(0).getInt64();
                if (history_detail::rootForPoint(c.db, seq) != seq)
                    throw std::runtime_error("invalid stored baseline");
                (void)history_detail::readCheckpointContent(c.db, roots.getColumn(1).getString());
            }
            SQLite::Statement heads(
                c.db,
                "SELECT head_seq FROM op_branches b WHERE NOT EXISTS(SELECT 1 FROM adi_meta "
                "WHERE key='history.dropped_branch.' || b.id) UNION SELECT op_seq FROM history_snapshots");
            while (heads.executeStep()) {
                if (heads.getColumn(0).isNull())
                    throw std::runtime_error("stored history has null point");
                (void)history_detail::rootForPoint(c.db, heads.getColumn(0).getInt64());
            }
            SQLite::Statement current(
                c.db, "SELECT c.state,h.state_hash,c.base_seq,r.state_hash FROM history_checkpoint "
                      "c JOIN history_checkpoint_content h ON h.id=c.id LEFT JOIN history_roots r "
                      "ON r.seq=c.base_seq WHERE c.id=1");
            if (!current.executeStep())
                throw std::runtime_error("missing stored checkpoint compatibility image");
            SQLite::Statement head(c.db, "SELECT head_seq FROM op_branches WHERE is_current=1");
            if (!head.executeStep() || head.getColumn(0).isNull() ||
                current.getColumn(3).isNull() ||
                current.getColumn(1).getString() != current.getColumn(3).getString() ||
                history_detail::rootForPoint(c.db, head.getColumn(0).getInt64()) !=
                    current.getColumn(2).getInt64())
                throw std::runtime_error("stored checkpoint does not match current baseline");
            std::string error;
            const auto legacy = decodeFromLog(blobOf(current.getColumn(0)), error);
            if (!legacy || *legacy != history_detail::readCheckpointContent(
                                          c.db, current.getColumn(1).getString()))
                throw std::runtime_error("stored checkpoint compatibility image mismatch");
        }
    } catch (const std::exception &error) {
        c.add(Severity::Error, "history.storedState", "history_roots", error.what());
    }

    c.ran();
    try {
        const auto current =
            c.db.execAndGet("SELECT COUNT(*) FROM op_branches WHERE is_current = 1").getInt();
        if (current != 1)
            c.add(Severity::Error, "history.currentBranch", "op_branches",
                  std::to_string(current) + " branches claim to be current; exactly one "
                  "must be (ADR-0026)");
    } catch (const std::exception& e) {
        c.add(Severity::Error, "history.checkFailed", "op_branches", e.what());
    }

    c.ran();
    try {
        SQLite::Statement st(c.db,
            "SELECT b.id, b.head_seq FROM op_branches b WHERE b.head_seq IS NOT NULL "
            "AND NOT EXISTS (SELECT 1 FROM ops o WHERE o.seq = b.head_seq)");
        while (st.executeStep())
            c.add(Severity::Error, "history.danglingHead",
                  "op_branches#" + std::to_string(st.getColumn(0).getInt64()),
                  "head_seq " + std::to_string(st.getColumn(1).getInt64()) +
                      " names no op");
    } catch (const std::exception& e) {
        c.add(Severity::Error, "history.checkFailed", "op_branches", e.what());
    }

    // Ephemeral ops are outside the tree by construction (ADR-0030). One with a
    // parent means something wrote it by hand, and undo would then walk into it.
    c.ran();
    try {
        SQLite::Statement st(c.db,
            "SELECT seq FROM ops WHERE tags = 'ephemeral' AND parent_seq IS NOT NULL");
        while (st.executeStep())
            c.add(Severity::Error, "history.ephemeralInTree",
                  "ops#" + std::to_string(st.getColumn(0).getInt64()),
                  "an ephemeral op has a parent_seq; it must be outside the undo tree");
    } catch (const std::exception& e) {
        c.add(Severity::Error, "history.checkFailed", "ops", e.what());
    }

    // A cycle in parent_seq would make undo loop forever. Walk every chain with
    // a visited set rather than trusting that inserts were always well-ordered.
    c.ran();
    try {
        std::map<std::int64_t, std::int64_t> parent;
        SQLite::Statement st(c.db,
            "SELECT seq, parent_seq FROM ops WHERE parent_seq IS NOT NULL");
        while (st.executeStep())
            parent[st.getColumn(0).getInt64()] = st.getColumn(1).getInt64();

        for (const auto& [seq, _] : parent) {
            std::unordered_set<std::int64_t> seen{seq};
            auto cur = seq;
            while (true) {
                const auto it = parent.find(cur);
                if (it == parent.end()) break;
                cur = it->second;
                if (!seen.insert(cur).second) {
                    c.add(Severity::Error, "history.cycle",
                          "ops#" + std::to_string(seq),
                          "the parent chain from this op loops; undo would not terminate");
                    break;
                }
            }
        }
    } catch (const std::exception& e) {
        c.add(Severity::Error, "history.checkFailed", "ops", e.what());
    }
}

// --- 5. project structure, time and media ----------------------------------------

void checkCycles(Ctx& c, const char* sql, const char* table, const char* code,
                 const char* detail) {
    c.ran();
    try {
        struct Node {
            std::size_t incoming = 0;
            std::vector<std::int64_t> outputs;
        };
        std::map<std::int64_t, Node> nodes;
        SQLite::Statement st(c.db, sql);
        while (st.executeStep()) {
            const auto src = st.getColumn(0).getInt64();
            const auto dst = st.getColumn(1).getInt64();
            nodes[src].outputs.push_back(dst);
            ++nodes[dst].incoming;
        }

        std::vector<Node*> ready;
        for (auto& [id, node] : nodes) {
            if (node.incoming == 0) ready.push_back(&node);
        }
        std::size_t visited = 0;
        while (!ready.empty()) {
            const auto* node = ready.back();
            ready.pop_back();
            ++visited;
            for (const auto dst : node->outputs) {
                auto& target = nodes.at(dst);
                if (--target.incoming == 0) ready.push_back(&target);
            }
        }
        if (visited != nodes.size()) c.add(Severity::Error, code, table, detail);
    } catch (const std::exception& e) {
        c.add(Severity::Error, "graph.checkFailed", table, e.what());
    }
}

void checkProjectStructure(Ctx& c) {
    checkCycles(c, "SELECT id, parent_id FROM tracks WHERE parent_id IS NOT NULL",
                "tracks", "track.parentCycle", "track parent links contain a cycle");

    // Match the planner's main edges, including ADR-0065's implicit output to
    // a parent or the first master when there is no usable explicit main row,
    // and suppressing both explicit and default main edges for tracks whose
    // track_outputs mode is sends_only or ext_out (plan.cpp).
    const char* mainCycleSql = c.db.tableExists("track_outputs") ? R"sql(
        WITH output_override AS (
            SELECT track_id FROM track_outputs
            WHERE (mode = 'sends_only' AND output_ref IS NULL)
               OR (mode = 'ext_out' AND output_ref IS NOT NULL AND instr(output_ref, char(0)) = 0 AND (
                   (output_ref GLOB 'ext:stereo:[1-9]*' AND substr(output_ref, 12) NOT GLOB '*[^0-9]*') OR
                   (output_ref GLOB 'ext:mono:[1-9]*' AND substr(output_ref, 10) NOT GLOB '*[^0-9]*')
               ))
        ), main_output AS (
            SELECT r.src_id, r.dst_id FROM routing r
            JOIN tracks src ON src.id = r.src_id
            JOIN tracks dst ON dst.id = r.dst_id
            WHERE r.kind = 'main' AND r.enabled <> 0
              AND r.src_kind = 'track' AND r.dst_kind = 'track'
              AND NOT EXISTS (SELECT 1 FROM output_override o WHERE o.track_id = r.src_id)
        ), defaults AS (
            SELECT t.id, COALESCE(t.parent_id, (SELECT MIN(id) FROM tracks
                                              WHERE kind = 'master')) AS dst_id
            FROM tracks t WHERE t.kind NOT IN ('master', 'vca')
            AND NOT EXISTS (SELECT 1 FROM output_override o WHERE o.track_id = t.id)
            AND NOT EXISTS (SELECT 1 FROM main_output m WHERE m.src_id = t.id)
        )
        SELECT src_id, dst_id FROM main_output
        UNION ALL
        SELECT id, dst_id FROM defaults WHERE dst_id IS NOT NULL
    )sql" : R"sql(
        WITH main_output AS (
            SELECT r.src_id, r.dst_id FROM routing r
            JOIN tracks src ON src.id = r.src_id
            JOIN tracks dst ON dst.id = r.dst_id
            WHERE r.kind = 'main' AND r.enabled <> 0
              AND r.src_kind = 'track' AND r.dst_kind = 'track'
        ), defaults AS (
            SELECT t.id, COALESCE(t.parent_id, (SELECT MIN(id) FROM tracks
                                              WHERE kind = 'master')) AS dst_id
            FROM tracks t WHERE t.kind NOT IN ('master', 'vca')
            AND NOT EXISTS (SELECT 1 FROM main_output m WHERE m.src_id = t.id)
        )
        SELECT src_id, dst_id FROM main_output
        UNION ALL
        SELECT id, dst_id FROM defaults WHERE dst_id IS NOT NULL
    )sql";
    checkCycles(c, mainCycleSql, "routing", "routing.mainCycle", "main track outputs contain a cycle");
}

void checkTimeBase(Ctx& c) {
    // SPEC §4.1: an object populates exactly the column matching its time_base.
    //
    // `clips` has a CHECK covering HALF of it -- `time_base = 1 OR pos_ns IS
    // NULL` stops a musical-time clip carrying a nanosecond position. It says
    // nothing about a clip with NO position at all, which is equally invalid and
    // equally silent. `markers` has the full constraint; `clips` does not, and
    // the gap is only visible from here.
    c.ran();
    try {
        SQLite::Statement st(c.db,
            "SELECT id, time_base, pos_ticks, pos_ns FROM clips "
            "WHERE (time_base = 0 AND (pos_ticks IS NULL OR pos_ns IS NOT NULL)) "
            "   OR (time_base = 1 AND (pos_ns IS NULL OR pos_ticks IS NOT NULL))");
        while (st.executeStep())
            c.add(Severity::Error, "time.baseMismatch",
                  "clips#" + std::to_string(st.getColumn(0).getInt64()),
                  "time_base is " + std::to_string(st.getColumn(1).getInt()) +
                      " but the wrong position column is set (SPEC 4.1)");
    } catch (const std::exception& e) {
        c.add(Severity::Error, "time.checkFailed", "clips", e.what());
    }

    c.ran();
    try {
        SQLite::Statement st(c.db,
            "SELECT id, time_base FROM clips "
            "WHERE (time_base = 0 AND (length_ticks IS NULL OR length_ticks < 0)) "
            "   OR (time_base = 1 AND (length_ns IS NULL OR length_ns < 0))");
        while (st.executeStep())
            c.add(Severity::Error, "time.clipLength",
                  "clips#" + std::to_string(st.getColumn(0).getInt64()),
                  std::string(st.getColumn(1).getInt() == 0 ? "length_ticks" : "length_ns") +
                      " is missing or negative");
    } catch (const std::exception& e) {
        c.add(Severity::Error, "time.checkFailed", "clips", e.what());
    }

    // A project with no tempo at tick 0 has no defined tempo before its first
    // event. Legal SQL, meaningless music.
    c.ran();
    try {
        const auto any = c.db.execAndGet("SELECT COUNT(*) FROM tempo_map").getInt();
        const auto atZero =
            c.db.execAndGet("SELECT COUNT(*) FROM tempo_map WHERE pos_ticks = 0").getInt();
        if (any > 0 && atZero == 0)
            c.add(Severity::Warning, "time.noInitialTempo", "tempo_map",
                  "there are tempo events but none at tick 0, so the tempo before the "
                  "first one is undefined");
    } catch (const std::exception& e) {
        c.add(Severity::Error, "time.checkFailed", "tempo_map", e.what());
    }
}

void checkMedia(Ctx& c) {
    c.ran();
    try {
        SQLite::Statement st(c.db,
            "SELECT m.id, m.embedded, (SELECT COUNT(*) FROM media_blobs b "
            "  WHERE b.media_id = m.id) FROM media_files m");
        while (st.executeStep()) {
            const auto id = st.getColumn(0).getInt64();
            const bool embedded = st.getColumn(1).getInt() != 0;
            const auto chunks = st.getColumn(2).getInt();
            // ADR-0127 / ADR-0136: media is never embedded. A 1.1 file cannot
            // hold any (the schema's triggers refuse it), so this finds 1.0
            // files, and a 1.1 file whose triggers someone dropped.
            if (embedded || chunks > 0)
                c.add(Severity::Error, "media.embedded",
                      "media_files#" + std::to_string(id),
                      std::string(embedded ? "marked embedded" : "not marked embedded") +
                          " with " + std::to_string(chunks) +
                          " blob chunk(s); media is never embedded (ADR-0127): "
                          "extract it to the project's audio/ folder");
        }
    } catch (const std::exception& e) {
        c.add(Severity::Error, "media.checkFailed", "media_files", e.what());
    }
}

// --- 6. remarks (ADR-0131) ---------------------------------------------------------

/// A remark whose track, clip or device is gone. A WARNING, not an error:
/// deleting the object is an ordinary edit and undoing it re-anchors the remark,
/// so the orphan is expected state between the two -- but a user who never
/// undoes should be told their note now points at nothing.
void checkRemarks(Ctx& c) {
    c.ran();
    try {
        // A 1.0 or 1.1 file has no remarks table (schema 1.2). Nothing to check.
        if (c.db.execAndGet("SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' "
                            "AND name = 'remarks'").getInt() == 0)
            return;
        // Only the kinds 1.2 defines. A kind a newer minor adds is its business,
        // and "no longer exists" would be a false statement about it.
        SQLite::Statement st(c.db,
            "SELECT r.id, r.target_kind, r.target_id FROM remarks r "
            "WHERE r.target_kind IN ('track','clip','device') AND NOT ("
            "  (r.target_kind = 'track'  AND EXISTS (SELECT 1 FROM tracks  WHERE id = r.target_id)) OR "
            "  (r.target_kind = 'clip'   AND EXISTS (SELECT 1 FROM clips   WHERE id = r.target_id)) OR "
            "  (r.target_kind = 'device' AND EXISTS (SELECT 1 FROM devices WHERE id = r.target_id)))");
        while (st.executeStep())
            c.add(Severity::Warning, "remark.danglingTarget",
                  "remarks#" + std::to_string(st.getColumn(0).getInt64()),
                  "anchored to " + st.getColumn(1).getString() + " " +
                      std::to_string(st.getColumn(2).getInt64()) +
                      ", which no longer exists");
    } catch (const std::exception& e) {
        c.add(Severity::Error, "remark.checkFailed", "remarks", e.what());
    }
}

void checkSendScopes(Ctx& c) {
    c.ran();
    try {
        SQLite::Statement sends(c.db,
            "SELECT id,src_id,dst_id FROM routing WHERE kind='send' AND src_kind='track' AND dst_kind='track'");
        while (sends.executeStep()) {
            if (!allowedSendToGroupedReturn(c.db, sends.getColumn(1).getInt64(), sends.getColumn(2).getInt64()))
                c.add(Severity::Error, "route.groupReturnScope",
                      "routing#" + std::to_string(sends.getColumn(0).getInt64()),
                      "send originates outside the group that owns its return");
        }
    } catch (const std::exception& exception) {
        c.add(Severity::Error, "route.groupReturnCheckFailed", "routing", exception.what());
    }
}

void checkAutomationLanes(Ctx& c) {
    c.ran();
    try {
        SQLite::Statement st(
            c.db,
            "SELECT id, param_ref, value_domain FROM automation_lanes WHERE owner_kind = 'device' ORDER BY id");
        while (st.executeStep()) {
            const auto id = st.getColumn(0).getInt64();
            const auto ref = st.getColumn(1).getString();
            std::uint32_t paramId = 0;
            bool canonical = false;
            if (ref == kDeviceActivatorParamRef) {
                if (st.getColumn(2).getString() != "enum")
                    c.add(Severity::Warning, "automation.paramRef",
                          "automation_lanes#" + std::to_string(id) + ".param_ref",
                          "Device Activator requires an enum lane; not played");
                continue;
            }
            const bool parsed = parseDeviceParamRef(ref, paramId, &canonical);
            if (parsed && canonical) continue;
            const std::string detail = parsed
                ? "device param_ref '" + ref + "' is not canonical decimal (SPEC 6.3.3); played as parameter " +
                      std::to_string(paramId)
                : "device param_ref '" + ref + "' is not a canonical decimal parameter id (SPEC 6.3.3); not played";
            c.add(Severity::Warning, "automation.paramRef",
                  "automation_lanes#" + std::to_string(id) + ".param_ref", detail);
        }
    } catch (const std::exception& e) {
        c.add(Severity::Error, "automation.checkFailed", "automation_lanes", e.what());
    }
}

}  // namespace

CheckReport checkProject(const Store& s, bool verifyMediaFiles) {
    CheckReport r;
    Ctx c{const_cast<SQLite::Database&>(s.db()), r};
    checkSqlite(c);
    checkPolyRefs(c);
    checkSendScopes(c);
    checkAutomationLanes(c);
    checkBlobs(c);
    checkNoteExpressionTargets(c);
    checkHistory(c);
    checkProjectStructure(c);
    checkTimeBase(c);
    checkMedia(c);
    if (verifyMediaFiles) {
        c.ran();
        try {
            SQLite::Statement rows(c.db, "SELECT id FROM media_files WHERE embedded=0 ORDER BY id");
            while (rows.executeStep()) {
                const auto id = rows.getColumn(0).getInt64();
                std::string error;
                if (media::resolveMedia(media::projectFolder(s), media::mediaRow(c.db, id), error).empty())
                    c.add(Severity::Error, "media.unresolved", "media_files#" + std::to_string(id), error);
            }
            for (const auto& path : mediaUsedInPlace(s))
                c.add(Severity::Info, "media.inPlace", "media_files", "Used in place: " + path);
        } catch (const std::exception& e) { c.add(Severity::Error, "media.checkFailed", "media_files", e.what()); }
    }
    checkRemarks(c);
    return r;
}

}  // namespace adi
