// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/freeze_fingerprint.hpp"
#include "adi/auto_fades.hpp"
#include "adi/clip_volume.hpp"
#include "adi/engine/plan.hpp"
#include "adi/media/blake3.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/track_image.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
namespace adi::freeze {
namespace {
std::string sqlName(const std::string &name) {
    std::string value = "\"";
    for (char c : name) {
        value += c;
        if (c == '"')
            value += c;
    }
    return value + '"';
}
bool tableExists(SQLite::Database &db, const std::string &table) {
    SQLite::Statement q(db, "SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE name=? UNION ALL SELECT 1 FROM "
                            "sqlite_temp_master WHERE name=?)");
    q.bind(1, table);
    q.bind(2, table);
    return q.executeStep() && q.getColumn(0).getInt() != 0;
}
Payload keyOf(SQLite::Database &db, const std::string &table, const Payload &row) {
    SQLite::Statement keys(db, "SELECT name FROM pragma_table_xinfo(?) WHERE pk>0 ORDER BY pk");
    keys.bind(1, table);
    Payload key = Payload::object();
    while (keys.executeStep())
        key[keys.getColumn(0).getString()] = row.at(keys.getColumn(0).getString());
    if (key.empty())
        throw std::runtime_error("freeze fingerprint requires keyed source rows: " + table);
    return key;
}
struct Row {
    std::string table;
    Payload key, value;
};
using Rows = std::map<std::pair<std::string, std::string>, Row>;
void add(Rows &rows, SQLite::Database &db, const std::string &table, const Payload &value) {
    auto key = keyOf(db, table, value);
    const auto identity = std::make_pair(table, key.dump());
    if (rows.contains(identity))
        return;
    if (rows.size() >= 100000)
        throw std::runtime_error("freeze fingerprint source row limit exceeded");
    rows.emplace(identity, Row{table, std::move(key), value});
}

void all(Rows &rows, SQLite::Database &db, const std::string &table) {
    if (!tableExists(db, table))
        return;
    SQLite::Statement q(db, "SELECT * FROM " + sqlName(table));
    while (q.executeStep())
        add(rows, db, table, detail::captureQueryRow(q));
}
std::int64_t id(const Payload &value, const char *column) {
    return value.contains(column) && !value.at(column).is_null() ? detail::signedInteger(value.at(column))
                                                                 : 0;
}
void erase(Payload &row, std::initializer_list<const char *> names) {
    for (const auto *name : names)
        row.erase(name);
}
void bind(SQLite::Statement &q, int index, const Payload &value) {
    if (value.is_null())
        q.bind(index);
    else if (value.is_string())
        q.bind(index, value.get<std::string>());
    else if (value.is_number_integer())
        q.bind(index, detail::signedInteger(value));
    else
        throw std::runtime_error("unsupported source asset key");
}
void parents(Rows &rows, SQLite::Database &db, const std::set<std::int64_t> &roots) {
    const std::set<std::string> scoped{
        "tracks",           "clips",           "devices",       "device_chains",       "lanes",
        "automation_lanes", "routing",         "ops",           "op_branches",         "history_snapshots",
        "agent_requests",   "op_clients",      "op_clocks",     "session_state",       "ui_view",
        "window_state",     "controller_maps", "device_panels", "device_panel_params", "device_panel_axes", "frozen_renders", "frozen_groups",
        "state_blobs"};
    std::vector<Row> pending;
    for (const auto &[identity, row] : rows) {
        (void)identity;
        pending.push_back(row);
    }
    for (std::size_t at = 0; at < pending.size(); ++at) {
        const auto row = pending[at];
        SQLite::Statement foreign(
            db, "SELECT id,\"table\",\"from\",\"to\" FROM pragma_foreign_key_list(?) ORDER BY id,seq");
        foreign.bind(1, row.table);
        struct Foreign {
            std::string table;
            std::vector<std::string> from, to;
        };
        std::map<int, Foreign> keys;
        while (foreign.executeStep()) {
            auto &key = keys[foreign.getColumn(0).getInt()];
            key.table = foreign.getColumn(1).getString();
            std::transform(key.table.begin(), key.table.end(), key.table.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            key.from.push_back(foreign.getColumn(2).getString());
            key.to.push_back(foreign.getColumn(3).isNull() ? "" : foreign.getColumn(3).getString());
        }
        for (auto &[number, key] : keys) {
            (void)number;
            if (scoped.contains(key.table))
                continue;
            if (row.table == "tracks" && roots.contains(id(row.value, "id")) &&
                std::find(key.from.begin(), key.from.end(), "freeze_media_id") != key.from.end())
                continue;
            if (std::all_of(key.to.begin(), key.to.end(),
                            [](const auto &column) { return column.empty(); })) {
                key.to.clear();
                SQLite::Statement pk(db, "SELECT name FROM pragma_table_xinfo(?) WHERE pk>0 ORDER BY pk");
                pk.bind(1, key.table);
                while (pk.executeStep())
                    key.to.push_back(pk.getColumn(0).getString());
            }
            if (key.to.size() != key.from.size())
                throw std::runtime_error("freeze source foreign-key arity differs");
            std::string where;
            bool nullable = false;
            for (std::size_t i = 0; i < key.from.size(); ++i) {
                if (row.value.at(key.from[i]).is_null()) {
                    nullable = true;
                    break;
                }
                if (i)
                    where += " AND ";
                where += sqlName(key.to[i]) + " IS ?";
            }
            if (nullable)
                continue;
            std::string columns = "*";
            if (key.table == "media_files") {
                columns.clear();
                SQLite::Statement metadata(
                    db, "SELECT name FROM pragma_table_xinfo(?) WHERE hidden=0 ORDER BY cid");
                metadata.bind(1, key.table);
                while (metadata.executeStep()) {
                    const auto name = metadata.getColumn(0).getString();
                    if (name == "peaks")
                        continue;
                    if (!columns.empty())
                        columns += ',';
                    columns += sqlName(name);
                }
            }
            SQLite::Statement q(db, "SELECT " + columns + " FROM " + sqlName(key.table) + " WHERE " + where);
            for (std::size_t i = 0; i < key.from.size(); ++i)
                bind(q, static_cast<int>(i) + 1, row.value.at(key.from[i]));
            while (q.executeStep()) {
                auto value = detail::captureQueryRow(q);
                auto primary = keyOf(db, key.table, value);
                const auto identity = std::make_pair(key.table, primary.dump());
                if (rows.contains(identity))
                    continue;
                add(rows, db, key.table, value);
                pending.push_back(rows.at(identity));
            }
        }
    }
}
bool liveStrip(const std::string &parameter) {
    static const std::set<std::string> names{"volume",      "pan",          "width",       "mute", "delay",
                                             "track_delay", "phase_invert", "phaseInvert", "solo"};
    return names.contains(parameter);
}

std::string hashSource(const Payload &source) {
    const auto bytes = encodePayload(source);
    if (bytes.size() > 64 * 1024 * 1024)
        throw std::runtime_error("freeze source fingerprint exceeds metadata limit");
    const auto digest = media::blake3Bytes(bytes);
    if (!digest)
        throw std::runtime_error("cannot hash freeze source state");
    return digest.hex;
}

Payload decodeIdentities(const Payload &render) {
    const auto &binary = render.at("identities").get_binary();
    const auto *bytes = reinterpret_cast<const std::byte *>(binary.data());
    std::string error;
    auto decoded = decodeFromLog({bytes, binary.size()}, error);
    if (!decoded)
        throw std::runtime_error(error.empty() ? "invalid frozen device provenance" : error);
    if (decoded->is_array())
        return std::move(*decoded);
    if (!decoded->is_object() || decoded->size() != 3 || decoded->value("version", 0) != 1 ||
        !decoded->contains("devices") || !decoded->at("devices").is_array() ||
        !decoded->contains("without_clip_volume") || !decoded->at("without_clip_volume").is_string() ||
        decoded->at("without_clip_volume").get_ref<const std::string &>().size() != 64)
        throw std::runtime_error("invalid frozen device provenance");
    return std::move(*decoded);
}
} // namespace
Fingerprint fingerprint(Store &store, const FingerprintSpec &spec) {
    if (spec.root <= 0 || spec.prefixDevices.size() > 4096)
        throw std::runtime_error("invalid freeze source fingerprint scope");
    const auto model = rows::readModel(store);
    if (!model.problems.empty())
        throw std::runtime_error("cannot fingerprint an unresolved project");
    const auto found = std::find_if(model.tracks.begin(), model.tracks.end(),
                                    [&](const auto &track) { return track.id == spec.root; });
    if (found == model.tracks.end())
        throw std::runtime_error("freeze source track is missing");
    if (spec.subtree && found->kind != "group")
        throw std::runtime_error("freeze subtree root must be a group");
    std::set<std::int64_t> roots{spec.root};
    if (spec.subtree)
        for (bool changed = true; changed;) {
            changed = false;
            for (const auto &track : model.tracks)
                if (track.parentId && roots.contains(*track.parentId) && !roots.contains(track.id)) {
                    if (roots.size() >= 4096)
                        throw std::runtime_error("freeze subtree limit exceeded");
                    roots.insert(track.id);
                    changed = true;
                }
        }
    const auto plan = spec.clipsOnly ? engine::GraphPlan{} : engine::planGraph(model);
    if (plan.cycle || !plan.problems.empty())
        throw std::runtime_error("cannot fingerprint unresolved routing");
    std::set<std::int64_t> selected = roots;
    // Tracks that enter by an edge, MIDI To or a VCA. The rest of `selected` outside `roots` enter
    // only as plug-in output sources (ADR-0292). Their render ends at the plug-in, before their mixer.
    std::set<std::int64_t> mixed;
    const auto reach = [&](std::int64_t track, bool viaMixer) {
        bool grew = selected.insert(track).second;
        if (viaMixer && !roots.contains(track))
            grew = mixed.insert(track).second || grew;
        return grew;
    };
    if (!spec.prefixOnly)
        for (bool changed = true; changed;) {
            changed = false;
            for (const auto &edge : plan.edges)
                if (!edge.feedback && selected.contains(plan.nodes.at(edge.to).trackId) &&
                    reach(plan.nodes.at(edge.from).trackId, true))
                    changed = true;
            for (const auto& source : model.tracks)
                if (!spec.clipsOnly && source.midiTrackOutput &&
                    selected.contains(source.midiTrackOutput->destination) && reach(source.id, true))
                    changed = true;
            for (const auto& [receiver, input] : plan.trackInputs) {
                if (input.tap == engine::Tap::PluginOutput && selected.contains(receiver) &&
                    reach(input.sourceTrack, false))
                    changed = true;
            }
            // A plug-in output source's VCA scales only its fader, which the render does not hear.
            for (const auto &strip : model.strips)
                if (strip.vcaGroupId && strip.trackId != spec.root &&
                    (roots.contains(strip.trackId) || mixed.contains(strip.trackId)) &&
                    reach(*strip.vcaGroupId, true))
                    changed = true;
            if (selected.size() > 4096)
                throw std::runtime_error("freeze dependency limit exceeded");
        }
    else {
        for (const auto& source : model.tracks)
            if (!spec.clipsOnly && source.midiTrackOutput && source.midiTrackOutput->destination == spec.root)
                throw std::runtime_error("source-prefix freeze requires a live MIDI input");
        for (const auto &edge : plan.edges)
            if (!edge.feedback && plan.nodes.at(edge.to).trackId == spec.root &&
                plan.nodes.at(edge.from).trackId != spec.root && edge.bus == engine::Bus::Main)
                throw std::runtime_error("source-prefix freeze requires a live mixed-input mode");
    }
    std::set<std::int64_t> pluginOnly;
    for (const auto track : selected)
        if (!roots.contains(track) && !mixed.contains(track))
            pluginOnly.insert(track);
    // A track's Audio To counts where Normal would send it into the render: a child of a frozen
    // group, or a track whose main output, explicit or default, ends in a selected track.
    std::set<std::int64_t> heardOutput;
    {
        std::optional<std::int64_t> master;
        for (const auto &track : model.tracks)
            if (track.kind == "master" && (!master || track.id < *master))
                master = track.id;
        std::map<std::int64_t, std::int64_t> explicitMain;
        for (const auto &route : model.routing)
            if (route.kind == "main" && route.enabled && route.srcKind == "track" && route.dstKind == "track")
                explicitMain.emplace(route.srcId, route.dstId);
        for (const auto &track : model.tracks) {
            if (!selected.contains(track.id) || track.id == spec.root || pluginOnly.contains(track.id))
                continue;
            const auto chosen = explicitMain.find(track.id);
            const auto destination = chosen != explicitMain.end() ? std::optional(chosen->second)
                                     : track.parentId               ? track.parentId
                                                                    : master;
            if (roots.contains(track.id) || (destination && selected.contains(*destination)))
                heardOutput.insert(track.id);
        }
    }
    Rows raw;
    std::vector<std::int64_t> capture{spec.root};
    for (const auto track : selected)
        if (track != spec.root)
            capture.push_back(track);
    for (const auto track : capture) {
        if (raw.contains({"tracks", Payload{{"id", track}}.dump()}))
            continue;
        const auto image = detail::captureTrackSource(store.db(), track);
        for (const auto &entry : image.at("rows"))
            add(raw, store.db(), entry.at("table").get<std::string>(), entry.at("before"));
    }
    std::set<std::int64_t> clips, devices, chains, lanes, routes, automation;
    for (const auto& clip : model.clips)
        if (selected.contains(clip.trackId)) clips.insert(clip.id);
    for (const auto &[identity, row] : raw) {
        (void)identity;
        if (row.table == "device_chains" && selected.contains(id(row.value, "track_id")))
            chains.insert(id(row.value, "id"));
        if (row.table == "lanes" && selected.contains(id(row.value, "track_id")))
            lanes.insert(id(row.value, "id"));
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto &[identity, row] : raw) {
            (void)identity;
            if (row.table == "devices" && chains.contains(id(row.value, "chain_id")) &&
                devices.insert(id(row.value, "id")).second)
                changed = true;
            if (row.table == "device_chains" && devices.contains(id(row.value, "parent_device_id")) &&
                chains.insert(id(row.value, "id")).second)
                changed = true;
        }
    }
    auto endpoint = [&](const Payload &value, const char *kind, const char *target) {
        const auto type = value.at(kind).get<std::string>();
        return type == "track" ? selected.contains(id(value, target))
                               : type == "device" && devices.contains(id(value, target));
    };
    std::set<std::int64_t> prefix(spec.prefixDevices.begin(), spec.prefixDevices.end());
    for (const auto device : prefix)
        if (device <= 0 || !devices.contains(device))
            throw std::runtime_error("cached prefix device is missing");
    for (const auto &[identity, row] : raw) {
        (void)identity;
        if (row.table != "routing")
            continue;
        const auto &value = row.value;
        if (!endpoint(value, "dst_kind", "dst_id"))
            continue;
        // A VCA on a plug-in output source moves only its fader.
        if (value.at("kind") == "vca" && value.at("dst_kind") == "track" && pluginOnly.contains(id(value, "dst_id")))
            continue;
        if (spec.prefixOnly && value.at("kind") == "sidechain") {
            if ((value.at("dst_kind") == "device" && prefix.contains(id(value, "dst_id"))) ||
                (value.at("dst_kind") == "track" && !prefix.empty()))
                throw std::runtime_error("a live sidechain drives the cached instrument prefix");
            continue;
        }
        routes.insert(id(value, "id"));
    }
    for (const auto &[identity, row] : raw) {
        (void)identity;
        if (row.table != "automation_lanes")
            continue;
        const auto &value = row.value;
        const auto owner = value.at("owner_kind").get<std::string>();
        const auto target = id(value, "owner_id");
        bool include = owner == "track"    ? selected.contains(target)
                       : owner == "device" ? devices.contains(target)
                       : owner == "clip"   ? clips.contains(target)
                                           : owner == "routing" && routes.contains(target);
        if (owner == "track" && (target == spec.root || pluginOnly.contains(target)) &&
            liveStrip(value.at("param_ref").get<std::string>()))
            include = false;
        if (include)
            automation.insert(id(value, "id"));
    }
    Rows source;
    for (const auto &[identity, row] : raw) {
        (void)identity;
        const auto &value = row.value;
        // A beat origin only places the Clip View's beat grid (SC-210). No render reads it, so a
        // frozen track keeps its cache. A clip's own Warp settings are heard and stay in.
        if (row.table == "clip_slots" || row.table == "clip_launch" || row.table == "scenes" ||
            row.table == "auto_fade_settings" || row.table == "clip_beat_origins")
            continue;
        // Where the root's sound goes after its mixer is live, as its outgoing main route is
        // (ADR-0059 d4, SC-628). A child's Audio To in a frozen group still changes the group's sum,
        // and so does that of a track whose main output Normal would send into the render.
        if (row.table == "track_outputs" && !heardOutput.contains(id(value, "track_id")))
            continue;
        // A render plays no monitored input: offline admission refuses a track that monitors one,
        // and the monitor switch is in the track's row. Only a plug-in output feed is rendered
        // into the cache (ADR-0292), so only that one counts.
        if (row.table == "track_inputs" && value.value("tap", std::string()) != "plugin_output")
            continue;
        // A plug-in output source is heard at the plug-in, before its fader and pan.
        if (row.table == "mixer_pan_settings" && pluginOnly.contains(id(value, "track_id")))
            continue;
        if (row.table == "tracks" && !selected.contains(id(value, "id")))
            continue;
        if (row.table == "clips" && !clips.contains(id(value, "id")))
            continue;
        if (row.table == "devices" && !devices.contains(id(value, "id")))
            continue;
        if (row.table == "device_chains" && !chains.contains(id(value, "id")))
            continue;
        if (row.table == "routing" && !routes.contains(id(value, "id")))
            continue;
        if (row.table == "automation_lanes" && !automation.contains(id(value, "id")))
            continue;
        if (value.contains("track_id") && !selected.contains(id(value, "track_id")) &&
            !value.at("track_id").is_null())
            continue;
        if (value.contains("clip_id") && !value.at("clip_id").is_null() &&
            !clips.contains(id(value, "clip_id")))
            continue;
        if (value.contains("device_id") && !devices.contains(id(value, "device_id")))
            continue;
        if (value.contains("lane_id") && !value.at("lane_id").is_null() &&
            !lanes.contains(id(value, "lane_id")) && !automation.contains(id(value, "lane_id")))
            continue;
        add(source, store.db(), row.table, value);
    }
    // Auto Fades shape the audio clips of every render (F11), so a track's own or inherited settings are
    // part of what it plays. Only settings that fade anything count: songs without them keep their hash.
    std::set<std::int64_t> audioTracks;
    for (const auto &[identity, row] : source) {
        (void)identity;
        if (row.table == "clips" && row.value.value("kind", std::string()) == "audio")
            audioTracks.insert(id(row.value, "track_id"));
    }
    const auto autoFades = readAutoFades(store);
    for (const auto track : audioTracks)
        if (const auto &fades = autoFades.forTrack(track); fades.enabled())
            add(source, store.db(), "auto_fade_settings",
                {{"id", track}, {"track_id", track}, {"fade_in", fades.fadeIn}, {"fade_out", fades.fadeOut},
                 {"crossfade", fades.crossfade}, {"in_milliseconds", fades.inMilliseconds},
                 {"out_milliseconds", fades.outMilliseconds},
                 {"law", fades.law == AutoFadeLaw::EqualGain ? "equalGain" : "equalPower"}});
    for (const auto *table :
         {"project", "tempo_map", "time_signature_map", "key_map", "key_map_tunings", "key_map_degrees"})
        all(source, store.db(), table);
    const bool hasClipGroove = std::any_of(source.begin(), source.end(), [](const auto &entry) {
        return entry.second.table == "clip_grooves";
    });
    if (hasClipGroove) {
        all(source, store.db(), "groove_global");
        for (const auto &track : model.tracks) {
            if (track.kind != "master")
                continue;
            SQLite::Statement grooveLanes(
                store.db(),
                "SELECT * FROM automation_lanes WHERE owner_kind='track' AND owner_id=? AND "
                "param_ref='grooveAmount' AND value_domain='real'");
            grooveLanes.bind(1, track.id);
            while (grooveLanes.executeStep()) {
                const auto laneRow = detail::captureQueryRow(grooveLanes);
                const auto laneId = id(laneRow, "id");
                add(source, store.db(), "automation_lanes", laneRow);
                SQLite::Statement grooveData(
                    store.db(), "SELECT * FROM automation_data WHERE lane_id=? AND clip_id IS NULL");
                grooveData.bind(1, laneId);
                while (grooveData.executeStep()) {
                    const auto dataRow = detail::captureQueryRow(grooveData);
                    const auto dataId = id(dataRow, "id");
                    add(source, store.db(), "automation_data", dataRow);
                    if (tableExists(store.db(), "automation_segment_ranges")) {
                        SQLite::Statement ranges(
                            store.db(),
                            "SELECT * FROM automation_segment_ranges WHERE data_id=? AND clip_id IS NULL");
                        ranges.bind(1, dataId);
                        while (ranges.executeStep())
                            add(source, store.db(), "automation_segment_ranges", detail::captureQueryRow(ranges));
                    }
                }
            }
        }
    }
    parents(source, store.db(), roots);
    Fingerprint result;
    result.tracks.assign(roots.begin(), roots.end());
    for (const auto track : selected)
        if (!roots.contains(track)) {
            result.dependencies.push_back(track);
            if (!pluginOnly.contains(track))
                result.liveDependencies.push_back(track);
        }
    result.source = {{"version", 1},
                     {"root", spec.root},
                     {"subtree", spec.subtree},
                     {"prefix_only", spec.prefixOnly},
                     {"prefix_devices", spec.prefixDevices},
                     {"tracks", result.tracks},
                     {"dependencies", result.dependencies},
                     {"rows", Payload::array()}};
    for (const auto &[identity, entry] : source) {
        (void)identity;
        auto value = entry.value;
        erase(value, {"name", "color", "param_name", "visible", "height"});
        if (entry.table == "tracks" && roots.contains(id(value, "id"))) {
            erase(value, {"frozen", "freeze_media_id", "record_armed", "locked"});
            if (id(value, "id") == spec.root)
                erase(value, {"parent_id", "index_in_parent", "muted", "soloed", "solo_defeat"});
        }
        if (entry.table == "tracks" && pluginOnly.contains(id(value, "id")))
            erase(value, {"locked", "parent_id", "index_in_parent", "muted", "soloed", "solo_defeat"});
        if (entry.table == "mixer_strip" &&
            (id(value, "track_id") == spec.root || pluginOnly.contains(id(value, "track_id"))))
            for (const auto *field :
                 {"volume_db", "pan", "pan_law", "width", "phase_invert", "delay_samples", "vca_group_id"})
                value.erase(field);
        if (entry.table == "media_files")
            erase(value, {"orig_name", "rel_path", "abs_path_hint", "size_bytes", "missing", "imported_utc",
                          "peaks", "embedded"});
        if (entry.table == "project")
            erase(value, {"author", "notes", "length_ticks"});
        result.source["rows"].push_back(
            {{"table", entry.table}, {"key", entry.key}, {"value", std::move(value)}});
    }
    result.hash = hashSource(result.source);
    result.withoutVolumeHash = result.hash;
    auto &fingerprintRows = result.source.at("rows");
    // The baseline leaves out clip volume and Auto Fades. Renders made before either was
    // fingerprinted hold neither, so a change to them only makes the freeze stale (F11).
    const auto outsideBaseline = [](const Payload &row) {
        return row.at("table") == clip_volume::kTable || row.at("table") == "auto_fade_settings";
    };
    if (std::any_of(fingerprintRows.begin(), fingerprintRows.end(), outsideBaseline)) {
        Payload withoutVolume = result.source;
        auto &baselineRows = withoutVolume.at("rows");
        baselineRows.erase(std::remove_if(baselineRows.begin(), baselineRows.end(), outsideBaseline),
                           baselineRows.end());
        result.withoutVolumeHash = hashSource(withoutVolume);
    }
    return result;
}

Payload cacheIdentities(Payload devices, const Fingerprint &source) {
    if (source.withoutVolumeHash == source.hash)
        return devices;
    return {{"version", 1}, {"devices", std::move(devices)}, {"without_clip_volume", source.withoutVolumeHash}};
}

Payload cachedDeviceIdentities(const Payload &render) {
    auto decoded = decodeIdentities(render);
    if (decoded.is_array()) return decoded;
    return std::move(decoded.at("devices"));
}

CacheMatch cacheMatch(const Payload &render, const Fingerprint &source) {
    const auto &captured = render.at("fingerprint").get_ref<const std::string &>();
    if (source.hash == captured)
        return CacheMatch::Current;
    const auto provenance = decodeIdentities(render);
    // Prior renders recorded no clip volume and no Auto Fades, so their full
    // hash already describes the exact baseline without those tables.
    const auto &baseline = provenance.is_array()
        ? captured : provenance.at("without_clip_volume").get_ref<const std::string &>();
    return source.withoutVolumeHash == baseline ? CacheMatch::VolumeStale : CacheMatch::SourceChanged;
}
} // namespace adi::freeze
