// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/warp_commands.hpp"
#include "adi/groove_edit.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/engine/automation.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/note_diff.hpp"
#include "adi/store_rows.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/warp_source_analysis.hpp"
#include "adi/clip_image.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/warp_projection.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <numeric>
#include <stdexcept>
namespace adi::clip_edit {
namespace {
struct Read {
    std::optional<SQLite::Transaction> transaction;
    explicit Read(SQLite::Database& db){if(sqlite3_get_autocommit(db.getHandle())!=0)transaction.emplace(db,SQLite::TransactionBehavior::DEFERRED);}
};
struct Decoded {
    std::filesystem::path file;bool pinned=false;
    Decoded(const std::filesystem::path& input,std::stop_token stop):file(audio::playableFile(input,stop)),pinned(file!=input){}
    ~Decoded(){if(pinned)try{audio::defaultDecodeCache().release(file);}catch(...){}}
};
void cancelled(std::stop_token stop){if(stop.stop_requested())throw std::runtime_error("Warp edit cancelled");}
std::int64_t integer(const Payload& row,const char* column){return detail::signedInteger(row.at(column));}
// Each interval is linear in the source map. The same interpolation converts
// source positions in either direction without depending on the song tempo.
std::int64_t mapPosition(std::span<const WarpMarker> markers,std::int64_t value,
                         std::int64_t WarpMarker::*from,std::int64_t WarpMarker::*to) {
    if(value<=markers.front().*from)return markers.front().*to;
    if(value>=markers.back().*from)return markers.back().*to;
    const auto right=std::upper_bound(markers.begin(),markers.end(),value,
        [from](auto position,const WarpMarker& point){return position<point.*from;});
    const auto left=right-1;
    const auto fraction=static_cast<long double>(value-(*left).*from)/
                        static_cast<long double>((*right).*from-(*left).*from);
    return (*left).*to+std::llround(fraction*static_cast<long double>((*right).*to-(*left).*to));
}
std::int64_t scaleWarpTicks(std::int64_t ticks,long double ratio) {
    const auto value=static_cast<long double>(ticks)*ratio;
    if(!std::isfinite(value) || value<0 ||
       value>=static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
        throw std::runtime_error("source tempo exceeds the supported musical clock");
    return std::llround(value);
}
long double correctWarpMap(std::vector<WarpMarker>& markers,double rate,double requested) {
    const auto bpm=audio::sourceTempoBpm(markers,rate);
    if(bpm<=0)throw std::runtime_error("Warp has no readable source tempo");
    const auto ratio=static_cast<long double>(requested)/bpm;
    for(auto& marker:markers)marker.tick=scaleWarpTicks(marker.tick,ratio);
    return ratio;
}
// 1.1.1 names a source tick. When an edit rescales the map, it stays on the same sound.
template<class Position>
void moveBeatOrigin(SQLite::Database& db,edit::RowEdits& plan,std::int64_t clipId,Position position) {
    if(!tablePresent(db,"clip_beat_origins"))return;
    auto row=plan.current("clip_beat_origins",clipId);
    if(!row)return;
    (*row)["origin_ticks"]=position(integer(*row,"origin_ticks"));
    plan.set("clip_beat_origins",clipId,std::move(row));
}
// The same interpolation as mapPosition, without rounding, so a position
// that maps through an unchanged interval comes back to the same tick.
long double mapExact(std::span<const WarpMarker> markers,long double value,
                     std::int64_t WarpMarker::*from,std::int64_t WarpMarker::*to) {
    if(value<=static_cast<long double>(markers.front().*from))return static_cast<long double>(markers.front().*to);
    if(value>=static_cast<long double>(markers.back().*from))return static_cast<long double>(markers.back().*to);
    const auto right=std::upper_bound(markers.begin(),markers.end(),value,
        [from](long double position,const WarpMarker& point){return position<static_cast<long double>(point.*from);});
    const auto left=right-1;
    const auto fraction=(value-static_cast<long double>((*left).*from))/
                        static_cast<long double>((*right).*from-(*left).*from);
    return static_cast<long double>((*left).*to)+fraction*static_cast<long double>((*right).*to-(*left).*to);
}
// An edit that rewrites the map moves 1.1.1 to the tick where its source
// frame now plays. A reversed clip counts its ticks from the other end. A
// 1.1.1 already past the end names no sound: it takes the last tick that
// Set 1.1.1 Here allows. A 1.1.1 whose map tick is at or before keepThrough
// keeps that map tick: Warp From Here leaves the music before its point alone.
void followBeatOrigin(SQLite::Database& db,edit::RowEdits& plan,std::int64_t clipId,
                      std::span<const WarpMarker> before,std::span<const WarpMarker> after,bool reverse,
                      std::int64_t keepThrough=-1) {
    if(std::ranges::equal(before,after))return;
    const auto oldEnd=before.back().tick,newEnd=after.back().tick;
    moveBeatOrigin(db,plan,clipId,[&](std::int64_t origin) {
        const auto last=std::max<std::int64_t>(0,newEnd-1);
        if(origin>=oldEnd)return last;
        const auto mapTick=reverse?oldEnd-origin:origin;
        if(mapTick<=keepThrough)return std::clamp<std::int64_t>(reverse?newEnd-mapTick:mapTick,0,last);
        const auto frame=mapExact(before,static_cast<long double>(mapTick),
                                  &WarpMarker::tick,&WarpMarker::sourceFrame);
        const auto tick=std::llround(mapExact(after,frame,&WarpMarker::sourceFrame,&WarpMarker::tick));
        return std::clamp<std::int64_t>(reverse?newEnd-tick:tick,0,last);
    });
}
Payload capturedWarpMap(std::span<const WarpMarker> markers,std::uint64_t frames) {
    const auto blob=audio::writeWarpMap(markers,frames);
    if(!blob)throw std::runtime_error("cannot capture the Warp markers");
    std::vector<std::uint8_t> bytes(blob.bytes.size());
    if(!bytes.empty())std::memcpy(bytes.data(),blob.bytes.data(),bytes.size());
    return Payload::binary(std::move(bytes));
}

struct WarpStretch {std::int64_t position,length;};
PreparedEdit prepareWarpChange(Store& store,std::int64_t clipId,const WarpOptions& options,double rate,
                               std::optional<WarpStretch> stretch={}) {
    PreparedEdit result;
    try {
        cancelled(options.stop);
        if(store.readOnly())throw std::runtime_error("project is read-only");
        if(!std::isfinite(rate) || rate<44100 || rate>768000 || rate!=std::floor(rate))throw std::runtime_error("invalid Warp session rate");
        const auto* mode=audio::warpModeName(options.mode);
        if(!mode)throw std::runtime_error("unknown Warp mode");
        Read read(store.db());result.options.expectHead.emplace(OpJournal(store).headSeq());
        SQLite::Statement location(store.db(),"PRAGMA database_list");
        while(location.executeStep())if(location.getColumn(1).getString()=="main")result.sourceFile=location.getColumn(2).getString();
        OpContext context{store,store.db()};auto image=captureDeleted(context,clipId);auto root=image.at("row");
        const auto& sources=image.at("children").at("audio_clips");
        if(root.at("kind")!="audio" || !root.at("alias_of").is_null() || sources.size()!=1)throw std::runtime_error("Warp needs an attached, independent audio clip");
        auto source=sources[0];
        const bool warped=integer(source,"warp_enabled")!=0;
        const bool looping=integer(root,"loop_enabled")!=0;
        const auto requested=options.enabled?options.analysis.sourceBpm:std::nullopt;
        const bool retiming=warped && (requested || stretch);
        if(stretch && (!warped || stretch->position<0 || stretch->length<=0))
            throw std::runtime_error("Stretch needs a positive span on a warped clip.");
        if(requested && (!std::isfinite(*requested) || *requested<=0 || *requested>=1000))
            throw std::runtime_error("source BPM must be greater than zero and below 1000");
        const auto capture=[&](const edit::RowEdits& plan,const char* label) {
            OpRequest request;request.opType="arranger.splice";request.payload={{"id",clipId},{"changes",plan.changes()}};
            request.targetKind="clip";request.targetId=clipId;request.label=label;
            result.requests.push_back(std::move(request));
        };
        if(warped==options.enabled && !retiming) {
            if(!warped || source.at("warp_mode")==mode)
                throw std::runtime_error("clip already has the requested Warp state");
            source["warp_mode"]=mode;
            edit::RowEdits plan(store.db());plan.set("audio_clips",clipId,source);
            capture(plan,"Change Warp Mode");
            result.options.beforeCommit=[stop=options.stop](SQLite::Database&,std::int64_t,std::string& error) {
                if(!stop.stop_requested())return true;
                error="Warp edit cancelled";return false;
            };
            cancelled(options.stop);result.ok=true;return result;
        }
        if(!retiming && ((options.enabled && looping) || integer(source,"reverse")!=0 ||
           source.at("transpose_semis")!=0 || source.at("formant_shift")!=0))
            throw std::runtime_error("Warp switching requires a clip without looping, reverse or pitch edits");
        const auto& savedProperties=image.at("children").at("clip_properties");
        auto properties=savedProperties.empty()?Payload(nullptr):savedProperties.front();
        const bool hasEnd=!properties.is_null() && !properties.at("end_marker_ticks").is_null();
        auto details=image.at("children").at("clip_playback_details").empty()?
            edit::defaultRow(store.db(),"clip_playback_details",{{"clip_id",clipId}}):image.at("children").at("clip_playback_details")[0];
        const auto start=integer(source,"src_start_frames"),storedLength=integer(source,"src_len_frames");
        std::filesystem::path file;
        std::string expectedHash;
        std::optional<Decoded> decoded;
        std::optional<audio::WavReader> reader;
        std::uint64_t frames=0;
        if(stretch) {
            if(start<0 || storedLength<=0 || storedLength>0x7fffffff)
                throw std::runtime_error("Warp source window is outside supported bounds");
            frames=static_cast<std::uint64_t>(storedLength);
        } else {
            const auto mediaId=integer(source,"media_id");
            const auto mediaRow=media::mediaRow(store.db(),mediaId);
            std::string mediaError;
            file=media::resolveMedia(media::projectFolder(store),mediaRow,mediaError);
            if(file.empty())throw std::runtime_error(mediaError.empty()?"Warp source is missing":mediaError);
            const auto hash=media::blake3File(file,options.stop);cancelled(options.stop);
            if(!hash)throw std::runtime_error("cannot verify Warp source");
            expectedHash=hash.hex;
            decoded.emplace(file,options.stop);
            reader.emplace(decoded->file);
            if(reader->frames()>0x7fffffff || start<0 || storedLength<0 || static_cast<std::uint64_t>(start)>=reader->frames())
                throw std::runtime_error("Warp source window is outside supported bounds");
            frames=storedLength>0?static_cast<std::uint64_t>(storedLength):reader->frames()-static_cast<std::uint64_t>(start);
            if(frames==0 || frames>reader->frames()-static_cast<std::uint64_t>(start) || reader->channels()>64 ||
               reader->sampleRate()<8000 || reader->sampleRate()>768000)
                throw std::runtime_error("Warp source window is outside supported bounds");
        }
        const auto physicalNs=reader?edit::nanosFromSeconds(static_cast<double>(frames)/reader->sampleRate()):0;
        edit::TimeMap time(store.db());const auto base=integer(root,"time_base");
        const auto oldOrigin=base==0?integer(root,"pos_ticks"):time.ticks(integer(root,"pos_ns"));
        const auto oldBeginNs=base==0?time.nanos(oldOrigin):integer(root,"pos_ns");
        const auto spanNs=base==0?time.duration(oldOrigin,integer(root,"length_ticks")):integer(root,"length_ns");
        const auto origin=stretch?stretch->position:oldOrigin;
        const auto beginNs=origin==oldOrigin?oldBeginNs:time.nanos(origin);
        const auto offsetTicks=integer(root,"content_offset_ticks");
        const auto storedMap=[&]{
            if(!source.at("warp_markers").is_binary())throw std::runtime_error("Warp needs a valid stored source map");
            const auto& bytes=source.at("warp_markers").get_binary();
            auto map=audio::readWarpMap(std::span<const std::byte>(reinterpret_cast<const std::byte*>(bytes.data()),bytes.size()),frames);
            if(!map || map.futureLayout)throw std::runtime_error("Warp cannot switch an unreadable or future source map");
            return map;
        };
        const auto nanosAtFrame=[&](std::int64_t frame) {
            return edit::nanosFromSeconds(static_cast<double>(frame)/reader->sampleRate());
        };
        const auto frameAtNanos=[&](std::int64_t nanos) {
            return std::llround(static_cast<long double>(nanos)*reader->sampleRate()/1e9L);
        };
        const auto physicalToTicks=[&](std::int64_t nanos){return time.ticks(edit::addTime(beginNs,nanos))-origin;};
        std::vector<WarpMarker> markers;
        long double ratio=1;
        bool freshMap=false;
        if(retiming) {
            markers=storedMap().markers;
            const auto spanTicks=base==0?integer(root,"length_ticks"):
                                 time.ticks(edit::addTime(oldBeginNs,spanNs))-oldOrigin;
            if(stretch) {
                if(spanTicks<=0 || edit::addTime(stretch->position,stretch->length)<=stretch->position)
                    throw std::runtime_error("Stretch needs a positive span on a warped clip.");
                ratio=static_cast<long double>(stretch->length)/static_cast<long double>(spanTicks);
                for(auto& marker:markers)marker.tick=scaleWarpTicks(marker.tick,ratio);
            } else {
                ratio=correctWarpMap(markers,reader->sampleRate(),*requested);
            }
            source["warp_markers"]=capturedWarpMap(markers,frames);
            const auto scale=[&](std::int64_t ticks){return scaleWarpTicks(ticks,ratio);};
            const auto startTick=scale(offsetTicks);
            const auto length=stretch?stretch->length:scale(edit::addTime(offsetTicks,spanTicks))-startTick;
            if(length<=0)throw std::runtime_error("source tempo collapses the visible clip");
            root["content_offset_ticks"]=startTick;
            if(base==0) {
                if(stretch)root["pos_ticks"]=origin;
                root["length_ticks"]=length;
            } else {
                if(stretch)root["pos_ns"]=beginNs;
                root["length_ns"]=time.duration(origin,length);
            }
            if(hasEnd)properties["end_marker_ticks"]=scale(integer(properties,"end_marker_ticks"));
            const auto loopStart=integer(root,"loop_start_ticks");
            root["loop_start_ticks"]=scale(loopStart);
            if(!root.at("loop_len_ticks").is_null()) {
                const auto loopLength=scale(edit::addTime(loopStart,integer(root,"loop_len_ticks")))-scale(loopStart);
                if(loopLength<=0)throw std::runtime_error("source tempo collapses the clip loop");
                root["loop_len_ticks"]=loopLength;
            }
            for(const char* side:{"fade_in_ticks","fade_out_ticks"})root[side]=std::min(scale(integer(root,side)),length);
        } else if(options.enabled) {
            const auto offsetNs=details.at("content_offset_ns").is_null()?time.duration(origin,offsetTicks):
                                integer(details,"content_offset_ns");
            const auto sourceEndNs=details.at("source_end_ns").is_null()?
                (hasEnd?time.duration(origin,integer(properties,"end_marker_ticks")):physicalNs):
                integer(details,"source_end_ns");
            const auto visibleEndNs=std::min({physicalNs,sourceEndNs,edit::addTime(offsetNs,spanNs)});
            const auto firstFrame=frameAtNanos(offsetNs),lastFrame=frameAtNanos(visibleEndNs);
            if(firstFrame<0 || lastFrame<=firstFrame)
                throw std::runtime_error("Warp needs a nonempty source interval");

            std::int64_t trimmed=0;
            bool enableLoop=false;
            if(source.at("warp_markers").is_null()) {
                freshMap=true;
                auto analysisOptions=options.analysis;
                if(options.shortSamplePolicy)
                    analysisOptions.transientSensitivity=options.shortSamplePolicy->transientSensitivity;
                const bool wholeInterval=firstFrame==0 && lastFrame==static_cast<std::int64_t>(frames) &&
                    offsetNs==0 && sourceEndNs>=physicalNs && !hasEnd;
                if(requested || !wholeInterval)analysisOptions.fromFirstBeat=false;
                using Action=audio::ShortSampleWarpAction;
                audio::ShortSampleWarpPlan shortPlan{Action::UseAutoWarp,{},{}};
                if(!requested && wholeInterval && start==0 && frames==reader->frames())
                    shortPlan=library::resolveSampleWarpPlan(audio::ShortSampleWarpTrigger::WarpPress,
                        options.shortSample,options.shortSamplePolicy,file,expectedHash,frames,reader->sampleRate(),
                        analysisOptions,options.stop);
                cancelled(options.stop);
                if(shortPlan.action==Action::KeepUnwarped){result.ok=true;return result;}
                audio::AutoWarpResult analysis;
                if(shortPlan.loopMarkers) {
                    analysis.markers.assign(shortPlan.loopMarkers->begin(),shortPlan.loopMarkers->end());
                    enableLoop=true;
                } else if(requested || shortPlan.action==Action::WarpedOneShot) {
                    if(!requested)analysisOptions.sourceBpm=shortPlan.sourceBpm;
                    analysisOptions.fromFirstBeat=false;
                    analysis=audio::autoWarpFromOnsets({},frames,reader->sampleRate(),analysisOptions,options.stop);
                } else {
                    analysis=audio::analyzeWarpSource(*reader,expectedHash,static_cast<std::uint64_t>(start),
                        frames,analysisOptions,options.stop);
                }
                cancelled(options.stop);
                if(!analysis)throw std::runtime_error(analysis.error==audio::AutoWarpError::NoTempo?
                    "Warp needs a detected beat. Enter the source BPM in the Clip View.":"source timing cannot be analyzed with these Warp options");
                source["warp_markers"]=capturedWarpMap(analysis.markers,frames-analysis.trimFrames);
                trimmed=static_cast<std::int64_t>(analysis.trimFrames);
                source["src_start_frames"]=edit::addTime(start,trimmed);
                source["src_len_frames"]=static_cast<std::int64_t>(frames-analysis.trimFrames);
                markers=std::move(analysis.markers);
            } else {
                markers=storedMap().markers;
                if(requested) {
                    ratio=correctWarpMap(markers,reader->sampleRate(),*requested);
                    source["warp_markers"]=capturedWarpMap(markers,frames);
                }
            }
            const auto tickAt=[&](std::int64_t frame) {
                return mapPosition(markers,frame-trimmed,&WarpMarker::sourceFrame,&WarpMarker::tick);
            };
            const auto first=tickAt(firstFrame),last=tickAt(lastFrame);
            if(last<=first)throw std::runtime_error("Warp source interval is shorter than one tick");

            root["content_offset_ticks"]=first;
            root["length_ticks"]=last-first;
            if(enableLoop){root["loop_enabled"]=1;root["loop_len_ticks"]=root["length_ticks"];}
            if(hasEnd || sourceEndNs<physicalNs) {
                if(properties.is_null())properties=edit::defaultRow(store.db(),"clip_properties",{{"clip_id",clipId}});
                properties["end_marker_ticks"]=tickAt(frameAtNanos(sourceEndNs));
            }
            source["warp_mode"]=mode;
            details["content_offset_ns"]=nullptr;details["source_end_ns"]=nullptr;
        } else {
            const auto map=storedMap();
            const auto frameAt=[&](std::int64_t ticks) {
                return mapPosition(map.markers,ticks,&WarpMarker::tick,&WarpMarker::sourceFrame);
            };
            const auto sourceLimit = map.markers.back().tick;
            auto sourceStart = offsetTicks;
            if (looping) {
                const auto begin = integer(root, "loop_start_ticks");
                const auto length = root.at("loop_len_ticks").is_null() ? 0 : integer(root, "loop_len_ticks");
                if (begin >= 0 && length > 0 && begin <= sourceLimit && length <= sourceLimit - begin) {
                    // Splitting a repeat stores an unrolled offset. Start at the
                    // same sample when the loop is switched off with Warp.
                    if (sourceStart >= begin)
                        sourceStart = begin + (sourceStart - begin) % length;
                } else {
                    root["loop_start_ticks"] = 0;
                    root["loop_len_ticks"] = nullptr;
                }
                root["loop_enabled"] = 0;
            }
            auto sourceEnd=hasEnd?integer(properties,"end_marker_ticks"):sourceLimit;
            if (looping && sourceEnd <= sourceStart)
                sourceEnd = sourceLimit;
            const auto visibleEnd=edit::addTime(sourceStart,base==0?integer(root,"length_ticks"):
                                              time.ticks(edit::addTime(beginNs,spanNs))-origin);
            const auto offsetNs=nanosAtFrame(frameAt(sourceStart));
            const auto lastNs=nanosAtFrame(frameAt(std::min(sourceEnd,visibleEnd)));
            const auto endNs=nanosAtFrame(frameAt(sourceEnd));
            if(lastNs<=offsetNs)throw std::runtime_error("Warp off needs a nonempty source interval");
            root["length_ticks"]=std::max<std::int64_t>(1,physicalToTicks(lastNs-offsetNs));
            root["content_offset_ticks"]=physicalToTicks(offsetNs);
            if(hasEnd)properties["end_marker_ticks"]=std::max(physicalToTicks(endNs),integer(root,"content_offset_ticks")+1);
            details["content_offset_ns"]=offsetNs;
            details["source_end_ns"]=endNs;
        }
        if(options.enabled) {
            engine::TempoMap tempo;
            SQLite::Statement points(store.db(),"SELECT pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks,id");
            while(points.executeStep())
                tempo.events.push_back({points.getColumn(0).getInt64(),points.getColumn(1).getDouble(),
                                       points.getColumn(2).getInt(),points.getColumn(3).getDouble()});
            if(tempo.events.empty())tempo.events.push_back({0,120,0});
            if(engine::projectWarpAnchors(markers,tempo,origin-integer(root,"content_offset_ticks"),rate).back().outputFrame>0x7fffffffULL)
                throw std::runtime_error("warped clip exceeds supported duration");
        }
        if(!retiming) {
            root["time_base"]=0;root["pos_ticks"]=origin;root["pos_ns"]=nullptr;root["length_ns"]=nullptr;
            for(const char* side:{"fade_in_ticks","fade_out_ticks"})root[side]=std::min(integer(root,side),integer(root,"length_ticks"));
            for(const char* column:{"loop_begin_ns","loop_end_ns","in_begin_ns","in_end_ns","out_begin_ns","out_end_ns"})details[column]=nullptr;
        }
        source["warp_enabled"]=options.enabled?1:0;
        edit::RowEdits plan(store.db());plan.set("clips",clipId,root);plan.set("audio_clips",clipId,source);plan.set("clip_playback_details",clipId,details);
        if(!properties.is_null())plan.set("clip_properties",clipId,properties);
        for(auto domain:image.at("children").at("clip_warp_fade_domains")) {
            for(const char* column:{"in_begin_ticks","in_end_ticks","out_begin_ticks","out_end_ticks"})
                if(!retiming)domain[column]=nullptr;
                else if(!domain.at(column).is_null())domain[column]=scaleWarpTicks(integer(domain,column),ratio);
            plan.set("clip_warp_fade_domains",clipId,domain);
        }
        moveBeatOrigin(store.db(),plan,clipId,[&](std::int64_t tick){return scaleWarpTicks(tick,ratio);});
        // A 1.1.1 kept from a map that is gone names no sound in the new analysis.
        if(freshMap && tablePresent(store.db(),"clip_beat_origins") && plan.current("clip_beat_origins",clipId))
            plan.set("clip_beat_origins",clipId,std::nullopt);
        capture(plan,stretch?"Stretch Clip":retiming?"Change Source Tempo":options.enabled?"Enable Warp":"Disable Warp");
        if(!stretch)
            result.options.beforeCommit=[file,expected=std::move(expectedHash),stop=options.stop](SQLite::Database&,std::int64_t,std::string& error) {
                if(stop.stop_requested()){error="Warp edit cancelled";return false;}
                const auto actual=media::blake3File(file,stop);
                if(!actual || actual.hex!=expected){error="Warp source changed after analysis";return false;}
                if(stop.stop_requested()){error="Warp edit cancelled";return false;}return true;
            };
        cancelled(options.stop);result.ok=true;
    } catch(const std::exception& exception){result.error=exception.what();}
    return result;
}
}
PreparedEdit prepareSetWarp(Store& store,std::int64_t clipId,const WarpOptions& options,double rate) {
    return prepareWarpChange(store,clipId,options,rate);
}
PreparedEdit prepareStretchWarpedClip(Store& store,std::int64_t clipId,std::int64_t position,std::int64_t length,double rate) {
    return prepareWarpChange(store,clipId,WarpOptions{},rate,WarpStretch{position,length});
}
namespace {
std::vector<std::uint64_t> sourceTransientFrames(const Payload& source,std::span<const std::uint64_t> fileFrames) {
    const auto first=static_cast<std::uint64_t>(integer(source,"src_start_frames"));
    const auto length=static_cast<std::uint64_t>(integer(source,"src_len_frames"));
    const bool reverse=integer(source,"reverse")!=0;
    std::vector<std::uint64_t> frames;
    for(const auto frame:fileFrames) {
        if(frame<first || frame-first>=length)continue;
        const auto local=frame-first;
        frames.push_back(reverse?length-1-local:local);
    }
    std::ranges::sort(frames);
    frames.erase(std::unique(frames.begin(),frames.end()),frames.end());
    return frames;
}
void promoteTransients(std::vector<WarpMarker>& markers,const Payload& source,
                       std::span<const std::uint64_t> fileFrames) {
    const auto interior=sourceTransientFrames(source,fileFrames);
    if(interior.empty())return;
    std::vector<WarpMarker> expanded;
    expanded.reserve(markers.size()+interior.size());
    auto onset=interior.begin();
    expanded.push_back(markers.front());
    for(std::size_t i=1;i<markers.size();++i) {
        const auto& right=markers[i];
        const auto segment=std::span<const WarpMarker>(markers).subspan(i-1,2);
        while(onset!=interior.end() && *onset<static_cast<std::uint64_t>(right.sourceFrame)) {
            const auto frame=static_cast<std::int64_t>(*onset++);
            if(frame<=expanded.back().sourceFrame)continue;
            const auto tick=mapPosition(segment,frame,&WarpMarker::sourceFrame,&WarpMarker::tick);
            if(tick>expanded.back().tick && tick<right.tick)expanded.push_back({frame,tick});
        }
        expanded.push_back(right);
    }
    markers=std::move(expanded);
}
// FollowSound: 1.1.1 stays on its source frame. Own: the edit decides where 1.1.1 goes.
enum class BeatOrigin {FollowSound,Own};
template<class Transform>
PreparedEdit prepareWarpMapEdit(Store& store,std::int64_t clipId,double referenceRate,const char* label,
                                Transform transform,bool writeMap=true,BeatOrigin originRule=BeatOrigin::FollowSound) {
    PreparedEdit result;
    try {
        if(store.readOnly())throw std::runtime_error("project is read-only");
        if(!std::isfinite(referenceRate) || referenceRate<44100 || referenceRate>768000)
            throw std::runtime_error("invalid Warp session rate");
        Read read(store.db());
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        SQLite::Statement location(store.db(),"PRAGMA database_list");
        while(location.executeStep())
            if(location.getColumn(1).getString()=="main")result.sourceFile=location.getColumn(2).getString();
        OpContext context{store,store.db()};
        auto image=captureImage(context,clipId);
        const auto& root=image.at("row");
        const auto& sources=image.at("children").at("audio_clips");
        if(root.at("kind")!="audio" || !root.at("alias_of").is_null() || sources.size()!=1)
            throw std::runtime_error("Warp markers need an independent audio clip");
        auto source=sources.front();
        if(integer(source,"warp_enabled")==0 || !source.at("warp_markers").is_binary())
            throw std::runtime_error("Enable Warp before editing its markers.");
        const auto frames=integer(source,"src_len_frames");
        const auto& data=source.at("warp_markers").get_binary();
        auto map=audio::readWarpMap(
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(data.data()),data.size()),
            static_cast<std::uint64_t>(frames));
        if(!map || map.futureLayout)throw std::runtime_error("Warp map is unreadable or in a newer format");
        edit::RowEdits plan(store.db());
        engine::TempoMap tempo;
        SQLite::Statement points(store.db(),"SELECT pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks,id");
        while(points.executeStep())
            tempo.events.push_back({points.getColumn(0).getInt64(),points.getColumn(1).getDouble(),
                                   points.getColumn(2).getInt(),points.getColumn(3).getDouble()});
        if(tempo.events.empty() || tempo.events.front().posTicks!=0)tempo.events.insert(tempo.events.begin(),{0,120,0});
        const auto origin=integer(root,"time_base")==0?integer(root,"pos_ticks"):
            tempo.storedNanosecondsToTicks(integer(root,"pos_ns"));
        const auto samplesAt=[&](std::int64_t offsetTicks,std::int64_t tick) {
            return engine::warpSourceSamples(tempo,origin-offsetTicks,tick,referenceRate);
        };
        const auto before=map.markers;
        transform(map.markers,source,image,plan,samplesAt);
        if(writeMap && originRule==BeatOrigin::FollowSound)
            followBeatOrigin(store.db(),plan,clipId,before,map.markers,integer(source,"reverse")!=0);
        if(writeMap)source["warp_markers"]=capturedWarpMap(map.markers,static_cast<std::uint64_t>(frames));
        const auto offset=integer(root,"content_offset_ticks");
        if(offset<0 || engine::projectWarpAnchors(map.markers,tempo,origin-offset,referenceRate).back().outputFrame>0x7fffffffULL)
            throw std::runtime_error("warped clip exceeds supported duration");
        plan.set("audio_clips",clipId,std::move(source));
        auto changes=plan.changes();
        if(!changes.empty()) {
            OpRequest op;
            op.opType="arranger.splice";
            op.payload={{"id",clipId},{"changes",std::move(changes)}};
            op.targetKind="clip";op.targetId=clipId;
            op.label=label;
            result.requests.push_back(std::move(op));
        }
        result.ok=true;
    } catch(const std::exception& error) {result.error=error.what();}
    return result;
}
}
// Retain each authored source frame. A sparse two-anchor loop also
// needs interior divisions on which to hear swing.
std::vector<WarpMarker> grooveGrid(std::span<const WarpMarker> points, std::int64_t grid) {
    if (points.size()<2 || grid<=0) return {};
    if (points.back().tick / grid > 1000000) throw std::runtime_error("Groove grid exceeds the Warp marker limit");
    std::vector<WarpMarker> expanded;
    expanded.reserve(points.size());
    expanded.push_back(points.front());
    for (std::size_t i=1; i<points.size(); ++i) {
        const auto& a = points[i-1];
        const auto& b = points[i];
        // An off-grid onset already owns the nearest division.
        for (auto t = a.tick - a.tick % grid + grid; t < b.tick; t += grid) {
            if (t-a.tick <= grid/2 || b.tick-t < (grid+1)/2) continue;
            const auto frame = mapPosition(std::span<const WarpMarker>(points).subspan(i-1,2),
                                           t,&WarpMarker::tick,&WarpMarker::sourceFrame);
            if (frame > expanded.back().sourceFrame && frame < b.sourceFrame) expanded.push_back({frame,t});
        }
        expanded.push_back(b);
    }
    return expanded;
}
namespace {
template<class AmountAt>
void applyGroove(std::vector<WarpMarker>& points, const groove::Pattern& pattern,
                 std::int64_t clip, AmountAt amountAt) {
    auto expanded = grooveGrid(points,pattern.base);
    bool moved = false;
    for (std::size_t i=1; i+1<expanded.size(); ++i) {
        auto& marker = expanded[i];
        auto tick = marker.tick;
        std::int64_t unused = 100;
        pattern.apply(clip,static_cast<std::uint64_t>(marker.sourceFrame),tick,unused,amountAt(marker.tick));
        const auto newTick = std::clamp(tick,expanded[i-1].tick+1,expanded[i+1].tick-1);
        moved = moved || newTick != marker.tick;
        marker.tick = newTick;
    }
    if (moved) points = std::move(expanded);
}
}
AudioGrooveLaps projectAudioGrooves(rows::Model& model, const groove::Pool& pool,
                                   const engine::AutomationLaneProgram* amount, double rate) {
    AudioGrooveLaps changes;
    if (pool.assignments.empty()) return changes;
    std::optional<engine::TempoMap> tempo;
    if (amount) tempo.emplace(engine::TempoMap::fromRows(model.tempo));
    for (auto& row : model.audioClips) {
        const auto* pattern = pool.forClip(row.clipId);
        if (!pattern || !row.warpEnabled || !row.warpMarkers || row.srcLenFrames<=0) continue;
        const auto frames = static_cast<std::uint64_t>(row.srcLenFrames);
        auto map = audio::readWarpMap(*row.warpMarkers,frames);
        if (!map || map.futureLayout) continue;
        const auto clip = amount ? std::ranges::find(model.clips,row.clipId,&rows::Clip::id) : model.clips.end();
        // A slot has no song origin until launch. Leave the authored map
        // intact for the launch clock instead of applying the pool twice.
        if (amount && clip == model.clips.end() &&
            std::ranges::find(model.slotClips,row.clipId,&rows::Clip::id) != model.slotClips.end()) continue;
        if (clip == model.clips.end()) {
            applyGroove(map.markers,*pattern,row.clipId,[&](std::int64_t) { return pool.amount; });
        } else {
            constexpr auto limit = std::int64_t{1} << 50;
            const auto beginNs = clip->posNs.value_or(0);
            const auto origin = clip->timeBase == 0 ? clip->posTicks.value_or(0) :
                tempo->storedNanosecondsToTicks(beginNs);
            if (origin < 0 || origin > limit || clip->contentOffsetTicks < 0 ||
                clip->contentOffsetTicks > limit || map.markers.back().tick > limit) continue;
            const auto sourceOrigin = origin - clip->contentOffsetTicks;
            const auto original = map.markers;
            const auto frameAt = [&](std::int64_t tick) {
                const auto frame = tempo->ticksToSeconds(std::clamp<std::int64_t>(tick,0,limit)) * rate;
                if (!std::isfinite(frame) || frame >= static_cast<double>(INT64_MAX))
                    throw std::runtime_error("Groove amount is outside the playback clock");
                return std::llround(frame);
            };
            const auto project = [&](auto& markers, std::int64_t start) {
                applyGroove(markers,*pattern,row.clipId,[&](std::int64_t tick) {
                    const auto local = row.reverse ? original.back().tick - tick : tick;
                    return std::clamp(engine::valueAt(*amount,frameAt(start+local)),0.,130.);
                });
            };
            project(map.markers,sourceOrigin);
            const auto loop = clip->loopLenTicks.value_or(0);
            if (clip->loopEnabled && loop > 0 && loop <= limit && clip->loopStartTicks >= 0 &&
                clip->loopStartTicks <= limit && amount->points.size() > 1) {
                auto length = clip->lengthTicks.value_or(0);
                const auto duration = clip->lengthNs.value_or(0);
                if (clip->timeBase != 0 && beginNs >= 0 && duration > 0 && beginNs <= INT64_MAX-duration)
                    length = tempo->storedNanosecondsToTicks(beginNs+duration)-origin;
                const auto end = origin + std::clamp<std::int64_t>(length,0,limit);
                engine::WarpLaps laps;
                std::size_t budget = 1'000'000;
                // A trimmed placement can start many laps into the source. Skip those laps in one step.
                const auto firstLap = std::max<std::int64_t>(1,(clip->contentOffsetTicks-clip->loopStartTicks)/loop);
                for (auto lap = firstLap, start = sourceOrigin+firstLap*loop;
                     start+clip->loopStartTicks < end; ++lap, start+=loop) {
                    if ((lap == 1 || lap > firstLap) && frameAt(start-loop) >= amount->points.back().sample) break;
                    auto next = original;
                    project(next,start);
                    if (next.size() > budget) throw std::runtime_error("Groove repeats exceed the Warp marker budget");
                    budget -= next.size();
                    if (next != (laps.empty() ? map.markers : laps.back().second))
                        laps.emplace_back(static_cast<double>(lap),std::move(next));
                }
                if (!laps.empty()) changes.emplace(row.clipId,std::move(laps));
            }
        }
        auto bytes = audio::writeWarpMap(map.markers,frames);
        if (!bytes) throw std::runtime_error("Invalid groove Warp map");
        row.warpMarkers = std::move(bytes.bytes);
    }
    return changes;
}
groove::Pattern extractGroove(const engine::ClipDetails& clip, std::int64_t length,
                              std::span<const GrooveHit> hits) {
    groove::Pattern p;
    p.name = clip.name.empty() ? "Groove" : clip.name;
    const auto start = clip.contentOffsetTicks;
    const auto loop = clip.loopEnabled ? clip.loopLengthTicks.value_or(0) : 0;
    constexpr auto limit = std::int64_t{1} << 52;
    if (length <= 0 || length > limit || start < 0 || start > limit ||
        clip.loopStartTicks < 0 || clip.loopStartTicks > limit || loop < 0 || loop > limit)
        throw std::runtime_error("Invalid playing range for Extract Groove.");
    if (loop > 0)
        length = std::min(length,loop + std::max<std::int64_t>(0,clip.loopStartTicks-start));
    else if (clip.endMarkerLocal && clip.endMarkerTicks && *clip.endMarkerTicks >= start)
        length = std::min(length,*clip.endMarkerTicks-start);
    p.length = length;
    const auto append = [&](std::int64_t tick, std::uint8_t velocity) {
        if (tick < 0 || tick > limit || velocity == 0) return;
        auto elapsed = tick-start;
        if (loop > 0) {
            if (tick >= clip.loopStartTicks+loop) return;
            if (elapsed < 0 && tick >= clip.loopStartTicks) elapsed += loop;
        }
        if (elapsed < 0 || elapsed >= length) return;
        const auto duration = clip.kind=="midi" ? textproj::kPPQ/16 : std::min(p.base/2,length-elapsed);
        p.notes.push_back({elapsed,duration,p.notes.size()+1,36,velocity,64,0,0,10000,0,0});
    };
    if (clip.kind == "midi") {
        for (const auto& n : clip.notes) if (n.active) append(n.startTicks,n.velocity);
    } else {
        for (const auto& hit : hits) append(hit.tick,hit.velocity);
    }
    if (p.notes.empty()) throw std::runtime_error("No notes or transients in the playing portion of the clip.");
    if (clip.kind=="midi") {
        // Normalize only the sounding notes retained from the playing range.
        const int peak = std::ranges::max(p.notes,{},&NoteRecord::vel_on).vel_on;
        for (auto& n : p.notes)
            n.vel_on = static_cast<std::uint8_t>((127*n.vel_on+peak/2)/peak);
    }
    std::stable_sort(p.notes.begin(),p.notes.end(),[](const auto& a,const auto& b){return a.start_ticks<b.start_ticks;});
    return p;
}
OpRequest grooveNotes(Store& store,std::int64_t clip,std::int64_t stream,const groove::Pattern& p) {
    auto empty = notes::captureNotesForNewClip(store,clip,stream);
    if (!empty.ok) throw std::runtime_error(empty.error);
    notes::Diff diff;
    std::string error;
    for (const auto& n : p.notes) {
        notes::NoteValues value;
        value.start = n.start_ticks;
        value.duration = n.dur_ticks;
        value.id = diff.added.size()+1;
        value.key = n.key;
        value.velocity = n.vel_on;
        value.releaseVelocity = n.vel_off;
        auto record = notes::makeRecord(value,{},error);
        if (!record) throw std::runtime_error(error);
        diff.added.push_back(std::move(*record));
    }
    auto edit = notes::prepareDiff(empty,diff);
    if (!edit.ok || edit.requests.size()!=1) throw std::runtime_error(edit.error);
    return std::move(edit.requests.front());
}
PreparedEdit prepareCommitGroove(Store& store,std::int64_t clip,double referenceRate) {
    PreparedEdit result;
    try {
        Read read(store.db());
        const auto pool = groove::read(store.db());
        const auto* pattern = pool.forClip(clip);
        if (!pattern) throw std::runtime_error("Choose a clip groove first.");
        const auto row = detail::captureRow(store.db(),"clips","id",clip);
        if (!row || !row->at("alias_of").is_null()) throw std::runtime_error("Choose an independent clip.");
        if (row->at("kind")=="audio") {
            result = prepareWarpMapEdit(store,clip,referenceRate,"Commit Groove",
                [&](auto& markers,const Payload&,Payload&,edit::RowEdits&,const auto&) {
                    applyGroove(markers,*pattern,clip,[&](std::int64_t) { return pool.amount; });
                });
            if (!result.ok) return result;
        } else {
            const auto snapshot = notes::captureNotes(store,clip);
            if (!snapshot.ok) throw std::runtime_error(snapshot.error);
            notes::Diff diff;
            std::string error;
            const auto draw = groove::newDraw();
            for (const auto& record : snapshot.records()) {
                auto value = notes::values(record,error);
                if (!value) throw std::runtime_error(error);
                auto tick = value->start;
                std::int64_t level = value->velocity;
                auto duration = value->duration;
                pattern->apply(clip,value->id,tick,level,pool.amount,&duration,draw);
                if (tick==value->start && level==value->velocity && duration==value->duration) continue;
                value->duration = duration;
                value->start = tick;
                value->velocity = static_cast<int>(level);
                auto changed = notes::withValues(record,*value,error);
                if (!changed) throw std::runtime_error(error);
                diff.changed.push_back({record,std::move(*changed)});
            }
            auto prepared = notes::prepareDiff(snapshot,diff);
            if (!prepared.ok) throw std::runtime_error(prepared.error);
            result.sourceFile = std::move(prepared.sourceFile);
            result.options = std::move(prepared.options);
            result.requests = std::move(prepared.requests);
        }
        auto& clear = result.requests.emplace_back();
        clear.opType = "clip.setGroove";
        clear.payload = {{"id",clip},{"groove",0}};
        for (auto& op : result.requests) op.label = "Commit Groove";
        result.ok = true;
    } catch (const std::exception& e) { result.ok=false; result.error=e.what(); }
    return result;
}
PreparedEdit prepareWarpMarkerEdit(Store& store,std::int64_t clipId,WarpMarkerChange change,
                                  WarpMarker marker,double referenceRate) {
    const auto* label=change==WarpMarkerChange::Add?"Insert Warp Marker(s)":
        change==WarpMarkerChange::Move?"Move Warp Marker(s)":"Delete Warp Marker";
    return prepareWarpMapEdit(store,clipId,referenceRate,label,[&](auto& markers,const Payload&,Payload&,edit::RowEdits&,const auto&) {
        if(marker.sourceFrame<=0 || marker.sourceFrame>=markers.back().sourceFrame)
            throw std::runtime_error("The Warp map's first and last anchors are fixed.");
        const auto it=std::ranges::lower_bound(markers,marker.sourceFrame,{},&WarpMarker::sourceFrame);
        const bool exists=it!=markers.end() && it->sourceFrame==marker.sourceFrame;
        if(change==WarpMarkerChange::Add) {
            if(exists)throw std::runtime_error("There is already a Warp marker on this source frame.");
            markers.insert(it,marker);
        } else {
            if(!exists)throw std::runtime_error("The Warp marker no longer exists.");
            if(change==WarpMarkerChange::Move)it->tick=marker.tick;
            else markers.erase(it);
        }
    });
}
PreparedEdit prepareBeatOrigin(Store& store,std::int64_t clipId,std::int64_t sourceTick,double referenceRate) {
    return prepareWarpMapEdit(store,clipId,referenceRate,"Set 1.1.1 Here",
        [&](const auto& markers,const Payload&,Payload&,edit::RowEdits& plan,const auto&) {
            if(!tablePresent(store.db(),"clip_beat_origins"))
                throw std::runtime_error("This project format cannot save a beat origin.");
            if(sourceTick<0 || sourceTick>=markers.back().tick)
                throw std::runtime_error("Choose a point before the end of the sample.");
            if(sourceTick==0) {
                plan.set("clip_beat_origins",clipId,std::nullopt);
                return;
            }
            auto row=plan.current("clip_beat_origins",clipId);
            if(!row)row=edit::defaultRow(store.db(),"clip_beat_origins",{{"clip_id",clipId},{"origin_ticks",sourceTick}});
            (*row)["origin_ticks"]=sourceTick;
            plan.set("clip_beat_origins",clipId,std::move(row));
        },false);
}
PreparedEdit prepareQuantizeWarpMarkers(Store& store,std::int64_t clipId,std::int64_t gridTicks,double referenceRate,
                                        std::span<const std::uint64_t> fileFrames) {
    return prepareWarpMapEdit(store,clipId,referenceRate,"Quantize Audio",[&](auto& markers,const Payload& source,Payload& image,edit::RowEdits&,const auto&) {
        if(gridTicks<=0 || gridTicks>(std::int64_t{1}<<50))
            throw std::runtime_error("The audio quantize grid is out of range.");
        if(!fileFrames.empty())promoteTransients(markers,source,fileFrames);
        const auto& children=image.at("children");
        const auto origin=children.contains("clip_beat_origins")?
            integer(children.at("clip_beat_origins").front(),"origin_ticks"):0;
        for(std::size_t i=1;i+1<markers.size();++i) {
            const auto tick=markers[i].tick;
            const auto within=((tick-origin)%gridTicks+gridTicks)%gridTicks;
            const auto snapped=tick-within+(within>=(gridTicks+1)/2?gridTicks:0);
            // Keep clips valid when close markers would otherwise land on the same grid point.
            markers[i].tick=std::clamp(snapped,markers[i-1].tick+1,markers[i+1].tick-1);
        }
    },true,BeatOrigin::Own); // The grid counts from 1.1.1: moving it would move the next Quantize's grid.
}
PreparedEdit prepareWarpMarkersAtTransients(Store& store,std::int64_t clipId,std::span<const std::uint64_t> fileFrames,
                                           double referenceRate) {
    return prepareWarpMapEdit(store,clipId,referenceRate,"Add Warp Markers at Transients",
        [&](auto& markers,const Payload& source,Payload&,edit::RowEdits&,const auto&) {
            promoteTransients(markers,source,fileFrames);
        });
}
PreparedEdit prepareWarpFromHere(Store& store,std::int64_t clipId,std::int64_t startTick,
                                std::span<const std::uint64_t> fileFrames,audio::AutoWarpOptions options,
                                double referenceRate) {
    options.fromFirstBeat=false;
    return prepareWarpMapEdit(store,clipId,referenceRate,"Warp From Here",
        [&](auto& markers,const Payload& source,Payload& image,edit::RowEdits& plan,const auto& samplesAt) {
            if(startTick<0 || startTick>=markers.back().tick)
                throw std::runtime_error("Choose a point before the end of the sample.");
            const auto oldMarkers=markers;
            const auto oldEnd=markers.back().tick;
            const auto startFrame=mapPosition(markers,startTick,&WarpMarker::tick,&WarpMarker::sourceFrame);
            const auto sourceEnd=markers.back().sourceFrame;
            const auto right=std::ranges::lower_bound(markers,startTick,{},&WarpMarker::tick);
            if(right->tick!=startTick &&
               (startFrame<=std::prev(right)->sourceFrame || startFrame>=right->sourceFrame))
                throw std::runtime_error("The Warp anchor is too close to an existing marker.");
            SQLite::Statement media(store.db(),"SELECT sample_rate FROM media_files WHERE id=?");
            media.bind(1,integer(source,"media_id"));
            const auto rate=media.executeStep()?media.getColumn(0).getInt64():0;
            if(rate<8000 || rate>768000)
                throw std::runtime_error("The Warp source has no supported sample rate.");
            std::vector<std::uint64_t> suffixOnsets;
            if(!options.sourceBpm) {
                suffixOnsets=sourceTransientFrames(source,fileFrames);
                const auto first=static_cast<std::uint64_t>(startFrame);
                suffixOnsets.erase(suffixOnsets.begin(),std::ranges::lower_bound(suffixOnsets,first));
                for(auto& frame:suffixOnsets)frame-=first;
            }
            const auto suffix=audio::autoWarpFromOnsets(suffixOnsets,static_cast<std::uint64_t>(sourceEnd-startFrame),
                                                        static_cast<std::uint32_t>(rate),options);
            if(suffix.error==audio::AutoWarpError::NoTempo)
                throw std::runtime_error("No steady tempo was found after this point. Use the Set BPM Warp command.");
            if(!suffix || suffix.markers.size()<2 || suffix.markers.back().tick>std::numeric_limits<std::int64_t>::max()-startTick)
                throw std::runtime_error("The Warp suffix cannot be represented.");
            markers.erase(right,markers.end());
            markers.push_back({startFrame,startTick});
            const bool straight=!options.detectTempoChanges || options.sourceBpm.has_value();
            for(std::size_t i=straight?suffix.markers.size()-1:1;i<suffix.markers.size();++i) {
                const auto& marker=suffix.markers[i];
                markers.push_back({startFrame+marker.sourceFrame,startTick+marker.tick});
            }
            const auto newEnd=markers.back().tick;
            const auto remap=[&](std::int64_t tick) {
                if(tick<=startTick)return tick;
                const auto frame=mapPosition(oldMarkers,tick,&WarpMarker::tick,&WarpMarker::sourceFrame);
                const auto moved=mapPosition(markers,frame,&WarpMarker::sourceFrame,&WarpMarker::tick);
                return std::min(moved,newEnd-1);
            };
            // A 1.1.1 at or before the point keeps its tick; after it, 1.1.1
            // follows its sound. A reversed clip counts from the other end.
            followBeatOrigin(store.db(),plan,clipId,oldMarkers,markers,integer(source,"reverse")!=0,startTick);
            if(newEnd>=oldEnd)return;

            // Playback rounds both edges on the source clock. Even a
            // start several ticks before End can land on the same sample.
            auto& root=image.at("row");
            const bool looping=integer(root,"loop_enabled")!=0;
            const auto fits=[&](std::int64_t offset,std::int64_t tick) {
                return tick>=0 && tick<newEnd && samplesAt(offset,tick)<samplesAt(offset,newEnd);
            };
            const auto oldOffset=integer(root,"content_offset_ticks");
            const auto oldLoopStart=integer(root,"loop_start_ticks");
            const auto oldLoopLen=root.at("loop_len_ticks").is_null()?std::int64_t{0}:integer(root,"loop_len_ticks");
            auto offset=oldOffset;
            if(looping && oldLoopStart>=0 && oldLoopLen>0 &&
               oldLoopStart<=oldEnd && oldLoopLen<=oldEnd-oldLoopStart && offset>=oldLoopStart)
                offset=oldLoopStart+(offset-oldLoopStart)%oldLoopLen;
            if(offset>=newEnd)offset=remap(offset);
            if(!fits(offset,offset))offset=fits(startTick,startTick)?startTick:0;
            root["content_offset_ticks"]=offset;
            auto loopStart=oldLoopStart;
            if(loopStart>=newEnd)loopStart=remap(loopStart);
            if(!fits(offset,loopStart))loopStart=fits(offset,startTick)?startTick:0;
            root["loop_start_ticks"]=loopStart;
            if(!root.at("loop_len_ticks").is_null()) {
                auto length=std::min(oldLoopLen,newEnd-loopStart);
                if(length>0 && looping) {
                    // A moved loop can now sit in faster music. Extend it
                    // only as far as the first distinct output sample.
                    const auto first=samplesAt(offset,loopStart);
                    if(samplesAt(offset,loopStart+length)==first) {
                        auto low=loopStart+length,high=newEnd;
                        while(high-low>1) {
                            const auto mid=std::midpoint(low,high);
                            if(samplesAt(offset,mid)>first)high=mid;
                            else low=mid;
                        }
                        length=high-loopStart;
                    }
                }
                root["loop_len_ticks"]=length;
            }
            const auto& children=image.at("children");
            const auto& properties=children.at("clip_properties");
            if(!properties.empty() && !properties.front().at("end_marker_ticks").is_null()) {
                auto property=properties.front();
                property["end_marker_ticks"]=std::clamp(integer(property,"end_marker_ticks"),
                                                        integer(root,"content_offset_ticks")+1,newEnd);
                plan.set("clip_properties",clipId,std::move(property));
            }
            const auto& fades=children.at("clip_warp_fade_domains");
            if(!fades.empty()) {
                struct FadePair {const char* begin;const char* end;const char* length;};
                auto domain=fades.front();
                bool changed=false;
                for(const FadePair pair:{
                        FadePair{"in_begin_ticks","in_end_ticks","fade_in_ticks"},
                        FadePair{"out_begin_ticks","out_end_ticks","fade_out_ticks"}}) {
                    if(domain.at(pair.begin).is_null() && domain.at(pair.end).is_null())continue;
                    if(looping) {
                        if(offset==oldOffset)continue;
                        const auto shift=offset-oldOffset;
                        const auto beginTick=edit::addTime(integer(domain,pair.begin),shift);
                        const auto endTick=edit::addTime(integer(domain,pair.end),shift);
                        if(endTick<=offset) {
                            domain[pair.begin]=nullptr;
                            domain[pair.end]=nullptr;
                            root[pair.length]=0;
                        } else {
                            domain[pair.begin]=std::max<std::int64_t>(0,beginTick);
                            domain[pair.end]=endTick;
                        }
                        changed=true;
                    } else if(integer(domain,pair.begin)>=newEnd) {
                        domain[pair.begin]=nullptr;
                        domain[pair.end]=nullptr;
                        root[pair.length]=0;
                        changed=true;
                    } else if(integer(domain,pair.end)>newEnd) {
                        domain[pair.end]=newEnd;
                        changed=true;
                    }
                }
                if(changed)plan.set("clip_warp_fade_domains",clipId,std::move(domain));
            }
            plan.set("clips",clipId,root);
        },true,BeatOrigin::Own);
}
PreparedEdit prepareWarpAsLoop(Store& store,std::int64_t clipId,std::optional<WarpLoopSelection> selection,
                              std::int64_t lengthTicks,double referenceRate) {
    return prepareWarpMapEdit(store,clipId,referenceRate,selection?"Warp Selection as Loop":"Warp Sample as Loop",
        [&](auto& markers,const Payload&,Payload& image,edit::RowEdits& plan,const auto&) {
            const auto range=selection.value_or(WarpLoopSelection{0,markers.back().tick});
            if(lengthTicks<=0 || range.from<0 || range.to<=range.from || range.to>markers.back().tick)
                throw std::runtime_error("Choose a nonempty part of the warped source and a positive loop length.");
            const auto fromFrame=mapPosition(markers,range.from,&WarpMarker::tick,&WarpMarker::sourceFrame);
            const auto toFrame=mapPosition(markers,range.to,&WarpMarker::tick,&WarpMarker::sourceFrame);
            if(toFrame<=fromFrame)throw std::runtime_error("The selection is shorter than one source frame.");
            const auto insertAnchor=[&](std::int64_t tick,std::int64_t frame) {
                const auto next=std::ranges::lower_bound(markers,tick,{},&WarpMarker::tick);
                if(next->tick==tick)return;
                if(frame<=std::prev(next)->sourceFrame || frame>=next->sourceFrame)
                    throw std::runtime_error("The selection boundary is too close to an existing Warp marker.");
                markers.insert(next,{frame,tick});
            };
            insertAnchor(range.from,fromFrame);
            insertAnchor(range.to,toFrame);
            const auto newEnd=edit::addTime(range.from,lengthTicks);
            const auto oldLength=range.to-range.from;
            const auto ratio=static_cast<long double>(lengthTicks)/static_cast<long double>(oldLength);
            const auto moved=[&](std::int64_t tick) {
                if(tick>=range.to)return edit::addTime(tick,lengthTicks-oldLength);
                if(tick>range.from)return edit::addTime(range.from,scaleWarpTicks(tick-range.from,ratio));
                return tick;
            };
            for(auto& marker:markers)marker.tick=moved(marker.tick);
            moveBeatOrigin(store.db(),plan,clipId,moved);

            auto& root=image.at("row");
            const auto oldOffset=integer(root,"content_offset_ticks");
            if(oldOffset<0)throw std::runtime_error("The clip has an invalid Warp source offset.");
            const auto shift=range.from-oldOffset;
            root["content_offset_ticks"]=range.from;
            root["loop_enabled"]=1;
            root["loop_start_ticks"]=range.from;
            root["loop_len_ticks"]=lengthTicks;
            plan.set("clips",clipId,root);
            const auto& children=image.at("children");
            const auto& properties=children.at("clip_properties");
            auto property=properties.empty()?edit::defaultRow(store.db(),"clip_properties",{{"clip_id",clipId}}):properties.front();
            property["end_marker_ticks"]=newEnd;
            plan.set("clip_properties",clipId,std::move(property));
            const auto& fades=children.at("clip_warp_fade_domains");
            if(shift!=0 && !fades.empty()) {
                struct FadePair {const char* begin;const char* end;bool fadeIn;};
                auto row=fades.front();
                bool clearedFadeIn=false;
                for(const FadePair pair:{
                        FadePair{"in_begin_ticks","in_end_ticks",true},
                        FadePair{"out_begin_ticks","out_end_ticks",false}}) {
                    if(row.at(pair.begin).is_null() && row.at(pair.end).is_null())continue;
                    if(row.at(pair.begin).is_null() || row.at(pair.end).is_null())
                        throw std::runtime_error("The clip has an incomplete Warp fade domain.");
                    const auto oldBegin=integer(row,pair.begin);
                    const auto oldEndTick=integer(row,pair.end);
                    const auto beginTick=edit::addTime(oldBegin,shift);
                    const auto endTick=edit::addTime(oldEndTick,shift);
                    if(beginTick<0) {
                        // A split or left-trim retains a fade-in that already ended at or before
                        // content_offset_ticks; it has no gain effect on this piece.
                        if(pair.fadeIn && oldEndTick<=oldOffset) {
                            row[pair.begin]=nullptr;
                            row[pair.end]=nullptr;
                            if(integer(root,"fade_in_ticks")!=0) {
                                root["fade_in_ticks"]=0;
                                clearedFadeIn=true;
                            }
                            continue;
                        }
                        throw std::runtime_error("The new loop would put a retained fade before the source start.");
                    }
                    row[pair.begin]=beginTick;
                    row[pair.end]=endTick;
                }
                if(clearedFadeIn)plan.set("clips",clipId,root);
                plan.set("clip_warp_fade_domains",clipId,std::move(row));
            }
        },true,BeatOrigin::Own);
}
}
