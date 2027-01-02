// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/bounce_commands.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/bounce_routing.hpp"
#include "adi/blob.hpp"
#include "adi/device_param_ref.hpp"
#include "adi/store_rows.hpp"
#include "adi/media/media_ops.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include "adi/render/admitted_render.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/plan.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/row_capture.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"
#include "adi/track_recording.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <cmath>
#include <limits>
#include <stdexcept>
namespace adi::clip_edit {
struct TrackBounce::Data {
    MaterialEdit material;
    std::uint64_t generation = 0;
    bool committed = false;
};
namespace {
void add(std::vector<OpRequest> &rows, const std::string &type, Payload payload) {
    OpRequest op;
    op.opType = type;
    op.payload = std::move(payload);
    op.label = "Bounce to New Track";
    rows.push_back(std::move(op));
}
bool exists(SQLite::Database &db, const char *table, std::int64_t id) {
    SQLite::Statement q(db, std::string("SELECT 1 FROM ") + table + " WHERE id=?");
    q.bind(1, id);
    return q.executeStep();
}
bool trackOrAncestorLocked(SQLite::Database &db, std::int64_t track) {
    SQLite::Statement locked(db,
        "WITH RECURSIVE enclosing(id,parent_id,locked) AS ("
        " SELECT id,parent_id,locked FROM tracks WHERE id=?"
        " UNION SELECT t.id,t.parent_id,t.locked FROM tracks t JOIN enclosing e ON t.id=e.parent_id)"
        " SELECT 1 FROM enclosing WHERE locked<>0 LIMIT 1");
    locked.bind(1, track);
    return locked.executeStep();
}
bool trackOrDescendantLocked(SQLite::Database &db, std::int64_t track) {
    SQLite::Statement locked(db,
        "WITH RECURSIVE subtree(id,locked) AS ("
        " SELECT id,locked FROM tracks WHERE id=?"
        " UNION SELECT t.id,t.locked FROM tracks t JOIN subtree s ON t.parent_id=s.id)"
        " SELECT 1 FROM subtree WHERE locked<>0 LIMIT 1");
    locked.bind(1, track);
    return locked.executeStep();
}
// track.create's captured image supports mixer fields without separate ops,
// including pan law and VCA membership. Read track defaults from the schema.
Payload bouncedTrackContents(SQLite::Database &db, const Payload &track, Payload mixer,
                             std::optional<Payload> splitPan, std::optional<Payload> trackOutput) {
    const auto id = track.at("id").get<std::int64_t>();
    SQLite::Statement table(db, "SELECT sql FROM sqlite_master WHERE type='table' AND name='tracks'");
    if (!table.executeStep())
        throw std::runtime_error("bounce cannot read the track schema");
    SQLite::Database defaults(":memory:", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    defaults.exec("PRAGMA foreign_keys=OFF");
    defaults.exec(table.getColumn(0).getString());
    detail::restoreRow(defaults, "tracks", {{"id", id}, {"kind", "audio"}, {"name", track.at("name")},
        {"parent_id", track.at("parent")}, {"index_in_parent", track.at("index")},
        {"monitor_mode", kNewAudioTrackMonitorMode}});
    const auto root = detail::captureRow(defaults, "tracks", "id", id);
    if (!root)
        throw std::runtime_error("bounce cannot capture the new track");
    auto rows = Payload::array();
    // The undo image's canonical order is table name, then key.
    if (splitPan) {
        (*splitPan)["track_id"] = id;
        rows.push_back({{"table", "mixer_pan_settings"}, {"key", {{"track_id", id}}},
                        {"before", std::move(*splitPan)}, {"after", nullptr}});
    }
    mixer["track_id"] = id;
    mixer["input_gain_db"] = 0.; // The wet render contains the source's input gain.
    rows.push_back({{"table", "mixer_strip"}, {"key", {{"track_id", id}}},
                    {"before", std::move(mixer)}, {"after", nullptr}});
    if (trackOutput) {
        (*trackOutput)["track_id"] = id;
        rows.push_back({{"table", "track_outputs"}, {"key", {{"track_id", id}}},
                        {"before", std::move(*trackOutput)}, {"after", nullptr}});
    }
    rows.push_back({{"table", "tracks"}, {"key", {{"id", id}}}, {"before", *root}, {"after", nullptr}});
    return {{"version", 1}, {"root", id}, {"rows", std::move(rows)}};
}
void copySends(SQLite::Database &db, std::vector<OpRequest> &prefix, const TrackBounceOptions &options) {
    RowIds ids(db);
    if (options.routingId > 0)
        ids.reserve("routing", options.routingId);
    SQLite::Statement sends(db, "SELECT * FROM routing WHERE src_kind='track' AND src_id=? AND kind='send' ORDER BY ord,id");
    sends.bind(1, options.sourceTrack);
    while (sends.executeStep()) {
        auto row = detail::captureQueryRow(sends);
        const auto original = row.at("id").get<std::int64_t>();
        const auto id = ids.next("routing");
        auto tap = detail::captureRow(db, "routing_send_taps", "routing_id", original);
        row["id"] = id;
        row["src_id"] = options.newTrack;
        Payload route{{"id", id}, {"srcKind", "track"}, {"src", options.newTrack},
                      {"dstKind", row.at("dst_kind")}, {"dst", row.at("dst_id")}, {"kind", "send"},
                      {"row", std::move(row)}};
        if (tap) {
            (*tap)["routing_id"] = id;
            route["sendTapRow"] = std::move(*tap);
        }
        add(prefix, "routing.connect", std::move(route));
    }
}
// Only the private render copy may change. Keep solos within the source
// and its MIDI To feeds, whose notes otherwise stop at the sender's strip.
void isolateBounce(Store &store, render::Control &control, const rows::Model &model,
                   std::set<std::int64_t> tracks, std::int64_t group,
                   const std::vector<std::int64_t> &omit) {
    // A live Group is tapped after its strip. Capture the bus before
    // its own mute, enclosing group mutes and outside solos, retaining the mix inside the Group.
    std::vector<std::int64_t> unmuteGroups, ancestorMuteLanes, outsideSolos;
    if (group) {
        std::map<std::int64_t, const rows::Track *> byId;
        for (const auto &track : model.tracks)
            byId[track.id] = &track;
        std::set<std::int64_t> ancestors, seen;
        for (std::optional<std::int64_t> cur = group; cur && seen.insert(*cur).second;) {
            const auto it = byId.find(*cur);
            if (it == byId.end()) break;
            if (it->second->muted) unmuteGroups.push_back(*cur);
            if (*cur != group) ancestors.insert(*cur);
            cur = it->second->parentId;
        }
        for (const auto &lane : model.automationLanes) {
            if (lane.enabled && lane.ownerKind == "track" && lane.paramRef == "mute" &&
                ancestors.contains(lane.ownerId))
                ancestorMuteLanes.push_back(lane.id);
        }
    }
    if (std::ranges::any_of(model.tracks, &rows::Track::soloed)) {
        const auto original = tracks.size();
        for (bool changed = true; changed;) {
            changed = false;
            for (const auto &track : model.tracks) {
                if (track.midiTrackOutput && tracks.contains(track.midiTrackOutput->destination) &&
                    tracks.insert(track.id).second)
                    changed = true;
                if (track.audioInput && track.audioInput->tap == engine::Tap::PluginOutput &&
                    tracks.contains(track.id) && tracks.insert(track.audioInput->sourceTrack).second)
                    changed = true;
            }
        }
        if (group || tracks.size() != original)
            for (const auto &track : model.tracks)
                if (track.soloed && !tracks.contains(track.id))
                    outsideSolos.push_back(track.id);
    }
    if (omit.empty() && unmuteGroups.empty() && ancestorMuteLanes.empty() && outsideSolos.empty())
        return;
    std::shared_ptr<const render::PinnedProject> isolated;
    if (control.pinnedProject) {
        StoreError err{};
        auto sourcePinned = Store::open(control.pinnedProject->path(), err, true);
        if (!sourcePinned || err != StoreError::Ok)
            throw std::runtime_error("cannot open the project's pinned bounce revision");
        isolated = render::PinnedProject::capture(*sourcePinned);
    } else {
        isolated = render::PinnedProject::capture(store);
    }
    control.pinnedProject = std::move(isolated);
    SQLite::Database copy(media::pathUtf8(control.pinnedProject->path()), SQLite::OPEN_READWRITE);
    const auto update = [&](const char *sql, const std::vector<std::int64_t> &ids) {
        if (ids.empty()) return;
        SQLite::Statement statement(copy, sql);
        for (const auto id : ids) {
            statement.bind(1, id);
            statement.exec();
            statement.reset();
        }
    };
    update("UPDATE tracks SET muted=0 WHERE id=?", unmuteGroups);
    update("UPDATE automation_lanes SET enabled=0 WHERE id=?", ancestorMuteLanes);
    update("UPDATE tracks SET soloed=0 WHERE id=?", outsideSolos);
    // Skipped clips must not feed a later selected clip's effects.
    update("UPDATE clips SET muted=1 WHERE id=?", omit);
}
void isolateTrack(Store &store, render::Control &control, std::int64_t source, bool group) {
    rows::Model model;
    {
        std::unique_ptr<Store> pinned;
        if (control.pinnedProject) {
            StoreError err{};
            pinned = Store::open(control.pinnedProject->path(), err, true);
            if (!pinned || err != StoreError::Ok)
                throw std::runtime_error("cannot open the project's pinned bounce revision");
        }
        auto &effective = pinned ? *pinned : store;
        if (!group) {
            const bool hasMidi = effective.db().tableExists("midi_track_outputs");
            const bool hasInputs = effective.db().tableExists("track_inputs");
            if (!hasMidi && !hasInputs) return;
            if (effective.db().execAndGet("SELECT EXISTS(SELECT 1 FROM tracks WHERE soloed=1)").getInt() == 0)
                return;
            if (hasMidi && !hasInputs) {
                SQLite::Statement sender(effective.db(),
                                         "SELECT 1 FROM midi_track_outputs WHERE destination_track_id=?");
                sender.bind(1, source);
                if (!sender.executeStep()) return;
            } else if (!hasMidi && hasInputs) {
                SQLite::Statement sender(effective.db(),
                                         "SELECT 1 FROM track_inputs WHERE track_id=? AND tap='plugin_output'");
                sender.bind(1, source);
                if (!sender.executeStep()) return;
            }
        }
        model = rows::readModel(effective);
    }
    auto tracks = group ? freeze::groupMembers(model, source) : std::set<std::int64_t>{source};
    isolateBounce(store, control, model, std::move(tracks), group ? source : 0, {});
}
} // namespace
bool TrackBounce::ready() const noexcept {
    return data_ && !data_->committed && data_->material.edit.ok && error_.empty();
}
TrackBounce prepareBounceToNewTrack(Store &store, const TrackBounceOptions &options,
                                    engine::DeviceLoader loader, render::Control control) {
    TrackBounce result;
    try {
        const render::detail::RenderAdmission admission(control, "Bounce to New Track");
        if (options.sourceTrack <= 0 || options.newTrack <= 0 || options.clipId <= 0 ||
            options.mediaId <= 0 || options.sourceTrack == options.newTrack)
            throw std::invalid_argument(
                "Bounce to New Track requires distinct positive allocated identities");
        const auto rate = options.job.session.sampleRate;
        if (!std::isfinite(rate) || rate < 8000 || rate > 768000 || std::floor(rate) != rate ||
            options.job.beginSample < 0 || options.job.endSample <= options.job.beginSample ||
            options.job.endSample > (std::int64_t{1} << 50))
            throw std::invalid_argument("invalid Bounce to New Track render range/rate");
        std::optional<std::int64_t> head;
        std::vector<OpRequest> prefix, silence;
        bool liveGroup = false;
        std::string name;
        {
            SQLite::Transaction capture(store.db(), SQLite::TransactionBehavior::DEFERRED);
            head = OpJournal(store).headSeq();
            if (exists(store.db(), "tracks", options.newTrack) || exists(store.db(), "clips", options.clipId))
                throw std::runtime_error("bounce target identity already exists");
            SQLite::Statement source(
                store.db(),
                "SELECT kind,name,parent_id,index_in_parent,color,locked,frozen FROM tracks WHERE id=?");
            source.bind(1, options.sourceTrack);
            if (!source.executeStep() ||
                (source.getColumn(0).getString() != "audio" && source.getColumn(0).getString() != "midi" &&
                 source.getColumn(0).getString() != "instrument" &&
                 source.getColumn(0).getString() != "group") ||
                source.getColumn(5).getInt() != 0 ||
                trackOrAncestorLocked(store.db(), options.sourceTrack) ||
                (source.getColumn(0).getString() == "group" && trackOrDescendantLocked(store.db(), options.sourceTrack)) ||
                (!options.copyMixerSettings && source.getColumn(6).getInt() != 0))
                throw std::runtime_error(
                    "bounce source is missing, locked, frozen or not a regular track/group");
            liveGroup = source.getColumn(0).getString() == "group" && source.getColumn(6).getInt() == 0;
            name = options.name.empty() ? source.getColumn(1).getString() + " (Bounce)" : options.name;
            const Payload parent =
                source.getColumn(2).isNull() ? Payload(nullptr) : Payload(source.getColumn(2).getInt64());
            const auto oldIndex = source.getColumn(3).getInt64();
            if (options.priorSiblings<0 || oldIndex >= std::numeric_limits<std::int64_t>::max()-options.priorSiblings)
                throw std::runtime_error("bounce sibling index overflows");
            const auto index = oldIndex + 1;
            SQLite::Statement siblings(store.db(), "SELECT id,index_in_parent FROM tracks WHERE parent_id IS "
                                                   "? AND index_in_parent>=? ORDER BY index_in_parent,id");
            if (parent.is_null())
                siblings.bind(1);
            else
                siblings.bind(1, parent.get<std::int64_t>());
            siblings.bind(2, index);
            while (siblings.executeStep()) {
                const auto previous = siblings.getColumn(1).getInt64();
                if (previous >= std::numeric_limits<std::int64_t>::max()-options.priorSiblings)
                    throw std::runtime_error("bounce sibling index overflows");
                add(prefix, "track.reorder",
                    {{"id", siblings.getColumn(0).getInt64()}, {"index", previous + 1 + options.priorSiblings}});
            }
            Payload track{{"id", options.newTrack}, {"kind", "audio"}, {"name", name},
                          {"parent", parent}, {"index", index + options.priorSiblings}};
            if (options.copyMixerSettings) {
                auto mixer = detail::captureRow(store.db(), "mixer_strip", "track_id", options.sourceTrack);
                if (mixer) {
                    auto splitPan = detail::captureRow(store.db(), "mixer_pan_settings", "track_id", options.sourceTrack);
                    auto trackOutput = store.db().tableExists("track_outputs")
                                           ? detail::captureRow(store.db(), "track_outputs", "track_id", options.sourceTrack)
                                           : std::nullopt;
                    track["contents"] = bouncedTrackContents(store.db(), track, std::move(*mixer), std::move(splitPan),
                                                             std::move(trackOutput));
                }
            }
            add(prefix, "track.create", std::move(track));
            if (!source.getColumn(4).isNull()) {
                const auto color = source.getColumn(4).getInt64();
                if (color < 0 || color > 69)
                    throw std::runtime_error("bounce source color is not a Live palette index");
                add(prefix, "track.setColor", {{"id", options.newTrack}, {"color", color}});
            }
            SQLite::Statement route(store.db(), "SELECT dst_kind,dst_id FROM routing WHERE src_kind='track' "
                                                "AND src_id=? AND kind='main' AND origin='user' ORDER BY id");
            route.bind(1, options.sourceTrack);
            if (route.executeStep()) {
                if (options.routingId <= 0 || exists(store.db(), "routing", options.routingId))
                    throw std::runtime_error(
                        "bounce needs a free routing id for the source's explicit Main destination");
                add(prefix, "routing.connect",
                    {{"id", options.routingId},
                     {"srcKind", "track"},
                     {"src", options.newTrack},
                     {"dstKind", route.getColumn(0).getString()},
                     {"dst", route.getColumn(1).getInt64()},
                     {"kind", "main"}});
                if (route.executeStep())
                    throw std::runtime_error("bounce source has multiple explicit Main destinations");
            }
            if (options.copyMixerSettings)
                copySends(store.db(), prefix, options);
            if (options.muteOriginal) {
                // Frozen and group output is not the sum of clips on the root track.
                if (!options.copyMixerSettings || source.getColumn(0).getString() == "group" || source.getColumn(6).getInt() != 0) {
                    add(silence, "track.setMute", {{"id", options.sourceTrack}, {"muted", true}});
                } else {
                    const auto begin = edit::nanosFromSeconds(static_cast<double>(options.job.beginSample) / rate);
                    const auto end = edit::nanosFromSeconds(static_cast<double>(options.job.endSample) / rate);
                    edit::TimeMap time(store.db());
                    SQLite::Statement clips(store.db(), "SELECT id,time_base,pos_ticks,length_ticks,pos_ns,length_ns FROM clips "
                                                       "WHERE track_id=? AND lane_id IS NULL AND muted=0" +
                                                       engine::excludeSlotClips(store.db(), "clips.id") +
                                                       " ORDER BY id");
                    clips.bind(1, options.sourceTrack);
                    while (clips.executeStep()) {
                        const bool absolute = clips.getColumn(1).getInt() != 0;
                        const auto at = clips.getColumn(absolute ? 4 : 2).getInt64();
                        const auto last = edit::addTime(at, clips.getColumn(absolute ? 5 : 3).getInt64());
                        const auto clipBegin = absolute ? at : time.nanos(at);
                        const auto clipEnd = absolute ? last : time.nanos(last);
                        if (clipBegin >= end || clipEnd <= begin)
                            continue;
                        if (clipBegin < begin || clipEnd > end)
                            throw std::runtime_error("To mute the source after bouncing, include its whole overlapping clips.");
                        add(silence, "clip.setMute", {{"id", clips.getColumn(0).getInt64()}, {"muted", true}});
                    }
                }
            }
            capture.commit();
        }
        isolateTrack(store, control, options.sourceTrack, liveGroup);
        BounceOptions bounce;
        bounce.job = options.job;
        bounce.job.source = {options.sourceTrack,
                             options.copyMixerSettings ? engine::OfflineTap::PreFader : engine::OfflineTap::PostFader};
        bounce.job.regionId.reset();
        bounce.destination.track = options.newTrack;
        bounce.destination.clipId = options.clipId;
        bounce.destination.mediaId = options.mediaId;
        const auto placement = edit::nanosFromSeconds(static_cast<double>(options.job.beginSample) / rate);
        if (std::llround(static_cast<double>(placement) * rate / 1e9) != options.job.beginSample)
            throw std::runtime_error("bounce placement cannot preserve its source sample");
        bounce.destination.at = {1, placement};
        auto data = std::make_shared<TrackBounce::Data>();
        data->generation = options.documentGeneration;
        data->material = prepareBounce(store, bounce, std::move(loader), std::move(control));
        if (!data->material.edit.ok)
            throw std::runtime_error(data->material.edit.error);
        if (!data->material.edit.options.expectHead || *data->material.edit.options.expectHead != head)
            throw std::runtime_error("project changed before track-bounce capture");
        auto &requests = data->material.edit.requests;
        requests.insert(requests.begin(), prefix.begin(), prefix.end());
        add(requests, "clip.setName", {{"id", options.clipId}, {"name", name}});
        requests.insert(requests.end(), silence.begin(), silence.end());
        for (auto &op : requests)
            op.label = "Bounce to New Track";
        result.data_ = std::move(data);
    } catch (const std::exception &error) {
        result.error_ = error.what();
    }
    return result;
}
TrackBounce prepareBounceSelection(Store &store, const TrackBounceOptions &settings, const RangeSelection &range,
                                   std::span<const std::int64_t> picked, engine::DeviceLoader loader, render::Control control) {
    if (audio::onAudioThread) return {};
    TrackBounce result;
    try {
        const render::detail::RenderAdmission admission(control, "Bounce to New Track");
        const auto rate = settings.job.session.sampleRate;
        edit::TimeMap clock(store.db());
        const auto ns = [&](TimePoint point) { return point.base ? point.value : clock.nanos(point.value); };
        const auto sample = [rate](std::int64_t time) {
            return static_cast<std::int64_t>(std::llround(static_cast<double>(time)*rate/1.e9));
        };
        const auto begin = ns(range.begin);
        auto end = ns(range.end);
        if (!std::isfinite(rate) || rate<8000 || rate>768000 || begin<0 || end<=begin ||
            (picked.empty() && sample(begin)>=sample(end)))
            throw std::runtime_error("invalid Bounce selection");

        struct Piece {
            std::int64_t source, start, finish;
            std::string name;
            bool startsInside;
            std::int64_t frozenSource;
        };
        std::map<std::int64_t,std::vector<Piece>> pieces;
        std::vector<ClipSplit> splits;
        const auto head = OpJournal(store).headSeq();
        auto model = rows::readModel(store);
        const std::set<std::int64_t> selected(picked.begin(),picked.end());
        std::set<std::int64_t> tracks(range.tracks.begin(),range.tracks.end());
        std::map<std::int64_t,std::int64_t> frozen;
        std::int64_t group = 0;
        for (const auto &track : model.tracks) {
            if (track.frozen) frozen[track.id] = track.id;
            if (selected.empty() && tracks.size()==1 && tracks.contains(track.id) && track.kind=="group") {
                group = track.id;
                tracks = freeze::groupMembers(model,group);
            }
        }
        if (group)
            for (const auto memberId : tracks)
                if (trackOrAncestorLocked(store.db(), memberId))
                    throw std::runtime_error("unlock every track in the group before bouncing");
        // Group members share the root's cache even though their own frozen flag is clear.
        for (const auto &[root,members] : freeze::groups(store.db()))
            for (const auto &member : members) frozen[member.id] = root;
        std::vector<std::int64_t> omit;
        std::set<std::int64_t> uncovered, audioTracks;
        for (const auto &clip : model.clips) {
            if (clip.laneId || clip.muted || !tracks.contains(clip.trackId)) continue;
            const auto source = group ? group : clip.trackId;
            const auto owner = frozen.find(frozen.contains(source) ? source : clip.trackId);
            const auto frozenSource = owner == frozen.end() ? 0 : owner->second;
            if (!selected.empty() && !selected.contains(clip.id)) {
                if (frozenSource) uncovered.insert(frozenSource);
                else omit.push_back(clip.id);
                continue;
            }
            const auto start = clip.timeBase ? *clip.posNs : clock.nanos(*clip.posTicks);
            const auto last = clip.timeBase ? edit::addTime(start,*clip.lengthNs)
                                            : clock.nanos(edit::addTime(*clip.posTicks,*clip.lengthTicks));
            // A whole clip pick carries its projected end tick. Recover the
            // exact linear end without widening a user's time selection.
            if (!selected.empty() && clip.timeBase && !range.end.base && last > end && clock.ticks(last) == range.end.value)
                end = last;
            const bool left = sample(start)<sample(begin), right = sample(last)>sample(end);
            // Muting the cache also silences clips completely outside the selection.
            if (frozenSource && (left || right)) uncovered.insert(frozenSource);
            if (sample(start)>=sample(end) || sample(last)<=sample(begin)) continue;
            if (frozenSource && (group ? !tracks.contains(frozenSource) : frozenSource != source))
                throw std::runtime_error("To bounce a frozen Group, select the whole Group.");
            if (!frozenSource && (left || right))
                splits.push_back({clip.id,left ? range.begin : range.end,
                                  left && right ? std::optional(range.end) : std::nullopt});
            if (clip.kind == "audio") audioTracks.insert(source);
            pieces[source].push_back({clip.id,left ? begin : start,right ? end : last,clip.name,left,frozenSource});
        }
        if (pieces.empty()) throw std::runtime_error("no active clips to bounce");
        for (const auto &entry : pieces)
            if (trackOrAncestorLocked(store.db(), entry.first))
                throw std::runtime_error("unlock the track or its enclosing group before bouncing");
        isolateBounce(store, control, model, std::move(tracks), frozen.contains(group) ? 0 : group, omit);
        std::erase_if(model.tracks,[&](const auto &track) { return !pieces.contains(track.id); });
        for (const auto &track : model.tracks) {
            for (const auto &piece : pieces.at(track.id))
                if (uncovered.contains(piece.frozenSource))
                    throw std::runtime_error("To bounce a frozen track, include all active clips in full.");
            if ((track.kind!="midi" && track.kind!="instrument") || audioTracks.contains(track.id)) continue;
            SQLite::Statement instrument(store.db(),
                "WITH RECURSIVE chains(id) AS ("
                " SELECT id FROM device_chains WHERE track_id=?"
                " UNION"
                " SELECT c.id FROM device_chains c JOIN devices d ON d.id=c.parent_device_id"
                " JOIN chains p ON p.id=d.chain_id WHERE d.is_rack=1 AND d.rack_kind IS NULL) "
                "SELECT 1 FROM chains c JOIN devices d ON d.chain_id=c.id "
                "LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id "
                "WHERE COALESCE(NULLIF(p.subtype,''),d.rack_kind,'') IN ('instrument','drum') LIMIT 1");
            instrument.bind(1,track.id);
            if (!instrument.executeStep()) {
                // SC-697: named as its header shows it (render::Control::shownNames).
                const auto shown = control.shownNames.find(track.id);
                throw std::runtime_error("Track \""+(shown == control.shownNames.end() ? track.name : shown->second)+
                                         "\" cannot be bounced because it has no audio output.");
            }
        }
        auto data = std::make_shared<TrackBounce::Data>();
        data->generation = settings.documentGeneration;
        auto &batch = data->material;
        auto &requests = batch.edit.requests;
        RowIds ids(store.db());
        std::map<std::int64_t,std::int64_t> rightIds;
        if (!splits.empty()) {
            auto captured = prepareSplits(store,splits,rate);
            if (!captured.refused.empty()) throw std::runtime_error(captured.refused.front().error);
            if (!captured.edit.ok) throw std::runtime_error(captured.edit.error);
            requests = std::move(captured.edit.requests);
            for (const auto &split : requests) {
                const auto original = split.payload.at("id").get<std::int64_t>();
                for (const auto &change : split.payload.at("changes")) {
                    if (change.at("table")!="clips" || !change.at("before").is_null()) continue;
                    const auto id = change.at("id").get<std::int64_t>();
                    ids.reserve("clips",id);
                    // Two cuts allocate the middle before the right tail.
                    auto &middle = rightIds[original];
                    if (!middle || id<middle) middle = id;
                }
            }
        }
        std::sort(model.tracks.begin(),model.tracks.end(),[](const auto &a,const auto &b) {
            return std::tie(a.parentId,a.indexInParent,a.id)<std::tie(b.parentId,b.indexInParent,b.id);
        });
        std::map<std::optional<std::int64_t>,std::int64_t> inserted;
        std::map<std::string,std::int64_t> mediaByHash;
        for (const auto &track : model.tracks) {
            auto options = settings;
            options.sourceTrack = track.id;
            options.newTrack = ids.next("tracks");
            options.clipId = ids.next("clips");
            options.routingId = ids.next("routing");
            options.mediaId = ids.next("media_files");
            options.priorSiblings = inserted[track.parentId]++;
            // A Group lane produces one post-mixer clip spanning the selection.
            options.copyMixerSettings = !group || track.frozen;
            options.muteOriginal = false;
            options.job.beginSample = sample(begin);
            options.job.endSample = sample(end);
            auto wet = prepareBounceToNewTrack(store,options,loader,control);
            if (!wet.ready()) throw std::runtime_error(wet.error());
            auto &rendered = wet.data_->material;
            if (!rendered.edit.options.expectHead || *rendered.edit.options.expectHead!=head)
                throw std::runtime_error("project changed during Bounce");
            batch.edit.sourceFile = rendered.edit.sourceFile;
            batch.edit.options.expectHead = rendered.edit.options.expectHead;
            std::optional<std::int64_t> shared;
            for (auto &request : rendered.edit.requests) {
                if (request.opType=="routing.connect") ids.reserve("routing",request.payload.at("id").get<std::int64_t>());
                if (request.opType=="media.import" || request.opType=="media.relink") {
                    const auto &row = request.opType=="media.import" ? request.payload.at("row") : request.payload;
                    const auto hash = row.at(request.opType=="media.import" ? "hash_blake3" : "hash").get<std::string>();
                    const auto [it,fresh] = mediaByHash.try_emplace(hash,request.payload.at("id").get<std::int64_t>());
                    if (!fresh) {
                        shared = it->second;
                        continue;
                    }
                }
                if (!group && request.opType=="clip.setName") continue;
                if (group || request.opType!="clip.duplicate") {
                    requests.push_back(std::move(request));
                    continue;
                }
                // Reuse the import's complete Warp-off image. Each clip is
                // a window into the same file on the selection's sample clock.
                bool first = true;
                for (const auto &piece : pieces.at(track.id)) {
                    const auto id = first ? options.clipId : ids.next("clips");
                    first = false;
                    auto window = request;
                    window.targetId = id;
                    window.payload["id"] = id;
                    for (auto &change : window.payload.at("changes")) {
                        change["id"] = id;
                        auto &row = change.at("after");
                        const auto table = change.at("table").get<std::string>();
                        row[table=="clips" ? "id" : "clip_id"] = id;
                        if (table=="clips") {
                            row["name"] = piece.name;
                            row["pos_ns"] = piece.start;
                            row["length_ns"] = piece.finish-piece.start;
                        } else if (table=="clip_playback_details") {
                            row["content_offset_ns"] = edit::nanosFromSeconds(
                                static_cast<double>(sample(piece.start)-sample(begin))/rate);
                        } else if (table=="audio_clips" && shared) row["media_id"] = *shared;
                    }
                    requests.push_back(std::move(window));
                }
            }
            for (const auto &piece : pieces.at(track.id)) {
                // A frozen source is one verified file. Leave its clips intact.
                if (piece.frozenSource) {
                    if (frozen.erase(piece.frozenSource))
                        add(requests,"track.setMute",{{"id",piece.frozenSource},{"muted",true}});
                    continue;
                }
                const auto muted = piece.startsInside ? rightIds.at(piece.source) : piece.source;
                add(requests,"clip.setMute",{{"id",muted},{"muted",true}});
            }
            if (!shared) batch.files.insert(batch.files.end(),rendered.files.begin(),rendered.files.end());
            if (track.muted) add(requests,"track.setMute",{{"id",options.newTrack},{"muted",true}});
        }
        for (auto &request : requests)
            request.label = pieces.size()>1 ? "Bounce to New Tracks" : "Bounce to New Track";
        batch.edit.ok = true;
        result.data_ = std::move(data);
    } catch (const std::exception &error) {
        result.error_ = error.what();
    }
    return result;
}
TrackBounce prepareBounceInPlace(Store &store, const InPlaceBounceOptions &options,
                                 engine::DeviceLoader loader, render::Control control) {
    TrackBounce result;
    try {
        const render::detail::RenderAdmission admission(control, "Bounce Track in Place");
        const auto rate = options.job.session.sampleRate;
        if (options.sourceTrack <= 0 || options.clipId <= 0 || options.mediaId <= 0 ||
            options.job.beginSample != 0 || options.job.endSample <= 0 ||
            options.job.endSample > (std::int64_t{1} << 50) || !std::isfinite(rate) || rate < 8000 ||
            rate > 768000 || std::floor(rate) != rate)
            throw std::invalid_argument(
                "Bounce in Place needs a whole-track range from zero and positive allocated ids");
        const auto endNs = edit::nanosFromSeconds(static_cast<double>(options.job.endSample) / rate);
        if (std::llround(static_cast<double>(endNs) * rate / 1e9) != options.job.endSample)
            throw std::runtime_error("Bounce in Place range cannot preserve its final sample");
        std::optional<std::int64_t> head;
        std::vector<OpRequest> conversion, devicesAfterBounce;
        std::string name;
        {
            SQLite::Transaction capture(store.db(), SQLite::TransactionBehavior::DEFERRED);
            head = OpJournal(store).headSeq();
            if (exists(store.db(), "clips", options.clipId))
                throw std::runtime_error("Bounce in Place clip identity already exists");
            SQLite::Statement track(store.db(),
                                    "SELECT kind,name,locked,frozen,record_armed FROM tracks WHERE id=?");
            track.bind(1, options.sourceTrack);
            if (!track.executeStep() ||
                (track.getColumn(0).getString() != "audio" && track.getColumn(0).getString() != "midi" &&
                 track.getColumn(0).getString() != "instrument") ||
                track.getColumn(2).getInt() != 0 ||
                trackOrAncestorLocked(store.db(), options.sourceTrack) || track.getColumn(3).getInt() != 0)
                throw std::runtime_error(
                    "Bounce in Place source is missing, locked, frozen or not a regular track");
            name = options.name.empty() ? track.getColumn(1).getString() + " (Bounce)" : options.name;
            if (options.replaceDevices && track.getColumn(0).getString() != "audio") {
                auto edits = freeze::audioTrackConversion(store, options.sourceTrack);
                for (auto &request : edits)
                    conversion.push_back(std::move(request));
            }
            SQLite::Statement incoming(store.db(), "SELECT 1 FROM routing WHERE dst_kind='track' AND "
                                                   "dst_id=? AND kind IN ('main','send') LIMIT 1");
            incoming.bind(1, options.sourceTrack);
            if (incoming.executeStep())
                throw std::runtime_error("Bounce in Place cannot retain live incoming audio while replacing "
                                         "its baked mix; use Bounce to New Track");
            edit::TimeMap time(store.db());
            SQLite::Statement clips(
                store.db(),
                "SELECT time_base,pos_ticks,length_ticks,pos_ns,length_ns FROM clips "
                "WHERE track_id=? AND lane_id IS NULL" + engine::excludeSlotClips(store.db(), "clips.id"));
            clips.bind(1, options.sourceTrack);
            while (clips.executeStep()) {
                const auto base = clips.getColumn(0).getInt();
                const auto position = clips.getColumn(base ? 3 : 1).getInt64(),
                           length = clips.getColumn(base ? 4 : 2).getInt64();
                if (position < 0 || length <= 0)
                    throw std::runtime_error("Bounce in Place requires finite clip extents");
                const auto last = edit::addTime(position, length);
                const auto lastNs = base ? last : time.nanos(last);
                if (lastNs > endNs)
                    throw std::runtime_error(
                        "Bounce in Place range must include every clip and the requested tail; use the "
                        "range-bounce producer for material edits");
            }
            bool bakesAudioProcessing = false;
            SQLite::Statement devices(
                store.db(),
                "WITH RECURSIVE instruments(id) AS ("
                " SELECT d.id FROM devices d LEFT JOIN plugin_refs r ON r.id=d.plugin_ref_id"
                " WHERE d.rack_kind IN ('instrument','drum') OR r.subtype='instrument'"
                " UNION"
                " SELECT p.id FROM instruments i JOIN devices d ON d.id=i.id"
                " JOIN device_chains c ON c.id=d.chain_id"
                " JOIN devices p ON p.id=c.parent_device_id"
                " WHERE p.is_rack=1 AND p.rack_kind IS NULL) "
                "SELECT d.id,d.enabled,"
                "CASE WHEN i.id IS NOT NULL THEN 'instrument' ELSE COALESCE(NULLIF(p.subtype,''),d.rack_kind,'') END "
                "FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                "LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id "
                "LEFT JOIN instruments i ON i.id=d.id "
                "WHERE c.track_id=? ORDER BY c.ord,c.id,d.ord,d.id");
            SQLite::Statement activator(store.db(),
                "SELECT a.id,d.clip_id FROM automation_lanes a JOIN automation_data d ON d.lane_id=a.id "
                "WHERE a.owner_kind='device' AND a.owner_id=? AND a.enabled=1 AND a.param_ref=? "
                "AND a.value_domain='enum' ORDER BY a.id");
            devices.bind(1, options.sourceTrack);
            while (devices.executeStep()) {
                const auto id = devices.getColumn(0).getInt64();
                const bool enabled = devices.getColumn(1).getInt() != 0;
                const auto subtype = devices.getColumn(2).getString();
                if (subtype != "instrument" && subtype != "drum" && subtype != "midi_effect") {
                    bakesAudioProcessing |= enabled;
                    // The activator is stepped and overrides manual bypass. A parked
                    // insert must stay off even where its automation would turn it on.
                    activator.bind(1, id);
                    activator.bind(2, std::string(kDeviceActivatorParamRef));
                    std::set<std::int64_t> active;
                    while (activator.executeStep()) {
                        const auto lane = activator.getColumn(0).getInt64();
                        if (active.contains(lane)) continue;
                        std::optional<std::int64_t> clip;
                        if (!activator.getColumn(1).isNull()) clip = activator.getColumn(1).getInt64();
                        const auto bytes = store.getAutomationData(lane, clip);
                        if (!bytes) throw std::runtime_error("Cannot read Device Activator automation");
                        const StreamReader<AutomationPoint> points(*bytes, FourCC::Automation);
                        if (!points.ok()) throw std::runtime_error("Invalid Device Activator automation");
                        for (std::uint32_t i = 0; i < points.count(); ++i)
                            if (const auto point = points.at(i); point && point->value >= 0.5) {
                                active.insert(lane);
                                break;
                            }
                    }
                    activator.reset();
                    bakesAudioProcessing |= !active.empty();
                    if (!options.replaceDevices)
                        for (const auto lane : active)
                            add(devicesAfterBounce, "automation.setLaneEnabled", {{"id", lane}, {"value", false}});
                }
                if (options.replaceDevices)
                    add(devicesAfterBounce, "device.remove", {{"id", id}});
                else if (enabled)
                    add(devicesAfterBounce, "device.setEnabled", {{"id", id}, {"enabled", false}});
            }
            SQLite::Statement gain(store.db(), "SELECT input_gain_db FROM mixer_strip WHERE track_id=?");
            gain.bind(1, options.sourceTrack);
            if (gain.executeStep() && gain.getColumn(0).getDouble() != 0) {
                bakesAudioProcessing = true;
                add(devicesAfterBounce, "mixer.setInputGain", {{"id", options.sourceTrack}, {"db", 0.0}});
            }
            if (bakesAudioProcessing) {
                const auto plan = engine::planGraph(rows::readModel(store));
                if (hasPreFxListener(plan, options.sourceTrack, options.replaceDevices))
                    throw std::runtime_error(
                        "Bounce in Place would change a Pre FX send, sidechain or track input. Change its tap first.");
            }
            if (track.getColumn(4).getInt() != 0)
                add(devicesAfterBounce, "track.setArm", {{"id", options.sourceTrack}, {"armed", false}});
            add(devicesAfterBounce, "session.clearTrackArmOverrides",
                {{"id", options.sourceTrack}, {"armed", false}});
            capture.commit();
        }
        isolateTrack(store, control, options.sourceTrack, false);
        BounceOptions bounce;
        bounce.job = options.job;
        bounce.job.source = {options.sourceTrack, engine::OfflineTap::PreFader};
        bounce.job.regionId.reset();
        bounce.destination.track = options.sourceTrack;
        bounce.destination.clipId = options.clipId;
        bounce.destination.mediaId = options.mediaId;
        bounce.destination.at = {1, 0};
        bounce.replace = RangeSelection{{options.sourceTrack}, {1, 0}, {1, endNs}};
        auto data = std::make_shared<TrackBounce::Data>();
        data->generation = options.documentGeneration;
        data->material = prepareBounce(store, bounce, std::move(loader), std::move(control));
        if (!data->material.edit.ok)
            throw std::runtime_error(data->material.edit.error);
        if (!data->material.edit.options.expectHead || *data->material.edit.options.expectHead != head)
            throw std::runtime_error("project changed before in-place capture");
        auto &requests = data->material.edit.requests;
        requests.insert(requests.begin(), conversion.begin(), conversion.end());
        requests.insert(requests.end(), devicesAfterBounce.begin(), devicesAfterBounce.end());
        add(requests, "clip.setName", {{"id", options.clipId}, {"name", name}});
        for (auto &op : requests)
            op.label = "Bounce in Place";
        result.data_ = std::move(data);
    } catch (const std::exception &error) {
        result.error_ = error.what();
    }
    return result;
}
CommitResult commitTrackBounce(Store &store, TrackBounce &bounce, std::uint64_t generation, Actor actor) {
    CommitResult result;
    if (!bounce.ready()) {
        result.error = bounce.error_.empty() ? "track bounce is absent or already committed" : bounce.error_;
        return result;
    }
    if (generation != bounce.data_->generation) {
        result.error = "track bounce belongs to a different document generation";
        return result;
    }
    result = commitMaterial(store, bounce.data_->material, actor);
    if (result.ok)
        bounce.data_->committed = true;
    return result;
}
} // namespace adi::clip_edit
