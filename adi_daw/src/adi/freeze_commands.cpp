// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/freeze_commands.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/bounce_routing.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/edit_rows.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/timeline_clips.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/freeze_state.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/render/private_copy.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/row_capture.hpp"
#include "adi/row_ids.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/track_image.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
namespace adi::freeze {
namespace fs = std::filesystem;
struct FreezeFiles {
    struct File {
        fs::path source, target;
        std::string hash;
    };
    render::FreezeAudioCapture capture;
    std::vector<OpRequest> requests;
    std::vector<File> files;
    bool committed = false;
};
bool FreezeEdit::ready() const noexcept {
    return files_ && !files_->committed && files_->capture.ready() && error_.empty();
}
namespace {
std::string identity(Store &store) {
    SQLite::Statement q(store.db(), "PRAGMA database_list");
    while (q.executeStep())
        if (q.getColumn(1).getString() == "main")
            return q.getColumn(2).getString();
    throw std::runtime_error("project filename is unavailable");
}
Payload identities(const engine::OfflineSourceInfo &source) {
    Payload values = Payload::array();
    for (const auto &device : source.devices)
        values.push_back({{"id", device.id},
                          {"format", device.identity.format},
                          {"uid", device.identity.uid},
                          {"version", device.identity.version},
                          {"vendor", device.identity.vendor}});
    return values;
}
OpRequest request(std::int64_t id, const Payload &before, const Payload &after, const char *label) {
    OpRequest q;
    q.opType = "track.setFreeze";
    q.payload = {{"id", id}, {"before", before}, {"after", after}};
    q.label = label;
    q.targetKind = "track";
    q.targetId = id;
    return q;
}
void destination(OpRequest &request, const fs::path &file, Store &store) {
    auto &paths = request.payload.at(request.opType == "media.import" ? "row" : "paths");
    paths["rel_path"] = media::pathUtf8(file.lexically_relative(media::projectFolder(store)));
    paths["abs_path_hint"] = media::pathUtf8(file);
    paths["missing"] = 0;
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
} // namespace
FreezeEdit prepareFreeze(Store &store, render::FreezeAudioCapture capture, std::uint64_t generation,
                         std::int64_t nextId, std::int64_t utc) {
    FreezeEdit result;
    try {
        if (audio::onAudioThread)
            throw std::runtime_error("freeze preparation requires the document owner or worker");
        if (!capture.ready() || capture.streams().empty())
            throw std::runtime_error("freeze capture is incomplete");
        if (capture.sourceGeneration() != generation || capture.sourceFile() != identity(store) ||
            capture.sourceHead() != OpJournal(store).headSeq())
            throw std::runtime_error("project changed since freeze capture");
        if (nextId <= 0 || nextId > std::numeric_limits<std::int64_t>::max() - 256)
            throw std::runtime_error("invalid freeze media ID range");
        auto files = std::make_shared<FreezeFiles>();
        files->capture = std::move(capture);
        SQLite::Transaction read(store.db(), SQLite::TransactionBehavior::DEFERRED);
        const auto model = rows::readModel(store);
        const auto tempo = engine::TempoMap::fromRows(model.tempo);
        const auto plan = engine::planGraph(model);
        if (!plan.problems.empty() || !model.problems.empty())
            throw std::runtime_error("freeze requires a fully resolved project");
        const auto job = files->capture.heavyJob();
        const auto stop = files->capture.stopToken();
        const double taps = 2.0 * static_cast<double>(files->capture.streams().size());
        double completed = 0;
        std::map<std::string, std::int64_t> mediaByHash;
        for (const auto &stream : files->capture.streams()) {
            const auto id = stream.track;
            const auto before = state(store.db(), id);
            const auto track = std::find_if(model.tracks.begin(), model.tracks.end(),
                                            [id](const auto &row) { return row.id == id; });
            if (track == model.tracks.end() ||
                (stream.wholeGroup
                     ? track->kind != "group"
                     : (track->kind != "audio" && track->kind != "midi" && track->kind != "instrument")) ||
                track->locked || trackOrAncestorLocked(store.db(), id) || track->frozen ||
                !before.at("render").is_null())
                throw std::runtime_error("freeze requires an unlocked, unfrozen track or group");
            for (const auto &edge : plan.edges)
                if (!stream.wholeGroup && plan.nodes.at(edge.to).trackId == id)
                    throw std::runtime_error("freeze is unavailable while the track receives audio or "
                                             "sidechain input from another track");
            if (!stream.wholeGroup && stream.source.prefixDevices.empty() &&
                std::ranges::any_of(engine::timelineClips(model), [id](const auto &clip) {
                    return clip.trackId == id && clip.kind == "midi" && !clip.muted;
                }))
                throw std::runtime_error(
                    "freeze cannot discard a forwarded MIDI stream; add its instrument to the track");
            FingerprintSpec spec;
            spec.root = id;
            spec.subtree = stream.wholeGroup;
            auto scoped = stream.wholeGroup ? groupMembers(model, id) : std::set<std::int64_t>{id};
            if (stream.wholeGroup) {
                for (const auto &member : model.tracks)
                    if (scoped.contains(member.id) && member.locked)
                        throw std::runtime_error("unlock every track in the group before freezing");
                checkGroup(model, id, scoped, false);
            }
            const auto capturedSource = fingerprint(store, spec);
            if (capturedSource.hash != stream.fingerprint)
                throw std::runtime_error("source changed after freeze render");
            std::int64_t mediaIds[2]{};
            std::int64_t frames = 0, rate = 0, channels = 0;
            for (unsigned point = 0; point < 2; ++point) {
                const auto source = point ? stream.postFx : stream.preFx;
                if (source.parent_path() != files->capture.directory())
                    throw std::runtime_error("freeze stream is not privately owned");
                audio::WavReader wave(source);
                if (point && (frames != static_cast<std::int64_t>(wave.frames()) ||
                              rate != wave.sampleRate() || channels != wave.channels()))
                    throw std::runtime_error("freeze tap formats disagree");
                if (wave.frames() > (std::uint64_t{1} << 50))
                    throw std::runtime_error("freeze file exceeds supported duration");
                frames = static_cast<std::int64_t>(wave.frames());
                rate = wave.sampleRate();
                channels = wave.channels();
                if (frames <= 0 || static_cast<long double>(frames) * 1000000000.0L / static_cast<long double>(rate) >
                                       static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
                    throw std::runtime_error("unsupported freeze duration");
                const auto size = static_cast<double>(fs::file_size(source));
                const auto hash = media::blake3File(source, stop, [&](std::uintmax_t bytes) {
                    if (job) job->setProgress((completed + static_cast<double>(bytes) / size) / taps);
                });
                if (stop.stop_requested()) throw std::runtime_error("freeze preparation cancelled");
                ++completed;
                if (!hash)
                    throw std::runtime_error("cannot hash freeze cache");
                if (const auto local = mediaByHash.find(hash.hex); local != mediaByHash.end()) {
                    mediaIds[point] = local->second;
                    continue;
                }
                OpRequest mediaRequest;
                const auto imported = media::prepareImport(store, source, nextId++, utc, mediaRequest,
                                                           nullptr, stop, false, &hash);
                if (!imported.ok)
                    throw std::runtime_error(imported.error);
                mediaIds[point] = imported.mediaId;
                mediaByHash.emplace(hash.hex, imported.mediaId);
                const auto target = media::projectFolder(store) / ("freeze-" + hash.hex + ".wav");
                if (imported.existing) {
                    mediaRequest.opType = "media.relink";
                    mediaRequest.payload = {
                        {"id", imported.mediaId}, {"hash", hash.hex}, {"paths", Payload::object()}};
                }
                destination(mediaRequest, target, store);
                files->requests.push_back(std::move(mediaRequest));
                files->files.push_back({source, target, hash.hex});
            }
            for (const auto &clip : engine::timelineClips(model))
                if (scoped.contains(clip.trackId)) {
                    if (clip.timeBase == 0 &&
                        clip.posTicks.value_or(0) >
                            std::numeric_limits<std::int64_t>::max() - clip.lengthTicks.value_or(0))
                        throw std::runtime_error("clip end overflows project time");
                    const auto end =
                        clip.timeBase == 0
                            ? tempo.ticksToSeconds(clip.posTicks.value_or(0) + clip.lengthTicks.value_or(0))
                            : (static_cast<long double>(clip.posNs.value_or(0)) + static_cast<long double>(clip.lengthNs.value_or(0))) *
                                  1e-9L;
                    if (std::llround(end * static_cast<long double>(rate)) > frames)
                        throw std::runtime_error(
                            "freeze range must include every clip and its requested tail");
                }
            auto capturedIdentities = identities(stream.source);
            for (const auto &contributor : stream.contributors)
                for (const auto &identity : identities(contributor))
                    capturedIdentities.push_back(identity);
            const auto bytes = encodePayload(cacheIdentities(std::move(capturedIdentities), capturedSource));
            std::vector<std::uint8_t> blob(bytes.size());
            for (std::size_t i = 0; i < bytes.size(); ++i)
                blob[i] = static_cast<std::uint8_t>(bytes[i]);
            Payload row = {{"track_id", id},
                           {"pre_media_id", mediaIds[0]},
                           {"post_media_id", mediaIds[1]},
                           {"frames", frames},
                           {"sample_rate", rate},
                           {"channels", channels},
                           {"fingerprint", stream.fingerprint},
                           {"identities", Payload::binary(std::move(blob))},
                           {"original_armed", before.at("armed")}};
            Payload after = {{"armed", 0}, {"frozen", 1}, {"media", mediaIds[1]}, {"render", row}};
            files->requests.push_back(request(id, before, after, "Freeze Tracks"));
            if (stream.wholeGroup) {
                Payload members = Payload::array();
                for (const auto member : scoped)
                    if (member != id) {
                        const auto found =
                            std::find_if(model.tracks.begin(), model.tracks.end(),
                                         [member](const auto &candidate) { return candidate.id == member; });
                        if (found == model.tracks.end())
                            throw std::runtime_error("group member disappeared during preparation");
                        members.push_back({{"id", member}, {"armed", found->recordArmed ? 1 : 0}});
                    }
                files->requests.push_back(
                    groupChange(id, groupState(store.db(), id), Payload{{"members", members}}));
            }
        }
        for (auto &operation : files->requests)
            operation.label = files->capture.streams().front().wholeGroup ? "Freeze Group" : "Freeze Tracks";
        read.commit();
        result.files_ = std::move(files);
    } catch (const std::exception &e) {
        result.error_ = e.what();
    }
    return result;
}
CommitResult commitFreeze(Store &store, FreezeEdit &prepared, std::uint64_t generation,
                          CommitOptions options) {
    CommitResult result;
    const auto files = prepared.files_;
    if (!prepared.ready() || files->committed) {
        result.error = "freeze edit is unavailable or already committed";
        return result;
    }
    if (audio::onAudioThread || generation != files->capture.sourceGeneration() || !files->capture.ready() ||
        identity(store) != files->capture.sourceFile()) {
        result.error = "freeze document changed";
        return result;
    }
    options.expectHead.emplace(files->capture.sourceHead());
    const auto previous = options.beforeCommit;
    std::vector<fs::path> created;
    options.beforeCommit = [&](SQLite::Database &db, std::int64_t txn, std::string &error) {
        if (previous && !previous(db, txn, error))
            return false;
        if (store.projectFileMoved()) {
            error = kProjectMoved;
            return false;
        }
        for (std::size_t i = 0; i < files->files.size(); ++i) {
            if (files->capture.cancelled()) {
                error = "freeze publication cancelled";
                return false;
            }
            const auto &file = files->files[i];
            const auto hash = media::blake3File(file.source, files->capture.stopToken());
            if (!hash || hash.hex != file.hash) {
                error = "freeze source bytes changed";
                return false;
            }
            const auto publication =
                files->capture.directory() / ("publication-" + std::to_string(i) + ".tmp");
            std::error_code ec;
            fs::remove(publication, ec);
            render::detail::copyPrivate(file.source, publication, files->capture.stopToken());
            const auto copied = media::blake3File(publication, files->capture.stopToken());
            if (!copied || copied.hex != file.hash) {
                error = "freeze publication copy changed";
                return false;
            }
            const auto published = media::publishFile(publication, file.target, {},
                                                      media::PublishPolicy::AtomicOnly);
            if (published.status == media::PublishStatus::exists) {
                const auto status = fs::symlink_status(file.target, ec);
                const auto existing = !ec && fs::is_regular_file(status)
                                          ? media::blake3File(file.target)
                                          : media::HashResult{{}, media::HashError::open};
                if (existing && existing.hex == file.hash)
                    continue;
            }
            if (published.status != media::PublishStatus::published) {
                error = "cannot publish freeze cache without replacing a file";
                return false;
            }
            created.push_back(file.target);
        }
        if (files->capture.cancelled()) {
            error = "freeze publication cancelled";
            return false;
        }
        return true;
    };
    result = OpJournal(store).commit(files->requests, options);
    if (result.ok)
        files->committed = true;
    else
        for (const auto &file : created) {
            std::error_code ec;
            fs::remove(file, ec);
        }
    return result;
}
CommitResult unfreeze(Store &store, std::span<const std::int64_t> tracks, bool acknowledgeChanged,
                      std::function<bool(std::int64_t, const Payload &, std::string &)> installed) {
    CommitResult result;
    try {
        if (audio::onAudioThread || tracks.empty() || tracks.size() > 128)
            throw std::runtime_error("unfreeze requires the document owner and 1..128 tracks");
        const auto head = OpJournal(store).headSeq();
        const auto scopes = groups(store.db());
        std::vector<OpRequest> requests;
        std::set<std::int64_t> unique;
        for (const auto id : tracks) {
            if (!unique.insert(id).second)
                throw std::runtime_error("duplicate unfreeze track");
            const auto before = state(store.db(), id);
            if (trackOrAncestorLocked(store.db(), id))
                throw std::runtime_error("unlock the track or its enclosing group before unfreezing");
            if (const auto scope = scopes.find(id); scope != scopes.end())
                for (const auto &member : scope->second)
                    if (trackOrAncestorLocked(store.db(), member.id))
                        throw std::runtime_error("unlock every track in the group before unfreezing");
            const auto &row = before.at("render");
            if (row.is_null() && before.at("frozen") == 0)
                throw std::runtime_error("track is not frozen");
            if (!acknowledgeChanged && !row.is_null()) {
                FingerprintSpec spec;
                spec.root = id;
                spec.subtree = scopes.contains(id);
                if (cacheMatch(row, fingerprint(store, spec)) == CacheMatch::SourceChanged)
                    throw std::runtime_error(
                        "frozen source changed outside native edits; acknowledge before unfreezing");
                const auto devices = cachedDeviceIdentities(row);
                std::string error;
                if (installed && !installed(id, devices, error))
                    throw std::runtime_error(error.empty() ? "installed device identity changed" : error);
            }
            if (scopes.contains(id))
                requests.push_back(
                    groupChange(id, groupState(store.db(), id), Payload{{"members", nullptr}}));
            auto after = before;
            after["render"] = nullptr;
            after["frozen"] = 0;
            after["media"] = nullptr;
            if (!row.is_null())
                after["armed"] = row.at("original_armed");
            requests.push_back(request(id, before, after, "Unfreeze Tracks"));
        }
        for (auto &operation : requests)
            operation.label = "Unfreeze Tracks";
        CommitOptions options;
        options.expectHead.emplace(head);
        return OpJournal(store).commit(requests, options);
    } catch (const std::exception &e) {
        result.error = e.what();
        return result;
    }
}
std::array<OpRequest, 2> audioTrackConversion(Store &store, std::int64_t track) {
    // The paired native delete/create operations retain causal rows,
    // including references from other tracks, at the same track ID.
    auto contents = detail::captureTrackForAudioConversion(store.db(), track);
    auto &entries = contents.at("rows");
    const auto trackEntry = std::find_if(entries.begin(), entries.end(), [&](const auto &entry) {
        return entry.at("table") == "tracks" && entry.at("key").at("id") == track;
    });
    if (trackEntry == entries.end())
        throw std::runtime_error("Could not capture the track's original type");
    (*trackEntry)["before"]["kind"] = "audio";
    // The delete inverse retains both directions for Undo. A new audio
    // track can be neither endpoint of a MIDI To route (SC-277).
    entries.erase(std::remove_if(entries.begin(), entries.end(), [track](const auto &entry) {
        if (entry.at("table") != "midi_track_outputs") return false;
        const auto &route = entry.at("before");
        return route.at("track_id") == track || route.at("destination_track_id") == track;
    }), entries.end());
    OpRequest remove, replace;
    remove.opType = "track.delete";
    remove.payload = {{"id", track}};
    replace.opType = "track.create";
    replace.payload = {{"id", track}, {"kind", "audio"}, {"contents", std::move(contents)}};
    return {std::move(remove), std::move(replace)};
}
CommitResult flatten(Store &store, std::int64_t track, std::int64_t clip, Actor actor) {
    CommitResult result;
    try {
        if (audio::onAudioThread || store.readOnly() || track <= 0 || clip <= 0)
            throw std::runtime_error("Flatten requires the writable document owner and allocated track and clip IDs");
        SQLite::Transaction read(store.db(), SQLite::TransactionBehavior::DEFERRED);
        const auto head = OpJournal(store).headSeq();
        const auto row = detail::captureRow(store.db(), "tracks", "id", track);
        if (!row || (row->at("kind") != "audio" && row->at("kind") != "midi" &&
                     row->at("kind") != "instrument") ||
            row->at("locked") != 0 || trackOrAncestorLocked(store.db(), track) || row->at("frozen") != 1)
            throw std::runtime_error("Flatten requires an unlocked, individually frozen audio or MIDI track");
        const auto before = state(store.db(), track);
        const auto &cache = before.at("render");
        if (cache.is_null())
            throw std::runtime_error("This frozen track has no verified cache. Unfreeze and freeze it again.");
        for (const auto &[root, members] : groups(store.db())) {
            if (root == track || std::ranges::any_of(members, [track](const auto &member) { return member.id == track; }))
                throw std::runtime_error("Unfreeze the group before flattening tracks inside it");
        }
        FingerprintSpec spec;
        spec.root = track;
        if (fingerprint(store, spec).hash != cache.at("fingerprint").get<std::string>())
            throw std::runtime_error("The frozen source changed. Unfreeze and freeze it again before flattening.");
        const auto mediaId = detail::signedInteger(cache.at("post_media_id"));
        const auto frames = detail::signedInteger(cache.at("frames"));
        const auto rate = detail::signedInteger(cache.at("sample_rate"));
        const auto channels = detail::signedInteger(cache.at("channels"));
        if (before.at("media") != mediaId || frames <= 0 || rate < 8000 || rate > 768000 ||
            channels <= 0 || channels > 64)
            throw std::runtime_error("Invalid frozen cache format");
        const auto duration = static_cast<long double>(frames) * 1'000'000'000.0L /
                              static_cast<long double>(rate);
        if (duration >= static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
            throw std::runtime_error("Frozen duration exceeds the supported timeline range");
        const auto mediaRow = media::mediaRow(store.db(), mediaId);
        if (cache.at("pre_media_id") != mediaId) {
            const auto plan = engine::planGraph(rows::readModel(store));
            if (hasPreFxListener(plan, track, true))
                throw std::runtime_error("Flatten would change a Pre FX send, sidechain or track input. Change its tap first.");
        }
        if (edit::row(store.db(), "clips", clip))
            throw std::runtime_error("Flatten clip ID is already in use");

        constexpr const char *label = "Bounce Track in Place";
        std::vector<OpRequest> requests;
        const auto add = [&](const char *type, Payload payload) {
            OpRequest operation;
            operation.opType = type;
            operation.payload = std::move(payload);
            requests.push_back(std::move(operation));
        };
        if (row->at("kind") != "audio")
            for (auto &operation : audioTrackConversion(store, track))
                requests.push_back(std::move(operation));
        const Payload after = {{"armed", 0}, {"frozen", 0}, {"media", nullptr}, {"render", nullptr}};
        requests.push_back(request(track, before, after, label));

        std::string name = row->at("name").get<std::string>();
        edit::TimeMap clock(store.db());
        long double contentEnd = 0;
        SQLite::Statement clips(store.db(), "SELECT id,name,time_base,pos_ticks,length_ticks,pos_ns,length_ns,muted "
                                            "FROM clips WHERE track_id=? AND lane_id IS NULL" +
                                            engine::excludeSlotClips(store.db(), "clips.id") + " ORDER BY id");
        clips.bind(1, track);
        bool first = true;
        while (clips.executeStep()) {
            if (clips.getColumn(7).getInt() == 0) {
                if (first && !clips.getColumn(1).getString().empty())
                    name = clips.getColumn(1).getString();
                first = false;
                const bool absolute = clips.getColumn(2).getInt() == 1;
                const auto end = edit::addTime(clips.getColumn(absolute ? 5 : 3).getInt64(),
                                               clips.getColumn(absolute ? 6 : 4).getInt64());
                contentEnd = std::max(contentEnd, absolute ? static_cast<long double>(end) / 1'000'000'000.0L
                                                           : static_cast<long double>(clock.seconds(end)));
            }
            add("clip.delete", {{"id", clips.getColumn(0).getInt64()}});
        }
        SQLite::Statement devices(store.db(), "SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                                              "WHERE c.track_id=? ORDER BY c.ord,c.id,d.ord,d.id");
        devices.bind(1, track);
        while (devices.executeStep())
            add("device.remove", {{"id", devices.getColumn(0).getInt64()}});
        SQLite::Statement automatedGain(store.db(), "SELECT id FROM automation_lanes WHERE owner_kind='track' "
                                                     "AND owner_id=? AND param_ref='input_gain' ORDER BY id");
        automatedGain.bind(1, track);
        while (automatedGain.executeStep())
            add("automation.deleteLane", {{"id", automatedGain.getColumn(0).getInt64()}});
        SQLite::Statement gain(store.db(), "SELECT input_gain_db FROM mixer_strip WHERE track_id=?");
        gain.bind(1, track);
        if (gain.executeStep() && gain.getColumn(0).getDouble() != 0.0)
            add("mixer.setInputGain", {{"id", track}, {"db", 0.0}});
        gain.reset();
        if (row->at("monitor_mode") == 1)
            add("track.setMonitorMode", {{"id", track}, {"mode", 0}});

        const auto contentFrames = contentEnd > 0
            ? static_cast<std::int64_t>(std::min(std::ceil(contentEnd * static_cast<long double>(rate)), static_cast<long double>(frames)))
            : frames;
        const auto place = [&](std::int64_t id, const std::string &title, std::int64_t begin, std::int64_t end) {
            const auto nanos = [rate](std::int64_t frame) {
                return std::llround(static_cast<long double>(frame) * 1'000'000'000.0L / static_cast<long double>(rate));
            };
            edit::RowEdits placement(store.db());
            placement.set("clips", id, edit::defaultRow(store.db(), "clips",
                {{"id", id}, {"track_id", track}, {"kind", "audio"}, {"name", title},
                 {"time_base", 1}, {"pos_ns", nanos(begin)}, {"length_ns", nanos(end) - nanos(begin)}}));
            placement.set("audio_clips", id, edit::defaultRow(store.db(), "audio_clips",
                {{"clip_id", id}, {"media_id", mediaId}, {"src_start_frames", begin},
                 {"src_len_frames", end - begin}, {"warp_enabled", 0}}));
            add("clip.duplicate", {{"id", id}, {"changes", placement.changes()}});
        };
        place(clip, name + " (Bounce)", 0, contentFrames);
        if (contentFrames < frames) {
            RowIds ids(store.db());
            ids.reserve("clips", clip);
            place(ids.next("clips"), name + " (Bounce tail)", contentFrames, frames);
        }
        read.commit();

        for (auto &operation : requests) {
            operation.actor = actor;
            operation.label = label;
        }
        CommitOptions options;
        options.expectHead.emplace(head);
        options.beforeCommit = [&](SQLite::Database &db, std::int64_t, std::string &error) {
            if (media::mediaRow(db, mediaId) != mediaRow) {
                error = "The frozen media row changed before attachment";
                return false;
            }
            const auto file = media::resolveMedia(media::projectFolder(store), mediaRow, error);
            if (file.empty())
                return false;
            audio::WavReader wave(file);
            if (wave.frames() != static_cast<std::uint64_t>(frames) || wave.sampleRate() != rate ||
                wave.channels() != channels) {
                error = "Frozen media dimensions disagree with the capture";
                return false;
            }
            return true;
        };
        return OpJournal(store).commit(requests, options);
    } catch (const std::exception &e) {
        result.error = e.what();
        return result;
    }
}
} // namespace adi::freeze
