// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/render/freeze_capture.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/render/disk_admission.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/engine/timeline_clips.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/freeze_state.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/render/private_copy.hpp"
#include "adi/store.hpp"
#include "adi/version.hpp"
#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <sqlite3.h>
#include <stdexcept>
namespace adi::render {
namespace fs = std::filesystem;
struct FreezeAudioCapture::Data {
    fs::path directory;
    std::string sourceFile;
    std::optional<std::int64_t> head;
    std::uint64_t generation = 0;
    std::stop_token stop;
    std::vector<FrozenStreamCapture> streams;
    std::shared_ptr<FreezeRecipeMemo> memo;
    std::optional<FreezeRecipeMemo::Key> recipe;
    bool reused = false;
    ~Data() {
        if (!directory.empty()) {
            std::error_code error;
            fs::remove_all(directory, error);
        }
    }
};
namespace {
using detail::Cancelled;
void cancellation(const Control &control) {
    if (control.stop.stop_requested())
        throw Cancelled{};
}
fs::path reserve(const fs::path &parent) {
    static std::atomic<std::uint64_t> sequence{0};
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        auto path = parent / (".adi-freeze-" +
                              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                              "-" + std::to_string(sequence.fetch_add(1)));
        std::error_code error;
        if (fs::create_directory(path, error))
            return path;
        if (error && error != std::errc::file_exists)
            throw fs::filesystem_error("freeze capture stage", path, error);
    }
    throw std::runtime_error("cannot reserve freeze capture stage");
}
std::string identity(Store &store) {
    SQLite::Statement q(store.db(), "PRAGMA database_list");
    while (q.executeStep())
        if (q.getColumn(1).getString() == "main")
            return q.getColumn(2).getString();
    throw std::runtime_error("freeze capture needs a file-backed project");
}
void backup(Store &source, const fs::path &path, const std::set<std::int64_t> &selected,
            bool wholeGroups, std::stop_token stop, std::uint64_t outputBytes = 0,
            std::uint64_t imageBytes = 0) {
    SQLite::Database copy(media::pathUtf8(path), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    {
        SQLite::Backup capture(copy, source.db());
        if (capture.executeStep() != SQLITE_DONE)
            throw std::runtime_error("freeze project backup is busy or incomplete");
    }
    copy.exec("CREATE TEMP TABLE freeze_tracks(id INTEGER PRIMARY KEY)");
    SQLite::Statement select(copy, "INSERT INTO freeze_tracks VALUES(?)");
    for (const auto track : selected) {
        select.bind(1, track);
        select.exec();
        select.reset();
    }
    if (wholeGroups) {
        copy.exec(R"sql(
            WITH RECURSIVE members(id) AS (
                SELECT id FROM freeze_tracks
                UNION
                SELECT t.id FROM tracks t JOIN members m ON t.parent_id = m.id
            )
            INSERT OR IGNORE INTO freeze_tracks SELECT id FROM members
        )sql");
    }
    std::set<std::int64_t> inactive;
    for (const auto &[root, members] : freeze::groups(copy)) {
        (void)root;
        for (const auto &member : members)
            inactive.insert(member.id);
    }
    // The private Session still builds the project graph. Scope its live audio
    // clips to the requested tracks. Parked material stays intact for the
    // existing caches' source fingerprints.
    SQLite::Statement unrelated(copy, "SELECT id FROM tracks WHERE frozen=0 "
                                       "AND id NOT IN (SELECT id FROM freeze_tracks)");
    SQLite::Statement mute(copy, "UPDATE clips SET muted=1 WHERE track_id=? "
                                  "AND kind='audio' AND lane_id IS NULL AND muted=0" +
                                  engine::excludeSlotClips(copy, "clips.id"));
    while (unrelated.executeStep()) {
        const auto id=unrelated.getColumn(0).getInt64();
        if (inactive.contains(id))
            continue;
        mute.bind(1, id);
        mute.exec();
        mute.reset();
    }
    const auto folder = media::projectFolder(source);
    SQLite::Statement files(copy, "SELECT id,rel_path,abs_path_hint,orig_name,hash_blake3 "
                                  "FROM media_files WHERE rel_path IS NOT NULL");
    while (files.executeStep()) {
        const auto id = files.getColumn(0).getInt64();
        const auto relative = media::pathFromUtf8(files.getColumn(1).getString());
        const auto original = folder / relative;
        // Resolve both paths against the source project before pinning the file
        // in the private backup.
        auto chosen = original;
        if (!files.getColumn(2).isNull()) {
            const auto hint = media::pathFromUtf8(files.getColumn(2).getString());
            if (original.lexically_normal() != hint.lexically_normal()) {
                std::string error;
                const auto verified = media::resolveMedia(folder, relative, hint,
                    files.getColumn(3).getString(), files.getColumn(4).getString(), error, stop);
                if (!verified.empty()) chosen = verified;
            }
        }
        SQLite::Statement update(copy, "UPDATE media_files SET rel_path=NULL,abs_path_hint=? WHERE id=?");
        update.bind(1, media::pathUtf8(fs::absolute(chosen)));
        update.bind(2, id);
        update.exec();
    }
    // Pin the selected audio assets and existing caches into the private generation before
    // loading any reader. A later external edit cannot change half a render.
    std::set<std::int64_t> assets;
    SQLite::Statement clips(copy, "SELECT a.media_id,c.track_id FROM audio_clips a JOIN clips c ON "
                                  "c.id=a.clip_id JOIN tracks t ON t.id=c.track_id "
                                  "JOIN freeze_tracks s ON s.id=c.track_id "
                                  "WHERE t.frozen=0 AND c.kind='audio' AND c.lane_id IS NULL AND c.muted=0" +
                                  engine::excludeSlotClips(copy, "c.id"));
    while (clips.executeStep())
        if (!inactive.contains(clips.getColumn(1).getInt64()))
            assets.insert(clips.getColumn(0).getInt64());
    if (copy.tableExists("frozen_renders")) {
        SQLite::Statement cached(
            copy, "SELECT pre_media_id FROM frozen_renders UNION SELECT post_media_id FROM frozen_renders");
        while (cached.executeStep())
            assets.insert(cached.getColumn(0).getInt64());
    }
    std::uint64_t inputBytes = 0;
    const auto imageOnDisk = outputBytes ? fs::file_size(path) : 0;
    for (const auto id : assets) {
        const auto row = media::mediaRow(copy, id);
        std::string error;
        const auto sourcePath = media::resolveMedia(path.parent_path(), row, error);
        if (sourcePath.empty())
            throw std::runtime_error("freeze media: " + error);
        auto destination = path.parent_path() / ("asset-" + std::to_string(id));
        destination += sourcePath.extension();
        if (outputBytes) {
            const auto bytes = fs::file_size(sourcePath);
            const auto prior = outputBytes + imageBytes + inputBytes;
            const auto total = bytes > std::numeric_limits<std::uint64_t>::max() - prior ?
                std::numeric_limits<std::uint64_t>::max() : prior + bytes;
            detail::checkBackgroundDisk(path.parent_path(), total, total, imageOnDisk + inputBytes);
            inputBytes += bytes;
        }
        detail::copyPrivate(sourcePath, destination, stop);
        const auto hash = media::blake3File(destination, stop);
        if (!hash || hash.hex != row.at("hash_blake3").get<std::string>())
            throw std::runtime_error("source media changed while capturing freeze inputs");
        SQLite::Statement update(copy, "UPDATE media_files SET rel_path=NULL,abs_path_hint=? WHERE id=?");
        update.bind(1, media::pathUtf8(destination));
        update.bind(2, id);
        update.exec();
    }
}
std::int64_t endWithLatency(std::int64_t end, std::int64_t latency) {
    if (latency > 0 && end > std::numeric_limits<std::int64_t>::max() - latency)
        throw std::runtime_error("freeze end plus latency overflows");
    if (latency == std::numeric_limits<std::int64_t>::min())
        throw std::runtime_error("freeze latency exceeds supported range");
    return end + latency;
}
struct Sink {
    engine::OfflineOutput endpoint;
    std::int64_t rawEnd = 0;
    std::uint64_t written = 0;
    std::unique_ptr<audio::WavWriter> writer;
};
Payload recipeSource(const engine::OfflineSourceInfo &source) {
    auto devices = Payload::array();
    for (const auto &device : source.devices)
        devices.push_back(Payload::array({device.id, device.identity.format, device.identity.uid,
                                          device.identity.version, device.identity.vendor}));
    return Payload::array({source.track, source.prefixDevices, std::move(devices)});
}
} // namespace
FreezeRecipeKey freezeRecipeKey(const FreezeCaptureSpec &spec, std::span<const FrozenStreamCapture> streams) {
    auto sources = Payload::array();
    for (const auto &stream : streams) {
        auto contributors = Payload::array();
        for (const auto &contributor : stream.contributors)
            contributors.push_back(recipeSource(contributor));
        sources.push_back(Payload::array({stream.fingerprint, stream.wholeGroup, stream.preFxLatency,
                                          stream.postFxLatency, recipeSource(stream.source),
                                          std::move(contributors)}));
    }
    // An ordered, versioned array avoids CBOR map-order ambiguity. Include
    // settings that may change what a loaded plug-in or host renders.
    const auto tempo = spec.session.externalTempoBpm ? Payload(*spec.session.externalTempoBpm) : Payload{};
    const auto bytes = encodePayload(Payload::array({
        1, "freeze", kVersion, spec.endSample, spec.session.channels, spec.session.sampleRate,
        spec.session.maxFrames, static_cast<int>(spec.session.precision), static_cast<int>(spec.format),
        spec.session.delayCompensation, spec.session.exporting, tempo, std::move(sources)}));
    auto digest = media::blake3Bytes(bytes);
    if (!digest)
        throw std::runtime_error("cannot hash freeze render recipe");
    return {std::move(digest.hex)};
}
bool FreezeAudioCapture::ready() const noexcept {
    return data_ && error_.empty() && !cancelled();
}
bool FreezeAudioCapture::cancelled() const noexcept {
    return cancelled_ || (data_ && data_->stop.stop_requested());
}
std::uint64_t FreezeAudioCapture::sourceGeneration() const noexcept {
    return data_ ? data_->generation : 0;
}
std::stop_token FreezeAudioCapture::stopToken() const noexcept {
    return data_ ? data_->stop : std::stop_token{};
}
const std::vector<FrozenStreamCapture> &FreezeAudioCapture::streams() const noexcept {
    static const std::vector<FrozenStreamCapture> empty;
    return data_ ? data_->streams : empty;
}
const fs::path &FreezeAudioCapture::directory() const noexcept {
    static const fs::path empty;
    return data_ ? data_->directory : empty;
}
const std::string &FreezeAudioCapture::sourceFile() const noexcept {
    static const std::string empty;
    return data_ ? data_->sourceFile : empty;
}
std::optional<std::int64_t> FreezeAudioCapture::sourceHead() const noexcept {
    return data_ ? data_->head : std::nullopt;
}
bool FreezeAudioCapture::reusedKeptWavs() const noexcept {
    return ready() && data_->reused;
}
void FreezeAudioCapture::rememberCommittedRecipe(Store &store) const noexcept {
    if (!ready() || !data_->memo || !data_->recipe) return;
    try {
        const auto &recipe = *data_->recipe;
        const auto *lease = store.boundFileLease();
        if (!lease || lease->identity() != recipe.nativeFile || identity(store) != recipe.sourceFile ||
            store.projectUuid() != recipe.projectUuid) return;
        FreezeRecipeMemo::KeptTaps kept;
        kept.reserve(data_->streams.size());
        for (const auto &stream : data_->streams) {
            const auto current = freeze::state(store.db(), stream.track).at("render");
            if (current.is_null() || current.at("fingerprint") != stream.fingerprint) return;
            std::array<FreezeRecipeMemo::KeptMedia, 2> taps;
            for (std::size_t point = 0; point < taps.size(); ++point) {
                const auto id = current.at(point == 0 ? "pre_media_id" : "post_media_id").get<std::int64_t>();
                taps[point] = {id, media::mediaRow(store.db(), id).at("hash_blake3").get<std::string>()};
            }
            kept.push_back(std::move(taps));
        }
        const std::scoped_lock lock(data_->memo->mutex_);
        data_->memo->records_.insert_or_assign(recipe, std::move(kept));
    } catch (...) {
        // The journal and kept PCM are authoritative. A missing memo is a miss.
    }
}
FreezeAudioCapture captureFreezeAudio(Store &store, FreezeCaptureSpec spec, engine::DeviceLoader loader,
                                      Control control) {
    return captureFreezeAudio(store, std::move(spec), std::move(loader), std::move(control), {});
}
FreezeAudioCapture captureFreezeAudio(Store &store, FreezeCaptureSpec spec, engine::DeviceLoader loader,
                                      Control control, std::shared_ptr<FreezeRecipeMemo> memo) {
    FreezeAudioCapture result;
    try {
        if (audio::onAudioThread)
            throw std::runtime_error("freeze capture requires the document worker");
        cancellation(control);
        const auto rate = spec.session.sampleRate;
        if (spec.tracks.empty() || spec.tracks.size() > 128 || spec.endSample <= 0 ||
            spec.endSample > (std::int64_t{1} << 50) || !std::isfinite(rate) || rate < 8000 ||
            rate > 768000 || std::floor(rate) != rate || spec.session.channels < 1 ||
            spec.session.channels > 64 || spec.session.maxFrames < 1 || spec.session.maxFrames > 4096 ||
            (spec.session.precision != engine::Precision::Float32 &&
             spec.session.precision != engine::Precision::Float64))
            throw std::invalid_argument(
                "freeze capture requires 1..128 distinct tracks and a bounded format/range");
        if (spec.format != audio::WavFormat::Float32 && spec.format != audio::WavFormat::Pcm16 &&
            spec.format != audio::WavFormat::Pcm24)
            throw std::invalid_argument("unsupported freeze cache format");
        std::set<std::int64_t> selected;
        for (const auto track : spec.tracks)
            if (track <= 0 || !selected.insert(track).second)
                throw std::invalid_argument("freeze capture track identities must be distinct and positive");
        auto data = std::make_shared<FreezeAudioCapture::Data>();
        data->sourceFile = identity(store);
        data->generation = spec.documentGeneration;
        data->stop = control.stop;
        data->memo = std::move(memo);
        const bool background = control.offlineAdmission == OfflineAdmission::Background;
        const auto folder = media::projectFolder(store);
        std::uint64_t outputBytes = 0;
        if (background) {
            detail::checkBackgroundTimeline(spec.endSample, rate);
            outputBytes = 2u * spec.tracks.size() * detail::backgroundPcmBytes(
                static_cast<std::uint64_t>(spec.endSample), spec.session.channels, spec.format);
        }
        StoreError error{};
        std::unique_ptr<Store> commandPin;
        if (control.pinnedProject) {
            commandPin = Store::open(control.pinnedProject->path(), error, true);
            if (!commandPin || error != StoreError::Ok)
                throw std::runtime_error("cannot open the project's pinned freeze revision");
        }
        auto &source = commandPin ? *commandPin : store;
        rows::Model model;
        fs::path captured;
        {
            SQLite::Transaction read(source.db(), SQLite::TransactionBehavior::DEFERRED);
            data->head = OpJournal(source).headSeq();
            model = rows::readModel(source);
            std::vector<Source> sources;
            sources.reserve(spec.tracks.size());
            for (const auto track : spec.tracks)
                sources.push_back({track, engine::OfflineTap::PreFader});
            if (auto admissionError = offlineAdmissionError(model, sources, control.offlineAdmission);
                !admissionError.empty())
                throw std::runtime_error(std::move(admissionError));
            const auto imageBytes = background ? detail::backgroundImageBytes(source) : 0;
            if (background) detail::checkBackgroundDisk(folder, outputBytes + imageBytes, outputBytes + imageBytes);
            data->directory = reserve(folder);
            captured = data->directory / "snapshot.adi";
            backup(source, captured, selected, spec.wholeGroups, control.stop, outputBytes, imageBytes);
            read.commit();
        }
        auto snapshot = Store::open(captured, error, true);
        if (!snapshot)
            throw std::runtime_error("cannot open freeze project snapshot");
        const auto projectUuid = data->memo ? snapshot->projectUuid() : std::string{};
        if (spec.wholeGroups)
            for (const auto root : spec.tracks) {
                const auto members = freeze::groupMembers(model, root);
                freeze::checkGroup(model, root, members, true);
                if (freeze::childAudioRoutesOutside(model, root, members) &&
                    !spec.acknowledgeChildAudioRoutes)
                    throw std::runtime_error("Freeze Group disables child audio sends/routes until unfreeze; "
                                             "acknowledge before capture");
                for (const auto other : spec.tracks)
                    if (other != root && members.contains(other))
                        throw std::runtime_error("whole-group capture roots cannot overlap");
            }
        const auto onHost = [&](std::function<void()> action) {
            if (control.onHost)
                control.onHost(std::move(action));
            else
                action();
        };
        const auto destroy = [&](engine::Session *value) { onHost([value] { delete value; }); };
        std::unique_ptr<engine::Session, decltype(destroy)> owned(nullptr, destroy);
        onHost([&] {
            owned.reset(new engine::Session);
            owned->graph().setFadeFrames(0);
        });
        auto &session = *owned;
        auto offlineSpec = spec.session;
        offlineSpec.offline = true;
        offlineSpec.performanceState = false;
        if (background) offlineSpec.synchronousClipReads = true;
        {
            SQLite::Transaction pinned(snapshot->db(), SQLite::TransactionBehavior::DEFERRED);
            detail::loadOfflineSession(session, *snapshot, std::move(loader), offlineSpec, control);
            pinned.commit();
        }
        if (session.stats().placeholders || session.stats().skipped || !session.problems().empty()) {
            std::string why = "freeze requires a fully resolved project";
            for (const auto &problem : session.problems())
                why += "; " + problem;
            throw std::runtime_error(why);
        }
        if (!session.clips()->waitForWarp(control.stop)) {
            cancellation(control);
            std::string why = "freeze Warp preparation failed";
            for (const auto &problem : session.clips()->decodeProblems()) why += "; " + problem;
            throw std::runtime_error(why);
        }
        auto *graph = session.graph().currentGraph();
        if (!graph)
            throw std::runtime_error("freeze has no prepared graph");
        const auto channels = static_cast<std::size_t>(spec.session.channels),
                   block = static_cast<std::size_t>(spec.session.maxFrames);
        std::vector<float> narrow(channels * block);
        std::vector<double> wide(spec.session.precision == engine::Precision::Float64 ? channels * block : 0),
            interleaved(channels * block);
        std::vector<float *> fp(channels);
        std::vector<double *> dp(wide.empty() ? 0 : channels);
        for (std::size_t c = 0; c < channels; ++c) {
            fp[c] = narrow.data() + c * block;
            if (!wide.empty())
                dp[c] = wide.data() + c * block;
        }
        BackgroundBudget budget;
        std::vector<Sink> sinks;
        std::vector<std::array<engine::OfflineOutput, 2>> endpoints;
        endpoints.reserve(spec.tracks.size());
        std::int64_t lastFrame = 0;
        for (std::size_t i = 0; i < spec.tracks.size(); ++i) {
            const auto id = spec.tracks[i];
            const auto pre = session.offlineTapOutput(id, engine::Tap::PreFx),
                       post = session.offlineTapOutput(id, engine::Tap::PostFx);
            const auto info = session.offlineSourceInfo(id);
            if (!pre || !post || !info)
                throw std::runtime_error("freeze source has no complete pre/post-effect output");
            FrozenStreamCapture stream;
            stream.track = id;
            stream.source = *info;
            freeze::FingerprintSpec fingerprintSpec;
            fingerprintSpec.root = id;
            fingerprintSpec.subtree = spec.wholeGroups;
            stream.wholeGroup = spec.wholeGroups;
            if (spec.wholeGroups) {
                const auto members = freeze::groupMembers(model, id);
                std::map<std::int64_t, bool> forwarded;
                for (const auto member : members) {
                    if (member == id)
                        continue;
                    const auto track = std::find_if(model.tracks.begin(), model.tracks.end(),
                                                    [member](const auto &row) { return row.id == member; });
                    if (track != model.tracks.end() && track->kind == "vca")
                        continue;
                    const auto contributor = session.offlineSourceInfo(member);
                    if (!contributor)
                        throw std::runtime_error("group contributor has no loaded source identity");
                    stream.contributors.push_back(*contributor);
                }
                for (const auto member : members) {
                    const auto *memberSource = member == id
                                             ? &stream.source
                                             : static_cast<const engine::OfflineSourceInfo *>(nullptr);
                    for (const auto &contributor : stream.contributors)
                        if (contributor.track == member)
                            memberSource = &contributor;
                    const bool consumed = memberSource && !memberSource->prefixDevices.empty();
                    forwarded[member] =
                        !consumed &&
                        std::ranges::any_of(engine::timelineClips(model), [member](const auto &clip) {
                            return clip.trackId == member && clip.kind == "midi" && !clip.muted;
                        });
                }
                const auto plan = engine::planGraph(model);
                for (std::size_t pass = 0; pass < members.size(); ++pass)
                    for (const auto &edge : plan.edges) {
                        const auto from = plan.nodes.at(edge.from).trackId,
                                   to = plan.nodes.at(edge.to).trackId;
                        if (edge.bus != engine::Bus::Main || edge.kind == "send" || !members.contains(from) ||
                            !members.contains(to) || !forwarded[from])
                            continue;
                        const auto *targetSource = to == id
                                                 ? &stream.source
                                                 : static_cast<const engine::OfflineSourceInfo *>(nullptr);
                        for (const auto &contributor : stream.contributors)
                            if (contributor.track == to)
                                targetSource = &contributor;
                        if (!targetSource || targetSource->prefixDevices.empty())
                            forwarded[to] = true;
                    }
                if (forwarded[id])
                    throw std::runtime_error(
                        "Freeze Group cannot discard a forwarded MIDI stream; include its instrument");
            }
            stream.fingerprint = freeze::fingerprint(*snapshot, fingerprintSpec).hash;
            stream.preFx = data->directory / ("pre-" + std::to_string(i) + ".wav");
            stream.postFx = data->directory / ("post-" + std::to_string(i) + ".wav");
            stream.preFxLatency = pre->latency;
            stream.postFxLatency = post->latency;
            data->streams.push_back(std::move(stream));
            endpoints.push_back({*pre, *post});
        }
        // Bind reused media IDs to the original song, whose native identity is
        // stable across requests, rather than to the private render snapshot.
        const auto *lease = store.boundFileLease();
        if (data->memo && lease && !projectUuid.empty()) {
            data->recipe = FreezeRecipeMemo::Key{data->sourceFile, projectUuid, lease->identity(),
                                                 freezeRecipeKey(spec, data->streams).hex};
            std::optional<FreezeRecipeMemo::KeptTaps> entry;
            if (!spec.bypassRecipeLookup) {
                const std::scoped_lock lock(data->memo->mutex_);
                if (const auto found = data->memo->records_.find(*data->recipe);
                    found != data->memo->records_.end() && found->second.size() == data->streams.size())
                    entry = found->second;
            }
            if (entry) {
                try {
                    for (std::size_t index = 0; index < data->streams.size(); ++index) {
                        const auto &stream = data->streams[index];
                        for (std::size_t point = 0; point < 2; ++point) {
                            cancellation(control);
                            const auto &tap = (*entry)[index][point];
                            const auto row = media::mediaRow(snapshot->db(), tap.id);
                            if (row.at("hash_blake3") != tap.hash)
                                throw std::runtime_error("cached freeze media row changed");
                            std::string why;
                            const auto path = media::resolveMedia(media::projectFolder(*snapshot), row, why, control.stop);
                            if (path.empty())
                                throw std::runtime_error("cached freeze audio is unavailable");
                            const auto &stage = point ? stream.postFx : stream.preFx;
                            detail::copyPrivate(path, stage, control.stop);
                            const auto copied = media::blake3File(stage, control.stop);
                            const audio::WavReader wave(stage);
                            if (!copied || copied.hex != tap.hash || wave.frames() != static_cast<std::uint64_t>(spec.endSample) ||
                                wave.sampleRate() != static_cast<std::uint32_t>(rate) ||
                                wave.channels() != static_cast<std::uint16_t>(channels) || wave.format() != spec.format)
                                throw std::runtime_error("cached freeze audio and its recipe disagree");
                        }
                    }
                    cancellation(control);
                    data->reused = true;
                    result.data_ = std::move(data);
                    return result;
                } catch (const std::exception &) {
                    cancellation(control);
                    // Only this call's private copies may be cleared. The
                    // authoritative render survives misses and failed copies.
                    for (const auto &stream : data->streams) {
                        fs::remove(stream.preFx);
                        fs::remove(stream.postFx);
                    }
                }
            }
        }
        for (std::size_t index = 0; index < data->streams.size(); ++index) {
            const auto &stream = data->streams[index];
            for (unsigned point = 0; point < 2; ++point) {
                Sink sink;
                sink.endpoint = endpoints[index][point];
                sink.rawEnd = endWithLatency(spec.endSample, sink.endpoint.latency);
                lastFrame = (std::max)(lastFrame, sink.rawEnd);
                sink.writer = std::make_unique<audio::WavWriter>(
                    point ? stream.postFx : stream.preFx, static_cast<std::uint32_t>(rate),
                    static_cast<std::uint16_t>(channels), spec.format);
                if (sink.endpoint.latency < 0) {
                    auto zeros = (std::min)(static_cast<std::uint64_t>(spec.endSample),
                                            static_cast<std::uint64_t>(-sink.endpoint.latency));
                    while (zeros) {
                        cancellation(control);
                        const auto n =
                            static_cast<std::uint32_t>((std::min)(zeros, static_cast<std::uint64_t>(block)));
                        sink.writer->write(interleaved.data(), n);
                        sink.written += n;
                        zeros -= n;
                        if (background) budget.yieldIfNeeded();
                    }
                }
                sinks.push_back(std::move(sink));
            }
        }
        auto &coalescer = session.devices().coalescer();
        coalescer.setQuietPeriodMs(0);
        const auto reports = coalescer.stats().reports;
        session.transport().loop(0, 0, false);
        session.transport().locate(0);
        session.transport().play();
        const auto started = std::chrono::steady_clock::now();
        auto service = [&] {
            cancellation(control);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count();
            onHost([&] {
                if (control.serviceHost)
                    control.serviceHost();
                cancellation(control);
                session.tick(elapsed);
            });
            if (coalescer.stats().reports != reports || session.graph().currentGraph() != graph)
                throw std::runtime_error(
                    "device latency or topology changed during freeze; retry after it settles");
            for (const auto &sink : sinks)
                if (graph->outputLatencyOf(sink.endpoint.node) != sink.endpoint.latency)
                    throw std::runtime_error("freeze source latency changed during capture");
        };
        for (std::int64_t at = 0; at < lastFrame;) {
            service();
            if (!session.clips()->prime(std::chrono::seconds(10), control.stop)) {
                cancellation(control);
                throw std::runtime_error("freeze clip read timed out");
            }
            const auto frames =
                static_cast<std::int32_t>((std::min)(static_cast<std::int64_t>(block), lastFrame - at));
            engine::AudioIo io;
            io.frames = frames;
            if (auto blockError = session.renderOfflineBlock(io); !blockError.empty())
                throw std::runtime_error(blockError);
            if (session.clips()->readErrors() || session.clips()->underrunSamples())
                throw std::runtime_error("freeze clip read failed or underrun");
            for (auto &sink : sinks) {
                engine::AudioIo copy;
                copy.frames = frames;
                copy.numOut = spec.session.channels;
                copy.out = dp.empty() ? fp.data() : nullptr;
                copy.out64 = dp.empty() ? nullptr : dp.data();
                if (!graph->copyNodeOutput(sink.endpoint.node, copy))
                    throw std::runtime_error("freeze source output block is incomplete");
                for (std::int32_t f = 0; f < frames; ++f)
                    for (std::size_t c = 0; c < channels; ++c) {
                        const auto index = static_cast<std::size_t>(f);
                        const double sample = dp.empty() ? static_cast<double>(fp[c][index]) : dp[c][index];
                        if (!std::isfinite(sample) ||
                            (spec.format == audio::WavFormat::Float32 &&
                             std::abs(sample) > static_cast<double>(std::numeric_limits<float>::max())))
                            throw std::runtime_error("nonfinite or out-of-range freeze source");
                    }
                const auto begin = (std::max)(at, sink.endpoint.latency),
                           end = (std::min)(at + frames, sink.rawEnd);
                if (begin >= end)
                    continue;
                for (auto f = begin; f < end; ++f)
                    for (std::size_t c = 0; c < channels; ++c) {
                        const auto index = static_cast<std::size_t>(f - at);
                        interleaved[static_cast<std::size_t>(f - begin) * channels + c] =
                            dp.empty() ? static_cast<double>(fp[c][index]) : dp[c][index];
                    }
                const auto count = static_cast<std::uint32_t>(end - begin);
                sink.writer->write(interleaved.data(), count);
                sink.written += count;
            }
            at += frames;
            if (control.heavyJob)
                control.heavyJob->setProgress(static_cast<double>(at) / static_cast<double>(lastFrame));
            if (control.progress)
                control.progress(0, static_cast<std::uint64_t>(at), static_cast<std::uint64_t>(lastFrame));
            cancellation(control);
            if (background) budget.yieldIfNeeded();
        }
        service();
        if (control.heavyJob) control.heavyJob->setStage(HeavyJobPhase::finalizing);
        for (auto &sink : sinks) {
            if (sink.written != static_cast<std::uint64_t>(spec.endSample))
                throw std::runtime_error("freeze source produced an incomplete range");
            sink.writer->close();
        }
        cancellation(control);
        result.data_ = std::move(data);
    } catch (const Cancelled &) {
        result.cancelled_ = true;
        result.error_ = "freeze capture cancelled";
    } catch (const std::exception &error) {
        result.cancelled_ = control.stop.stop_requested();
        result.error_ = error.what();
    }
    return result;
}
} // namespace adi::render
