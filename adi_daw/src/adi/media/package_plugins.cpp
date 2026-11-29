// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/package_plugins.hpp"
#include "adi/history.hpp"
#include "adi/history_compaction.hpp"
#include "adi/history_content.hpp"
#include "adi/history_roots.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace adi::media {
namespace {
using Point = std::optional<std::int64_t>;
using PluginKey = std::tuple<std::string, std::string, std::optional<std::int64_t>>;
using Plugins = std::map<PluginKey, PackagePlugin>;

struct InventoryError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw InventoryError("plug-in inventory cancelled");
}

bool pathShaped(std::string_view value) {
    const auto lower = [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
    };
    const auto leading = value.find_first_not_of(' ');
    if (leading == std::string_view::npos) return false;
    value.remove_prefix(leading);
    constexpr std::string_view fileScheme = "file:";
    const bool fileUri = value.size() >= fileScheme.size() &&
        std::equal(fileScheme.begin(), fileScheme.end(), value.begin(),
                   [&](char expected, char actual) { return expected == lower(actual); });
    const char first = lower(value.front());
    const bool drive = value.size() >= 3 && first >= 'a' && first <= 'z' && value[1] == ':' &&
        (value[2] == '/' || value[2] == '\\');
    return value.starts_with('/') || value.find('\\') != std::string_view::npos || fileUri || drive;
}

bool controlText(std::string_view value) {
    return std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool pathMetadata(std::string_view value) {
    if (controlText(value) || pathShaped(value)) return true;
    // Some scanners return a label with a path appended. Check delimited
    // pieces as well, while keeping an ordinary separator such as "A / B".
    constexpr std::string_view delimiters = " \"'([={";
    for (auto boundary = value.find_first_of(delimiters); boundary != std::string_view::npos;
         boundary = value.find_first_of(delimiters, boundary + 1)) {
        const auto rest = value.substr(boundary + 1);
        if (rest.size() > 1 && rest[1] != ' ' && pathShaped(rest)) return true;
    }
    return false;
}

void includePlugin(Plugins& plugins, PackagePlugin value) {
    if (value.id.find_first_not_of(' ') == std::string::npos || pathShaped(value.id) || controlText(value.id) ||
        value.format.empty() || pathShaped(value.format) || controlText(value.format))
        throw InventoryError("plug-in has an invalid or file-shaped identifier");
    if (pathMetadata(value.name)) value.name.clear();
    if (pathMetadata(value.version)) value.version.clear();
    PluginKey key{value.format, value.id, value.shellId};
    plugins.try_emplace(std::move(key), std::move(value));
}

void readPluginRows(SQLite::Statement& rows, Plugins& plugins, std::stop_token stop) {
    while (rows.executeStep()) {
        checkStop(stop);
        if (rows.getColumn(0).isNull())
            throw InventoryError("device references a missing plug-in identity");
        std::optional<std::int64_t> shell;
        if (!rows.getColumn(4).isNull()) shell = rows.getColumn(4).getInt64();
        includePlugin(plugins, {rows.getColumn(0).getString(), rows.getColumn(1).getString(),
                                rows.getColumn(2).getString(), rows.getColumn(3).getString(), shell});
    }
}

Plugins readCurrent(const SQLite::Database& db, std::stop_token stop) {
    SQLite::Statement rows(db, R"sql(
        SELECT DISTINCT p.uid,p.name,p.format,p.version,p.shell_id
        FROM devices d LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id
        WHERE d.plugin_ref_id IS NOT NULL
    )sql");
    Plugins result;
    readPluginRows(rows, result, stop);
    return result;
}

// Triggers live only in the private replay image. Observe row IDs rather
// than op names, so nested rack/track captures and state restores are covered.
void observePluginChanges(SQLite::Database& db) {
    db.exec(R"sql(
        CREATE INDEX package_plugin_replay_refs ON devices(plugin_ref_id);
        CREATE TEMP TABLE package_plugin_changes(kind INTEGER, id INTEGER, PRIMARY KEY(kind, id));
        CREATE TEMP TRIGGER package_plugin_device_insert AFTER INSERT ON main.devices BEGIN
            INSERT OR IGNORE INTO package_plugin_changes VALUES (0, new.id);
        END;
        CREATE TEMP TRIGGER package_plugin_device_update AFTER UPDATE OF id,plugin_ref_id ON main.devices BEGIN
            INSERT OR IGNORE INTO package_plugin_changes VALUES (0, new.id);
        END;
        CREATE TEMP TRIGGER package_plugin_ref_insert AFTER INSERT ON main.plugin_refs BEGIN
            INSERT OR IGNORE INTO package_plugin_changes VALUES (1, new.id);
        END;
        CREATE TEMP TRIGGER package_plugin_ref_update AFTER UPDATE OF id,uid,name,format,version,shell_id ON main.plugin_refs BEGIN
            INSERT OR IGNORE INTO package_plugin_changes VALUES (1, new.id);
        END;
    )sql");
}

void readChanged(SQLite::Database& db, Plugins& plugins, std::stop_token stop) {
    SQLite::Statement rows(db, R"sql(
        WITH refs(id) AS (
            SELECT d.plugin_ref_id FROM devices d WHERE d.id IN
                (SELECT id FROM package_plugin_changes WHERE kind=0)
            UNION
            SELECT d.plugin_ref_id FROM devices d WHERE d.plugin_ref_id IN
                (SELECT id FROM package_plugin_changes WHERE kind=1))
        SELECT p.uid,p.name,p.format,p.version,p.shell_id FROM refs
        LEFT JOIN plugin_refs p ON p.id=refs.id
        WHERE refs.id IS NOT NULL
    )sql");
    readPluginRows(rows, plugins, stop);
    db.exec("DELETE FROM package_plugin_changes");
}

const Payload& namedTable(const Payload& state, std::string_view name) {
    const auto& tables = state.at("tables");
    const auto it = std::find_if(tables.begin(), tables.end(), [&](const auto& table) {
        return table.at("name").template get_ref<const std::string&>() == name;
    });
    if (it == tables.end()) throw InventoryError("retained state lacks a plug-in table");
    return *it;
}

std::size_t column(const Payload& table, std::string_view name) {
    const auto& columns = table.at("columns");
    const auto it = std::find_if(columns.begin(), columns.end(), [&](const auto& entry) {
        return entry.is_string() && entry.template get_ref<const std::string&>() == name;
    });
    if (it == columns.end()) throw InventoryError("retained state lacks a plug-in column");
    return static_cast<std::size_t>(it - columns.begin());
}

const Payload& cell(const Payload& row, std::size_t index, std::string_view type, bool nullable = false) {
    const auto& value = row.at(index);
    if (!value.is_array() || value.size() != 2 || !value.at(0).is_string())
        throw InventoryError("invalid plug-in cell in retained state");
    const auto& tag = value.at(0).get_ref<const std::string&>();
    if (tag != type && !(nullable && tag == "null" && value.at(1).is_null()))
        throw InventoryError("invalid plug-in cell in retained state");
    return value.at(1);
}

void readCheckpoint(Plugins& plugins, const Payload& state, std::stop_token stop) {
    const auto& devices = namedTable(state, "devices");
    const auto refColumn = column(devices, "plugin_ref_id");
    std::set<std::int64_t> used;
    for (const auto& row : devices.at("rows")) {
        checkStop(stop);
        const auto& ref = cell(row, refColumn, "int", true);
        if (!ref.is_null()) used.insert(ref.get<std::int64_t>());
    }
    const auto& refs = namedTable(state, "plugin_refs");
    const auto id = column(refs, "id");
    const auto format = column(refs, "format");
    const auto uid = column(refs, "uid");
    const auto name = column(refs, "name");
    const auto version = column(refs, "version");
    const auto shell = column(refs, "shell_id");
    for (const auto& row : refs.at("rows")) {
        checkStop(stop);
        if (used.erase(cell(row, id, "int").get<std::int64_t>()) == 0) continue;
        std::optional<std::int64_t> shellId;
        const auto& shellCell = cell(row, shell, "int", true);
        if (!shellCell.is_null()) shellId = shellCell.get<std::int64_t>();
        includePlugin(plugins, {cell(row, uid, "text").get<std::string>(),
                                cell(row, name, "text").get<std::string>(),
                                cell(row, format, "text").get<std::string>(),
                                cell(row, version, "text").get<std::string>(), shellId});
    }
    if (!used.empty()) throw InventoryError("retained device references a missing plug-in identity");
}

std::unique_ptr<Store> privateCopy(SQLite::Database& source, std::stop_token stop) {
    StoreError error{};
    // An empty SQLite filename is an automatically deleted temporary image,
    // allowing the backup to spill to disk instead of keeping the song in RAM.
    auto target = Store::createEmpty({}, error);
    if (!target) throw InventoryError("could not create the private plug-in history image");
    SQLite::Backup backup(target->db(), source);
    int status;
    do {
        checkStop(stop);
        status = backup.executeStep(128);
    } while (status == SQLITE_OK);
    if (status != SQLITE_DONE) throw InventoryError("could not copy the staged plug-in history revision");
    return target;
}

struct HistoryEdge {
    Point target;
    std::int64_t transaction;
    bool inverse;
};
using RetainedGraph = std::map<Point, std::vector<HistoryEdge>>;

RetainedGraph retainedGraph(const History::Timeline& timeline, std::stop_token stop) {
    std::map<std::int64_t, const History::TimelineStep*> steps;
    std::vector<Point> tips;
    for (const auto& step : timeline.steps) {
        steps.emplace(step.step.lastSeq, &step);
        if (step.onCurrentLine || !step.branchIds.empty()) tips.emplace_back(step.step.lastSeq);
    }
    for (const auto& branch : timeline.branches) tips.push_back(branch.headSeq);
    for (const auto& snapshot : timeline.snapshots) tips.push_back(snapshot.opSeq);
    if (timeline.originSeq) tips.push_back(timeline.originSeq);

    const Point implicitRoot = timeline.originSeq ? timeline.originSeq :
        timeline.baseSeq == 0 ? Point{} : Point{timeline.baseSeq};
    RetainedGraph graph;
    std::set<Point> linked;
    for (auto tip : tips) {
        // A point can outlive its dropped branch. Follow structural parents as
        // well as the steps shown on the current or saved branch menus.
        for (;;) {
            checkStop(stop);
            if (!tip) tip = implicitRoot;
            graph.try_emplace(tip);
            if (!tip || !linked.insert(tip).second) break;
            const auto step = steps.find(*tip);
            if (step == steps.end()) break;
            auto parent = step->second->parentSeq;
            if (!parent) parent = implicitRoot;
            const auto transaction = step->second->step.txnId;
            graph[tip].push_back({parent, transaction, true});
            graph[parent].push_back({tip, transaction, false});
            tip = parent;
        }
    }
    return graph;
}

void visitComponent(Store& image, const RetainedGraph& graph, Point root, std::set<Point>& visited,
                    Plugins& plugins, std::stop_token stop) {
    struct Frame {
        Point point;
        std::size_t edge = 0;
        bool rollbackOnExit = false;
    };
    auto& db = image.db();
    std::vector<Frame> stack{{root}};
    visited.insert(root);
    while (!stack.empty()) {
        checkStop(stop);
        auto& frame = stack.back();
        const auto& edges = graph.at(frame.point);
        if (frame.edge == edges.size()) {
            if (frame.rollbackOnExit)
                db.exec("ROLLBACK TO package_plugin_branch; RELEASE package_plugin_branch;");
            stack.pop_back();
            continue;
        }
        const auto& edge = edges[frame.edge++];
        if (!visited.insert(edge.target).second) continue;
        const bool hasSibling = std::any_of(edges.begin() + static_cast<std::ptrdiff_t>(frame.edge), edges.end(),
                                            [&](const auto& sibling) { return !visited.contains(sibling.target); });
        if (hasSibling) db.exec("SAVEPOINT package_plugin_branch");
        history_detail::replayRetainedEdit(image, edge.transaction, edge.inverse, stop);
        readChanged(db, plugins, stop);
        stack.push_back({edge.target, 0, hasSibling});
    }
}

Plugins readRetained(Store& image, std::stop_token stop) {
    const auto timeline = History(image).readTimeline();
    if (!timeline.error.empty()) throw InventoryError("could not read the staged plug-in history timeline");
    const auto graph = retainedGraph(timeline, stop);
    auto& db = image.db();
    observePluginChanges(db);
    SQLite::Transaction rollback(db);
    Plugins plugins;
    std::set<Point> visited;
    if (!graph.contains(timeline.headSeq))
        throw InventoryError("staged plug-in history head is missing from its graph");
    visitComponent(image, graph, timeline.headSeq, visited, plugins, stop);

    std::set<std::string> projected;
    for (const auto& branch : timeline.branches)
        if (branch.keptRedoStateHash) projected.insert(*branch.keptRedoStateHash);
    // Stored baselines form disconnected components and can have a higher seq
    // than their descendants. Seed an unvisited component only at its root.
    for (const auto& [point, edges] : graph) {
        checkStop(stop);
        if (visited.contains(point) || !point) continue;
        const auto hash = history_detail::storedRootHash(db, *point);
        if (!hash) continue;
        if (edges.empty()) {
            projected.insert(*hash);
            visited.insert(point);
            continue;
        }
        const auto state = history_detail::readCheckpointTables(db, *hash, {}, stop);
        history_detail::installCheckpoint(image, state, true);
        readChanged(db, plugins, stop);
        visitComponent(image, graph, point, visited, plugins, stop);
    }
    if (visited.size() != graph.size())
        throw InventoryError("staged plug-in history component has no baseline");
    constexpr std::array<std::string_view, 2> pluginTables{"devices", "plugin_refs"};
    for (const auto& hash : projected) {
        checkStop(stop);
        readCheckpoint(plugins, history_detail::readCheckpointTables(db, hash, pluginTables, stop), stop);
    }
    return plugins;
}
} // namespace

PackagePluginInventory packagePlugins(Store& staged, bool keepUndoHistory, std::stop_token stop) {
    try {
        checkStop(stop);
        if (staged.schemaMajor() != kSchemaMajor || staged.schemaMinor() != kSchemaMinor)
            throw InventoryError("plug-in inventory requires a current staged project");
        auto& db = staged.db();
        if (sqlite3_txn_state(db.getHandle(), nullptr) == SQLITE_TXN_WRITE)
            throw InventoryError("plug-in inventory requires a committed staged project");
        Plugins current;
        std::unique_ptr<Store> image;
        {
            std::optional<SQLite::Transaction> pin;
            if (sqlite3_get_autocommit(db.getHandle()) != 0)
                pin.emplace(db, SQLite::TransactionBehavior::DEFERRED);
            current = readCurrent(db, stop);
            if (keepUndoHistory) image = privateCopy(db, stop);
            if (pin) pin->commit();
        }
        Plugins retained;
        if (image) retained = readRetained(*image, stop);
        checkStop(stop);
        PackagePluginInventory result;
        for (auto& [key, plugin] : current) result.current.push_back(std::move(plugin));
        for (auto& [key, plugin] : retained)
            if (!current.contains(key)) result.retainedOnly.push_back(std::move(plugin));
        return result;
    } catch (const InventoryError& error) {
        return {{}, {}, error.what()};
    } catch (const std::exception&) {
        // Database/op errors may contain project-supplied text.
        return {{}, {}, stop.stop_requested() ? "plug-in inventory cancelled" :
            "could not reconstruct plug-in inventory from staged project state"};
    }
}
} // namespace adi::media
