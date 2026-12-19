// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/consolidate.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/version.hpp"
#include "adi/audio/warp_map.hpp"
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
#include "adi/edit_time.hpp"
#include "adi/edit_plan.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/pitch_edit_store.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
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
    bool published=false,committed=false;
    std::stop_token stop;
    ~MaterialFiles() {
        std::error_code ec;
        if(published && !committed)fs::remove(target,ec);
        fs::remove_all(directory,ec);
    }
};
namespace {
std::shared_ptr<MaterialFiles> stage(const fs::path& parent) {
    auto result=std::make_shared<MaterialFiles>();
    static std::atomic<std::uint64_t> serial{0};
    for(unsigned attempt=0;attempt<128;++attempt) {
        auto path=parent/(".adi-edit-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+
                          "-"+std::to_string(serial.fetch_add(1)));
        std::error_code ec;
        if(fs::create_directory(path,ec)){result->directory=std::move(path);return result;}
        if(ec && ec!=std::errc::file_exists)throw fs::filesystem_error("stage edit",path,ec);
    }
    throw std::runtime_error("cannot reserve material stage");
}
void paths(OpRequest& request,Store& store,const fs::path& target) {
    const auto relative=fs::relative(target,media::projectFolder(store));
    Payload captured={{"rel_path",media::pathUtf8(relative)},{"abs_path_hint",nullptr},{"missing",0}};
    if(request.opType=="media.import")request.payload["row"].update(captured);
    else if(request.opType=="media.relink")request.payload["paths"]=std::move(captured);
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
        auto source=options.source.is_absolute()?options.source:media::projectFolder(store)/options.source;
        auto files=stage(media::projectFolder(store));files->stop=options.stop;result.files.push_back(files);
        if(options.copyIn) {
            files->staged=files->directory/source.filename();
            copyImport(source,files->staged,options.stop);source=files->staged;
        }
        OpRequest mediaRequest;
        const auto imported=media::prepareImport(store,source,options.mediaId,options.importedUtc,mediaRequest,nullptr,options.stop,!options.warp);
        if(!imported.ok)throw std::runtime_error(imported.error);
        if(!imported.audio)throw std::runtime_error("import prompt needs a supported audio file; video playback is not built");
        const auto& info=*imported.audio;
        const auto capturedHash=(mediaRequest.opType=="media.import"?mediaRequest.payload.at("row").at("hash_blake3"):
            media::mediaRow(store.db(),imported.mediaId).at("hash_blake3")).get<std::string>();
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
                struct Decoded {
                    std::filesystem::path file;bool pinned=false;
                    explicit Decoded(const std::filesystem::path& input):file(audio::playableFile(input)),pinned(file!=input){}
                    ~Decoded(){if(pinned)try{audio::defaultDecodeCache().release(file);}catch(...){}}
                } decoded(source);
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
        if(options.copyIn && firstUse) {
            const auto folder=media::projectFolder(store)/"audio";
            if(fs::is_symlink(fs::symlink_status(folder)))throw std::runtime_error("audio directory must not be a symlink");
            fs::create_directories(folder);
            auto extension=options.source.extension().string();
            if(extension.size()>12 || !std::all_of(extension.begin(),extension.end(),[](unsigned char c){return std::isalnum(c)!=0 || c=='.';}))extension=".bin";
            const auto hash=media::blake3File(source);
            if(!hash)throw std::runtime_error("cannot verify copied import");
            files->hash=hash.hex;files->target=folder/("import-"+std::to_string(imported.mediaId)+"-"+hash.hex.substr(0,16)+extension);
            // A damaged derivative may still belong to another undo branch.
            // Keep it intact and give the replacement a fresh publication path.
            if (exactMap && fs::exists(files->target) && media::blake3File(files->target,options.stop).hex!=files->hash)
                files->target = folder/(files->directory.filename().string()+"-consolidated.wav");
            if(imported.existing) {
                mediaRequest.opType="media.relink";
                mediaRequest.payload={{"id",imported.mediaId},{"hash",files->hash},{"paths",Payload::object()}};
            }
            paths(mediaRequest,store,files->target);
        }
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
            const auto folder=media::projectFolder(store)/"audio";
            if(fs::is_symlink(fs::symlink_status(folder)))throw std::runtime_error("audio directory must not be a symlink");
            fs::create_directories(folder);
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
    return recipeHash({{"version",1},{"kind","PreFx"},{"source",source},{"engine",kVersion},
                       {"rate",rate},{"frames",frames},{"format","stereo-f32-peak"}});
}

// A reference is only a hint. Neither its contents nor the named WAV is
// trusted, and the private copy used for import is what we verify.
bool reuseDry(DryTrack& track, std::stop_token stop) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(track.ref,ec)) || fs::file_size(track.ref,ec)>1024 || ec)
        return false;
    std::ifstream stream(track.ref);
    auto hint = Payload::parse(stream,nullptr,false);
    if (!hint.is_object() || !hint["gain"].is_number() || !hint["file"].is_string() ||
        !hint["hash"].is_string() || !hint["check"].is_string()) return false;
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
    track.gain = hint["gain"].get<double>();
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
        engine::ClipPlayback playback(engine::readClipProject(store,model),transport,rate,2,512,nullptr,true);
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
                track.capture = std::make_unique<render::NormalizationCapture>(track.scratch->directory/"raw",rate,2,settings);
            }
        }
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
            std::vector<WarpMarker> markers{{0,0}};
            for (const auto& point : model.tempo) {
                const auto frame = sample(time.nanos(point.posTicks))-first;
                if (frame>markers.back().sourceFrame && frame<length && point.posTicks>tick)
                    markers.push_back({frame,point.posTicks-tick});
            }
            markers.push_back({length,time.ticks(end)-tick});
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
bool publishMaterialFile(MaterialFiles& files, std::string& error) {
    if (files.stop.stop_requested()) { error = "operation cancelled"; return false; }
    const auto hash = media::blake3File(files.staged, files.stop);
    if (!hash || hash.hex != files.hash) { error = "staged media changed after capture"; return false; }
    if (files.target.empty()) return true;
    // publishFile moves its source. Retain the capture to allow a retry after
    // a publication failure or a deferred constraint rejecting SQL COMMIT.
    const auto publication = files.directory / "publication.tmp";
    std::error_code cleanup;
    fs::remove(publication, cleanup);
    fs::copy_file(files.staged, publication, fs::copy_options::none);
    const auto copied = media::blake3File(publication, files.stop);
    if (!copied || copied.hex != files.hash) { error = "material changed while staging publication"; return false; }
    const auto published = media::publishFile(publication, files.target, {}, media::PublishPolicy::AtomicOnly);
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
    files.published = true;
    return true;
}
} // namespace
CommitResult commitMaterial(Store& store,MaterialEdit& material,Actor actor) {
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
    if (!material.files.empty()) {
        const auto previous = prepared.options.beforeCommit;
        prepared.options.beforeCommit = [files = material.files, previous](SQLite::Database& db,
                                                std::int64_t transaction, std::string& error) {
            if (previous && !previous(db, transaction, error)) return false;
            return std::all_of(files.begin(), files.end(), [&](const auto& file) {
                return publishMaterialFile(*file, error);
            });
        };
    }
    auto result = commitPrepared(store, prepared, actor);
    for (const auto& files : material.files) {
        if (result.ok) {
            files->committed = true;
            if (!files->recipeRef.empty()) (void)media::replaceCacheFile(files->recipePart,files->recipeRef);
        }
        else if (files->published && !files->committed) {
            std::error_code error;
            fs::remove(files->target, error);
            if (!error) files->published = false;
        }
    }
    return result;
}
} // namespace adi::clip_edit
