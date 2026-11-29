// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/plugin_editor_save.hpp"

#include "adi/media/blake3.hpp"
#include "adi/op_transaction_resources.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string_view>

namespace adi::plugin_editor_save {
namespace {
using DeviceState = engine::ParamOps::DevicePresetState;
constexpr std::string_view prefix = "devices.saved_open_editor.";
constexpr std::string_view snapshots = "devices.saved_editor_snapshot.";
constexpr std::string_view hex = "0123456789abcdef";

struct Baseline {
    Payload device, reference;
    std::vector<Payload> params, states;
};

struct Saved {
    std::int64_t id = 0;
    Payload head;
    std::string baseline, value;
    DeviceState opening, current;
};

std::string key(std::int64_t id) { return std::string(prefix) + std::to_string(id); }
std::string snapshotPrefix(std::int64_t id) { return std::string(snapshots) + std::to_string(id) + "."; }

void erasePrefix(SQLite::Database& db, std::string_view first) {
    SQLite::Statement remove(db, "DELETE FROM main.session_state WHERE key GLOB ?");
    remove.bind(1, std::string(first) + "*");
    remove.exec();
}

void copyPrefix(SQLite::Database& db, std::string_view from, std::string_view to) {
    SQLite::Statement copy(db, "INSERT INTO main.session_state(key,value) "
                              "SELECT ? || substr(key,?),value FROM main.session_state WHERE key GLOB ?");
    copy.bind(1, std::string(to));
    copy.bind(2, static_cast<int>(from.size()) + 1);
    copy.bind(3, std::string(from) + "*");
    copy.exec();
}

Payload head(SQLite::Database& db) {
    SQLite::Statement query(db, "SELECT head_seq FROM op_branches WHERE is_current=1");
    if (!query.executeStep() || query.getColumn(0).isNull()) return nullptr;
    return query.getColumn(0).getInt64();
}

std::vector<Payload> rows(SQLite::Database& db, std::int64_t device, const char* sql) {
    SQLite::Statement query(db, sql);
    query.bind(1, device);
    std::vector<Payload> result;
    while (query.executeStep()) result.push_back(detail::captureQueryRow(query));
    return result;
}

std::optional<Baseline> baseline(SQLite::Database& db, std::int64_t id) {
    const auto device = detail::captureRow(db, "devices", "id", id);
    if (!device || device->at("plugin_ref_id").is_null()) return {};
    const auto reference = detail::captureRow(db, "plugin_refs", "id",
                                              detail::signedInteger(device->at("plugin_ref_id")));
    if (!reference) return {};
    return Baseline{*device, *reference,
        rows(db, id, "SELECT * FROM plugin_params WHERE device_id=? ORDER BY param_id"),
        rows(db, id, "SELECT * FROM plugin_state WHERE device_id=? ORDER BY stream_role")};
}

std::string hash(std::span<const std::byte> bytes) {
    const auto digest = media::blake3Bytes(bytes);
    if (!digest) throw std::runtime_error("Could not hash the open plug-in state");
    return digest.hex;
}

std::string fingerprint(const Baseline& image) {
    return hash(encodePayload({image.device, image.reference, image.params, image.states}));
}

void validName(const std::string& value) {
    if (value.empty() || value.find('\0') != std::string::npos)
        throw std::runtime_error("Invalid plug-in state role or parameter");
}

double normalized(const Payload& value) {
    if (!value.is_number()) throw std::runtime_error("Invalid plug-in parameter value");
    const auto norm = value.get<double>();
    if (!std::isfinite(norm) || norm < 0 || norm > 1)
        throw std::runtime_error("Invalid normalized plug-in parameter value");
    return norm;
}

std::size_t textLimit(SQLite::Database& db) {
    return static_cast<std::size_t>(sqlite3_limit(db.getHandle(), SQLITE_LIMIT_LENGTH, -1));
}

Payload encodeState(const DeviceState& image, std::size_t& remaining) {
    auto states = Payload::object();
    for (const auto& [role, bytes] : image.state) {
        validName(role);
        if (bytes.empty() || bytes.size() > remaining)
            throw std::runtime_error("Open plug-in state exceeds the project record limit");
        remaining -= bytes.size();
        const auto* begin = reinterpret_cast<const std::uint8_t*>(bytes.data());
        states[role] = Payload::binary(std::vector<std::uint8_t>(begin, begin + bytes.size()));
    }
    for (const auto& [param, norm] : image.parameters) {
        validName(param);
        (void)normalized(norm);
    }
    return {{"params", image.parameters}, {"states", std::move(states)}};
}

DeviceState decodeState(const Payload& image) {
    const auto& params = image.at("params");
    const auto& states = image.at("states");
    if (image.size() != 2 || !params.is_object() || !states.is_object())
        throw std::runtime_error("Invalid open plug-in state image");
    DeviceState result;
    for (auto item = params.begin(); item != params.end(); ++item) {
        validName(item.key());
        result.parameters.emplace(item.key(), normalized(item.value()));
    }
    for (auto item = states.begin(); item != states.end(); ++item) {
        validName(item.key());
        const auto& bytes = item.value().get_binary();
        if (bytes.empty()) throw std::runtime_error("Empty open plug-in state role");
        const auto* begin = reinterpret_cast<const std::byte*>(bytes.data());
        result.state.emplace(item.key(), std::vector<std::byte>(begin, begin + bytes.size()));
    }
    return result;
}

std::string pack(SQLite::Database& db, const engine::ParamOps::PluginEditorState& editor,
                 const Payload& seq, const Baseline& base) {
    auto remaining = textLimit(db) / 2;
    const auto opening = encodeState(editor.opening, remaining);
    const auto current = encodeState(editor.current, remaining);
    const auto bytes = encodePayload({{"v", 1}, {"id", editor.deviceId}, {"head", seq},
        {"baseline", fingerprint(base)}, {"opening", opening}, {"current", current}});
    if (bytes.size() > textLimit(db) / 2)
        throw std::runtime_error("Open plug-in state exceeds the project record limit");
    std::string text(bytes.size() * 2, '0');
    for (std::size_t at = 0; at < bytes.size(); ++at) {
        const auto byte = std::to_integer<unsigned>(bytes[at]);
        text[2 * at] = hex[byte >> 4u];
        text[2 * at + 1] = hex[byte & 15u];
    }
    return text;
}

Saved unpack(std::string text, const std::string& storedKey) {
    if (text.empty() || text.size() % 2 != 0)
        throw std::runtime_error("Invalid saved open plug-in state size");
    std::vector<std::byte> bytes(text.size() / 2);
    for (std::size_t at = 0; at < bytes.size(); ++at) {
        const auto hi = hex.find(text[2 * at]), lo = hex.find(text[2 * at + 1]);
        if (hi == std::string_view::npos || lo == std::string_view::npos)
            throw std::runtime_error("Invalid saved open plug-in state encoding");
        bytes[at] = static_cast<std::byte>((hi << 4u) | lo);
    }
    std::string error;
    const auto packet = decodeFromLog(bytes, error);
    if (!packet || packet->size() != 6 || !packet->at("v").is_number_integer() || packet->at("v") != 1)
        throw std::runtime_error("Unsupported saved open plug-in state");
    const auto id = detail::signedInteger(packet->at("id"));
    const auto& seq = packet->at("head");
    const auto fingerprint = packet->at("baseline").get<std::string>();
    if (id <= 0 || storedKey != key(id) || (!seq.is_null() && detail::signedInteger(seq) <= 0) ||
        fingerprint.size() != 64 || fingerprint.find_first_not_of(hex) != std::string::npos)
        throw std::runtime_error("Invalid saved open plug-in state identity");
    return Saved{id, seq, fingerprint, std::move(text),
                 decodeState(packet->at("opening")), decodeState(packet->at("current"))};
}

std::vector<Saved> read(SQLite::Database& db) {
    SQLite::Statement query(db, "SELECT key,value FROM main.session_state WHERE key GLOB ? ORDER BY key");
    query.bind(1, std::string(prefix) + "*");
    std::vector<Saved> result;
    while (query.executeStep())
        result.push_back(unpack(query.getColumn(1).getString(), query.getColumn(0).getString()));
    return result;
}

void erase(SQLite::Database& db, std::int64_t id) {
    SQLite::Statement remove(db, "DELETE FROM main.session_state WHERE key=?");
    remove.bind(1, key(id));
    remove.exec();
}

void consume(SQLite::Database& db, const Saved& saved) {
    SQLite::Statement remove(db, "DELETE FROM main.session_state WHERE key=? AND value=?");
    remove.bind(1, key(saved.id));
    remove.bind(2, saved.value);
    if (remove.exec() != 1) throw std::runtime_error("Saved open plug-in state changed before recovery");
}

struct Changes {
    std::vector<OpRequest> requests;
    OpTransactionInputs inputs;
};

Changes changes(const Saved& saved, const Baseline& base) {
    Changes result;
    result.inputs.rowGuards = {
        {"devices", {{"id", saved.id}}, base.device},
        {"plugin_refs", {{"id", base.reference.at("id")}}, base.reference}};
    result.inputs.rowSetGuards = {
        {"plugin_params", {{"device_id", saved.id}}, base.params},
        {"plugin_state", {{"device_id", saved.id}}, base.states}};
    const auto label = base.device.at("name").get<std::string>() + ": plug-in window";
    auto add = [&](const char* op, Payload payload) {
        OpRequest request;
        request.opType = op;
        request.payload = std::move(payload);
        request.label = label;
        request.targetKind = "device";
        request.targetId = saved.id;
        result.requests.push_back(std::move(request));
    };
    std::set<std::string> hashes;
    const auto addBlob = [&](const std::string& digest, const std::vector<std::byte>& bytes) {
        if (hashes.insert(digest).second) result.inputs.stateBlobs.push_back({digest, bytes});
    };
    for (const auto& [role, bytes] : saved.current.state) {
        const auto stored = std::ranges::find_if(base.states, [&](const auto& row) { return row.at("stream_role") == role; });
        const auto digest = hash(bytes);
        const auto opening = saved.opening.state.find(role);
        const bool existing = stored != base.states.end();
        if (existing && stored->at("state_hash") == digest &&
            (opening == saved.opening.state.end() || opening->second == bytes)) continue;
        Payload payload = {{"dev", saved.id}, {"role", role}, {"hash", digest}, {"hint", base.reference.at("format")}};
        if (opening != saved.opening.state.end()) {
            const auto openingDigest = hash(opening->second);
            if (!existing || stored->at("state_hash") != openingDigest) {
                payload["undoLiveHash"] = openingDigest;
                addBlob(openingDigest, opening->second);
            }
        }
        addBlob(digest, bytes);
        add("device.loadState", std::move(payload));
    }
    for (const auto& [param, value] : saved.current.parameters) {
        const auto stored = std::ranges::find_if(base.params, [&](const auto& row) { return row.at("param_id") == param; });
        if (stored != base.params.end() && stored->at("normalized_value") == value) continue;
        if (stored == base.params.end()) {
            const auto opening = saved.opening.parameters.find(param);
            if (opening == saved.opening.parameters.end() || opening->second == value) continue;
            add("device.setParam", {{"dev", saved.id}, {"param", param}, {"norm", opening->second}});
        }
        add("device.setParam", {{"dev", saved.id}, {"param", param}, {"norm", value}});
    }
    return result;
}

void stageState(SQLite::Database& db, const Saved& saved, const Baseline& base) {
    for (const auto& [role, bytes] : saved.current.state) {
        const auto digest = hash(bytes);
        SQLite::Statement blob(db, "INSERT OR IGNORE INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
        blob.bind(1, digest);
        blob.bind(2, bytes.data(), static_cast<int>(bytes.size()));
        blob.bind(3, static_cast<std::int64_t>(bytes.size()));
        blob.exec();
        SQLite::Statement state(db, "INSERT INTO plugin_state(device_id,stream_role,state_hash,format_hint) VALUES(?,?,?,?) "
            "ON CONFLICT(device_id,stream_role) DO UPDATE SET state_hash=excluded.state_hash,format_hint=excluded.format_hint");
        state.bind(1, saved.id);
        state.bind(2, role);
        state.bind(3, digest);
        state.bind(4, base.reference.at("format").get<std::string>());
        state.exec();
    }
    for (const auto& [param, norm] : saved.current.parameters) {
        SQLite::Statement parameter(db,
            "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(?,?,?) "
            "ON CONFLICT(device_id,param_id) DO UPDATE SET normalized_value=excluded.normalized_value,real_value=NULL,display='' "
            "WHERE plugin_params.normalized_value<>excluded.normalized_value");
        parameter.bind(1, saved.id);
        parameter.bind(2, param);
        parameter.bind(3, norm);
        parameter.exec();
    }
}
} // namespace

Image prepare(Store& store, std::span<const engine::ParamOps::PluginEditorState> editors) {
    Image result;
    if (editors.empty()) return result;
    auto& db = store.db();
    SQLite::Transaction transaction(db);
    result.head = head(db);
    for (const auto& editor : editors) {
        const auto base = baseline(db, editor.deviceId);
        if (!base) throw std::runtime_error("Open plug-in changed before its state could be saved");
        auto [entry, inserted] = result.editors.try_emplace(editor.deviceId);
        if (!inserted) throw std::runtime_error("Open plug-in state was captured twice");
        if (editor.opening.state != editor.current.state || editor.opening.parameters != editor.current.parameters)
            entry->second = pack(db, editor, result.head, *base);
    }
    transaction.commit();
    return result;
}

void write(SQLite::Database& db, const Image& image) {
    if (!image.editors.empty() && image.head != head(db))
        throw std::runtime_error("The project changed before saving open plug-in state");
    for (const auto& [id, value] : image.editors) {
        if (!value) {
            erase(db, id);
            continue;
        }
        SQLite::Statement put(db, "INSERT INTO main.session_state(key,value) VALUES(?,?) "
            "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
        put.bind(1, key(id));
        put.bind(2, *value);
        put.exec();
    }
}

void discard(Store& store, std::int64_t device) {
    erase(store.db(), device);
}

void bookmark(SQLite::Database& db, std::int64_t snapshot, const Image& image) {
    write(db, image);
    const auto seq = head(db);
    const auto first = snapshotPrefix(snapshot);
    for (const auto& saved : read(db)) {
        const auto base = baseline(db, saved.id);
        if (!base || saved.head != seq || fingerprint(*base) != saved.baseline) continue;
        SQLite::Statement put(db, "INSERT INTO main.session_state(key,value) VALUES(?,?)");
        put.bind(1, first + std::to_string(saved.id));
        put.bind(2, saved.value);
        put.exec();
    }
}

bool hasSnapshot(SQLite::Database& db, std::int64_t snapshot) {
    SQLite::Statement query(db, "SELECT 1 FROM main.session_state WHERE key GLOB ? LIMIT 1");
    query.bind(1, snapshotPrefix(snapshot) + "*");
    return query.executeStep();
}

void activateSnapshot(SQLite::Database& db, std::int64_t snapshot) {
    erasePrefix(db, prefix);
    copyPrefix(db, snapshotPrefix(snapshot), prefix);
}

void discardSnapshot(SQLite::Database& db, std::int64_t snapshot) {
    erasePrefix(db, snapshotPrefix(snapshot));
}

void materialize(SQLite::Database& db) {
    const auto seq = head(db);
    for (const auto& saved : read(db)) {
        const auto base = baseline(db, saved.id);
        if (base && saved.head == seq && fingerprint(*base) == saved.baseline)
            stageState(db, saved, *base);
        consume(db, saved);
    }
}

void materializeShared(SQLite::Database& db) {
    materialize(db);
    erasePrefix(db, snapshots);
}

void recover(Store& store) {
    if (store.readOnly()) return;
    auto& db = store.db();
    OpJournal journal(store);
    const auto initial = journal.headSeq();
    const auto seq = initial ? Payload(*initial) : Payload(nullptr);
    const auto savedImages = read(db);
    if (savedImages.empty()) return;
    Changes all;
    std::vector<std::size_t> groupEnds;
    std::set<std::string> hashes;
    const auto append = [](auto& destination, auto& source) {
        std::ranges::move(source, std::back_inserter(destination));
    };
    for (const auto& saved : savedImages) {
        const auto base = baseline(db, saved.id);
        if (!base || saved.head != seq || fingerprint(*base) != saved.baseline) continue;
        auto captured = changes(saved, *base);
        if (captured.requests.empty()) continue;
        append(all.requests, captured.requests);
        groupEnds.push_back(all.requests.size());
        append(all.inputs.rowGuards, captured.inputs.rowGuards);
        append(all.inputs.rowSetGuards, captured.inputs.rowSetGuards);
        for (auto& blob : captured.inputs.stateBlobs)
            if (hashes.insert(blob.hash).second) all.inputs.stateBlobs.push_back(std::move(blob));
    }
    const auto consumeImages = [&](SQLite::Database& transaction) {
        for (const auto& saved : savedImages) consume(transaction, saved);
    };
    if (all.requests.empty()) {
        SQLite::Transaction transaction(db);
        consumeImages(db);
        transaction.commit();
        return;
    }
    CommitOptions options;
    options.expectHead.emplace(initial);
    options.beforeCommit = [&](SQLite::Database& transaction, std::int64_t, std::string&) {
        consumeImages(transaction);
        return true;
    };
    const auto result = journal.commitGroupedCaptured(all.requests, groupEnds, appliedSource(store), options, all.inputs);
    if (!result.ok) throw std::runtime_error(result.error);
}
} // namespace adi::plugin_editor_save
