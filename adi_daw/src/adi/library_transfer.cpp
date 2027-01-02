// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/library_transfer.hpp"
#include "adi/json_reader.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/edit_rows.hpp"
#include "adi/clip_image.hpp"
#include "adi/edit_plan.hpp"
#include <iterator>
#include "adi/edit_time.hpp"
#include "adi/row_capture.hpp"
#include "adi/row_ids.hpp"
#include "adi/track_image.hpp"
#include "juce/builtin_samples.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <set>
#include <span>
#include <stdexcept>

namespace adi::library {
namespace {
using Id = std::int64_t;
void append(Transfer &transfer, std::string type, Payload payload, const char *kind, Id id) {
    auto &op = transfer.requests.emplace_back();
    op.opType = std::move(type);
    op.payload = std::move(payload);
    op.targetKind = kind;
    op.targetId = id;
    op.label = transfer.clip ? "Import Clip" : "Import Track";
}
void dependencies(Store &store, const Item &item, Payload &rows, Transfer &transfer, bool withDevices, bool copyIn,
                  std::span<detail::ClipDropTrack> otherTracks = {}) {
    auto &db = store.db();
    std::set<Id> audio;
    if (!withDevices)
        for (const auto &entry : rows)
            if (entry.at("table") == "audio_clips")
                audio.insert(entry.at("before").at("media_id").get<Id>());
    RowIds ids(db);
    std::map<Id, Id> mediaIds, pluginIds;
    for (const auto &[id, source] : item.media) {
        if (!withDevices && !audio.contains(id))
            continue;
        SQLite::Statement match(db, "SELECT id FROM media_files WHERE hash_blake3=?");
        match.bind(1, source.at("hash_blake3").get<std::string>());
        const bool existing = match.executeStep();
        const Id next = existing ? match.getColumn(0).getInt64() : ids.next("media_files");
        mediaIds[id] = next;
        if (copyIn) {
            std::string error;
            auto file = existing ? media::resolveMedia(media::projectFolder(store), media::mediaRow(db, next), error)
                                 : std::filesystem::path{};
            if (file.empty()) file = media::resolveMedia(item.folder, source, error);
            if (file.empty()) throw std::runtime_error(error);
            OpRequest request;
            if (!existing) {
                request.opType = "media.import";
                request.payload = {{"id", next}, {"row", source}};
            }
            transfer.imports.push_back(clip_edit::stageImportCopy(
                store, next, request, file, source.at("hash_blake3").get<std::string>()));
            if (!request.opType.empty())
                append(transfer, std::move(request.opType), std::move(request.payload), "media", next);
            continue;
        }
        if (existing) continue;
        auto row = source;
        if (!row.at("rel_path").is_null()) {
            const auto raw = row.at("rel_path").get<std::string>();
            const auto relative = media::pathFromUtf8(raw);
            std::string error;
            if (media::isAbsolutePathText(raw, relative) ||
                !media::pathAllowedFromProject(item.folder, relative, raw, error))
                throw std::runtime_error("The sample path is not relative to its project.");
            row["abs_path_hint"] = media::pathUtf8((item.folder / relative).lexically_normal());
            row["rel_path"] = nullptr;
        }
        append(transfer, "media.import", {{"id", next}, {"row", row}}, "media", next);
    }
    for (const auto &[id, source] : item.plugins) {
        if (!withDevices)
            break;
        SQLite::Statement match(db, "SELECT id FROM plugin_refs WHERE format=? AND uid=? AND shell_id IS ?");
        match.bind(1, source.at("format").get<std::string>());
        match.bind(2, source.at("uid").get<std::string>());
        if (source.at("shell_id").is_null())
            match.bind(3);
        else
            match.bind(3, source.at("shell_id").get<Id>());
        if (match.executeStep()) {
            pluginIds[id] = match.getColumn(0).getInt64();
            continue;
        }
        const Id next = ids.next("plugin_refs");
        pluginIds[id] = next;
        auto row = source;
        row["id"] = next;
        append(transfer, "pluginRef.register", {{"id", next}, {"row", row}}, "plugin", next);
    }
    const auto remap = [&](Payload &entries) {
        for (auto &entry : entries) {
            auto &row = entry.at("before");
            if (entry.at("table") == "audio_clips")
                row["media_id"] = mediaIds.at(row.at("media_id").get<Id>());
            if (entry.at("table") == "devices" && !row.at("plugin_ref_id").is_null())
                row["plugin_ref_id"] = pluginIds.at(row.at("plugin_ref_id").get<Id>());
        }
    };
    remap(rows);
    for (auto &other : otherTracks)
        remap(other.contents.at("rows"));
    if (withDevices)
        for (const auto &[hash, bytes] : item.states)
            transfer.inputs.stateBlobs.push_back({hash, bytes});
}
// Resolve the main-lane replacement with the same clock and split rules as a
// file drop. Reserve the incoming ids before the resolver creates any right tails.
void clearCoveredSpan(Store &store, const Payload &rows, Transfer &transfer, Id target, double rate) {
    clip_edit::CopyIds ids(store.db());
    const Payload *clip = nullptr;
    for (const auto &entry : rows) {
        const auto &row = entry.at("before");
        const auto table = entry.at("table").get<std::string>();
        if (table == "clips") {
            clip = &row;
            ids.reserve(table, row.at("id").get<Id>());
        } else if (table == "automation_lanes" || table == "event_streams" || table == "note_expression" ||
                   table == "note_variations" ||
                   table == "automation_data" || table == "automation_segment_ranges" || table == "extensions") {
            ids.reserve(table, row.at("id").get<Id>());
        }
    }
    if (!clip)
        throw std::runtime_error("The library clip is missing.");
    const bool linear = clip->at("time_base") == 1;
    const auto &length = clip->at(linear ? "length_ns" : "length_ticks");
    if (length.is_null() || length == 0)
        return;
    const auto start = clip->at(linear ? "pos_ns" : "pos_ticks").get<Id>();
    const auto end = edit::addTime(start, length.get<Id>());
    const auto clock = linear ? edit_plan::PlacementClock::Nanoseconds : edit_plan::PlacementClock::Ticks;
    auto scope = edit_plan::materialScope(std::span(&target, 1), clock, {start, end});
    scope.domains = edit_plan::Domains::Clips;
    edit_plan::Options options{rate, {}};
    options.policy.automationFollowsClips = false;
    edit_plan::detail::PlacementBatch batch;
    batch.clear.push_back({{target, std::nullopt}, {start, end}});
    auto cleared = edit_plan::detail::prepareCaptured(store, scope, std::move(batch), options, ids, "Insert Library Clip");
    if (!cleared.ok)
        throw std::runtime_error(cleared.error);
    transfer.requests.insert(transfer.requests.end(), std::make_move_iterator(cleared.requests.begin()),
                             std::make_move_iterator(cleared.requests.end()));
}
// Live 12 manual 5.3. An occupied track keeps its sound. On an empty track
// restore the chain after the clip, so a device envelope can refer to it.
void placeClip(Store &store, const Item &item, Payload &rows, Transfer &transfer, Id target, bool copyIn) {
    auto &db = store.db();
    SQLite::Statement track(db, "SELECT kind,locked,frozen,EXISTS(SELECT 1 FROM clips WHERE track_id=t.id) OR "
                                "EXISTS(SELECT 1 FROM device_chains c JOIN devices d ON d.chain_id=c.id "
                                "WHERE c.track_id=t.id) FROM tracks t WHERE t.id=?");
    track.bind(1, target);
    if (!track.executeStep() || track.getColumn(1).getInt() || track.getColumn(2).getInt())
        throw std::runtime_error("Choose an unlocked, unfrozen track for this clip.");
    const auto kind = track.getColumn(0).getString();
    const bool empty = track.getColumn(3).getInt() == 0;
    transfer.track = target;
    if (empty)
        dependencies(store, item, rows, transfer, true, copyIn);
    const auto devices = detail::takeLibraryDevices(db, rows);
    if (!empty)
        dependencies(store, item, rows, transfer, false, copyIn);
    edit::RowEdits edits(db);
    // Clip envelopes use the target strip's single lane per parameter.
    std::map<Id, Id> reuse;
    for (const auto &entry : rows) {
        const auto &lane = entry.at("before");
        if (entry.at("table") != "automation_lanes" || lane.at("owner_kind") != "track")
            continue;
        const auto id = lane.at("id").get<Id>();
        SQLite::Statement existing(db, "SELECT id FROM automation_lanes WHERE owner_kind='track' AND owner_id=? "
                                       "AND param_ref=? ORDER BY id LIMIT 1");
        existing.bind(1, target);
        existing.bind(2, lane.at("param_ref").get<std::string>());
        if (existing.executeStep())
            reuse[id] = existing.getColumn(0).getInt64();
    }
    std::map<Id, Id> chains;
    for (auto &entry : rows) {
        auto &row = entry.at("before");
        const auto table = entry.at("table").get<std::string>();
        if (table == "device_chains") {
            if (empty && !devices.empty() && !row.at("track_id").is_null()) {
                const Id chain = row.at("id").get<Id>();
                SQLite::Statement existing(db, "SELECT id FROM device_chains WHERE track_id=? AND ord=? LIMIT 1");
                existing.bind(1, target);
                existing.bind(2, row.at("ord").get<Id>());
                if (existing.executeStep())
                    chains[chain] = existing.getColumn(0).getInt64();
                else {
                    chains[chain] = chain;
                    append(transfer, "chain.create", {{"id", chain}, {"track", target}, {"ord", row.at("ord")},
                                                       {"name", row.at("name")}}, "chain", chain);
                }
            }
            continue;
        }
        if (table == "clips") {
            const bool midi = row.at("kind") == "midi";
            if (midi ? kind != "midi" && kind != "instrument" : kind != "audio")
                throw std::runtime_error("Choose a track of the same kind as the clip.");
            row["track_id"] = target;
        } else if (table == "automation_lanes") {
            if (row.at("owner_kind") == "track") {
                const auto id = row.at("id").get<Id>();
                if (reuse.contains(id))
                    continue;
                row["owner_id"] = target;
            } else if (row.at("owner_kind") != "clip")
                continue;
        } else if (table == "automation_data") {
            // Segment ranges refer to this same data id, not directly to a lane.
            if (const auto it = reuse.find(row.at("lane_id").get<Id>()); it != reuse.end())
                row["lane_id"] = it->second;
        } else if (table != "event_streams" && table != "note_expression" && table != "audio_clips" &&
                   table != "note_variations" && table != "midi_clip_programs" &&
                   table != "automation_segment_ranges" && table != "extensions" &&
                   !table.starts_with("clip_")) {
            continue;
        }
        edits.setKey(table, entry.at("key"), row);
    }
    append(transfer, "arranger.splice", {{"id", transfer.clip}, {"changes", edits.changes()}}, "clip", transfer.clip);
    if (!empty)
        return;
    for (auto packet : devices) {
        const auto root = packet.at("root").get<Id>();
        Id chain = 0;
        for (auto &entry : packet.at("rows")) {
            auto &row = entry.at("before");
            if (entry.at("table") == "devices" && row.at("id") == root) {
                chain = chains.at(row.at("chain_id").get<Id>());
                row["chain_id"] = chain;
            }
        }
        append(transfer, "device.insert", {{"id", root}, {"chain", chain}, {"contents", std::move(packet)}},
               "device", root);
    }
}
} // namespace

Item capture(Store &store, Id track, std::optional<Id> clip) {
    Item item;
    auto &db = store.db();
    SQLite::Transaction snapshot(db);
    item.clip = clip;
    item.folder = media::projectFolder(store);
    item.sourceProject = store.path();
    std::error_code identityError;
    item.sourceIdentity = media::readFileIdentity(item.sourceProject, identityError);
    if (store.projectFileMoved()) item.sourceIdentity.reset();
    const auto collect = [&](Id source) {
        const auto &image = item.tracks.emplace_back(detail::captureLibraryRows(db, source, clip));
        for (const auto &entry : image.at("rows")) {
            if (!entry.at("after").is_null())
                continue;
            const auto &row = entry.at("before");
            const auto &table = entry.at("table");
            if (table == "tracks" && !clip && db.tableExists("clip_slots")) {
                SQLite::Statement slotted(db, "SELECT 1 FROM clip_slots WHERE track_id=? AND clip_id IS NOT NULL LIMIT 1");
                slotted.bind(1, row.at("id").get<Id>());
                item.omittedSessionClips = item.omittedSessionClips || slotted.executeStep();
            } else if (table == "audio_clips") {
                const auto id = row.at("media_id").get<Id>();
                if (!item.media.contains(id))
                    item.media.emplace(id, media::mediaRow(db, id));
            } else if (table == "devices" && !row.at("plugin_ref_id").is_null()) {
                const auto id = row.at("plugin_ref_id").get<Id>();
                if (!item.plugins.contains(id))
                    item.plugins.emplace(id, detail::captureRow(db, "plugin_refs", "id", id).value());
            } else if (table == "plugin_state") {
                const auto hash = row.at("state_hash").get<std::string>();
                if (!item.states.contains(hash)) {
                    auto bytes = store.getStateBlob(hash);
                    if (!bytes)
                        throw std::runtime_error("A device state is missing from this project.");
                    item.states.emplace(hash, std::move(*bytes));
                }
                if (row.at("stream_role").get<std::string>().starts_with("sample:")) {
                    const auto &bytes = item.states.at(hash);
                    const auto state = json_reader::fromCbor(bytes);
                    const auto sample = device::inspectBuiltinSample(state);
                    if (sample.empty || sample.mediaHash.empty())
                        continue;
                    SQLite::Statement find(db, "SELECT id FROM media_files WHERE hash_blake3=?");
                    find.bind(1, sample.mediaHash);
                    if (!find.executeStep()) {
                        // A portable preset carries its own source in the state blob.
                        const auto sourceData = state.find("source_f32le");
                        if (sourceData != state.end() && sourceData->is_binary()) {
                            const auto size = sourceData->get_binary().size();
                            const auto channels = state.value("channels", 1);
                            if (size > 0 && size <= device::builtinSampleMaxFrames * 4 && (channels == 1 || channels == 2) &&
                                size % (4 * static_cast<std::size_t>(channels)) == 0)
                                continue;
                        }
                        throw std::runtime_error("A device sample is missing from this project.");
                    }
                    const auto id = find.getColumn(0).getInt64();
                    item.media.try_emplace(id, media::mediaRow(db, id));
                }
            }
        }
    };
    if (track != 0 || clip) {
        collect(track);
    } else {
        SQLite::Statement read(db, "SELECT id FROM tracks WHERE parent_id IS NULL AND kind NOT IN ('master','return') "
                                   "ORDER BY index_in_parent,id");
        while (read.executeStep())
            collect(read.getColumn(0).getInt64());
        if (item.tracks.empty())
            throw std::runtime_error("The project contains no tracks to import.");
    }
    snapshot.commit();
    return item;
}
Transfer prepare(Store &store, const Item &item, Id target, Id tick, Id retainedDeviceId, double referenceRate, bool copyIn) {
    if (audio::onAudioThread) throw std::runtime_error("Browser transfers require the owner thread");
    auto &db = store.db();
    Transfer transfer;
    transfer.source = appliedSource(store);
    SQLite::Transaction snapshot(db);
    transfer.options.expectHead.emplace(OpJournal(store).headSeq());
    auto index = db.execAndGet("SELECT coalesce(max(index_in_parent),-1)+1 FROM tracks "
                                     "WHERE parent_id IS NULL AND kind NOT IN ('master','return')").getInt64();
    if (item.tracks.empty() || (item.clip && item.tracks.size() != 1))
        throw std::runtime_error("Invalid Browser track selection.");
    // A single allocation context prevents separate roots from receiving the same new IDs.
    RowIds ids(db);
    std::vector<detail::ClipDropTrack> copies;
    const bool acceptsVariations = db.tableExists("note_variations");
    std::vector<Id> indices;
    for (const auto &image : item.tracks) {
        if (!acceptsVariations && !transfer.omittedVariations) {
            const auto &rows = image.at("rows");
            transfer.omittedVariations = std::any_of(rows.begin(), rows.end(), [](const auto &entry) {
                return entry.at("table") == "note_variations";
            });
        }
        if (!indices.empty())
            index = edit::addTime(index, 1);
        indices.push_back(index);
    }
    // The tracks of one song come in together, so a route between two of
    // them follows both copies.
    if (item.clip)
        copies.push_back(detail::cloneLibraryRows(db, item.tracks.front(), item.clip, indices.front(),
                                                  retainedDeviceId, ids));
    else
        copies = detail::cloneLibraryTracks(db, item.tracks, indices, retainedDeviceId, ids);
    transfer.track = copies.front().id;
    transfer.clip = copies.front().clip;
    if (!item.clip || target == 0)
        dependencies(store, item, copies.front().contents.at("rows"), transfer, true, copyIn,
                     std::span<detail::ClipDropTrack>(copies).subspan(1));
    std::vector<Payload> states;
    for (auto &copy : copies) {
        auto &rows = copy.contents.at("rows");
        // The journal admits state bytes only for explicit device.loadState ops.
        // Keep those in the same transaction, after creating their devices.
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto &entry) {
            if (entry.at("table") != "plugin_state")
                return false;
            states.push_back(entry.at("before"));
            return true;
        }), rows.end());
        std::string kind;
        for (auto &entry : rows) {
            auto &row = entry.at("before");
            if (entry.at("table") == "tracks" && row.at("id") == copy.id)
                kind = row.at("kind").get<std::string>();
            if (item.clip && entry.at("table") == "clips") {
                const bool linear = row.at("time_base") == 1;
                const auto start = linear ? edit::TimeMap(db).nanos(tick) : tick;
                const auto &length = row.at(linear ? "length_ns" : "length_ticks");
                if (!length.is_null())
                    (void)edit::addTime(start, length.get<Id>());
                row[linear ? "pos_ns" : "pos_ticks"] = start;
                row["lane_id"] = nullptr;
            }
        }
        if (target != 0 && item.clip) {
            clearCoveredSpan(store, rows, transfer, target, referenceRate);
            placeClip(store, item, rows, transfer, target, copyIn);
        } else {
            append(transfer, "track.create", {{"id", copy.id}, {"kind", kind}, {"contents", std::move(copy.contents)}},
                   "track", copy.id);
        }
    }
    if (!transfer.inputs.stateBlobs.empty())
        for (const auto &state : states) {
            const auto id = state.at("device_id").get<Id>();
            append(transfer, "device.loadState", {{"dev", id}, {"role", state.at("stream_role")},
                   {"hash", state.at("state_hash")}, {"hint", state.at("format_hint")}}, "device", id);
        }
    snapshot.commit();
    return transfer;
}
CommitResult commit(Store &store, const Transfer &transfer, Actor actor) {
    auto requests = transfer.requests;
    for (auto &op : requests)
        op.actor = actor;
    return clip_edit::commitWithImports(store, transfer.imports, transfer.options, [&](const CommitOptions &options) {
        return OpJournal(store).commitCaptured(requests, transfer.source, options, transfer.inputs);
    });
}
} // namespace adi::library
