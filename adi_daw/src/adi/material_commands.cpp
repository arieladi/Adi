// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/consolidate.hpp"
#include "adi/import_copy.hpp"
#include "adi/json_reader.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/version.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/clip_volume.hpp"
#include "adi/clip_modulation.hpp"
#include <ctime>
#include <mutex>
#include "adi/render/admitted_render.hpp"
#include "adi/sample_defaults.hpp"
#include "adi/library/index.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/transients.hpp"
#include "adi/audio/warp_source_analysis.hpp"
#include "adi/audio/decode.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/engine/warp_projection.hpp"
#include "adi/clip_image.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/edit_rows.hpp"
#include "adi/row_capture.hpp"
#include "adi/edit_time.hpp"
#include "adi/edit_plan.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/pitch_edit_store.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/media/published_rollback.hpp"
#include "adi/media/owned_sample.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <atomic>
#include <array>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cctype>
#include <cstring>
#include <iterator>
#include <limits>
#include <set>
#include <span>
#include <map>
#include <stdexcept>

namespace adi::clip_edit {
namespace fs=std::filesystem;
namespace {
void copyImport(const fs::path& source,const fs::path& target,std::stop_token stop) {
    const auto expected=fs::file_size(source);std::uintmax_t total=0;
    std::ifstream input(source,std::ios::binary);std::ofstream output(target,std::ios::binary);
    if(!input || !output)throw std::runtime_error("cannot open import copy");
    std::array<char,65536> bytes{};
    for(;;) {
        if(stop.stop_requested())throw std::runtime_error("import cancelled");
        input.read(bytes.data(),static_cast<std::streamsize>(bytes.size()));const auto got=input.gcount();
        if(static_cast<std::uintmax_t>(got)>expected-total)throw std::runtime_error("import source changed size during copy");
        total+=static_cast<std::uintmax_t>(got);output.write(bytes.data(),got);
        if(!output)throw std::runtime_error("import copy write failed");
        if(input.eof())break;
        if(!input)throw std::runtime_error("import copy read failed");
    }
    output.close();
    if(!output || total!=expected)throw std::runtime_error("import copy close/size check failed");
}
bool matchesFadeInput(const fs::path& resolved, const fs::path& input, const media::FileRevision& expected,
                      const std::string& hash, std::stop_token stop) {
    std::error_code error;
    if (fs::canonical(resolved, error) != input || error || media::readFileRevision(input, error) != expected)
        return false;
    const auto actual = media::blake3FileWithRevision(input, stop);
    // Coarse or remote file revisions are unavailable for caching. The hash
    // and two live revision checks still apply to this individual operation.
    return actual.hash && actual.hash.hex == hash && (!actual.revision || *actual.revision == expected) &&
           media::readFileRevision(input, error) == expected;
}
}
struct MaterialFiles {
    fs::path directory,staged,target,recipePart,recipeRef;
    std::string hash;
    bool committed=false, reuseOnly=false;
    std::stop_token stop;
    ~MaterialFiles() {
        std::error_code ec;
        if (!directory.empty()) fs::remove_all(directory, ec);
    }
};
namespace {
void reserveStage(MaterialFiles& files, const fs::path& parent) {
    static std::atomic<std::uint64_t> serial{0};
    for(unsigned attempt=0;attempt<128;++attempt) {
        auto path=parent/(".adi-edit-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+
                          "-"+std::to_string(serial.fetch_add(1)));
        std::error_code ec;
        if(fs::create_directory(path,ec)){files.directory=std::move(path);return;}
        if(ec && ec!=std::errc::file_exists)throw fs::filesystem_error("stage edit",path,ec);
    }
    throw std::runtime_error("cannot reserve material stage");
}
std::shared_ptr<MaterialFiles> stage(const fs::path& parent) {
    auto result = std::make_shared<MaterialFiles>();
    reserveStage(*result, parent);
    return result;
}
void paths(OpRequest& request,Store& store,const fs::path& target) {
    const auto relative=target.lexically_relative(media::projectFolder(store));
    Payload captured={{"rel_path",media::pathUtf8(relative)},{"abs_path_hint",nullptr},{"missing",0}};
    if(request.opType=="media.import")request.payload["row"].update(captured);
    else if(request.opType=="media.relink")request.payload["paths"]=std::move(captured);
}
// An Undo branch can retain the bytes after the pool id disappears. Give each
// digest a stable destination independent of the id and the source basename.
void planCopy(Store& store, MaterialFiles& files, std::int64_t id, OpRequest& request, bool derivative = false,
              const fs::path& ownedSource = {}) {
    const auto projectFolder = media::projectFolder(store);
    if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);
    const auto folder = projectFolder / "audio";
    const auto matches = [&](const fs::path& path) {
        return fs::is_regular_file(fs::symlink_status(path)) &&
               media::blake3FileNoBlock(path, files.stop).hex == files.hash;
    };
    std::string format;
    if (request.opType == "media.import") {
        const auto& row = request.payload.at("row");
        if (row.at("format").is_string()) format = row.at("format").get<std::string>();
    } else {
        // Keep a verified, already owned copy, including older id-based names.
        const auto current = media::mediaRow(store.db(), id);
        if (current.at("format").is_string()) format = current.at("format").get<std::string>();
        files.target = media::ownedSample(projectFolder, current, files.stop);
        if (!files.target.empty()) {
            files.reuseOnly = true;
            if (current.at("missing") == 0 && current.at("abs_path_hint").is_null() &&
                current.at("rel_path") == media::pathUtf8(files.target.lexically_relative(projectFolder))) {
                request = {};
                return;
            }
        }
        request.opType = "media.relink";
        request.payload = {{"id", id}, {"hash", files.hash}, {"paths", Payload::object()}};
    }
    if (files.target.empty() && !ownedSource.empty()) {
        files.target = ownedSource;
        files.reuseOnly = true;
    }
    if (files.target.empty()) {
        if (fs::is_symlink(fs::symlink_status(folder)))
            throw std::runtime_error("audio directory must not be a symlink");
        fs::create_directories(folder);
        // A WAV can be named .wav, .wave or something unrelated. Its detected
        // format makes the same destination available even after Undo.
        auto ext = format.empty() ? media::pathUtf8(files.staged.extension()) : "." + format;
        if (ext.size() > 12 || ext.find_first_not_of(".abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos)
            ext = ".bin";
        for (char& letter : ext)
            letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
        const auto base = "import-" + files.hash;
        files.target = folder / (base + ext);
        // Preserve the ordinary import's no-clobber refusal. Only generated
        // consolidations may choose a fresh location for a damaged derivative.
        if (derivative && fs::exists(files.target) && !matches(files.target))
            files.target = folder / (media::pathUtf8(files.directory.filename()) + "-consolidated.wav");
    }
    paths(request, store, files.target);
}
void snapshot(Store& store,const fs::path& target) {
    SQLite::Database output(media::pathUtf8(target),SQLite::OPEN_READWRITE|SQLite::OPEN_CREATE);
    auto* backup=sqlite3_backup_init(output.getHandle(),"main",store.db().getHandle(),"main");
    if(!backup)throw std::runtime_error("cannot start bounce snapshot");
    const int copied=sqlite3_backup_step(backup,-1),finished=sqlite3_backup_finish(backup);
    if(copied!=SQLITE_DONE || finished!=SQLITE_OK)throw std::runtime_error("cannot capture bounce snapshot");
    // Keep both locations against the private backup's new base so a project
    // moved by hand bounces the same file that plays in the live session.
    const auto sourceFolder=media::projectFolder(store),captureFolder=media::projectFolder(output);
    SQLite::Statement rows(output,"SELECT id,rel_path FROM media_files WHERE rel_path IS NOT NULL");
    SQLite::Statement update(output,"UPDATE media_files SET rel_path=?,abs_path_hint=COALESCE(?,abs_path_hint) WHERE id=?");
    while(rows.executeStep()) {
        const auto original=media::pathFromUtf8(rows.getColumn(1).getString());
        const auto source=sourceFolder/original;
        const auto relative=source.lexically_normal().lexically_relative(captureFolder);
        if(relative.empty() || original.empty() || *original.begin()!="..") {
            update.bind(1);update.bind(2,media::pathUtf8(source));
        } else {
            update.bind(1,media::pathUtf8(relative));update.bind(2);
        }
        update.bind(3,rows.getColumn(0).getInt64());update.exec();update.reset();
    }
}
}
namespace {
using ImportedHashes = std::map<std::string, std::int64_t>;
struct ImportedPlacement {
    edit_plan::ClearInterval range;
    std::int64_t endTicks = 0;
};
// Keep the pin until after the reader closes, including on cancellation.
struct DecodedSource {
    fs::path file;
    bool pinned;
    DecodedSource(const fs::path& input, std::stop_token stop)
        : file(audio::playableFile(input, stop)), pinned(file != input) {}
    ~DecodedSource() {
        if (pinned) try { audio::defaultDecodeCache().release(file); } catch (...) {}
    }
    DecodedSource(const DecodedSource&) = delete;
    DecodedSource& operator=(const DecodedSource&) = delete;
};
MaterialEdit prepareAudio(Store& store, const ImportOptions& options, double referenceRate,
                          const library::Index* index, ImportedHashes* hashes = nullptr,
                          ImportedPlacement* placement = nullptr, const std::vector<WarpMarker>* exactMap = nullptr,
                          bool mediaOnly = false) {
    // The callback refusal is a prvalue built in the caller's slot: guaranteed
    // elision, not optional NRVO, so it costs exactly one empty result.
    if(audio::onAudioThread)return {};
    MaterialEdit result;
    try {
        if(options.stop.stop_requested())throw std::runtime_error("import cancelled");
        if(!std::isfinite(referenceRate) || referenceRate<=0 || referenceRate>768000)
            throw std::runtime_error("invalid reference render rate");
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(store.db().getHandle()) != 0)
            read.emplace(store.db(), SQLite::TransactionBehavior::DEFERRED);
        result.edit.options.expectHead.emplace(OpJournal(store).headSeq());
        SQLite::Statement identity(store.db(),"PRAGMA database_list");
        while(identity.executeStep())if(identity.getColumn(1).getString()=="main")result.edit.sourceFile=identity.getColumn(2).getString();
        if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);
        const auto projectFolder = media::projectFolder(store);
        auto source = options.source.is_absolute() ? options.source : projectFolder / options.source;
        auto files = std::make_shared<MaterialFiles>();
        files->stop = options.stop;
        fs::path ownedSource;
        std::string originalHash;
        if (options.copyIn) {
            const auto original = media::blake3File(source, options.stop);
            if (!original) throw std::runtime_error("cannot read import source: " + media::pathUtf8(source));
            originalHash = original.hex;
            if (const auto ownedRel = media::ownedSampleRelative(projectFolder, source, originalHash)) {
                ownedSource = projectFolder / *ownedRel;
            } else {
                SQLite::Statement existing(store.db(), "SELECT id FROM media_files WHERE hash_blake3=? AND embedded=0");
                existing.bind(1, originalHash);
                if (existing.executeStep()) {
                    const auto row = media::mediaRow(store.db(), existing.getColumn(0).getInt64());
                    ownedSource = media::ownedSample(projectFolder, row, options.stop);
                }
            }
            // Consolidate writes a private recipe even when its audio already exists.
            if (ownedSource.empty() || exactMap) reserveStage(*files, projectFolder);
            if (!ownedSource.empty()) {
                source = ownedSource;
            } else {
                files->staged = files->directory / source.filename();
                copyImport(source, files->staged, options.stop);
                source = files->staged;
            }
        }
        result.files.push_back(files);
        OpRequest mediaRequest;
        const auto imported=media::prepareImport(store,source,options.mediaId,options.importedUtc,mediaRequest,nullptr,options.stop,!options.warp);
        if(!imported.ok)throw std::runtime_error(imported.error);
        if(!imported.audio)throw std::runtime_error("import prompt needs a supported audio file; video playback is not built");
        const auto& info=*imported.audio;
        const auto capturedHash=(mediaRequest.opType=="media.import"?mediaRequest.payload.at("row").at("hash_blake3"):
            media::mediaRow(store.db(),imported.mediaId).at("hash_blake3")).get<std::string>();
        if(options.copyIn && originalHash != capturedHash)
            throw std::runtime_error("source changed while copying the sample");
        if(!index && options.shortSamplePolicy) index=options.shortSamplePolicy->library;
        const auto saved=index?loadSampleDefaults(store,*index,imported,mediaRequest):std::nullopt;
        std::optional<audio::AutoWarpResult> warped;
        std::optional<audio::WarpMapWrite> markers;
        using WarpAction=audio::ShortSampleWarpAction;
        audio::ShortSampleWarpPlan shortWarp{WarpAction::UseAutoWarp,{},{}};
        auto warpSettings=options.warpAnalysis;
        if(options.shortSamplePolicy) warpSettings.transientSensitivity=options.shortSamplePolicy->transientSensitivity;
        if(options.warp && !saved && !exactMap && info.frames>0)
            shortWarp=library::resolveSampleWarpPlan(audio::ShortSampleWarpTrigger::ImportWarp,
                options.shortSample,options.shortSamplePolicy,source,capturedHash,
                static_cast<std::uint64_t>(info.frames),static_cast<std::uint32_t>(info.sampleRate),
                warpSettings,options.stop);
        if(options.warp && !saved && shortWarp.action!=WarpAction::KeepUnwarped) {
            if(referenceRate<44100 || referenceRate!=std::floor(referenceRate) || info.sampleRate<8000 ||
               info.sampleRate>768000 || info.channels<1 || info.channels>64 || info.frames<=0 || info.frames>0x7fffffff ||
               !audio::warpModeName(options.warpMode))throw std::runtime_error("audio source is outside supported warp bounds");
            if(exactMap) {
                warped.emplace();
                warped->markers=*exactMap;
            } else if(shortWarp.loopMarkers) {
                warped.emplace();
                warped->markers.assign(shortWarp.loopMarkers->begin(),shortWarp.loopMarkers->end());
            } else if(shortWarp.action==WarpAction::WarpedOneShot) {
                warpSettings.sourceBpm=shortWarp.sourceBpm;warpSettings.fromFirstBeat=false;
                warped=audio::autoWarpFromOnsets({},static_cast<std::uint64_t>(info.frames),
                    static_cast<std::uint32_t>(info.sampleRate),warpSettings,options.stop);
            } else {
                DecodedSource decoded(source, options.stop);
                audio::WavReader reader(decoded.file);
                if(reader.frames()!=static_cast<std::uint64_t>(info.frames) || reader.sampleRate()!=static_cast<std::uint32_t>(info.sampleRate) || reader.channels()!=static_cast<std::uint16_t>(info.channels))
                    throw std::runtime_error("source dimensions changed during import");
                warped=audio::analyzeWarpSource(reader,capturedHash,0,static_cast<std::uint64_t>(info.frames),warpSettings,options.stop);
            }
            if(options.stop.stop_requested())throw std::runtime_error("import cancelled");
            if(!*warped) {
                if(warped->error==audio::AutoWarpError::NoTempo)throw std::runtime_error("Warp needs a detected beat or an explicit source tempo");
                if(warped->error==audio::AutoWarpError::InvalidOptions)throw std::runtime_error("invalid source tempo or meter for Warp");
                if(warped->error==audio::AutoWarpError::TooManyMarkers)throw std::runtime_error("source needs too many warp markers");
                throw std::runtime_error("detected source timing cannot be represented by warp markers");
            }
            markers=audio::writeWarpMap(warped->markers,static_cast<std::uint64_t>(info.frames)-warped->trimFrames);
            if(!*markers)throw std::runtime_error("cannot capture the detected warp map");
        }
        const auto sourceHash=media::blake3File(source,options.stop);
        if(!sourceHash || capturedHash!=sourceHash.hex)throw std::runtime_error("source changed during material capture");
        files->staged=source;files->hash=sourceHash.hex;
        auto mediaId = imported.mediaId;
        bool firstUse = true;
        if (hashes) {
            const auto [owner, inserted] = hashes->try_emplace(sourceHash.hex, mediaId);
            mediaId = owner->second;
            firstUse = inserted;
            if (!firstUse) mediaRequest = {};
        }
        if (options.copyIn && firstUse)
            planCopy(store, *files, imported.mediaId, mediaRequest, exactMap != nullptr, ownedSource);
        if(!mediaRequest.opType.empty())result.edit.requests.push_back(std::move(mediaRequest));
        if(mediaOnly) {
            result.renderedMediaId=mediaId;
            result.edit.ok=true;
            return result;
        }
        edit::TimeMap time(store.db());
        if((options.at.base!=0 && options.at.base!=1) || options.at.value<0)throw std::runtime_error("invalid import placement");
        const auto beginNs=options.at.base==0?time.nanos(options.at.value):options.at.value;
        const auto duration=edit::nanosFromSeconds(static_cast<double>(info.frames)/static_cast<double>(info.sampleRate));
        const auto beginTicks=options.at.base==0?options.at.value:time.ticks(beginNs);
        const auto tickSpan=warped?warped->markers.back().tick:time.ticks(edit::addTime(beginNs,duration))-beginTicks;
        const int base=warped?0:options.at.base;
        if(warped) {
            engine::TempoMap tempo;
            SQLite::Statement points(store.db(),"SELECT pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks,id");
            while(points.executeStep())tempo.events.push_back({points.getColumn(0).getInt64(),points.getColumn(1).getDouble(),points.getColumn(2).getInt(),points.getColumn(3).getDouble()});
            if(tempo.events.empty())tempo.events.push_back({0,120,0});
            const auto projected=engine::projectWarpAnchors(warped->markers,tempo,beginTicks,referenceRate);
            if(projected.back().outputFrame>0x7fffffffULL)throw std::runtime_error("warped clip exceeds supported render duration");
        }
        Payload values={{"id",options.clipId},{"track_id",options.track},{"kind","audio"},
                        {"name",media::pathUtf8(options.source.stem())},{"time_base",base}};
        if(base==0){values["pos_ticks"]=beginTicks;values["length_ticks"]=tickSpan;}
        else {values["pos_ns"]=beginNs;values["length_ns"]=duration;}
        if(shortWarp.loopMarkers){values["loop_enabled"]=1;values["loop_len_ticks"]=tickSpan;}
        if(options.edgeFades) {
            const auto placedDuration=warped?time.duration(beginTicks,tickSpan):duration;
            const auto fadeNs = std::min<std::int64_t>(placedDuration / 2, 4'000'000);
            const auto endNs = edit::addTime(beginNs, placedDuration);
            const auto endTicks = edit::addTime(beginTicks, tickSpan);
            const auto fadeIn = std::clamp(time.ticks(edit::addTime(beginNs, fadeNs)) - beginTicks,
                                           std::int64_t{0}, tickSpan);
            values["fade_in_ticks"] = fadeIn;
            values["fade_out_ticks"] = std::clamp(endTicks - time.ticks(endNs - fadeNs),
                                                  std::int64_t{0}, tickSpan - fadeIn);
            values["fade_in_curve"] = values["fade_out_curve"] = static_cast<int>(engine::CurveShape::SCurve);
        }
        auto root=edit::defaultRow(store.db(),"clips",values);
        Payload image={{"id",options.clipId},{"row",root},{"children",Payload::object()},{"alias_links",Payload::array()}};
        Payload sourceValues={{"clip_id",options.clipId},{"media_id",mediaId},{"src_len_frames",info.frames}};
        Payload playbackValues={{"clip_id",options.clipId}};
        if(warped) {
            sourceValues["src_start_frames"]=static_cast<std::int64_t>(warped->trimFrames);sourceValues["src_len_frames"]=info.frames-static_cast<std::int64_t>(warped->trimFrames);
            sourceValues["warp_enabled"]=1;sourceValues["warp_mode"]=audio::warpModeName(options.warpMode);
            std::vector<std::uint8_t> bytes(markers->bytes.size());
            if(!bytes.empty())std::memcpy(bytes.data(),markers->bytes.data(),bytes.size());
            sourceValues["warp_markers"]=Payload::binary(std::move(bytes));
        } else {playbackValues["content_offset_ns"]=0;playbackValues["source_end_ns"]=duration;}
        image["children"]["audio_clips"]=Payload::array({edit::defaultRow(store.db(),"audio_clips",sourceValues)});
        image["children"]["clip_playback_details"]=Payload::array({edit::defaultRow(store.db(),"clip_playback_details",playbackValues)});
        if(saved)applySampleDefaults(store,image,*saved,referenceRate);
        if (options.arrangementPlacement || placement) {
            const auto& placed = image.at("row");
            const int clock = placed.at("time_base").get<int>();
            const auto first = placed.at(clock == 0 ? "pos_ticks" : "pos_ns").get<std::int64_t>();
            const auto length = placed.at(clock == 0 ? "length_ticks" : "length_ns").get<std::int64_t>();
            const auto last = edit::addTime(first, length);
            if (placement) {
                placement->range = {{options.track, std::nullopt},
                                    {clock == 0 ? time.nanos(first) : first, clock == 0 ? time.nanos(last) : last}};
                placement->endTicks = clock == 0 ? last : time.ticks(last);
            }
            if (options.arrangementPlacement) {
                auto cleared = prepareAudioDropReplacement(store, options.track, {clock, first}, {clock, last},
                    {referenceRate, *options.arrangementPlacement}, options.clipId);
                if (!cleared.ok)
                    throw std::runtime_error(cleared.error);
                for (auto& request : cleared.requests) {
                    request.label = "Import Audio";
                    result.edit.requests.push_back(std::move(request));
                }
            }
        }
        edit::RowEdits plan(store.db());createImage(plan,image);
        OpRequest request;request.opType="clip.duplicate";request.payload={{"id",options.clipId},{"changes",plan.changes()}};
        request.label="Import Audio";request.targetKind="clip";request.targetId=options.clipId;result.edit.requests.push_back(std::move(request));
        if(options.stop.stop_requested())throw std::runtime_error("import cancelled");
        result.edit.ok=true;
    } catch(const std::exception& exception){result.edit.error=exception.what();}
    return result;
}
// One splice for all affected original rows. Separate per-file splices would
// each capture the same old clip when a consecutive drop cuts through it twice.
PreparedEdit prepareBatchReplacement(Store& store, std::span<const edit_plan::ClearInterval> ranges,
                                     const edit_plan::Options& options, std::int64_t lastIncomingId) {
    edit::TimeMap time(store.db());
    edit_plan::EditScope scope;
    scope.clock = edit_plan::PlacementClock::Nanoseconds;
    scope.bounds = {std::numeric_limits<std::int64_t>::max(), 0};
    edit_plan::detail::PlacementBatch material;
    std::set<edit_plan::PlacementLane> tracks;
    SQLite::Statement clips(store.db(),
        "SELECT time_base,COALESCE(pos_ticks,pos_ns),COALESCE(length_ticks,length_ns) "
        "FROM clips WHERE track_id=? AND lane_id IS NULL" + engine::excludeSlotClips(store.db(), "clips.id"));
    for (const auto& range : ranges) {
        if (range.span.begin >= range.span.end)
            continue;
        clips.bind(1, range.lane.track);
        bool covered = false;
        while (clips.executeStep()) {
            const auto clock = clips.getColumn(0).getInt();
            const auto start = clips.getColumn(1).getInt64();
            const auto physical = [&](std::int64_t value) { return clock == 0 ? time.nanos(value) : value; };
            if (physical(start) >= range.span.end)
                continue;
            const auto length = clips.getColumn(2);
            if (length.isNull() || (length.getInt64() > 0 &&
                physical(edit::addTime(start, length.getInt64())) > range.span.begin)) {
                covered = true;
                break;
            }
        }
        clips.reset();
        if (!covered)
            continue;
        tracks.insert(range.lane);
        scope.bounds.begin = std::min(scope.bounds.begin, range.span.begin);
        scope.bounds.end = std::max(scope.bounds.end, range.span.end);
        material.clear.push_back(range);
        if (options.policy.automationFollowsClips)
            material.envelopes.push_back({range.lane.track, {1, range.span.begin}, {1, range.span.end}, Payload::array()});
    }
    if (tracks.empty()) {
        PreparedEdit ready;
        ready.ok = true;
        return ready;
    }
    scope.targets.assign(tracks.begin(), tracks.end());
    CopyIds ids(store.db());
    ids.reserve("clips", lastIncomingId);
    return edit_plan::detail::prepareCaptured(store, scope, std::move(material), options, ids, "Import Audio");
}

} // namespace
std::shared_ptr<MaterialFiles> stageImportCopy(Store& store, std::int64_t id, OpRequest& request,
                                                const fs::path& source, const std::string& hash,
                                                std::stop_token stop) {
    if (audio::onAudioThread) throw std::runtime_error("sample copies require a worker or owner thread");
    const auto projectFolder = media::projectFolder(store);
    const auto resolvedSource = source.is_absolute() ? source : projectFolder / source;
    auto files = std::make_shared<MaterialFiles>();
    const auto relative = media::ownedSampleRelative(projectFolder, resolvedSource, hash);
    const auto kept = relative ? projectFolder / *relative : fs::path{};
    files->hash = hash;
    files->stop = stop;
    files->staged = resolvedSource;
    planCopy(store, *files, id, request, false, kept);
    if (files->reuseOnly) {
        files->staged = files->target;
    } else {
        reserveStage(*files, projectFolder);
        files->staged = files->directory / resolvedSource.filename();
        copyImport(resolvedSource, files->staged, stop);
    }
    const auto copied = media::blake3FileNoBlock(files->staged, stop);
    if (!copied || copied.hex != hash)
        throw std::runtime_error("sample changed while copying: " + media::pathUtf8(source));
    return files;
}
MaterialEdit prepareClipboardAudio(Store& store,const Payload& source,double referenceRate) {
    ImportOptions options;
    std::string error;
    options.source=media::resolveMedia(media::pathFromUtf8(source.at("folder").get<std::string>()),source,error);
    if(options.source.empty())throw std::runtime_error(error);
    options.copyIn=true;
    options.mediaId=RowIds(store.db()).next("media_files");
    auto imported=prepareAudio(store,options,referenceRate,nullptr,nullptr,nullptr,nullptr,true);
    if(!imported.edit.ok)throw std::runtime_error(imported.edit.error);
    const auto hash=source.at("hash_blake3").get<std::string>();
    if(!hash.empty() && hash!=imported.files.front()->hash)
        throw std::runtime_error("The copied clip's audio file changed.");
    return imported;
}
MaterialEdit prepareImportAudio(Store& store,const ImportOptions& options,double referenceRate) {
    return prepareImportAudio(store,options,referenceRate,nullptr);
}
MaterialEdit prepareImportAudio(Store& store,const ImportOptions& options,double referenceRate,const library::Index* index) {
    return prepareAudio(store, options, referenceRate, index);
}
MaterialEdit prepareImportAudioBatch(Store& store, const ImportBatch& batch, double referenceRate,
                                     const library::Index* sampleDefaults) {
    if (audio::onAudioThread) return {};
    MaterialEdit material;
    try {
        if (batch.imports.empty()) throw std::runtime_error("Drop an audio file.");
        SQLite::Transaction read(store.db(), SQLite::TransactionBehavior::DEFERRED);
        if (OpJournal(store).headSeq() != batch.expectedHead)
            throw std::runtime_error("The project changed before the drop could be prepared. Drop it again.");
        material.edit.options.expectHead.emplace(batch.expectedHead);
        material.edit.requests = batch.createTracks;
        ImportedHashes hashes;
        auto next = batch.imports.front().at;
        const bool replace = batch.placementPolicy && batch.placementPolicy->deleteOverlaps;
        std::vector<edit_plan::ClearInterval> covered;
        std::int64_t lastIncomingId = 0;
        for (std::size_t i = 0; i < batch.imports.size(); ++i) {
            auto options = batch.imports[i];
            if (batch.consecutive && i != 0) options.at = next;
            if (batch.placementPolicy)
                options.arrangementPlacement.reset();
            ImportedPlacement placement;
            auto file = prepareAudio(store, options, referenceRate, sampleDefaults, &hashes, &placement);
            if (!file.edit.ok) {
                material.edit.error = std::move(file.edit.error);
                material.refusedImport = i;
                return material;
            }
            next = {0, placement.endTicks};
            lastIncomingId = std::max(lastIncomingId, options.clipId);
            if (replace)
                covered.push_back(placement.range);
            if (i == 0) material.edit.sourceFile = std::move(file.edit.sourceFile);
            for (auto &request : file.edit.requests)
                material.edit.requests.push_back(std::move(request));
            material.files.push_back(std::move(file.files.front()));
        }
        if (replace) {
            auto cleared = prepareBatchReplacement(store, covered, {referenceRate, *batch.placementPolicy}, lastIncomingId);
            if (!cleared.ok)
                throw std::runtime_error(cleared.error);
            const auto afterTracks = material.edit.requests.begin() + static_cast<std::ptrdiff_t>(batch.createTracks.size());
            material.edit.requests.insert(afterTracks, std::make_move_iterator(cleared.requests.begin()),
                                          std::make_move_iterator(cleared.requests.end()));
        }
        material.edit.ok = true;
    } catch (const std::exception& error) {
        material.edit.error = error.what();
    }
    return material;
}
media::MediaResult stageRenderedAudio(Store& store,MaterialEdit& material,const fs::path& rendered,
                                     std::int64_t mediaId,std::int64_t importedUtc,std::stop_token stop) {
    if(audio::onAudioThread)return {};
    try {
        if(!material.files.empty() || mediaId<=0 || stop.stop_requested())
            throw std::runtime_error("invalid or cancelled rendered material capture");
        if(store.projectFileMoved())throw std::runtime_error(kProjectMoved);
        material.files.reserve(1);
        auto files=stage(media::projectFolder(store));files->stop=stop;
        files->staged=files->directory/"rendered.wav";
        copyImport(rendered,files->staged,stop);
        OpRequest request;
        auto imported=media::prepareImport(store,files->staged,mediaId,importedUtc,request,nullptr,stop);
        if(!imported.ok)return imported;
        if(!imported.audio)throw std::runtime_error("rendered material is not audio");
        if(imported.existing) {
            if(!request.opType.empty())throw std::runtime_error("identical rendered media is unavailable; relink it first");
            const auto row=media::mediaRow(store.db(),imported.mediaId);
            files->hash=row.at("hash_blake3").get<std::string>();
            std::string error;
            const auto path=media::resolveMedia(media::projectFolder(store),row,error,stop);
            if(path.empty())throw std::runtime_error(error.empty()?"identical rendered media is unavailable":error);
            const auto previous=material.edit.options.beforeCommit;
            material.edit.options.beforeCommit=[previous,row,path,hash=files->hash,id=imported.mediaId,stop]
                (SQLite::Database& db,std::int64_t transaction,std::string& why) {
                if(previous && !previous(db,transaction,why))return false;
                if(media::mediaRow(db,id)!=row){why="identical rendered media changed after capture";return false;}
                const auto actual=media::blake3File(path,stop);
                if(!actual || actual.hex!=hash){why="identical rendered media changed after capture";return false;}
                return true;
            };
        } else {
            SQLite::Statement occupied(store.db(),"SELECT 1 FROM media_files WHERE id=?");
            occupied.bind(1,imported.mediaId);
            if(occupied.executeStep())throw std::runtime_error("rendered media id is already in use");
            files->hash=request.payload.at("row").at("hash_blake3").get<std::string>();
            if(store.projectFileMoved())throw std::runtime_error(kProjectMoved);
            const auto folder=media::projectFolder(store)/"audio";
            if(fs::is_symlink(fs::symlink_status(folder)))throw std::runtime_error("audio directory must not be a symlink");
            fs::create_directory(folder);
            files->target=folder/("render-"+std::to_string(imported.mediaId)+"-"+files->hash.substr(0,16)+".wav");
            paths(request,store,files->target);
            material.edit.requests.push_back(std::move(request));
        }
        material.files.push_back(std::move(files));
        return imported;
    } catch(const std::exception& error){return {false,error.what()};}
}
MaterialEdit prepareBounce(Store& store,const BounceOptions& options,engine::DeviceLoader loader,render::Control control) {
    MaterialEdit result;
    try {
        const auto callerStop = control.stop;
        const render::detail::RenderAdmission admission(control, "Bounce");
        if(store.projectFileMoved())throw std::runtime_error(kProjectMoved);
        const auto expected=OpJournal(store).headSeq();
        auto files=stage(media::projectFolder(store));
        auto job=options.job;
        if (control.pinnedProject) {
            job.project=control.pinnedProject->path();
        } else {
            SQLite::Transaction read(store.db(),SQLite::TransactionBehavior::DEFERRED);
            if(OpJournal(store).headSeq()!=expected)throw std::runtime_error("project changed before bounce capture");
            job.project=files->directory/"capture.adi";
            snapshot(store,job.project);
        }
        job.directory=files->directory;
        job.nameTemplate="bounce";job.regionId.reset();
        const auto rendered=render::renderWav(job,std::move(loader),control);
        if(rendered.state!=render::JobState::Completed)throw std::runtime_error(rendered.error.empty()?"bounce cancelled":rendered.error);
        if (!rendered.snapshot || rendered.snapshot->journalHead != expected.value_or(0))
            throw std::runtime_error("project changed before bounce capture");
        if(control.stop.stop_requested())throw std::runtime_error("bounce cancelled");
        auto destination=options.destination;destination.source=rendered.output;destination.copyIn=true;destination.warp=false;destination.stop=control.stop;
        result=prepareImportAudio(store,destination,job.session.sampleRate);
        if(!result.edit.ok)return result;
        result.edit.options.expectHead.emplace(expected);
        result.files.front()->stop = callerStop.stop_possible() ? callerStop : control.stop;
        if(options.replace) {
            edit_plan::Options placement{job.session.sampleRate,{}};
            placement.policy.automationFollowsClips=false; // Replace material while leaving its mixer controls live.
            const auto remove=prepareDeleteRange(store,*options.replace,placement,options.destination.clipId);
            if(!remove.ok)throw std::runtime_error(remove.error);
            result.edit.requests.insert(result.edit.requests.begin(),remove.requests.begin(),remove.requests.end());
        }
        for(auto& request:result.edit.requests)request.label="Bounce";
    } catch(const std::exception& exception){result.edit.ok=false;result.edit.error=exception.what();}
    return result;
}
namespace {
struct DryTrack {
    std::int64_t id = 0, clip = 0;
    bool warp = false;
    engine::Node* node = nullptr;
    std::string key;
    fs::path ref, wav;
    std::shared_ptr<MaterialFiles> scratch;
    std::unique_ptr<render::NormalizationCapture> capture;
    double gain = 0;
};

std::string recipeHash(const Payload& value) {
    const auto hash = media::blake3Bytes(encodePayload(value));
    if (!hash) throw std::runtime_error("cannot hash render recipe");
    return hash.hex;
}

std::string dryRecipe(Store& store, std::int64_t id, std::int64_t ns, std::int64_t tick,
                      std::int64_t frames, std::uint32_t rate) {
    auto source = freeze::fingerprint(store, {id,false,false,{},true}).source;
    // Device rows and identities are in the fingerprint. No plug-in is
    // instantiated at this tap. Make clip placement relative to the cut.
    std::size_t tempoRows = 0;
    for (auto& entry : source.at("rows")) {
        if (entry.at("table") == "tempo_map") ++tempoRows;
        auto& row = entry.at("value");
        if (entry.at("table") == "clips") {
            for (const auto field : {"pos_ticks","pos_ns"})
                if (!row.at(field).is_null())
                    row[field] = row.at(field).get<std::int64_t>() - (field == std::string_view("pos_ns") ? ns : tick);
        }
    }
    // Tempo points in the fingerprint are absolute. Equal frame counts can span
    // different beats once the tempo changes, even at identical clip offsets.
    if (tempoRows > 1) source["start_tick"] = tick;
    return recipeHash({{"version",2},{"kind","PreFx"},{"source",source},{"engine",kVersion},
                       {"rate",rate},{"frames",frames},{"format","stereo-f32-peak"}});
}

// A reference is only a hint. Neither its contents nor the named WAV is
// trusted, and the private copy used for import is what we verify.
bool reuseDry(DryTrack& track, std::stop_token stop) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(track.ref,ec)) || fs::file_size(track.ref,ec)>1024 || ec)
        return false;
    std::ifstream stream(track.ref);
    auto hint = json_reader::parseOrDiscard(json_reader::readAll(stream));
    if (!hint.is_object() || !hint["gain"].is_number() || !hint["file"].is_string() ||
        !hint["hash"].is_string() || !hint["check"].is_string()) return false;
    const auto hintedGain = hint["gain"].get<double>();
    if (!std::isfinite(hintedGain) || std::abs(hintedGain) > 120.) return false;
    const auto check = hint.at("check");
    hint.erase("check");
    if (hint["key"] != track.key || check != recipeHash(hint)) return false;
    const auto file = media::pathFromUtf8(hint["file"].get<std::string>());
    if (file != file.filename() || file.extension() != ".wav") return false;
    const auto source = track.ref.parent_path()/file;
    if (!fs::is_regular_file(fs::symlink_status(source,ec))) return false;
    fs::copy_file(source,track.wav,ec);
    if (ec) return false;
    const auto hash = media::blake3File(track.wav,stop);
    if (!hash || hint["hash"] != hash.hex) {
        fs::remove(track.wav,ec);
        return false;
    }
    track.gain = hintedGain;
    return true;
}

void renderDry(engine::ClipPlayback& playback, engine::Transport& transport, std::vector<DryTrack>& tracks,
               std::uint32_t rate, std::int64_t first, std::int64_t length, const render::Control& control) {
    constexpr int block = 512;
    int delay = 0;
    bool needed = false;
    for (auto& track : tracks) {
        if (!track.capture) continue;
        needed = true;
        const auto nodes = playback.sourcesFor(track.id);
        if (nodes.size()!=1) throw std::runtime_error("missing clip playback source");
        track.node = nodes.front();
        delay = std::max(delay,track.node->latencySamples());
    }
    if (!needed) return;
    if (!playback.waitForWarp(control.stop)) throw std::runtime_error("cannot prepare warped audio");
    std::array<float,2*block> planar{};
    float* out[]{planar.data(),planar.data()+block};
    std::array<double,2*block> pcm{};
    engine::NodeIo io;
    io.channels = 2;
    io.sampleRate = rate;
    io.exporting = true;
    io.out = out;
    transport.locate(first);
    transport.play();
    const auto service = [&] {
        if (control.stop.stop_requested()) throw std::runtime_error("Consolidate cancelled");
    };
    for (std::int64_t pos = 0; pos < length+delay; pos += io.frames) {
        service();
        io.frames = static_cast<int>(std::min<std::int64_t>(block,length+delay-pos));
        if (!playback.prime(std::chrono::seconds(10),control.stop))
            throw std::runtime_error("could not read clip playback pages");
        for (auto& track : tracks) {
            if (!track.node) continue;
            planar.fill(0);
            track.node->process(io);
            const auto start = pos-track.node->latencySamples();
            const auto skip = std::max<std::int64_t>(0,-start);
            const auto count = std::min<std::int64_t>(io.frames,length-start)-skip;
            if (count<=0) continue;
            for (int i=0; i<count; ++i) {
                pcm.data()[2*i] = out[0][skip+i];
                pcm.data()[2*i+1] = out[1][skip+i];
            }
            track.capture->append({pcm.data(),static_cast<std::size_t>(2*count)},static_cast<std::uint32_t>(count));
        }
        transport.advance(io.frames);
        if (playback.readErrors() || playback.underrunSamples()) throw std::runtime_error("clip audio unavailable");
        if (control.progress) control.progress(0,static_cast<std::uint64_t>(pos+io.frames),static_cast<std::uint64_t>(length+delay));
    }
    for (auto& track : tracks)
        if (track.capture)
            track.gain = -track.capture->finish(track.wav,audio::WavFormat::Float32,audio::WavDither::None,0,service).appliedGainDb;
}
// The new file already contains the tempo changes. Map its source frames
// back to the project clock so playback does not stretch a ramp a second time.
std::vector<WarpMarker> consolidationMarkers(const edit::TimeMap& time, std::span<const rows::TempoEvent> events,
                                             std::int64_t start, std::int64_t end, std::uint32_t rate,
                                             std::int64_t first, std::int64_t length) {
    if (end <= start) throw std::runtime_error("Consolidate range is shorter than one musical tick");
    std::vector<WarpMarker> markers{{0,0}};
    const auto frameAt = [&](std::int64_t tick) {
        return static_cast<double>(time.nanos(tick)) * 1.e-9 * rate - static_cast<double>(first);
    };
    // Within a tempo segment, time per tick is monotone. As in Warp playback,
    // split at a quarter-frame of midpoint error before rounding to samples.
    const auto segment = [&](auto&& self, std::int64_t left, double a, std::int64_t right, double b,
                             bool ramp) -> void {
        if (ramp && right - left > 1 && std::llround(b) - std::llround(a) > 1) {
            const auto middle = left + (right - left) / 2;
            const auto frame = frameAt(middle);
            const auto fraction = static_cast<double>(middle - left) / static_cast<double>(right - left);
            if (std::llround(frame) > std::llround(a) && std::llround(frame) < std::llround(b) &&
                std::abs(frame - std::lerp(a,b,fraction)) > 0.25) {
                self(self,left,a,middle,frame,true);
                self(self,middle,frame,right,b,true);
                return;
            }
        }
        const auto rounded = std::llround(b);
        if (right == end || rounded <= markers.back().sourceFrame || rounded >= length) return;
        if (markers.size() + 1 >= 1000000) throw std::runtime_error("Consolidate needs too many Warp markers");
        markers.push_back({rounded,right-start});
    };
    auto previous = start;
    auto frame = frameAt(start);
    bool ramp = false;
    for (const auto& event : events) {
        if (event.posTicks >= end) break;
        if (event.posTicks > previous) {
            const auto next = frameAt(event.posTicks);
            segment(segment,previous,frame,event.posTicks,next,ramp);
            previous = event.posTicks;
            frame = next;
        }
        ramp = event.curve == 1 || event.curve == 2;
    }
    segment(segment,previous,frame,end,frameAt(end),ramp);
    markers.push_back({length,end-start});
    return markers;
}
}

MaterialEdit prepareAudioConsolidation(Store& store, const RangeSelection& selection, std::uint32_t rate,
                                       render::Control control) {
    if (audio::onAudioThread) return {};
    MaterialEdit result;
    try {
        const auto callerStop = control.stop;
        render::detail::RenderAdmission admission(control,"Consolidate");
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(store.db().getHandle())!=0)
            read.emplace(store.db(),SQLite::TransactionBehavior::DEFERRED);
        edit::TimeMap time(store.db());
        const auto ns = [&](TimePoint p) { return p.base==0 ? time.nanos(p.value) : p.value; };
        const auto sample = [rate](std::int64_t n) { return std::llround(static_cast<double>(n)*1.e-9*rate); };
        const auto begin = ns(selection.begin), end = ns(selection.end);
        const auto first = sample(begin), length = sample(end)-first;
        if (begin<0 || length<=0 || rate<8000 || rate>768000) throw std::runtime_error("invalid Consolidate range");
        const auto tick = time.ticks(begin);
        auto model = rows::readModel(store);
        std::map<std::int64_t,bool> warp;
        for (const auto& audioClip : model.audioClips) warp.emplace(audioClip.clipId,audioClip.warpEnabled);
        std::map<std::int64_t,bool> active;
        std::erase_if(model.clips,[&](const rows::Clip& clip) {
            if (clip.laneId || clip.kind!="audio" || clip.muted ||
                std::find(selection.tracks.begin(),selection.tracks.end(),clip.trackId)==selection.tracks.end()) return true;
            const auto start = clip.timeBase==0 ? time.nanos(*clip.posTicks) : *clip.posNs;
            const auto finish = clip.timeBase==0 ? time.nanos(edit::addTime(*clip.posTicks,*clip.lengthTicks))
                                                : edit::addTime(start,*clip.lengthNs);
            if (start>=end || finish<=begin) return true;
            active[clip.trackId] |= warp.at(clip.id);
            return false;
        });
        if (active.empty()) throw std::runtime_error("no audio clips in selection");
        engine::Transport transport;
        engine::ClipPlayback playback(engine::readClipProject(store,model,false,rate),transport,rate,2,512,nullptr,true,
                                      engine::ClipPlayback::WarpPlayback::Streaming,true);
        const auto fatal = playback.fatalProblems();
        if (!fatal.empty()) throw std::runtime_error(fatal.front());
        for (const auto& clip : model.clips)
            if (playback.clipUnavailable(clip.id)) throw std::runtime_error("clip audio unavailable");
        const auto sources = playback.externalSources();
        const auto verify = [inputs=std::vector<engine::ClipMediaSource>(sources.begin(),sources.end()),callerStop]
                            (SQLite::Database&,std::int64_t,std::string& error) {
            for (const auto& input : inputs) {
                const auto actual = media::blake3File(input.path,callerStop);
                if (!actual || actual.hex!=input.storedBlake3) {
                    error = "audio source changed during Consolidate";
                    return false;
                }
            }
            return true;
        };
        std::string why;
        if (!verify(store.db(),0,why)) throw std::runtime_error(why);
        if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);
        const auto folder = media::projectFolder(store);
        std::vector<DryTrack> tracks;
        auto range = selection;
        range.tracks.clear();
        RowIds ids(store.db());
        // RenderAdmission serializes top-level jobs. Nested callers sharing
        // one lease must not render the same key concurrently either.
        static std::mutex mutex;
        static std::set<std::string> running;
        struct Release {
            std::vector<std::string> keys;
            ~Release() { std::lock_guard lock(mutex); for (const auto& key : keys) running.erase(key); }
        } release;
        for (const auto& [id,warped] : active) {
            range.tracks.push_back(id);
            auto& track = tracks.emplace_back();
            track.id = id;
            track.clip = ids.next("clips");
            track.warp = warped;
            track.scratch = stage(folder);
            track.wav = track.scratch->directory/"Consolidated.wav";
            track.key = dryRecipe(store,id,begin,tick,length,rate);
            {
                std::lock_guard lock(mutex);
                if (!running.insert(track.key).second) throw std::runtime_error("Consolidate already running");
                release.keys.push_back(track.key);
            }
            track.ref = folder/"audio"/(track.key+".ref");
            if (!reuseDry(track,control.stop)) {
                render::Normalization settings;
                settings.mode = render::NormalizeMode::Peak;
                settings.maxAbsGainDb = 120.0;
                track.capture = std::make_unique<render::NormalizationCapture>(track.scratch->directory/"raw",rate,2,settings);
            }
        }
        std::vector<WarpMarker> markers;
        if (std::any_of(tracks.begin(),tracks.end(),[](const DryTrack& track) { return track.warp; }))
            markers = consolidationMarkers(time,model.tempo,tick,time.ticks(end),rate,first,length);
        renderDry(playback,transport,tracks,rate,first,length,control);
        edit_plan::Options placement{static_cast<double>(rate),{}};
        placement.policy.automationFollowsClips = false;
        result.edit = prepareDeleteRange(store,range,placement,tracks.back().clip);
        if (!result.edit.ok) return result;
        result.edit.options.beforeCommit = verify;
        ImportedHashes hashes;
        std::map<std::string,fs::path> targets;
        for (auto& track : tracks) {
            ImportOptions options;
            options.source = track.wav;
            options.copyIn = true;
            options.stop = control.stop;
            options.track = track.id;
            options.mediaId = ids.next("media_files");
            options.clipId = track.clip;
            options.warp = track.warp;
            options.at = track.warp ? TimePoint{0,tick} : TimePoint{1,begin};
            auto add = prepareAudio(store,options,rate,nullptr,&hashes,nullptr,&markers);
            if (!add.edit.ok) throw std::runtime_error(add.edit.error);
            auto files = add.files.front();
            files->stop = callerStop.stop_possible() ? callerStop : control.stop;
            const auto& target = targets.try_emplace(files->hash,files->target).first->second;
            files->recipePart = files->directory/"recipe.part";
            files->recipeRef = track.ref;
            Payload ref = {{"file",media::pathUtf8(target.filename())},{"hash",files->hash},
                           {"key",track.key},{"gain",track.gain}};
            ref["check"] = recipeHash(ref);
            std::ofstream(files->recipePart) << ref.dump();
            result.files.push_back(files);
            auto& requests = result.edit.requests;
            requests.insert(requests.end(),add.edit.requests.begin(),add.edit.requests.end());
            OpRequest gain;
            gain.opType = "clip.setGain";
            gain.payload = {{"id",track.clip},{"gain",track.gain}};
            requests.push_back(std::move(gain));
        }
        for (auto& request : result.edit.requests) request.label = "Consolidate";
    } catch (const std::exception& error) {
        result.edit.ok = false;
        result.edit.error = error.what();
    }
    return result;
}

namespace {
// SC-185. Keep placement in the clip's native clock. The sample and Warp map
// always use forward file coordinates, even when playback is reversed.
using CropTick = std::int64_t;
struct CropWindow {
    CropTick first = 0, last = 0, elapsed = 0, offset = 0, span = 0, phase = 0, phaseNs = 0, endNs = 0;
    CropTick fadeShiftNs = 0, sourceBegin = 0, sourceEnd = 0, sourceTicks = 0;
    Payload markers = nullptr;
};
CropTick cropFrame(std::span<const WarpMarker> map, CropTick tick) {
    const auto right = std::ranges::lower_bound(map, tick, {}, &WarpMarker::tick);
    if (right == map.end() || tick < 0) throw std::runtime_error("Crop extends beyond the Warp map.");
    if (right->tick == tick) return right->sourceFrame;
    const auto& left = right[-1];
    const auto fraction = static_cast<double>(tick - left.tick) / static_cast<double>(right->tick - left.tick);
    return std::llround(std::lerp(static_cast<double>(left.sourceFrame), static_cast<double>(right->sourceFrame), fraction));
}
CropWindow cropWindow(const rows::Clip& clip, const rows::AudioClip& audioClip, const edit::TimeMap& time,
                      std::optional<std::pair<CropTick, CropTick>> range, double rate) {
    const bool musical = clip.timeBase == 0;
    const auto pos = musical ? clip.posTicks.value() : clip.posNs.value();
    const auto end = edit::addTime(pos, musical ? clip.lengthTicks.value() : clip.lengthNs.value());
    const auto native = [&](CropTick ticks) { return musical ? ticks : time.nanos(ticks); };
    const auto ticksAt = [&](CropTick point) { return musical ? point : time.ticks(point); };
    const auto nanosAt = [&](CropTick point) { return musical ? time.nanos(point) : point; };
    CropWindow w;
    w.first = range ? std::max(pos, native(range->first)) : pos;
    w.last = range ? std::min(end, native(range->second)) : end;
    if (w.first >= w.last || clip.contentOffsetTicks < 0)
        throw std::runtime_error("Select a playing range inside the clip.");
    const auto start = ticksAt(w.first);
    w.span = ticksAt(w.last) - start;
    w.elapsed = start - ticksAt(pos);
    w.offset = edit::addTime(clip.contentOffsetTicks, w.elapsed);
    w.sourceTicks = w.span;
    if (clip.loopEnabled) {
        const auto length = clip.loopLenTicks.value_or(0);
        if (length <= 0 || w.offset < clip.loopStartTicks)
            throw std::runtime_error("Select a range starting inside the loop.");
        w.phase = (w.offset - clip.loopStartTicks) % length;
        w.offset = clip.loopStartTicks;
        w.sourceTicks = length;
    }
    if (audioClip.warpEnabled) {
        if (!audioClip.warpMarkers) throw std::runtime_error("Crop needs a Warp map.");
        const auto read = audio::readWarpMap(*audioClip.warpMarkers, static_cast<std::uint64_t>(audioClip.srcLenFrames));
        if (!read || read.futureLayout) throw std::runtime_error("Cannot crop this Warp map.");
        const auto limit = read.markers.back().tick;
        const auto stop = edit::addTime(w.offset, w.sourceTicks);
        if (stop > limit || (!clip.loopEnabled && stop > clip.endMarkerTicks.value_or(limit)))
            throw std::runtime_error("Crop extends past the clip's End marker.");
        const auto from = audioClip.reverse ? limit - stop : w.offset;
        const auto to = audioClip.reverse ? limit - w.offset : stop;
        w.sourceBegin = cropFrame(read.markers, from);
        w.sourceEnd = cropFrame(read.markers, to);
        std::vector<WarpMarker> markers{{0, 0}};
        for (const auto& m : read.markers)
            if (m.tick > from && m.tick < to)
                markers.push_back({m.sourceFrame - w.sourceBegin, m.tick - from});
        const auto count = w.sourceEnd - w.sourceBegin;
        markers.push_back({count, w.sourceTicks});
        const auto map = audio::writeWarpMap(markers, static_cast<std::uint64_t>(count));
        if (!map) throw std::runtime_error("The crop would collapse a Warp marker.");
        const auto* data = reinterpret_cast<const std::uint8_t*>(map.bytes.data());
        w.markers = Payload::binary(std::vector<std::uint8_t>(data, data + map.bytes.size()));
    } else {
        const auto physical = [&](CropTick tick) { return time.duration(ticksAt(pos), tick); };
        const auto offset = clip.contentOffsetNs ? *clip.contentOffsetNs : physical(clip.contentOffsetTicks);
        auto from = edit::addTime(offset, nanosAt(w.first) - nanosAt(pos));
        auto to = edit::addTime(offset, nanosAt(w.last) - nanosAt(pos));
        const auto startNs = from;
        if (clip.loopEnabled) {
            const auto begin = clip.loopBeginNs ? *clip.loopBeginNs : physical(w.offset);
            const auto finish = clip.loopEndNs ? *clip.loopEndNs : physical(edit::addTime(w.offset, w.sourceTicks));
            if (finish <= begin || from < begin) throw std::runtime_error("Invalid source loop.");
            w.phaseNs = (from - begin) % (finish - begin);
            from = begin;
            to = finish;
        }
        w.fadeShiftNs = w.phaseNs - startNs;
        const double speed = audio::pitchedSampleRate(rate, audioClip.transposeSemis);
        const auto frame = [&](CropTick ns) -> CropTick {
            const auto value = static_cast<double>(ns) * 1e-9 * speed;
            if (!std::isfinite(value) || value < 0 || value > 0x1p50)
                throw std::runtime_error("Invalid source clock.");
            return std::llround(value);
        };
        if (!clip.loopEnabled && clip.sourceEndNs && frame(to) > frame(*clip.sourceEndNs))
            throw std::runtime_error("Crop extends past the clip's End marker.");
        w.sourceBegin = audioClip.reverse ? audioClip.srcLenFrames - frame(to) : frame(from);
        w.sourceEnd = audioClip.reverse ? audioClip.srcLenFrames - frame(from) : frame(to);
        w.endNs = to - from;
    }
    if (w.sourceBegin < 0 || w.sourceEnd <= w.sourceBegin || w.sourceEnd > audioClip.srcLenFrames)
        throw std::runtime_error("Crop needs a nonempty range inside the sample.");
    return w;
}
fs::path cropDestination(const fs::path& project, const fs::path& source, std::time_t when,
                         std::set<fs::path>& reserved) {
    auto folder = project;
    for (const auto* part : {"Samples", "Processed", "Crop"}) {
        folder /= part;
        if (fs::is_symlink(fs::symlink_status(folder)))
            throw std::runtime_error("The project crop directory is a link.");
        fs::create_directory(folder);
        if (fs::canonical(folder) != fs::canonical(project) / folder.lexically_relative(project))
            throw std::runtime_error("The crop directory is outside the project.");
    }
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &when) != 0) throw std::runtime_error("Cannot date the cropped sample.");
#else
    if (!localtime_r(&when, &local)) throw std::runtime_error("Cannot date the cropped sample.");
#endif
    char date[32]{};
    if (!std::strftime(date, sizeof(date), " [%Y-%m-%d %H%M%S]", &local))
        throw std::runtime_error("Cannot date the cropped sample.");
    const auto stem = media::pathUtf8(source.stem()) + date;
    for (int index = 0; index < 1000; ++index) {
        const auto name = stem + (index ? " " + std::to_string(index + 1) : "") + ".wav";
        const auto path = folder / media::pathFromUtf8(name);
        if (fs::symlink_status(path).type() == fs::file_type::not_found && !reserved.contains(path)) {
            reserved.insert(path);
            return path;
        }
    }
    throw std::runtime_error("Cannot find a free name for the cropped sample.");
}
void writeCrop(audio::WavReader& reader, const fs::path& dest, CropTick from, CropTick count, CropTick stamp, std::stop_token stop) {
    if (from < 0 || static_cast<std::uint64_t>(edit::addTime(from, count)) > reader.frames())
        throw std::runtime_error("The selected audio extends beyond its file.");
    reader.seek(static_cast<std::uint64_t>(from));
    // Date the derivative so a second crop of identical frames has its own media identity.
    audio::WavMetadata metadata;
    metadata.description = "Crop Clip " + std::to_string(stamp);
    audio::WavWriter writer(dest, reader.sampleRate(), reader.channels(), reader.format(), &metadata);
    constexpr std::uint32_t block = 8192;
    std::vector<float> buffer(block * reader.channels());
    while (count > 0) {
        if (stop.stop_requested()) throw std::runtime_error("Crop cancelled.");
        const auto n = static_cast<std::uint32_t>(std::min<CropTick>(count, block));
        if (reader.read(buffer.data(), n) != n) throw std::runtime_error("The source ended during Crop.");
        writer.write(buffer.data(), n);
        count -= n;
    }
    writer.close();
}
// Linked points use source ticks. Keep the adjacent knots for ramps cut by
// either edge, sampling the original curve before changing its coordinates.
void cropLinkedPoints(clip_mod::Envelope& lane, CropTick begin, CropTick length) {
    const auto end = edit::addTime(begin, length);
    const auto& points = lane.points;
    auto first = std::ranges::lower_bound(points, begin, {}, &AutomationPoint::time);
    auto last = std::ranges::upper_bound(points, end, {}, &AutomationPoint::time);
    if (first != points.begin() && (first == points.end() || first->time > begin)) --first;
    if (last != points.end() && (last == points.begin() || last[-1].time < end)) ++last;
    std::vector<AutomationPoint> kept(first, last);
    for (auto& point : kept) {
        const auto tick = std::clamp(point.time, begin, end);
        if (point.time != tick) point.value = lane.at(static_cast<double>(tick));
        point.time = tick - begin;
    }
    lane.points = std::move(kept);
}
void cropModulation(SQLite::Database& db, edit::RowEdits& changes, CropTick id, const CropWindow& w) {
    auto lanes = clip_mod::read(db, id);
    if (lanes.empty()) return;
    if (w.offset < 0 || w.elapsed < 0 || w.sourceTicks <= 0)
        throw std::runtime_error("Cannot preserve the clip envelopes over this selection.");
    for (auto& lane : lanes.at(id)) {
        if (lane.points.empty()) continue;
        auto row = changes.current("clip_modulation", lane.id).value();
        if (lane.linked) {
            cropLinkedPoints(lane, w.offset, w.sourceTicks);
        } else {
            // Unlinked lanes advance in song time, even on later audio laps.
            const auto start = edit::addTime(lane.start, w.elapsed);
            if (lane.loop) {
                const auto stop = edit::addTime(lane.loopStart, lane.length);
                lane.start = start < stop ? start : lane.loopStart + (start - lane.loopStart) % lane.length;
                lane.end = std::max(lane.end, lane.start + 1);
            } else if (start < lane.end) {
                lane.start = start;
            } else {
                // The player holds the end value. A stored region must still
                // have positive duration, even after its last tick has passed.
                const auto held = lane.at(static_cast<double>(lane.end));
                lane.start = lane.end - 1;
                lane.points = {{lane.start, held, 0, 0, 0, 0, lane.points.back().point_id}};
            }
            row["start_ticks"] = lane.start;
            row["end_ticks"] = lane.end;
        }
        const auto bytes = writeStream<AutomationPoint>(FourCC::Automation, lane.points);
        const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
        row["data"] = Payload::binary(std::vector<std::uint8_t>(data, data + bytes.size()));
        changes.set("clip_modulation", lane.id, std::move(row));
    }
}
void cropRows(Store& store, MaterialEdit& result, const rows::Clip& clip, const rows::AudioClip& source,
              const CropWindow& w, CropTick mediaId, CropTick firstFrame) {
    auto& db = store.db();
    const auto id = clip.id;
    const auto frames = w.sourceEnd - w.sourceBegin;
    edit::RowEdits changes(db);
    auto core = changes.current("clips", id).value();
    core[clip.timeBase == 0 ? "pos_ticks" : "pos_ns"] = w.first;
    core[clip.timeBase == 0 ? "length_ticks" : "length_ns"] = w.last - w.first;
    core.update({{"content_offset_ticks", w.phase}, {"loop_start_ticks", 0},
                 {"loop_len_ticks", w.sourceTicks > 0 ? Payload(w.sourceTicks) : Payload(nullptr)}});
    const bool cutLeft = w.first != (clip.timeBase == 0 ? *clip.posTicks : *clip.posNs);
    const bool cutRight = w.last != (clip.timeBase == 0 ? edit::addTime(*clip.posTicks, *clip.lengthTicks)
                                                        : edit::addTime(*clip.posNs, *clip.lengthNs));
    const auto clampFade = [&](const char* column, bool cut) {
        const auto value = cut ? CropTick{0} : std::clamp<CropTick>(detail::signedInteger(core.at(column)), 0, w.span);
        core[column] = value;
    };
    clampFade("fade_in_ticks", cutLeft);
    clampFade("fade_out_ticks", cutRight);
    changes.set("clips", id, std::move(core));
    if ((cutLeft || cutRight) && db.tableExists(clip_fade_shapes::kTable)) {
        if (auto shapes = changes.current(clip_fade_shapes::kTable, id)) {
            if (cutLeft) (*shapes)["in_shape"] = nullptr;
            if (cutRight) (*shapes)["out_shape"] = nullptr;
            if (shapes->at("in_shape").is_null() && shapes->at("out_shape").is_null())
                changes.set(clip_fade_shapes::kTable, id, std::nullopt);
            else
                changes.set(clip_fade_shapes::kTable, id, std::move(*shapes));
        }
    }
    auto settings = changes.current("audio_clips", id).value();
    settings.update({{"media_id", mediaId}, {"src_start_frames", 0}, {"src_len_frames", frames},
                     {"warp_markers", w.markers}});
    changes.set("audio_clips", id, std::move(settings));
    const auto rebaseFade = [](Payload& row, const char* beginKey, const char* endKey, bool drop, CropTick shift) {
        if (drop || row.at(beginKey).is_null() || row.at(endKey).is_null()) {
            row[beginKey] = nullptr;
            row[endKey] = nullptr;
            return;
        }
        const auto begin = edit::addTime(detail::signedInteger(row.at(beginKey)), shift);
        const auto end = edit::addTime(detail::signedInteger(row.at(endKey)), shift);
        if (begin >= 0 && end > begin) {
            row[beginKey] = begin;
            row[endKey] = end;
        } else {
            row[beginKey] = nullptr;
            row[endKey] = nullptr;
        }
    };
    auto clocks = changes.current("clip_playback_details", id);
    if (!clocks && !source.warpEnabled) clocks = edit::defaultRow(db, "clip_playback_details", {{"clip_id", id}});
    if (clocks) {
        clocks->update({{"content_offset_ns", nullptr}, {"source_end_ns", nullptr}, {"loop_begin_ns", nullptr},
                        {"loop_end_ns", nullptr}});
        if (!source.warpEnabled) {
            clocks->update({{"content_offset_ns", w.phaseNs}, {"source_end_ns", w.endNs}});
            if (clip.loopEnabled) clocks->update({{"loop_begin_ns", 0}, {"loop_end_ns", w.endNs}});
            rebaseFade(*clocks, "in_begin_ns", "in_end_ns", cutLeft, w.fadeShiftNs);
            rebaseFade(*clocks, "out_begin_ns", "out_end_ns", cutRight, w.fadeShiftNs);
        } else {
            clocks->update({{"in_begin_ns", nullptr}, {"in_end_ns", nullptr},
                            {"out_begin_ns", nullptr}, {"out_end_ns", nullptr}});
        }
        changes.set("clip_playback_details", id, std::move(*clocks));
    }
    if (auto props = changes.current("clip_properties", id)) {
        (*props)["end_marker_ticks"] = w.sourceTicks;
        changes.set("clip_properties", id, std::move(*props));
    }
    if (auto domains = changes.current("clip_warp_fade_domains", id)) {
        const auto shift = w.phase - edit::addTime(clip.contentOffsetTicks, w.elapsed);
        rebaseFade(*domains, "in_begin_ticks", "in_end_ticks", !source.warpEnabled || cutLeft, shift);
        rebaseFade(*domains, "out_begin_ticks", "out_end_ticks", !source.warpEnabled || cutRight, shift);
        if (domains->at("in_begin_ticks").is_null() && domains->at("out_begin_ticks").is_null())
            changes.set("clip_warp_fade_domains", id, std::nullopt);
        else
            changes.set("clip_warp_fade_domains", id, std::move(*domains));
    }
    if (db.tableExists("clip_beat_origins")) {
        if (auto origin = changes.current("clip_beat_origins", id)) {
            const auto at = origin->at("origin_ticks").get<CropTick>();
            (*origin)["origin_ticks"] = std::clamp<CropTick>(at - w.offset, 0, w.sourceTicks);
            changes.set("clip_beat_origins", id, std::move(*origin));
        }
    }
    cropModulation(db, changes, id, w);
    OpRequest crop;
    crop.opType = "arranger.splice";
    crop.targetKind = "clip";
    crop.targetId = id;
    crop.payload = {{"id", id}, {"changes", changes.changes()}};
    result.edit.requests.push_back(std::move(crop));
    if (db.tableExists(clip_volume::kTable)) {
        const auto envelope = clip_volume::read(store, id);
        if (!envelope.empty()) {
            const auto original = static_cast<double>(firstFrame);
            const auto length = static_cast<double>(frames);
            const auto copied = clip_volume::copy(envelope, {original, original + length, 1}, {0, length, 1},
                                                  clip_volume::CopyMode::FromStart);
            result.edit.requests.push_back(clip_volume::set(id, copied.points));
        }
    }
}
} // namespace
MaterialEdit prepareAudioCrops(Store& store, std::span<const AudioCropTarget> targets, std::stop_token stop) {
    if (audio::onAudioThread) return {};
    MaterialEdit result;
    try {
        if (stop.stop_requested()) throw std::runtime_error("Crop cancelled.");
        if (targets.empty()) throw std::runtime_error("Choose at least one independent audio clip with its own sample.");
        auto& db = store.db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0) read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        const auto* name = sqlite3_db_filename(db.getHandle(), "main");
        if (!name || !*name) throw std::runtime_error("Save the project before cropping.");
        result.edit.sourceFile = name;
        result.edit.options.expectHead.emplace(OpJournal(store).headSeq());
        if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);
        const auto model = rows::readModel(store);
        const auto frozenGroups = freeze::groups(db);
        const auto folder = media::projectFolder(store);
        const edit::TimeMap time(db);
        auto nextMediaId = RowIds(db).next("media_files");
        const auto now = std::chrono::system_clock::now();
        const auto baseStamp = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
        const auto when = std::chrono::system_clock::to_time_t(now);
        std::set<std::int64_t> seenClips;
        std::set<fs::path> reservedTargets;
        struct SourceCheck {
            Payload original;
            fs::path resolved;
            fs::path input;
            std::string hash;
            media::FileRevision captured;
            std::int64_t id = 0;
        };
        std::vector<SourceCheck> checks;
        for (std::size_t index = 0; index < targets.size(); ++index) {
            if (stop.stop_requested()) throw std::runtime_error("Crop cancelled.");
            const auto clipId = targets[index].clipId;
            if (!seenClips.insert(clipId).second)
                throw std::runtime_error("Each clip can be cropped only once in a batch.");
            const auto clip = std::ranges::find(model.clips, clipId, &rows::Clip::id);
            const auto source = std::ranges::find(model.audioClips, clipId, &rows::AudioClip::clipId);
            const auto aliases = [clipId](const auto& list) {
                return std::ranges::find(list, std::optional{clipId}, &rows::Clip::aliasOf) != list.end();
            };
            if (clip == model.clips.end() || clip->kind != "audio" || clip->aliasOf || source == model.audioClips.end() ||
                source->srcLenFrames <= 0 || source->srcStartFrames < 0 || aliases(model.clips) || aliases(model.slotClips))
                throw std::runtime_error("Choose independent audio clips with their own samples.");
            const auto track = std::ranges::find(model.tracks, clip->trackId, &rows::Track::id);
            if (track == model.tracks.end() || track->frozen) throw std::runtime_error("Unfreeze the track before cropping.");
            for (const auto& [group, members] : frozenGroups)
                if (group == clip->trackId || std::ranges::find(members, clip->trackId, &freeze::GroupMember::id) != members.end())
                    throw std::runtime_error("Unfreeze the group before cropping.");
            const auto original = media::mediaRow(db, source->mediaId);
            const auto hash = original.at("hash_blake3").get<std::string>();
            const auto pitch = readClipPitchEdits(store, clipId);
            if (pitch.blocksSource(hash) || (pitch.edits && pitch.edits->sourceHash == hash && !pitch.edits->rows.empty()))
                throw std::runtime_error("Finish or remove the clip's pitch edits before cropping.");
            std::string error;
            const auto resolved = media::resolveMedia(folder, original, error, stop);
            if (resolved.empty()) throw std::runtime_error(error.empty() ? "The original audio is unavailable." : error);
            const auto input = fs::canonical(resolved);
            std::error_code ec;
            const auto revision = media::readFileRevision(input, ec);
            if (!revision) throw std::runtime_error("Cannot verify the source audio.");
            DecodedSource decoded(input, stop);
            audio::WavReader reader(decoded.file);
            const auto w = cropWindow(*clip, *source, time, targets[index].range, reader.sampleRate());
            const auto from = edit::addTime(source->srcStartFrames, w.sourceBegin);
            const auto count = w.sourceEnd - w.sourceBegin;
            const auto stamp = baseStamp + static_cast<CropTick>(index);
            auto files = stage(folder);
            files->target = cropDestination(folder, resolved, when, reservedTargets);
            files->staged = files->directory / files->target.filename();
            files->stop = stop;
            writeCrop(reader, files->staged, from, count, stamp, stop);
            OpRequest add;
            const auto imported = media::prepareImport(store, files->staged, nextMediaId++, stamp, add, nullptr, stop);
            if (!imported.ok || imported.existing || !imported.audio || imported.audio->frames != count || add.opType != "media.import")
                throw std::runtime_error(imported.error.empty() ? "Cannot import the cropped sample." : imported.error);
            files->hash = add.payload.at("row").at("hash_blake3").get<std::string>();
            paths(add, store, files->target);
            result.files.push_back(files);
            result.edit.requests.push_back(std::move(add));
            cropRows(store, result, *clip, *source, w, imported.mediaId, from);
            checks.push_back({original, resolved, input, hash, *revision, source->mediaId});
        }
        const char* label = targets.size() > 1 ? "Crop Clip(s)" : "Crop Clip";
        for (auto& request : result.edit.requests) request.label = label;
        result.edit.options.beforeCommit = [checks = std::move(checks), stop]
            (SQLite::Database& target, std::int64_t, std::string& why) {
                for (const auto& check : checks) {
                    if (media::mediaRow(target, check.id) != check.original ||
                        !matchesFadeInput(check.resolved, check.input, check.captured, check.hash, stop)) {
                        why = "The original sample changed during Crop.";
                        return false;
                    }
                }
                return true;
            };
        result.edit.ok = true;
    } catch (const std::exception& ex) {
        result = {};
        result.edit.error = ex.what();
    }
    return result;
}
MaterialEdit prepareAudioCrop(Store& store, std::int64_t clipId,
                              std::optional<std::pair<std::int64_t, std::int64_t>> range, std::stop_token stop) {
    const std::array single{AudioCropTarget{clipId, range}};
    return prepareAudioCrops(store, single, stop);
}
MaterialEdit prepareWriteFadesIntoAudio(Store& store, std::int64_t clipId, std::int64_t mediaId,
                                       std::int64_t importedUtc, std::stop_token stop) {
    return prepareWriteFadesIntoAudio(store, {clipId, mediaId, importedUtc, std::nullopt, stop});
}
MaterialEdit prepareWriteFadesIntoAudio(Store& store, const WriteFadesOptions& options) {
    if (audio::onAudioThread) return {};
    MaterialEdit result;
    constexpr auto label = "Write Fades into Audio";
    const auto clipId = options.clipId;
    const auto stop = options.stop;
    try {
        if (store.readOnly()) throw std::runtime_error("project is read-only");
        if (clipId <= 0 || options.mediaId <= 0 || stop.stop_requested())
            throw std::runtime_error("invalid or cancelled fade render");
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(store.db().getHandle()) != 0)
            read.emplace(store.db(), SQLite::TransactionBehavior::DEFERRED);
        const auto expected = OpJournal(store).headSeq();
        const auto model = rows::readModel(store);
        const auto clip = std::ranges::find(model.clips, clipId, &rows::Clip::id);
        const auto source = std::ranges::find(model.audioClips, clipId, &rows::AudioClip::clipId);
        if (clip == model.clips.end() || clip->kind != "audio" || clip->aliasOf || source == model.audioClips.end())
            throw std::runtime_error("choose an independent Arrangement audio clip with its own sample");
        const auto linked = std::ranges::find(model.clips, std::optional{clipId}, &rows::Clip::aliasOf);
        const auto linkedSlot = std::ranges::find(model.slotClips, std::optional{clipId}, &rows::Clip::aliasOf);
        if (!options.copyOnly && (linked != model.clips.end() || linkedSlot != model.slotClips.end()))
            throw std::runtime_error("make the clip and its linked copies independent before writing fades");
        const auto track = std::ranges::find(model.tracks, clip->trackId, &rows::Track::id);
        if (track == model.tracks.end() || track->frozen)
            throw std::runtime_error("unfreeze the clip's track before writing fades into audio");
        for (const auto& [groupId, members] : freeze::groups(store.db()))
            if (groupId == clip->trackId || std::ranges::find(members, clip->trackId, &freeze::GroupMember::id) != members.end())
                throw std::runtime_error("unfreeze the clip's group before writing fades into audio");

        OpRequest clear;
        clear.opType = "clip.setFades";
        clear.targetKind = "clip";
        clear.targetId = clipId;
        clear.payload = {{"id", clipId}};
        const auto& fadeClock = source->warpEnabled ? clip->fadeClockTicks : clip->fadeClockNs;
        if (clip->fadeInTicks != 0 || fadeClock[0] || fadeClock[1])
            clear.payload["in"] = {{"ticks", 0}};
        if (clip->fadeOutTicks != 0 || fadeClock[2] || fadeClock[3])
            clear.payload["out"] = {{"ticks", 0}};
        if (clear.payload.size() == 1) throw std::runtime_error("the clip has no fades to write");

        const auto original = media::mediaRow(store.db(), source->mediaId);
        const auto hash = original.at("hash_blake3").get<std::string>();
        const auto pitch = readClipPitchEdits(store, clipId);
        if (pitch.blocksSource(hash)) throw std::runtime_error(pitch.error);
        const bool flatten = source->warpEnabled || clip->loopEnabled ||
            (pitch.edits && pitch.edits->sourceHash == hash && !pitch.edits->rows.empty());
        if (flatten && !options.flattenAtSampleRate)
            throw std::runtime_error("writing these fades requires choosing to render the clip's Warp, Loop or pitch edits");
        if (flatten && !options.copyOnly && store.db().tableExists("clip_volume_envelopes")) {
            SQLite::Statement envelope(store.db(), "SELECT 1 FROM clip_volume_envelopes WHERE clip_id=?");
            envelope.bind(1, clipId);
            if (envelope.executeStep())
                throw std::runtime_error("cannot flatten these fades while the clip has an editable volume curve");
        }
        std::string error;
        const auto resolved = media::resolveMedia(media::projectFolder(store), original, error, stop);
        if (resolved.empty()) throw std::runtime_error(error.empty() ? "the original audio is unavailable" : error);
        std::error_code revisionError;
        const auto input = fs::canonical(resolved, revisionError);
        if (revisionError) throw std::runtime_error("cannot find the original audio: " + revisionError.message());
        const auto revision = media::readFileRevision(input, revisionError);
        if (!revision) throw std::runtime_error("cannot verify the original audio: " + revisionError.message());
        if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);

        auto render = stage(media::projectFolder(store));
        const auto rendered = render->directory / "fades.wav";
        if (flatten)
            engine::renderClipFadesIntoAudio(store, model, *clip, *source, input, rendered, *options.flattenAtSampleRate, stop);
        else
            engine::writeClipFadesIntoSource(*clip, *source, engine::TempoMap::fromRows(model.tempo), input, rendered, stop);
        if (!matchesFadeInput(resolved, input, *revision, hash, stop))
            throw std::runtime_error("the original audio changed during fade rendering");

        const auto imported = stageRenderedAudio(store, result, rendered, options.mediaId, options.importedUtc, stop);
        if (!imported.ok || !imported.audio)
            throw std::runtime_error(imported.error.empty() ? "cannot stage the faded audio" : imported.error);
        result.renderedMediaId = imported.mediaId;
        const auto* filename = sqlite3_db_filename(store.db().getHandle(), "main");
        if (!filename || *filename == '\0') throw std::runtime_error("fade render needs an open project file");
        result.edit.sourceFile = filename;
        if (flatten && !options.copyOnly) {
            // Captured Arrangement rows preserve the same clip id and undo all
            // source and clock changes without replaying file I/O.
            auto& db = store.db();
            edit::RowEdits rows(db);
            auto core = rows.current("clips", clipId).value();
            core.update({{"loop_enabled", 0}, {"loop_start_ticks", 0}, {"loop_len_ticks", nullptr},
                         {"content_offset_ticks", 0}});
            if (clear.payload.contains("in")) core["fade_in_ticks"] = 0;
            if (clear.payload.contains("out")) core["fade_out_ticks"] = 0;
            rows.set("clips", clipId, std::move(core));
            auto settings = rows.current("audio_clips", clipId).value();
            settings.update({{"media_id", imported.mediaId}, {"src_start_frames", 0},
                             {"src_len_frames", imported.audio->frames}, {"warp_enabled", 0},
                             {"warp_markers", nullptr}, {"reverse", 0}, {"transpose_semis", 0.0}, {"formant_shift", 0.0}});
            rows.set("audio_clips", clipId, std::move(settings));
            auto clocks = rows.current("clip_playback_details", clipId);
            if (!clocks) clocks = edit::defaultRow(db, "clip_playback_details", {{"clip_id", clipId}});
            const auto end = edit::nanosFromSeconds(static_cast<double>(imported.audio->frames) /
                                                    static_cast<double>(imported.audio->sampleRate));
            clocks->update({{"content_offset_ns", 0}, {"source_end_ns", end}, {"loop_begin_ns", nullptr},
                            {"loop_end_ns", nullptr}, {"in_begin_ns", nullptr}, {"in_end_ns", nullptr},
                            {"out_begin_ns", nullptr}, {"out_end_ns", nullptr}});
            rows.set("clip_playback_details", clipId, std::move(*clocks));
            if (auto properties = rows.current("clip_properties", clipId)) {
                (*properties)["end_marker_ticks"] = nullptr;
                rows.set("clip_properties", clipId, std::move(*properties));
            }
            if (auto warpedFades = rows.current("clip_warp_fade_domains", clipId)) {
                warpedFades->update({{"in_begin_ticks", nullptr}, {"in_end_ticks", nullptr},
                                     {"out_begin_ticks", nullptr}, {"out_end_ticks", nullptr}});
                rows.set("clip_warp_fade_domains", clipId, std::move(*warpedFades));
            }
            if (clip->manualFadeShapes)
                rows.set(clip_fade_shapes::kTable, clipId, std::nullopt);
            OpRequest replace;
            replace.opType = "arranger.splice";
            replace.targetKind = "clip";
            replace.targetId = clipId;
            replace.payload = {{"id", clipId}, {"changes", rows.changes()}};
            result.edit.requests.push_back(std::move(replace));
        } else if (!options.copyOnly) {
            auto swap = prepareSetSource(store, clipId, imported.mediaId, imported.audio->frames, imported.audio->sampleRate);
            if (!swap.ok) throw std::runtime_error(swap.error);
            for (auto& request : swap.requests) result.edit.requests.push_back(std::move(request));
            result.edit.requests.push_back(std::move(clear));
        }
        result.edit.options.expectHead.emplace(expected);
        for (auto& request : result.edit.requests) request.label = label;
        const auto verifyStaged = std::move(result.edit.options.beforeCommit);
        result.edit.options.beforeCommit = [verifyStaged, original, resolved, input, hash, revision = *revision, stop,
                                            originalId = source->mediaId]
            (SQLite::Database& db, std::int64_t transaction, std::string& why) {
                if (verifyStaged && !verifyStaged(db, transaction, why)) return false;
                if (media::mediaRow(db, originalId) != original || !matchesFadeInput(resolved, input, revision, hash, stop)) {
                    why = "the original audio changed after capturing the fades";
                    return false;
                }
                return true;
            };
        result.edit.ok = true;
    } catch (const std::exception& error) {
        result = {};
        result.edit.error = error.what();
    }
    return result;
}
namespace {
bool publishMaterialFile(MaterialFiles& files, media::detail::PublishedRollback& owned, std::string& error) {
    if (files.stop.stop_requested()) { error = "operation cancelled"; return false; }
    const auto hash = media::blake3File(files.staged, files.stop);
    if (!hash || hash.hex != files.hash) { error = "staged media changed after capture"; return false; }
    if (files.target.empty()) return true;
    if (fs::is_symlink(fs::symlink_status(files.target.parent_path()))) {
        error = "the media destination is a symbolic link";
        return false;
    }
    if (fs::is_regular_file(fs::symlink_status(files.target)) &&
        media::blake3FileNoBlock(files.target, files.stop).hex == files.hash)
        return true;
    if (files.reuseOnly) { error = "owned sample changed during import"; return false; }
    // publishFile moves its source. Retain the capture to allow a retry after
    // a publication failure or a deferred constraint rejecting SQL COMMIT.
    const auto publication = files.directory / (files.staged.filename() == "publication.tmp" ? "publish.tmp" : "publication.tmp");
    std::error_code cleanup;
    fs::remove(publication, cleanup);
    fs::copy_file(files.staged, publication, fs::copy_options::none);
    const auto copied = media::blake3File(publication, files.stop);
    if (!copied || copied.hex != files.hash) { error = "material changed while staging publication"; return false; }
    media::PublishHooks hooks;
    hooks.digest = files.hash;
    hooks.stop = files.stop;
    owned.files.push_back({files.target, {}, files.hash});
    const auto published = media::publishFile(publication, files.target, hooks, media::PublishPolicy::AtomicOnly);
    if (published.status == media::PublishStatus::published)
        owned.files.back().identity = published.identity;
    else
        owned.files.pop_back();
    if (published.status == media::PublishStatus::exists) {
        // Undo retains owned media for redo. Reuse an identical regular file;
        // this commit must never remove pre-existing bytes on failure.
        std::error_code statusError;
        const auto status = fs::symlink_status(files.target, statusError);
        if (!statusError && fs::is_regular_file(status)) {
            const auto existing = media::blake3File(files.target, files.stop);
            if (existing && existing.hex == files.hash) return true;
        }
    }
    if (published.status != media::PublishStatus::published) {
        error = "publish imported media " + media::pathUtf8(files.target) + ": " +
            (published.status == media::PublishStatus::exists ? "file exists" : published.error);
        return false;
    }
    return true;
}
} // namespace
CommitResult commitWithImports(Store& store, const std::vector<std::shared_ptr<MaterialFiles>>& files, CommitOptions options,
                               const std::function<CommitResult(const CommitOptions&)>& commit) {
    if (audio::onAudioThread) return {};
    if (files.empty()) return commit(options);
    media::detail::PublishedRollback owned;
    const auto previous = options.beforeCommit;
    options.beforeCommit = [&](SQLite::Database& db, std::int64_t transaction, std::string& error) {
        if (previous && !previous(db, transaction, error)) return false;
        const bool publishes = std::any_of(files.begin(), files.end(), [](const auto& file) {
            return !file->target.empty() || !file->recipeRef.empty();
        });
        if (publishes && store.projectFileMoved()) { error = kProjectMoved; return false; }
        for (const auto& file : files) {
            if (file->committed) { error = "material edit was already committed"; return false; }
            if (!publishMaterialFile(*file, owned, error)) return false;
        }
        return true;
    };
    auto result = commit(options);
    if (result.ok) {
        owned.committed = true;
        for (const auto& file : files) {
            file->committed = true;
            if (!file->recipeRef.empty()) (void)media::replaceCacheFile(file->recipePart, file->recipeRef);
        }
    } else if (const auto warning = owned.rollback(); !warning.empty()) {
        result.error += " " + warning;
    }
    return result;
}
CommitResult commitMaterial(Store& store,MaterialEdit& material,Actor actor) {
    if (audio::onAudioThread) return {};
    auto prepared = material.edit;
    for (const auto& files : material.files) {
        CommitResult refused;
        if (files->committed) refused.error = "material edit was already committed";
        else if (files->stop.stop_requested()) refused.error = "operation cancelled";
        if (!refused.error.empty()) return refused;
    }
    // A copy-only render can deduplicate to an existing pool entry. With no
    // edit to journal, check the same captured inputs without making an Undo step.
    if (prepared.ok && prepared.requests.empty() && material.renderedMediaId) {
        auto result = commitPrepared(store, prepared, actor);
        if (!result.ok) return result;
        try {
            std::optional<SQLite::Transaction> read;
            if (sqlite3_get_autocommit(store.db().getHandle()) != 0)
                read.emplace(store.db(), SQLite::TransactionBehavior::DEFERRED);
            const auto currentHead = OpJournal(store).headSeq();
            if (prepared.options.expectHead && *prepared.options.expectHead != currentHead) {
                result.ok = false;
                result.stale = true;
                result.headFound = currentHead;
                result.error = "project changed after fade rendering";
            } else if (prepared.options.beforeCommit && !prepared.options.beforeCommit(store.db(), 0, result.error)) {
                result.ok = false;
            }
        } catch (const std::exception& error) {
            result.ok = false;
            result.error = error.what();
        }
        return result;
    }
    return commitWithImports(store, material.files, prepared.options, [&](const CommitOptions& options) {
        prepared.options = options;
        return commitPrepared(store, prepared, actor);
    });
}
} // namespace adi::clip_edit
