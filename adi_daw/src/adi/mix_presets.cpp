// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix_presets.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/mix_function_edit.hpp"
#include "adi/op_transaction_resources_detail.hpp"
#include "adi/row_capture.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <span>
#include <sqlite3.h>
#include <stdexcept>

namespace adi::mix {
namespace {
constexpr std::size_t byteBudget = 64u * 1024u * 1024u;
void require(bool yes, const char *why) {
    if (!yes)
        throw std::runtime_error(why);
}
bool validId(const std::string &id) {
    std::uint32_t value = 0;
    const auto result = std::from_chars(id.data(), id.data() + id.size(), value);
    return !id.empty() && result.ec == std::errc{} && result.ptr == id.data() + id.size() &&
           std::to_string(value) == id;
}
std::string identity(Store &store) { return media::pathUtf8(store.path()); }
struct Read {
    std::optional<SQLite::Transaction> transaction;
    explicit Read(SQLite::Database &db) {
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            transaction.emplace(db, SQLite::TransactionBehavior::DEFERRED);
    }
};
struct Native {
    std::int64_t id, chain;
    Function kind;
};
struct Builder {
    Store &store;
    PreparedPresetLoad result;
    OpTransactionInputs inputs;
    std::set<std::pair<std::string, std::int64_t>> captured;
    explicit Builder(Store &s) : store(s) {
        require(!audio::onAudioThread, "preset preparation belongs off audio");
        require(!store.readOnly(), "project is read-only");
        result.sourceFile = identity(store);
        result.options.expectHead.emplace(OpJournal(store).headSeq());
    }
    void row(const char *table, std::int64_t id) {
        if (captured.emplace(table, id).second)
            inputs.rowGuards.push_back(
                {table, {{"id", id}}, detail::captureRow(store.db(), table, "id", id)});
    }
    void rows(const char *table, Payload selector) {
        inputs.rowSetGuards.push_back(
            {table, selector, detail::captureGuardRows(store, table, selector)});
    }
    void op(std::string type, Payload payload, std::int64_t id, const char *label) {
        OpRequest request;
        request.opType = std::move(type);
        request.payload = std::move(payload);
        request.targetKind = "device";
        request.targetId = id;
        request.label = label;
        result.requests.push_back(std::move(request));
    }
    std::vector<Native> natives(std::int64_t track) {
        row("tracks", track);
        require(detail::captureRow(store.db(), "tracks", "id", track).has_value(),
                "channel is missing");
        rows("device_chains", {{"track_id", track}});
        SQLite::Statement chains(
            store.db(),
            "WITH RECURSIVE c(id) AS ("
            "SELECT id FROM device_chains WHERE track_id=? AND parent_device_id IS NULL "
            "UNION SELECT child.id FROM device_chains child JOIN devices d ON "
            "d.id=child.parent_device_id "
            "JOIN c ON c.id=d.chain_id) SELECT id FROM c ORDER BY id");
        chains.bind(1, track);
        std::vector<Native> found;
        std::set<Function> seen;
        while (chains.executeStep()) {
            const auto chain = chains.getColumn(0).getInt64();
            row("device_chains", chain);
            rows("devices", {{"chain_id", chain}});
            SQLite::Statement devices(store.db(),
                                      "SELECT d.id,p.id,p.format,p.uid,d.is_rack FROM devices d "
                                      "LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE "
                                      "d.chain_id=? ORDER BY d.ord,d.id");
            devices.bind(1, chain);
            while (devices.executeStep()) {
                const auto id = devices.getColumn(0).getInt64();
                rows("device_chains", {{"parent_device_id", id}});
                if (devices.getColumn(1).isNull())
                    continue;
                const auto *info = functionForReference(devices.getColumn(2).getString(),
                                                        devices.getColumn(3).getString());
                if (!info)
                    continue;
                require(devices.getColumn(4).getInt() == 0,
                        "a rack cannot be a native preset function");
                require(seen.insert(info->kind).second,
                        "channel has duplicate native function kinds");
                row("plugin_refs", devices.getColumn(1).getInt64());
                found.push_back({id, chain, info->kind});
            }
        }
        return found;
    }
    std::string blob(const std::vector<std::uint8_t> &bytes) {
        const auto view = std::as_bytes(std::span(bytes));
        const auto hash = media::blake3Bytes(view);
        require(static_cast<bool>(hash), "preset state could not be hashed");
        if (std::none_of(inputs.stateBlobs.begin(), inputs.stateBlobs.end(),
                         [&](const auto &b) { return b.hash == hash.hex; }))
            inputs.stateBlobs.push_back({hash.hex, {view.begin(), view.end()}});
        return hash.hex;
    }
    void openers(std::int64_t id, const FunctionPreset *baseline, const char *label) {
        if (!baseline)
            return;
        std::string error;
        if (!validatePreset(*baseline, error))
            throw std::runtime_error(error);
        row("devices", id);
        rows("plugin_state", {{"device_id", id}});
        for (const auto &[role, bytes] : baseline->states) {
            SQLite::Statement q(store.db(),
                                "SELECT 1 FROM plugin_state WHERE device_id=? AND stream_role=?");
            q.bind(1, id);
            q.bind(2, role);
            if (!q.executeStep())
                op("device.loadState", {{"dev", id}, {"role", role}, {"hash", blob(bytes)}}, id,
                   label);
        }
    }
    void settings(std::int64_t id, const FunctionPreset &preset, bool existing, const char *label,
                  const FunctionPreset *baseline = nullptr, std::optional<std::string> name = {}) {
        openers(id, baseline, label);
        std::set<std::string> mirrored;
        if (existing) {
            row("devices", id);
            const auto device = detail::captureRow(store.db(), "devices", "id", id);
            require(device.has_value(), "preset target disappeared");
            if (name && device->at("preset_name") != *name)
                op("device.setPreset", {{"dev", id}, {"preset", *name}}, id, label);
            if (preset.enabled && device->at("enabled").get<int>() != (*preset.enabled ? 1 : 0))
                op("device.setEnabled", {{"id", id}, {"enabled", *preset.enabled}}, id, label);
            rows("plugin_params", {{"device_id", id}});
            rows("plugin_state", {{"device_id", id}});
            SQLite::Statement params(
                store.db(),
                "SELECT param_id FROM plugin_params WHERE device_id=? ORDER BY param_id");
            params.bind(1, id);
            while (params.executeStep()) {
                const auto key = params.getColumn(0).getString();
                mirrored.insert(key);
                if (!preset.parameters.contains(key))
                    op("device.setParam", {{"dev", id}, {"param", key}, {"norm", nullptr}}, id,
                       label);
            }
            SQLite::Statement roles(
                store.db(),
                "SELECT stream_role FROM plugin_state WHERE device_id=? ORDER BY stream_role");
            roles.bind(1, id);
            while (roles.executeStep()) {
                const auto role = roles.getColumn(0).getString();
                if (!preset.states.contains(role))
                    op("device.loadState", {{"dev", id}, {"role", role}, {"hash", nullptr}}, id,
                       label);
            }
        }
        for (const auto &[role, bytes] : preset.states) {
            op("device.loadState", {{"dev", id}, {"role", role}, {"hash", blob(bytes)}}, id, label);
        }
        for (const auto &[key, normalized] : preset.parameters)
            // Full native chunks carry their exact physical values. Reconcile
            // existing row mirrors only, avoiding a lossy normalized round trip
            // and redundant asynchronous configuration setters on fresh loads.
            if (preset.states.empty() || mirrored.contains(key)) {
                if (preset.states.empty() && baseline && !mirrored.contains(key)) {
                    const auto old = baseline->parameters.find(key);
                    require(old != baseline->parameters.end(),
                            "preset baseline omitted a parameter");
                    op("device.setParam", {{"dev", id}, {"param", key}, {"norm", old->second}}, id,
                       label);
                }
                op("device.setParam", {{"dev", id}, {"param", key}, {"norm", normalized}}, id,
                   label);
            }
    }
    PreparedPresetLoad finish() {
        if (!result.requests.empty()) {
            const auto packet =
                CapturedTransactionAccess::seal(appliedSource(store), *result.options.expectHead,
                                                result.requests, std::move(inputs));
            for (auto &request : result.requests)
                request.capturedTransaction = packet;
        }
        result.ok = true;
        return std::move(result);
    }
};
} // namespace
bool validatePreset(const FunctionPreset &preset, std::string &error) {
    error.clear();
    if (!functionInfo(preset.kind)) {
        error = "unknown native function";
        return false;
    }
    if (preset.parameters.empty() && preset.states.empty()) {
        error = "function preset has no authored settings";
        return false;
    }
    if (preset.parameters.size() > 65536 || preset.states.size() > 16) {
        error = "preset resource count is excessive";
        return false;
    }
    std::size_t total = 0;
    for (const auto &[id, value] : preset.parameters)
        if (!validId(id) || !std::isfinite(value) || value < 0 || value > 1) {
            error = "preset has an invalid normalized parameter";
            return false;
        }
    for (const auto &[role, bytes] : preset.states) {
        if (role.empty() || role.size() > 64 || role.find('\0') != std::string::npos ||
            bytes.size() > byteBudget - total) {
            error = "preset state is invalid or excessive";
            return false;
        }
        total += bytes.size();
    }
    return true;
}
bool validatePreset(const MixSetPreset &preset, std::string &error) {
    error.clear();
    std::set<Function> kinds;
    std::size_t total = 0;
    if (preset.functions.size() > functionCatalog().size()) {
        error = "too many native functions";
        return false;
    }
    for (const auto &function : preset.functions) {
        if (!kinds.insert(function.kind).second) {
            error = "duplicate native function";
            return false;
        }
        if (!validatePreset(function, error))
            return false;
        for (const auto &[role, bytes] : function.states) {
            (void)role;
            if (bytes.size() > byteBudget - total) {
                error = "Mix Set state is excessive";
                return false;
            }
            total += bytes.size();
        }
    }
    return true;
}
PreparedPresetLoad prepareFunctionPreset(Store &store, std::int64_t device,
                                         const FunctionPreset &preset,
                                         const FunctionPreset *baseline,
                                         std::optional<std::string> presetName) {
    PreparedPresetLoad failed;
    if (audio::onAudioThread) {
        failed.error = "preset preparation belongs off audio";
        return failed;
    }
    try {
        if (!validatePreset(preset, failed.error))
            return failed;
        Read read(store.db());
        Builder builder(store);
        SQLite::Statement target(store.db(),
                                 "SELECT p.format,p.uid,p.id,d.is_rack FROM devices d JOIN "
                                 "plugin_refs p ON p.id=d.plugin_ref_id WHERE d.id=?");
        target.bind(1, device);
        require(target.executeStep(), "preset target is missing");
        const auto *info =
            functionForReference(target.getColumn(0).getString(), target.getColumn(1).getString());
        require(info && info->kind == preset.kind, "preset is for a different native function");
        require(target.getColumn(3).getInt() == 0, "a rack cannot be a native preset function");
        builder.row("plugin_refs", target.getColumn(2).getInt64());
        require(!baseline || baseline->kind == preset.kind, "preset baseline has a different kind");
        builder.settings(device, preset, true, "Load Function Preset", baseline, std::move(presetName));
        return builder.finish();
    } catch (const std::exception &e) {
        failed.error = e.what();
    }
    return failed;
}
PreparedPresetLoad prepareMixSetPreset(Store &store, std::int64_t track, const MixSetPreset &preset,
                                       std::span<const PresetBaseline> baselines,
                                       std::int64_t retainedDeviceId) {
    PreparedPresetLoad failed;
    if (audio::onAudioThread) {
        failed.error = "preset preparation belongs off audio";
        return failed;
    }
    try {
        if (!validatePreset(preset, failed.error))
            return failed;
        Read read(store.db());
        Builder builder(store);
        const auto existing = builder.natives(track);
        const auto baselineFor = [&](const Native &n) -> const FunctionPreset * {
            const auto b = std::find_if(baselines.begin(), baselines.end(),
                                        [&](const auto &p) { return p.device == n.id; });
            if (b == baselines.end())
                return nullptr;
            require(b->image.kind == n.kind, "preset baseline has a different kind");
            return &b->image;
        };
        std::set<Function> wanted;
        for (const auto &entry : preset.functions)
            wanted.insert(entry.kind);
        for (const auto &old : existing)
            if (!wanted.contains(old.kind)) {
                builder.openers(old.id, baselineFor(old), "Load Mix Set");
                builder.op("device.remove", {{"id", old.id}}, old.id, "Load Mix Set");
            }
        // Matching functions keep exact identity/position. Missing insertion is
        // staged by the existing authority; combine its virtual tail below.
        RowIds ids(store.db());
        ids.reserve("devices", retainedDeviceId);
        std::int64_t chain = 0;
        struct Ordered {
            std::int64_t id, ord;
            const FunctionInfo *info;
        };
        std::vector<Ordered> order;
        bool haveOrder = false, createdChain = false, added = false;
        static constexpr std::array defaultOrder{Function::Gate, Function::Eq, Function::Compressor,
                                                 Function::Deesser, Function::Limiter};
        for (auto kindIt = defaultOrder.begin(); kindIt != defaultOrder.end(); ++kindIt) {
            const auto &info = *functionInfo(*kindIt);
            const auto entry = std::find_if(preset.functions.begin(), preset.functions.end(),
                                            [&](const auto &p) { return p.kind == info.kind; });
            if (entry == preset.functions.end())
                continue;
            const auto old = std::find_if(existing.begin(), existing.end(),
                                          [&](const auto &n) { return n.kind == info.kind; });
            if (old != existing.end()) {
                builder.settings(old->id, *entry, true, "Load Mix Set", baselineFor(*old), std::string{});
                continue;
            }
            auto insertion = prepareFunctionInsert(store, info.kind, track, true);
            require(insertion.ok, insertion.error.c_str());
            const auto id = ids.next("devices");
            builder.row("devices", id);
            if (!haveOrder) {
                chain = insertion.chainId;
                for (const auto &request : insertion.requests)
                    if (request.opType == "chain.create") {
                        auto create = request;
                        create.label = "Load Mix Set";
                        builder.row("device_chains", chain);
                        builder.result.requests.push_back(std::move(create));
                        createdChain = true;
                    }
                if (!createdChain) {
                    builder.row("device_chains", chain);
                    builder.rows("devices", {{"chain_id", chain}});
                    SQLite::Statement rows(
                        store.db(),
                        "SELECT d.id,d.ord,p.format,p.uid FROM devices d LEFT JOIN plugin_refs p "
                        "ON p.id=d.plugin_ref_id WHERE d.chain_id=? ORDER BY d.ord,d.id");
                    rows.bind(1, chain);
                    while (rows.executeStep()) {
                        const auto *kind =
                            rows.getColumn(2).isNull()
                                ? nullptr
                                : functionForReference(rows.getColumn(2).getString(),
                                                       rows.getColumn(3).getString());
                        if (!kind || wanted.contains(kind->kind))
                            order.push_back(
                                {rows.getColumn(0).getInt64(), rows.getColumn(1).getInt64(), kind});
                    }
                }
                haveOrder = true;
            }
            auto reference = insertion.referenceId;
            for (const auto &request : insertion.requests)
                if (request.opType == "pluginRef.register") {
                    reference = ids.next("plugin_refs");
                    builder.row("plugin_refs", reference);
                    auto registration = request;
                    registration.payload["id"] = reference;
                    registration.payload["row"]["id"] = reference;
                    registration.targetId = reference;
                    registration.label = "Load Mix Set";
                    builder.result.requests.push_back(std::move(registration));
                }
            std::size_t tail = order.size();
            while (tail > 0 && order[tail - 1].info)
                --tail;
            const auto position = std::find_if(order.begin() + static_cast<std::ptrdiff_t>(tail),
                                                order.end(), [&](const Ordered &device) {
                return std::find(kindIt + 1, defaultOrder.end(), device.info->kind) != defaultOrder.end();
            });
            order.insert(position, {id, -1, &info});
            // Assign temporary ordinals; the moves below establish the
            // complete virtual ordering after all missing functions are staged.
            builder.op("device.insert",
                       {{"id", id},
                        {"chain", chain},
                        {"ord", 0},
                        {"ref", reference},
                        {"name", info.name},
                        {"enabled", entry->enabled.value_or(true)},
                        {"rack", false}},
                       id, "Load Mix Set");
            builder.settings(id, *entry, false, "Load Mix Set");
            added = true;
        }
        if (added)
            for (std::size_t i = 0; i < order.size(); ++i) {
                require(i < static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max()),
                        "device order is exhausted");
                const auto ordinal = static_cast<std::int64_t>(i);
                if (order[i].ord != ordinal)
                    builder.op("device.move",
                               {{"id", order[i].id}, {"chain", chain}, {"ord", ordinal}},
                               order[i].id, "Load Mix Set");
            }
        return builder.finish();
    } catch (const std::exception &e) {
        failed.error = e.what();
    }
    return failed;
}
CommitResult commitPresetLoad(Store &store, const PreparedPresetLoad &prepared, Actor actor) {
    CommitResult result;
    if (audio::onAudioThread) {
        result.error = "preset commit belongs off audio";
        return result;
    }
    if (!prepared.ok) {
        result.error = prepared.error;
        return result;
    }
    if (identity(store) != prepared.sourceFile) {
        result.stale = true;
        result.error = "preset destination project changed";
        return result;
    }
    if (prepared.options.expectHead && OpJournal(store).headSeq() != *prepared.options.expectHead) {
        result.stale = true;
        result.error = "project moved after preset preparation";
        return result;
    }
    if (prepared.requests.empty()) {
        result.ok = true;
        return result;
    }
    auto requests = prepared.requests;
    for (auto &request : requests)
        request.actor = actor;
    return OpJournal(store).commit(requests, prepared.options);
}
} // namespace adi::mix
