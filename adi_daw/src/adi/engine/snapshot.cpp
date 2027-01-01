// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/track_audio_input.hpp"
#include "adi/json_reader.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/engine/curves.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_volume.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/track_recording.hpp"
#include "adi/return_name.hpp"
#include "adi/freeze_state.hpp"

#include "adi/controller_lanes.hpp"
#include "adi/pitch_edit_store.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/media/media_ops.hpp"
#include "juce/builtin_samples.hpp"
#include "juce/pd_declarations.hpp"
#include "adi/builtin_catalog.hpp"
#include <filesystem>

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <stdexcept>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <unordered_set>
#include <sqlite3.h>

namespace adi::engine {
namespace {
std::vector<float> colorCabResponse(const Payload &state) {
    const auto derived = state.find("derived");
    if (derived == state.end() || !derived->is_object()) return {};
    const auto rate = derived->find("rate");
    const auto target = derived->find("target");
    if (rate == derived->end() || !rate->is_number() || target == derived->end() ||
        !target->is_array() || target->size() < 2 || target->size() > 65537) return {};
    const double sampleRate = rate->get<double>();
    if (!std::isfinite(sampleRate) || sampleRate < 44100. || sampleRate > 768000.) return {};

    constexpr std::size_t count = 128;
    std::vector<float> response(count);
    for (std::size_t i = 0; i < count; ++i) {
        const double hz = 20. * std::pow(1000., static_cast<double>(i) / static_cast<double>(count - 1));
        const double bin = hz * 2. * static_cast<double>(target->size() - 1) / sampleRate;
        const auto lower = static_cast<std::size_t>(bin);
        const auto upper = lower + 1;
        if (!(*target)[lower].is_number() || !(*target)[upper].is_number()) return {};
        const auto lowerMagnitude = (*target)[lower].get<double>();
        const auto upperMagnitude = (*target)[upper].get<double>();
        if (!std::isfinite(lowerMagnitude) || !std::isfinite(upperMagnitude) ||
            lowerMagnitude < 0. || upperMagnitude < 0.) return {};
        const double magnitude = std::lerp(lowerMagnitude, upperMagnitude, bin - static_cast<double>(lower));
        const double db = 20. * std::log10(std::max(1.e-6, magnitude));
        response[i] = static_cast<float>(std::clamp((db + 48.) / 60., 0., 1.));
    }
    return response;
}

bool same(const SendRoute& a, const SendRoute& b) {
    return a.id==b.id && a.sourceKind==b.sourceKind && a.destinationKind==b.destinationKind &&
        a.sourceId==b.sourceId && a.destinationId==b.destinationId && a.order==b.order &&
        a.gainDb==b.gainDb && a.pan==b.pan && a.preFader==b.preFader && a.enabled==b.enabled &&
        a.sendTap==b.sendTap;
}


/// Do two clips hold the same values? Used to decide whether a node can be
/// reused. Comparing content rather than tracking dirty flags is deliberate: a
/// dirty flag is a second source of truth about what changed, and it is wrong
/// the first time someone forgets to set it.
bool same(const ClipNode& a, const ClipNode& b) {
    return a.id == b.id && a.name == b.name && a.posTicks == b.posTicks && a.lengthTicks == b.lengthTicks &&
           a.timeBase==b.timeBase && a.posNs==b.posNs && a.lengthNs==b.lengthNs && a.laneId==b.laneId &&
           a.muted == b.muted && a.gainDb == b.gainDb && a.color == b.color && a.fadeInTicks==b.fadeInTicks &&
           a.fadeOutTicks==b.fadeOutTicks && a.fadeInCurve==b.fadeInCurve && a.fadeOutCurve==b.fadeOutCurve &&
           a.fadeInTension==b.fadeInTension && a.fadeOutTension==b.fadeOutTension &&
           a.manualFadeShapes==b.manualFadeShapes &&
           a.contentOffsetTicks==b.contentOffsetTicks && a.loopEnabled==b.loopEnabled &&
           a.loopStartTicks==b.loopStartTicks && a.loopLengthTicks==b.loopLengthTicks &&
           a.contentOffsetNs==b.contentOffsetNs && a.loopBeginNs==b.loopBeginNs &&
           a.loopEndNs==b.loopEndNs && a.sourceEndNs==b.sourceEndNs && a.fadeClockNs==b.fadeClockNs && a.fadeClockTicks==b.fadeClockTicks &&
           a.audio == b.audio && a.fadeInHandles == b.fadeInHandles && a.fadeOutHandles == b.fadeOutHandles &&
           a.controllers == b.controllers && a.midiPreview == b.midiPreview && a.volumeCurve == b.volumeCurve;
}

MidiClipPreview readMidiBars(const SQLite::Column& blob) {
    MidiClipPreview preview;
    const auto data = std::span(static_cast<const std::byte*>(blob.getBlob()), static_cast<std::size_t>(blob.getBytes()));
    const StreamReader<NoteRecord> stream(data, FourCC::Notes);
    if (!stream.ok() || (stream.header().flags & ~StreamFlags::SortedByTime) != 0) return preview;
    preview.bars.reserve(stream.count());
    for (std::uint32_t i = 0; i < stream.count(); ++i) {
        const auto note = stream.at(i);
        if (!note || !detail::displayableNote(*note)) return {};
        const auto key = static_cast<int>(note->key);
        preview.bars.push_back({note->start_ticks, note->dur_ticks, key, (note->flags & NoteFlags::Muted) == 0});
        preview.low = std::min(preview.low, key);
        preview.high = std::max(preview.high, key);
    }
    return preview;
}

void projectFadeHandles(ClipNode& clip,const TempoMap& tempo,std::int64_t offsetTicks) {
    clip.fadeInHandles={0,clip.fadeInTicks};
    clip.fadeOutHandles={0,clip.fadeOutTicks};
    if(!clip.audio)return;
    const auto& domain=clip.audio->warpEnabled?clip.fadeClockTicks:clip.fadeClockNs;
    if(!domain[0] && !domain[2])return;
    constexpr auto limit=std::numeric_limits<std::int64_t>::max();
    const auto begin=clip.posTicks;
    if(begin<0 || clip.lengthTicks<0 || clip.lengthTicks>limit-begin)return;
    const auto end=begin+clip.lengthTicks;
    double beginSeconds=tempo.ticksToSeconds(begin),endSeconds=tempo.ticksToSeconds(end);
    if(clip.timeBase==1 && clip.posNs && clip.lengthNs) {
        if(*clip.posNs<0 || *clip.lengthNs<0 || *clip.lengthNs>limit-*clip.posNs)return;
        beginSeconds=static_cast<double>(*clip.posNs)*1e-9;
        endSeconds=static_cast<double>(*clip.posNs+*clip.lengthNs)*1e-9;
    }
    if(end<begin || offsetTicks<0 || offsetTicks>limit-begin ||
       !std::isfinite(beginSeconds) || !std::isfinite(endSeconds) || endSeconds<beginSeconds)return;
    const auto span=end-begin;
    const double offsetSeconds=clip.contentOffsetNs?static_cast<double>(*clip.contentOffsetNs)*1e-9:
        tempo.ticksToSeconds(begin+offsetTicks)-tempo.ticksToSeconds(begin);
    const auto fromLeft=[&](std::int64_t bound) {
        if(clip.audio->warpEnabled)return std::clamp(bound-offsetTicks,std::int64_t{0},span);
        const double seconds=beginSeconds+(static_cast<double>(bound)*1e-9-offsetSeconds);
        if(seconds<=beginSeconds)return std::int64_t{0};
        if(seconds>=endSeconds)return span;
        auto tick=std::clamp(tempo.secondsToTicks(seconds),begin,end);
        // The stored nanosecond can round just below its originating tick.
        if(tick<end && std::abs(tempo.ticksToSeconds(tick+1)-seconds)<
                        std::abs(tempo.ticksToSeconds(tick)-seconds))++tick;
        return tick-begin;
    };
    if(!clip.audio->warpEnabled && !std::isfinite(offsetSeconds))return;
    if(domain[0] && domain[1])clip.fadeInHandles={fromLeft(*domain[0]),fromLeft(*domain[1])};
    if(domain[2] && domain[3])clip.fadeOutHandles={span-fromLeft(*domain[3]),span-fromLeft(*domain[2])};
}

bool same(const TrackNode& a, const TrackNode& b) {
    if (a.id != b.id || a.name != b.name || a.parent != b.parent || a.indexInParent != b.indexInParent ||
        a.kind != b.kind || a.role != b.role || a.recording != b.recording || a.controllerLayout != b.controllerLayout ||
        a.layoutEdo != b.layoutEdo || a.customLayout != b.customLayout || a.returnSendTap != b.returnSendTap || a.color != b.color || a.muted != b.muted || a.soloed != b.soloed ||
        a.recordArmed != b.recordArmed || a.monitorMode != b.monitorMode || a.inputRef != b.inputRef || a.audioOutput != b.audioOutput ||
        a.midiOutput != b.midiOutput || a.midiTrackOutput != b.midiTrackOutput ||
        a.audioInput != b.audioInput || a.audioOutputMode != b.audioOutputMode || a.outputRef != b.outputRef ||
        a.volumeDb != b.volumeDb || a.pan != b.pan || a.panMode != b.panMode ||
        a.panLeft != b.panLeft || a.panRight != b.panRight || a.delaySamples != b.delaySamples ||
        a.rackChains != b.rackChains ||
        a.clips != b.clips || a.takeClips != b.takeClips || a.takeLanes != b.takeLanes || // pointer identity: already shared
        a.frozen != b.frozen || a.freezeStale != b.freezeStale || a.frozenByGroup != b.frozenByGroup ||
        a.freezeMediaId != b.freezeMediaId || a.freezeMode != b.freezeMode)
        return false;
    return true;
}

}  // namespace

// --- snapshot -------------------------------------------------------------------

const TrackNode* Snapshot::findTrack(std::int64_t id) const noexcept {
    for (const auto& t : tracks)
        if (t->id == id) return t.get();
    return nullptr;
}

const MarkerNode* Snapshot::findMarker(std::int64_t id) const noexcept {
    for (const auto& marker : markers)
        if (marker->id == id) return marker.get();
    return nullptr;
}

bool Snapshot::anySoloed() const noexcept {
    for (const auto& t : tracks)
        if (t->soloed) return true;
    return false;
}

const AutomationLaneNode* Snapshot::findAutomationLane(std::int64_t id) const noexcept {
    for (const auto& lane : automationLanes)
        if (lane->id == id) return lane.get();
    return nullptr;
}

// --- building --------------------------------------------------------------------

std::unique_ptr<Snapshot> SnapshotBuilder::fromStore(const Store& store,
                                                    const std::set<std::int64_t>& overridden, bool probeMediaFiles) {
    Snapshot empty;
    return fromStore(store, empty, overridden, probeMediaFiles);
}

std::unique_ptr<Snapshot> SnapshotBuilder::fromStore(const Store& store,
                                                     const Snapshot& previous,
                                                     const std::set<std::int64_t>& overridden, bool probeMediaFiles) {
    auto snap = std::make_unique<Snapshot>();
    snap->transport=readTransportSettings(store);
    snap->cue=readCueSettings(store);
    auto& db = const_cast<SQLite::Database&>(store.db());
    snap->automationLanes = detail::readAutomationSnapshot(db, previous.automationLanes, overridden);
    snap->automationOverridden = !overridden.empty();
    // A frame and its anchor owners must come from one WAL state. Reuse a
    // caller's read/write transaction rather than nesting or committing it.
    std::optional<SQLite::Transaction> readSnapshot;
    if(sqlite3_get_autocommit(db.getHandle())!=0)
        readSnapshot.emplace(db,SQLite::TransactionBehavior::DEFERRED);
    const auto returnTaps=readReturnSendTaps(store);
    const auto individualTaps = readIndividualSendTaps(db);
    std::optional<SQLite::Transaction> transaction;
    if (sqlite3_get_autocommit(db.getHandle()) != 0)
        transaction.emplace(db, SQLite::TransactionBehavior::DEFERRED);
    auto controllerRows = controllers::readLanes(store);
    if (!controllerRows.ok)
        throw std::runtime_error("controller snapshot: " + controllerRows.error);
    std::map<std::int64_t, std::vector<controllers::Lane>> controllersByClip;
    for (auto &lane : controllerRows.lanes)
        controllersByClip[lane.clipId].push_back(std::move(lane));

    // Index the previous snapshot by id so reuse is a lookup rather than a scan.
    std::map<std::int64_t, std::shared_ptr<const TrackNode>> prevTracks;
    std::map<std::int64_t, std::shared_ptr<const ClipNode>> prevClips;
    std::map<std::int64_t, std::shared_ptr<const SendRoute>> prevSends;
    for (const auto& send : previous.sends) prevSends[send->id] = send;
    for (const auto& t : previous.tracks) {
        prevTracks[t->id] = t;
        for (const auto& c : t->clips) prevClips[c->id] = c;
        for (const auto& c : t->takeClips) prevClips[c->id] = c;
    }

    {
        SQLite::Statement st(db, "SELECT sample_rate FROM project WHERE id=1");
        snap->sampleRate = st.executeStep() ? st.getColumn(0).getInt() : 44100;
        if (db.tableExists("project_scale_mode")) {
            snap->scaleMode = Snapshot::ScaleMode{};
            auto& choice = *snap->scaleMode;
            SQLite::Statement scale(db, "SELECT enabled,root,scale_id FROM project_scale_mode WHERE project_id=1");
            if (scale.executeStep())
                choice = {scale.getColumn(0).getInt() != 0, scale.getColumn(1).getInt(), scale.getColumn(2).getString()};
        }
        if (db.tableExists("project_time_ruler")) {
            SQLite::Statement format(db, "SELECT format FROM project_time_ruler WHERE project_id=1");
            snap->timeRulerFormat = format.executeStep() ? format.getColumn(0).getInt() : 0;
        }
    }

    // --- tempo -----------------------------------------------------------------
    {
        auto tempo = std::make_shared<TempoMap>();
        auto points = std::make_shared<AutomationEnvelopeNode>();
        points->id = points->laneId = -1; // no automation_data or automation_lanes row
        {
            SQLite::Statement st(db,
                "SELECT pos_ticks, bpm, curve, tension, id FROM tempo_map ORDER BY pos_ticks, id");
            std::int64_t lastTick = -1;
            while (st.executeStep()) {
                const auto pos = st.getColumn(0).getInt64();
                const auto bpm = st.getColumn(1).getDouble();
                const auto curve = st.getColumn(2).getInt();
                const auto tension = st.getColumn(3).getDouble();
                if (pos < 0 || pos <= lastTick || !std::isfinite(bpm) || bpm <= 0.0 || bpm >= 1000.0)
                    continue;
                tempo->events.push_back({pos, bpm, curve >= 0 && curve <= 2 ? curve : 0,
                                         std::isfinite(tension) ? tension : 0.0});
                const auto& event = tempo->events.back();
                const auto shape = event.curve == 2 ? CurveShape::Bezier :
                                   event.curve == 1 ? CurveShape::Linear : CurveShape::Hold;
                points->points.push_back({static_cast<std::uint64_t>(st.getColumn(4).getInt64()), pos, bpm,
                                          static_cast<float>(event.tension), static_cast<std::uint8_t>(shape)});
                lastTick = pos;
            }
        }
        // Match TempoMap::fromRows: a project without a tick-zero event holds
        // its first authored tempo from the start, falling back to 120 only when empty.
        const double leadBpm = tempo->events.empty() ? 120.0 : tempo->events.front().bpm;
        if (tempo->events.empty() || tempo->events.front().posTicks != 0)
            tempo->events.insert(tempo->events.begin(), {0, leadBpm, 0});

        // Keep an empty project's implicit 120 out of the authored-parameter filter.
        if (!points->points.empty() && points->points.front().time != 0)
            points->points.insert(points->points.begin(), {0, 0, leadBpm, 0.f, 0});
        if (previous.songTempo && *previous.songTempo->envelopes.front() == *points)
            snap->songTempo = previous.songTempo;
        else {
            auto lane = std::make_shared<AutomationLaneNode>();
            lane->id = points->laneId;
            lane->ownerKind = "track";
            lane->paramRef = "songTempo";
            lane->valueDomain = "real";
            lane->defaultValue = 120.;
            lane->envelopes.push_back(std::move(points));
            snap->songTempo = std::move(lane);
        }

        if (previous.tempo && previous.tempo->events == tempo->events)
            snap->tempo = previous.tempo;      // shared
        else
            snap->tempo = std::move(tempo);
    }

    // --- time signatures --------------------------------------------------------
    {
        SQLite::Statement st(db,
            "SELECT pos_ticks, numerator, denominator FROM time_signature_map ORDER BY pos_ticks, id");
        std::int64_t lastTick = -1;
        while (st.executeStep()) {
            const auto pos = st.getColumn(0).getInt64();
            const auto num = st.getColumn(1).getInt64();
            const auto den = st.getColumn(2).getInt64();
            const bool validDen = den == 1 || den == 2 || den == 4 || den == 8 ||
                                  den == 16 || den == 32 || den == 64 || den == 128;
            if (pos < 0 || pos <= lastTick || num < 1 || num > 255 || !validDen)
                continue;
            snap->meters.push_back({pos, static_cast<std::uint16_t>(num), static_cast<std::uint16_t>(den)});
            lastTick = pos;
        }
        // Match textproj_store: a late first event must not reset bar numbering.
        if (snap->meters.empty() || snap->meters.front().start_ticks != 0)
            snap->meters.insert(snap->meters.begin(), {0, 4, 4});
    }

    // --- marker/locator metadata ------------------------------------------------
    {
        std::map<std::int64_t, std::shared_ptr<const MarkerNode>> prior;
        for (const auto& marker : previous.markers) prior[marker->id] = marker;
        SQLite::Statement q(db, "SELECT m.id,m.time_base,m.pos_ticks,m.pos_ns,m.length_ticks,m.length_ns,m.name,m.color,m.kind,"
            "COALESCE(d.note,''),COALESCE(d.prompt,'') FROM markers m LEFT JOIN marker_details d ON d.marker_id=m.id ORDER BY m.id");
        while (q.executeStep()) {
            MarkerNode marker;
            marker.id = q.getColumn(0).getInt64(); marker.timeBase = q.getColumn(1).getInt64();
            auto integer = [&](int column) -> std::optional<std::int64_t> {
                if (q.getColumn(column).isNull()) return std::nullopt;
                return q.getColumn(column).getInt64();
            };
            marker.posTicks = integer(2); marker.posNs = integer(3);
            marker.lengthTicks = integer(4); marker.lengthNs = integer(5);
            marker.name = q.getColumn(6).getString(); marker.color = integer(7);
            marker.kind = q.getColumn(8).getString(); marker.note = q.getColumn(9).getString();
            marker.prompt = q.getColumn(10).getString();
            const auto found = prior.find(marker.id);
            if (found != prior.end() && *found->second == marker) snap->markers.push_back(found->second);
            else snap->markers.push_back(std::make_shared<const MarkerNode>(std::move(marker)));
        }
    }

    struct FadeGeometry {std::optional<double> in,out;std::optional<std::int64_t> offset,loopBegin,loopLength,end;std::array<std::optional<std::int64_t>,4> clock{},warpClock{};};
    std::map<std::int64_t,FadeGeometry> fadeShapes;
    if (db.tableExists("clip_playback_details")) {
        SQLite::Statement st(db,"SELECT clip_id,in_tension,out_tension,content_offset_ns,loop_begin_ns,loop_end_ns,source_end_ns,in_begin_ns,in_end_ns,out_begin_ns,out_end_ns FROM clip_playback_details");
        while(st.executeStep()) {
            auto& shape=fadeShapes[st.getColumn(0).getInt64()];
            if(!st.getColumn(1).isNull())shape.in=st.getColumn(1).getDouble();
            if(!st.getColumn(2).isNull())shape.out=st.getColumn(2).getDouble();
            if(!st.getColumn(3).isNull())shape.offset=st.getColumn(3).getInt64();
            if(!st.getColumn(4).isNull())shape.loopBegin=st.getColumn(4).getInt64();
            if(!st.getColumn(5).isNull())shape.loopLength=st.getColumn(5).getInt64();
            if(!st.getColumn(6).isNull())shape.end=st.getColumn(6).getInt64();
            for(std::size_t i=0;i<4;++i)if(!st.getColumn(7+static_cast<int>(i)).isNull())shape.clock[i]=st.getColumn(7+static_cast<int>(i)).getInt64();
        }
    }

    if (db.tableExists("clip_warp_fade_domains")) {
        SQLite::Statement st(db,"SELECT clip_id,in_begin_ticks,in_end_ticks,out_begin_ticks,out_end_ticks FROM clip_warp_fade_domains");
        while(st.executeStep()) {
            auto& shape=fadeShapes[st.getColumn(0).getInt64()];
            for(std::size_t i=0;i<4;++i)if(!st.getColumn(1+static_cast<int>(i)).isNull())shape.warpClock[i]=st.getColumn(1+static_cast<int>(i)).getInt64();
        }
    }

    auto manualFadeShapes = clip_fade_shapes::readProject(db);
    // Source metadata only: no pool peaks, decoding or filesystem work while
    // rebuilding a frame. Waveform data is read/built by media/peaks off-thread.
    std::map<std::int64_t,AudioClipSource> audioSources;
    std::map<std::int64_t, std::string> sampleNames;
    {
        const auto pitchEdits = clip_edit::readProjectPitchEdits(store);
        SQLite::Statement query(db,"SELECT a.clip_id,a.media_id,a.src_start_frames,a.src_len_frames,a.warp_enabled,"
                                  "a.warp_mode,a.warp_markers,a.transpose_semis,a.formant_shift,a.reverse,a.channel_mode,"
                                  "m.id,m.hash_blake3,m.sample_rate,m.channels,m.frames,m.missing,m.orig_name,m.bit_depth,c.track_id,c.name "
                                  + std::string(rows::clipRamAvailable(store) ? ",EXISTS(SELECT 1 FROM clip_ram r WHERE r.clip_id=a.clip_id) " : ",NULL ") +
                                  "FROM audio_clips a LEFT JOIN media_files m ON m.id=a.media_id "
                                  "LEFT JOIN clips c ON c.id=a.clip_id AND c.kind='audio' AND c.lane_id IS NULL ORDER BY a.clip_id");
        while(query.executeStep()) {
            const auto clipId = query.getColumn(0).getInt64();
            AudioClipSource source;
            if (!query.isColumnNull(21)) source.ramMode = query.getColumn(21).getInt() != 0;
            source.mediaId=query.getColumn(1).getInt64();source.sourceStartFrames=query.getColumn(2).getInt64();source.sourceLengthFrames=query.getColumn(3).getInt64();source.warpEnabled=query.getColumn(4).getInt()!=0;source.warpMode=query.getColumn(5).getString();
            if(!query.getColumn(6).isNull()) {
                const auto blob=query.getColumn(6);source.warpMarkers.emplace(static_cast<std::size_t>(blob.getBytes()));
                if(blob.getBytes()>0)std::copy_n(static_cast<const std::byte*>(blob.getBlob()),source.warpMarkers->size(),source.warpMarkers->data());
            }
            source.transposeSemis=query.getColumn(7).getDouble();source.formantShift=query.getColumn(8).getDouble();source.reverse=query.getColumn(9).getInt()!=0;source.channelMode=query.getColumn(10).getInt64();
            if(!query.getColumn(11).isNull()) {
                AudioMediaIdentity media;media.contentHash=query.getColumn(12).getString();
                if(!query.getColumn(13).isNull())media.sampleRate=query.getColumn(13).getInt64();
                if(!query.getColumn(14).isNull())media.channels=query.getColumn(14).getInt64();
                if(!query.getColumn(15).isNull())media.frames=query.getColumn(15).getInt64();
                media.missing=query.getColumn(16).getInt()!=0;
                media.originalName=query.getColumn(17).getString();
                if(!query.getColumn(18).isNull())media.bitDepth=query.getColumn(18).getInt64();
                // SC-1742: changing the file leaves any pitch edits for the old source dormant.
                if (pitchEdits.clips) {
                    const auto found = pitchEdits.clips->find(clipId);
                    if (found != pitchEdits.clips->end()) {
                        const auto& authored = found->second.edits;
                        source.hasPitchEdits = authored && authored->sourceHash == media.contentHash && !authored->rows.empty();
                    }
                }
                source.mediaInfo=std::move(media);
            }
            if (!query.getColumn(19).isNull()) {
                const auto track = query.getColumn(19).getInt64();
                if (!sampleNames.contains(track)) {
                    const auto name = source.mediaInfo && !source.mediaInfo->originalName.empty()
                        ? media::pathUtf8(media::pathFromUtf8(source.mediaInfo->originalName).stem())
                        : query.getColumn(20).getString();
                    if (!name.empty()) sampleNames.emplace(track, name);
                }
            }
            audioSources.emplace(clipId,std::move(source));
        }
    }

    // --- clips, grouped by track -------------------------------------------------
    using ClipList = std::vector<std::shared_ptr<const ClipNode>>;
    struct ClipRows { ClipList main, takes; };
    std::map<std::int64_t, ClipRows> clipsByTrack;
    std::map<std::int64_t, clip_volume::Envelope> volumeCurves;
    try {
        volumeCurves = clip_volume::readProject(store);
    } catch (const SQLite::Exception&) {
        throw;
    } catch (const std::exception&) {
        // A failed optional projection leaves the Arrangement's clips available.
    }
    std::map<std::int64_t, MidiClipPreview> midiContents;
    {
        SQLite::Statement notes(db, "SELECT e.clip_id,e.data FROM event_streams e JOIN clips c ON c.id=e.clip_id "
                                    "WHERE c.kind='midi' AND e.stream_kind='notes' AND e.channel IS NULL "
                                    "AND e.controller IS NULL" + excludeSlotClips(db, "c.id") +
                                    " ORDER BY e.clip_id,e.id");
        while (notes.executeStep()) {
            const auto clip = notes.getColumn(0).getInt64();
            if (!midiContents.contains(clip)) midiContents.emplace(clip, readMidiBars(notes.getColumn(1)));
        }
    }
    {
        SQLite::Statement st(db,
            "SELECT id, track_id, IFNULL(pos_ticks,0), IFNULL(length_ticks,0), muted, "
            "gain_db, name, fade_in_ticks, fade_out_ticks, fade_in_curve, fade_out_curve, "
            "content_offset_ticks,time_base,pos_ns,length_ns,lane_id,color, "
            "kind,loop_enabled,loop_start_ticks,loop_len_ticks "
            "FROM clips WHERE track_id IS NOT NULL" + excludeSlotClips(db, "clips.id") +
            " ORDER BY track_id, pos_ticks, id");
        while (st.executeStep()) {
            ClipNode c;
            c.id = st.getColumn(0).getInt64();
            const auto trackId = st.getColumn(1).getInt64();
            c.posTicks = st.getColumn(2).getInt64();
            c.lengthTicks = st.getColumn(3).getInt64();
            c.muted = st.getColumn(4).getInt() != 0;
            c.gainDb = static_cast<float>(st.getColumn(5).getDouble());
            c.name = st.getColumn(6).getString();
            c.fadeInTicks=st.getColumn(7).getInt64();c.fadeOutTicks=st.getColumn(8).getInt64();
            c.fadeInCurve=st.getColumn(9).getInt64();c.fadeOutCurve=st.getColumn(10).getInt64();
            c.contentOffsetTicks=st.getColumn(11).getInt64();
            if(const auto it=fadeShapes.find(c.id);it!=fadeShapes.end()) {
                c.fadeInTension=it->second.in;c.fadeOutTension=it->second.out;
                c.contentOffsetNs=it->second.offset;c.loopBeginNs=it->second.loopBegin;
                c.loopEndNs=it->second.loopLength;c.sourceEndNs=it->second.end;c.fadeClockNs=it->second.clock;c.fadeClockTicks=it->second.warpClock;
            }
            if(const auto source=audioSources.find(c.id);source!=audioSources.end())c.audio=source->second;
            if(const auto shapes=manualFadeShapes.find(c.id);shapes!=manualFadeShapes.end())
                c.manualFadeShapes.emplace(std::move(shapes->second));
            const auto linear=[&](int column)->std::optional<std::int64_t> {
                return st.getColumn(column).isNull()?std::nullopt:std::optional{st.getColumn(column).getInt64()};
            };
            c.timeBase=st.getColumn(12).getInt64();
            c.posNs=linear(13);
            c.lengthNs=linear(14);
            c.laneId=linear(15);
            c.color=linear(16);
            c.loopEnabled=st.getColumn(18).getInt()!=0;
            c.loopStartTicks=st.getColumn(19).getInt64();
            c.loopLengthTicks=linear(20);
            if(c.timeBase==1) {
                c.posTicks=c.posNs?snap->tempo->storedNanosecondsToTicks(*c.posNs):0;
                c.lengthTicks=0;
                if(c.posNs && c.lengthNs && *c.posNs>=0 && *c.lengthNs>=0 &&
                   *c.lengthNs<=std::numeric_limits<std::int64_t>::max()-*c.posNs) {
                    const auto end=snap->tempo->storedNanosecondsToTicks(*c.posNs+*c.lengthNs);
                    c.lengthTicks=std::max(std::int64_t{0},end-c.posTicks);
                }
            }
            projectFadeHandles(c,*snap->tempo,c.contentOffsetTicks);
            if (const auto lanes = controllersByClip.find(c.id); lanes != controllersByClip.end())
                c.controllers = lanes->second;

            auto& rows = clipsByTrack[trackId];
            auto& destination = c.laneId ? rows.takes : rows.main;
            const auto prev = prevClips.find(c.id);
            if (const auto points = volumeCurves.find(c.id); points != volumeCurves.end() && !points->second.empty()) {
                const auto prior = prev != prevClips.end() ? prev->second->volumeCurve : nullptr;
                c.volumeCurve = prior && *prior == points->second ? prior
                    : std::make_shared<const clip_volume::Envelope>(std::move(points->second));
            }
            if (st.getColumn(17).getString() == "midi") {
                MidiClipPreview preview;
                if (const auto notes = midiContents.find(c.id); notes != midiContents.end()) preview = std::move(notes->second);
                preview.startMarker = c.contentOffsetTicks;
                if (c.loopEnabled && c.loopLengthTicks.value_or(0) > 0) {
                    preview.loopStart = c.loopStartTicks;
                    preview.loopLength = *c.loopLengthTicks;
                }
                const auto prior = prev != prevClips.end() ? prev->second->midiPreview : nullptr;
                c.midiPreview = prior && *prior == preview ? prior : std::make_shared<const MidiClipPreview>(std::move(preview));
            }
            if (prev != prevClips.end() && same(*prev->second, c))
                destination.push_back(prev->second);
            else
                destination.push_back(std::make_shared<const ClipNode>(std::move(c)));
        }
    }
    const auto clipOrder=[](const auto& a,const auto& b) {
        return std::tie(a->posTicks,a->id)<std::tie(b->posTicks,b->id);
    };
    for (auto& [track, rows] : clipsByTrack)
        for (auto* clips : {&rows.main, &rows.takes})
            if (!std::is_sorted(clips->begin(), clips->end(), clipOrder))
                std::sort(clips->begin(), clips->end(), clipOrder);

    struct PanSettings {std::string mode;double left=-1.0,right=1.0;};
    std::map<std::int64_t,PanSettings> panSettings;
    if (db.tableExists("mixer_pan_settings")) {
        SQLite::Statement st(db,"SELECT track_id,mode,pan_left,pan_right FROM mixer_pan_settings");
        while(st.executeStep())panSettings[st.getColumn(0).getInt64()]={st.getColumn(1).getString(),st.getColumn(2).getDouble(),st.getColumn(3).getDouble()};
    }

    const auto recording=readTrackRecordingOptions(store);
    const bool showLayouts = db.tableExists("track_controller_layouts") &&
        db.execAndGet("SELECT EXISTS(SELECT 1 FROM key_map_tunings)").getInt() != 0;
    const auto layouts = rows::readControllerLayouts(store);
    const auto customLayouts = rows::readCustomControllerLayouts(store);
    int layoutEdo = 0;
    if (showLayouts && db.tableExists("track_custom_controller_layouts")) {
        // Only one distinct tuning, and verify its actual degrees rather than its name.
        layoutEdo = db.execAndGet(
            "WITH selected AS (SELECT DISTINCT tuning_id FROM key_map_tunings), "
            "degrees AS (SELECT d.degree,d.cents,s.period_cents FROM selected k "
            "JOIN tuning_degrees d USING(tuning_id) JOIN tuning_systems s ON s.id=k.tuning_id), "
            "size AS (SELECT count(*) n FROM degrees) "
            "SELECT CASE WHEN (SELECT count(*) FROM selected)=1 AND n IN (7,19) AND NOT EXISTS "
            "(SELECT 1 FROM degrees WHERE period_cents<>1200 OR degree<0 OR degree>=n "
            "OR abs(cents-1200.0*degree/n)>=0.00001) THEN n ELSE 0 END FROM size").getInt();
    }
    // Native role format/migration belongs to win (N38); older projects have
    // no assignment. Read the column in the same statement as each track.
    bool hasRole=false;
    {SQLite::Statement columns(db,"PRAGMA table_info(tracks)");while(columns.executeStep())hasRole=hasRole || columns.getColumn(1).getString()=="role";}

    std::map<std::int64_t, std::int64_t> groupOwners;
    std::set<std::int64_t> groupRoots;
    std::vector<std::int64_t> staleFrozenTracks;
    for (const auto &[root, members] : freeze::groups(db)) {
        groupRoots.insert(root);
        for (const auto &member : members)
            groupOwners[member.id] = root;
    }
    try {
        staleFrozenTracks = freeze::staleVolumeTracks(const_cast<Store&>(store));
    } catch (const SQLite::Exception&) {
        throw;
    } catch (const std::exception&) {
        // Keep the track visible if its cache failed validation.
    }
    std::map<std::int64_t, std::int64_t> audioOutputs;
    {
        SQLite::Statement routes(db,
            "SELECT src_id,dst_id FROM routing WHERE src_kind='track' AND dst_kind='track' "
            "AND kind='main' AND enabled<>0 ORDER BY id");
        while (routes.executeStep())
            audioOutputs.try_emplace(routes.getColumn(0).getInt64(), routes.getColumn(1).getInt64());
    }

    std::map<std::int64_t, rows::TrackAudioInput> audioInputs;
    std::map<std::int64_t, std::string> audioOutputRefs;
    if (db.tableExists("track_inputs")) {
        SQLite::Statement inputs(db, "SELECT * FROM track_inputs");
        while (inputs.executeStep())
            if (const auto tap = trackAudioTapFromKey(inputs.getColumn(2).getString())) {
                rows::TrackAudioInput input{inputs.getColumn(1).getInt64(), *tap};
                if (*tap == Tap::PluginOutput) {
                    input.sourceDevice = inputs.getColumn("source_device_id").getInt64();
                    input.outputIndex = static_cast<std::uint32_t>(inputs.getColumn("output_index").getInt64());
                }
                audioInputs.emplace(inputs.getColumn(0).getInt64(), input);
            }
    }
    if (db.tableExists("track_outputs")) {
        SQLite::Statement outputs(db, "SELECT track_id,mode,output_ref FROM track_outputs");
        while (outputs.executeStep()) {
            const auto mode = outputs.getColumn(1).getString();
            const auto ref = outputs.getColumn(2).getString();
            if ((mode == "sends_only" && outputs.isColumnNull(2)) || (mode == "ext_out" && rows::validOutputRef(ref)))
                audioOutputRefs.emplace(outputs.getColumn(0).getInt64(), ref);
        }
    }
    std::map<std::int64_t, std::vector<TakeLaneNode>> takeLanes;
    if (db.tableExists("lanes")) {
        SQLite::Statement lanes(db, "SELECT track_id,id,name,muted FROM lanes WHERE kind='take' ORDER BY track_id,ord,id");
        while (lanes.executeStep())
            takeLanes[lanes.getColumn(0).getInt64()].push_back(
                {lanes.getColumn(1).getInt64(), lanes.getColumn(2).getString(), lanes.getColumn(3).getInt() != 0});
    }

    const auto trackOutputs = rows::readMidiTrackOutputs(store);
    std::map<std::int64_t, rows::MidiOutput> midiOutputs;
    {
        const bool allowMpe = rows::midiMpeRoutingAvailable(store);
        SQLite::Statement routes(db, "SELECT src_id,channel_map FROM routing WHERE src_kind='track' "
                                    "AND dst_kind='hw_out' AND dst_id=0 AND kind='main' "
                                    "AND enabled<>0 AND channel_map IS NOT NULL ORDER BY id");
        while (routes.executeStep()) {
            const auto data = routes.getColumn(1);
            if (data.getBytes() == 0) continue;
            auto route = rows::decodeMidiOutput({static_cast<const std::byte*>(data.getBlob()),
                                                 static_cast<std::size_t>(data.getBytes())}, allowMpe);
            if (route) midiOutputs.try_emplace(routes.getColumn(0).getInt64(), std::move(*route));
        }
    }

    std::map<std::int64_t, std::vector<RackChainNode>> rackChains;
    if (db.execAndGet("SELECT EXISTS(SELECT 1 FROM devices WHERE is_rack=1)").getInt() != 0) {
        // Follow ownership down and inferred instruments up. UNION also bounds a malformed cycle.
        const bool mix = db.tableExists("rack_chain_mix");
        const bool drums = db.tableExists("rack_drum_chains");
        SQLite::Statement chains(db,
            "WITH RECURSIVE owners(id,track) AS ("
            " SELECT id,track_id FROM device_chains WHERE track_id IS NOT NULL UNION "
            " SELECT c.id,o.track FROM owners o JOIN devices d ON d.chain_id=o.id AND d.is_rack=1 "
            " JOIN device_chains c ON c.parent_device_id=d.id), "
            "instruments(id) AS ("
            " SELECT d.id FROM devices d LEFT JOIN plugin_refs r ON r.id=d.plugin_ref_id "
            " WHERE d.rack_kind IN ('instrument','drum') OR r.subtype='instrument' UNION "
            " SELECT p.id FROM instruments i JOIN devices d ON d.id=i.id JOIN device_chains c ON c.id=d.chain_id "
            " JOIN devices p ON p.id=c.parent_device_id WHERE p.is_rack=1 AND p.rack_kind IS NULL), "
            "parallel(id) AS (SELECT parent_device_id FROM device_chains WHERE parent_device_id IS NOT NULL "
            " GROUP BY parent_device_id HAVING count(*)>1) "
            "SELECT o.track,d.id,c.id,CASE WHEN p.track_id IS NULL THEN p.id ELSE 0 END,c.name,c.muted,c.soloed,"
            " i.id IS NOT NULL AND a.id IS NOT NULL," +
            std::string(mix ? "coalesce(m.volume_db,0),coalesce(m.pan,0)" : "0,0") +
            std::string(drums ? ",r.receive_note,r.play_note,r.choke_group,r.is_return,"
                                "EXISTS(SELECT 1 FROM devices x WHERE x.chain_id=c.id)" : "") +
            " FROM owners o JOIN device_chains c ON c.id=o.id JOIN devices d ON d.id=c.parent_device_id "
            " JOIN device_chains p ON p.id=d.chain_id LEFT JOIN instruments i ON i.id=d.id "
            " LEFT JOIN parallel a ON a.id=d.id " +
            std::string(mix ? "LEFT JOIN rack_chain_mix m ON m.chain_id=c.id " : "") +
            std::string(drums ? "LEFT JOIN rack_drum_chains r ON r.chain_id=c.id AND d.rack_kind='drum' " : "") +
            "ORDER BY p.ord,p.id,d.ord,d.id,c.ord,c.id");
        while (chains.executeStep()) {
            auto& list = rackChains[chains.getColumn(0).getInt64()];
            list.push_back({
                chains.getColumn(1).getInt64(), chains.getColumn(2).getInt64(), chains.getColumn(3).getInt64(),
                chains.getColumn(4).getString(), chains.getColumn(5).getInt()!=0, chains.getColumn(6).getInt()!=0,
                mix, chains.getColumn(7).getInt()!=0, chains.getColumn(8).getDouble(), chains.getColumn(9).getDouble()});
            if (drums && !chains.getColumn(13).isNull()) {
                auto& mapping = list.back().drum.emplace();
                if (!chains.getColumn(10).isNull()) mapping.receive = chains.getColumn(10).getInt64();
                if (!chains.getColumn(11).isNull()) mapping.play = chains.getColumn(11).getInt64();
                if (!chains.getColumn(12).isNull()) mapping.choke = chains.getColumn(12).getInt64();
                mapping.isReturn = chains.getColumn(13).getInt()!=0;
                list.back().hasDevices = chains.getColumn(14).getInt()!=0;
            }
        }
    }

    std::map<std::int64_t, std::string> instrumentNames;
    try {
        SQLite::Statement instruments(db,
            "SELECT c.track_id,COALESCE(NULLIF(d.name,''),p.name) FROM device_chains c "
            "JOIN devices d ON d.chain_id=c.id JOIN plugin_refs p ON p.id=d.plugin_ref_id "
            "WHERE c.track_id IS NOT NULL AND p.subtype='instrument' ORDER BY c.track_id,c.ord,c.id,d.ord,d.id");
        while (instruments.executeStep()) {
            auto name = instruments.getColumn(1).getString();
            if (!name.empty()) instrumentNames.try_emplace(instruments.getColumn(0).getInt64(), std::move(name));
        }
    } catch (const std::exception&) {
    }

    // --- tracks --------------------------------------------------------------------
    // This deterministic flat traversal is not a display order. The window
    // orders the tree using parent and indexInParent from the snapshot.
    {
        std::map<std::int64_t, std::size_t> returnPlaces;
        const auto manualArms = readManualTrackArms(db);
        const bool hasFrozenRenders = db.tableExists("frozen_renders");
        SQLite::Statement st(db,
            "SELECT t.id, t.name, t.muted, t.soloed, "
            "  IFNULL(m.volume_db, 0.0), IFNULL(m.pan, 0.0), "
            "  IFNULL(t.parent_id, 0), t.index_in_parent, t.kind, t.color, IFNULL(m.delay_samples,0), " +
            std::string(hasRole?"t.role ":"NULL ")+ ", t.frozen, t.freeze_media_id, " +
            std::string(hasFrozenRenders ? "f.track_id, " : "NULL, ") +
            "t.record_armed, t.monitor_mode, t.input_ref, parent.name "
            "FROM tracks t LEFT JOIN tracks parent ON parent.id=t.parent_id LEFT JOIN mixer_strip m ON m.track_id = t.id " +
            std::string(hasFrozenRenders ? "LEFT JOIN frozen_renders f ON f.track_id=t.id " : "") +
            "ORDER BY t.index_in_parent, t.id");
        while (st.executeStep()) {
            TrackNode t;
            t.id = st.getColumn(0).getInt64();
            if (auto found = rackChains.find(t.id); found != rackChains.end())
                t.rackChains = std::move(found->second);
            if(const auto options=recording.find(t.id);options!=recording.end())t.recording=options->second;
            t.name = st.getColumn(1).getString();
            t.muted = st.getColumn(2).getInt() != 0;
            t.soloed = st.getColumn(3).getInt() != 0;
            t.volumeDb = static_cast<float>(st.getColumn(4).getDouble());
            t.pan = static_cast<float>(st.getColumn(5).getDouble());
            if(const auto it=panSettings.find(t.id);it!=panSettings.end()) {
                t.panMode=it->second.mode;t.panLeft=it->second.left;t.panRight=it->second.right;
            }
            t.parent = st.getColumn(6).getInt64();
            t.indexInParent = st.getColumn(7).getInt64();
            t.kind = st.getColumn(8).getString();
            if (showLayouts && (t.kind == "midi" || t.kind == "instrument")) {
                const auto layout = layouts.find(t.id);
                t.controllerLayout = layout != layouts.end() ? layout->second : ControllerLayout::All;
                t.layoutEdo = layoutEdo;
                if (const auto found = customLayouts.find(t.id); found != customLayouts.end())
                    t.customLayout = found->second;
            }
            if (t.kind == "return") {
                t.name = returnTitle(returnPlaces[t.parent]++, t.parent != 0, st.getColumn(18).getString(), t.name);
            } else if ((t.kind == "midi" || t.kind == "instrument") && t.name == "# MIDI") {
                if (const auto instrument = instrumentNames.find(t.id); instrument != instrumentNames.end())
                    t.name = "# " + instrument->second;
            } else if (t.kind == "audio" && t.name == "# Audio") {
                if (const auto sample = sampleNames.find(t.id); sample != sampleNames.end())
                    t.name = sample->second;
            }
            if(const auto tap=returnTaps.find(t.id);tap!=returnTaps.end())t.returnSendTap=tap->second;
            if (!st.getColumn(9).isNull()) t.color = st.getColumn(9).getInt64();
            t.delaySamples = st.getColumn(10).getInt64();
            if (!st.getColumn(11).isNull()) t.role = st.getColumn(11).getString();  // 10 is delay_samples (chain)
            t.frozen = st.getColumn(12).getInt() != 0;  // 10 delay_samples, 11 role (chain)
            if (!st.getColumn(13).isNull())
                t.freezeMediaId = st.getColumn(13).getInt64();
            t.freezeMode = !st.getColumn(14).isNull() ? "wet" : t.frozen ? "unverified" : "";
            t.recordArmed = resolveTrackArm(manualArms, t.id, st.getColumn(15).getInt() != 0);
            t.monitorMode = st.getColumn(16).getInt64();
            if (!st.getColumn(17).isNull())
                t.inputRef = st.getColumn(17).getString();
            if (const auto output = audioOutputs.find(t.id); output != audioOutputs.end())
                t.audioOutput = output->second;
            if (const auto input = audioInputs.find(t.id); input != audioInputs.end())
                t.audioInput = input->second;
            if (const auto ref = audioOutputRefs.find(t.id); ref != audioOutputRefs.end()) {
                t.outputRef = ref->second;
                t.audioOutputMode = t.outputRef.empty() ? rows::TrackAudioOutputMode::SendsOnly : rows::TrackAudioOutputMode::ExtOut;
            }
            if (const auto internal = trackOutputs.find(t.id); internal != trackOutputs.end())
                t.midiTrackOutput = internal->second;
            if (const auto output = midiOutputs.find(t.id); output != midiOutputs.end())
                t.midiOutput = output->second;
            if (groupRoots.contains(t.id))
                t.freezeMode = "group";
            if (groupOwners.contains(t.id)) {
                t.frozenByGroup = groupOwners.at(t.id);
                t.frozen = true;
                t.freezeMode = "group-member";
            }
            if (t.frozen) t.recordArmed = false;
            const auto cacheOwner = t.frozenByGroup ? t.frozenByGroup : t.id;
            t.freezeStale = std::binary_search(staleFrozenTracks.begin(), staleFrozenTracks.end(), cacheOwner);
            if (auto it = clipsByTrack.find(t.id); it != clipsByTrack.end()) {
                t.clips = std::move(it->second.main);
                t.takeClips = std::move(it->second.takes);
            }

            if (auto found = takeLanes.find(t.id); found != takeLanes.end())
                t.takeLanes = std::move(found->second);

            const auto prev = prevTracks.find(t.id);
            if (prev != prevTracks.end() && same(*prev->second, t))
                snap->tracks.push_back(prev->second);                 // shared
            else
                snap->tracks.push_back(std::make_shared<const TrackNode>(std::move(t)));
        }
    }

    // Endpoint ids and the filtered send list cannot supply routing identity.
    // Keep this root observation coherent with the rows in this same frame.
    snap->maxRoutingId=std::max(std::int64_t{0},db.execAndGet("SELECT COALESCE(MAX(id),0) FROM routing").getInt64());
    // Session slot clips live in clips but are excluded from TrackNode::clips.
    snap->maxClipId=std::max(std::int64_t{0},db.execAndGet("SELECT COALESCE(MAX(id),0) FROM clips").getInt64());

    // --- sends ------------------------------------------------------------------
    // Snapshot construction is off the audio thread; every control value is
    // captured once for this rebuild, including muted/disabled send controls.
    {
        SQLite::Statement st(db,
            "SELECT id,src_kind,src_id,dst_kind,dst_id,ord,gain_db,pan,pre_fader,enabled "
            "FROM routing WHERE kind='send' ORDER BY id");
        while (st.executeStep()) {
            SendRoute send;
            send.id=st.getColumn(0).getInt64();
            send.sourceKind=st.getColumn(1).getString();send.sourceId=st.getColumn(2).getInt64();
            send.destinationKind=st.getColumn(3).getString();send.destinationId=st.getColumn(4).getInt64();
            send.order=st.getColumn(5).getInt64();send.gainDb=st.getColumn(6).getDouble();
            send.pan=st.getColumn(7).getDouble();send.preFader=st.getColumn(8).getInt()!=0;
            send.enabled=st.getColumn(9).getInt()!=0;
            if (const auto tap = individualTaps.find(send.id); tap != individualTaps.end())
                send.sendTap = tap->second;
            if(send.destinationKind=="track")if(const auto tap=returnTaps.find(send.destinationId);tap!=returnTaps.end() && tap->second.explicitChoice)send.preFader=tap->second.preFader;

            const auto prior=prevSends.find(send.id);
            if(prior!=prevSends.end() && same(*prior->second,send))snap->sends.push_back(prior->second);
            else snap->sends.push_back(std::make_shared<const SendRoute>(std::move(send)));
        }
    }
    if (db.tableExists("object_info")) {
        Snapshot::InfoText notes;
        SQLite::Statement query(db, "SELECT kind,coalesce(track_id,clip_id,device_id,chain_id),text FROM object_info");
        while (query.executeStep())
            notes.emplace(Snapshot::InfoOwner{query.getColumn(0).getString(), query.getColumn(1).getInt64()},
                          query.getColumn(2).getString());
        snap->objectInfo = previous.objectInfo && *previous.objectInfo == notes ? previous.objectInfo
            : std::make_shared<const Snapshot::InfoText>(std::move(notes));
    }

    // Most projects have no remarks: avoid reading device ownership at all. A guarded
    // block, not an early return: the sections other items append below still run.
    const bool hasRemarks = db.tableExists("remarks") &&
                            db.execAndGet("SELECT EXISTS(SELECT 1 FROM remarks)").getInt() != 0;
    if(hasRemarks) {
    // Resolve weak remark anchors from the same read snapshot. Build small
    // ownership maps once; no per-device filesystem/host/state queries.
    std::map<std::int64_t,std::int64_t> clipTrack,deviceChain;
    std::unordered_set<std::int64_t> trackIds;
    trackIds.reserve(snap->tracks.size());
    for(const auto& track:snap->tracks)trackIds.insert(track->id);
    struct ChainOwner {std::optional<std::int64_t> track,parentDevice;};
    std::map<std::int64_t,ChainOwner> chainOwner;
    {
        SQLite::Statement clips(db,"SELECT id,track_id FROM clips");
        while(clips.executeStep())clipTrack.emplace(clips.getColumn(0).getInt64(),clips.getColumn(1).getInt64());
        SQLite::Statement devices(db,"SELECT id,chain_id FROM devices");
        while(devices.executeStep())deviceChain.emplace(devices.getColumn(0).getInt64(),devices.getColumn(1).getInt64());
        SQLite::Statement chains(db,"SELECT id,track_id,parent_device_id FROM device_chains");
        while(chains.executeStep()) {
            ChainOwner owner;
            if(!chains.getColumn(1).isNull())owner.track=chains.getColumn(1).getInt64();
            if(!chains.getColumn(2).isNull())owner.parentDevice=chains.getColumn(2).getInt64();
            chainOwner.emplace(chains.getColumn(0).getInt64(),owner);
        }
    }
    const auto deviceTrack=[&](std::int64_t deviceId)->std::optional<std::int64_t> {
        std::set<std::int64_t> visited;
        for(;;) {
            const auto device=deviceChain.find(deviceId);if(device==deviceChain.end())return {};
            if(!visited.insert(device->second).second)return {};
            const auto chain=chainOwner.find(device->second);if(chain==chainOwner.end())return {};
            const auto& owner=chain->second;
            if(owner.track && !owner.parentDevice)return owner.track;
            if(owner.track || !owner.parentDevice)return {};
            deviceId=*owner.parentDevice;
        }
    };
    std::map<std::int64_t,std::shared_ptr<const RemarkNode>> previousRemarks;
    for(const auto& remark:previous.remarks)previousRemarks.emplace(remark->id,remark);
    {
        SQLite::Statement query(db,"SELECT id,target_kind,target_id,param_id,author,actor_detail,text,created_utc,resolved FROM remarks ORDER BY id");
        while(query.executeStep()) {
            RemarkNode remark;remark.id=query.getColumn(0).getInt64();remark.targetKind=query.getColumn(1).getString();
            remark.targetId=query.getColumn(2).getInt64();if(!query.getColumn(3).isNull())remark.paramId=query.getColumn(3).getString();
            remark.author=query.getColumn(4).getString();remark.actorDetail=query.getColumn(5).getString();remark.text=query.getColumn(6).getString();
            remark.createdUtc=query.getColumn(7).getInt64();remark.resolved=query.getColumn(8).getInt()!=0;
            if(remark.targetKind=="track")remark.trackId=remark.targetId;
            else if(remark.targetKind=="clip") {
                const auto owner=clipTrack.find(remark.targetId);if(owner!=clipTrack.end())remark.trackId=owner->second;
            }else if(remark.targetKind=="device")remark.trackId=deviceTrack(remark.targetId);
            if(remark.trackId && !trackIds.contains(*remark.trackId))remark.trackId.reset();
            remark.anchorMissing=!remark.trackId;
            const auto old=previousRemarks.find(remark.id);
            if(old!=previousRemarks.end() && *old->second==remark)snap->remarks.push_back(old->second);
            else snap->remarks.push_back(std::make_shared<const RemarkNode>(std::move(remark)));
        }
    }
    }
    if (transaction)
        transaction->commit();
    // State bytes are immutable: decode only a changed state hash. Ordinary
    // edits reuse its metadata and check only the small pool row and locator.
    std::map<std::pair<std::int64_t,std::int32_t>,std::shared_ptr<const SampleSlotNode>> previousSlots;
    for(const auto& slot:previous.sampleSlots)previousSlots[{slot->deviceId,slot->slot}]=slot;
    SQLite::Statement slots(db,"SELECT s.device_id,s.stream_role,s.state_hash,p.uid,s.format_hint FROM plugin_state s "
        "JOIN devices d ON d.id=s.device_id JOIN plugin_refs p ON p.id=d.plugin_ref_id "
        "WHERE p.format='internal' AND s.stream_role LIKE 'sample:%' "
        "ORDER BY s.device_id,CAST(substr(s.stream_role,8) AS INTEGER),s.stream_role");
    // DEV-21: a slot is any one the device declares (the Sampler declares 32),
    // named as it is declared. Parsed once per device kind per rebuild.
    std::map<std::string,device::PdDeclarations> declared;
    while(slots.executeStep()) {
        SampleSlotNode node;node.deviceId=slots.getColumn(0).getInt64();node.stateHash=slots.getColumn(2).getString();
        try {
            const auto role=slots.getColumn(1).getString();
            const auto uid=slots.getColumn(3).getString();
            auto found=declared.find(uid);
            if(found==declared.end()) {
                found=declared.emplace(uid,device::parsePdDeclarations(builtinDeclarations(uid))).first;
            }
            std::int32_t slot=0;
            const auto digits=role.substr(7);
            if(digits.empty() || digits.size()>9 || digits.front()=='0' ||
               !std::all_of(digits.begin(),digits.end(),[](char c){return c>='0' && c<='9';})) {
                throw std::runtime_error("unknown built-in sample role");
            }
            slot=static_cast<std::int32_t>(std::stol(digits));
            const auto& samples=found->second.samples;
            const auto declaration=std::find_if(samples.begin(),samples.end(),[&](const auto& d){return d.id==slot;});
            if(declaration!=samples.end()) {
                node.slot=slot;node.name=declaration->name;
            } else if(samples.empty() && slot==1) {
                // A build that cannot read the declarations keeps the one slot it always had.
                node.slot=1;node.name="Impulse";
            } else {
                throw std::runtime_error("unknown built-in sample role");
            }
            const auto old=previousSlots.find({node.deviceId,node.slot});
            if(old!=previousSlots.end() && old->second->stateHash==node.stateHash && old->second->problem.empty())node=*old->second;
            else {
                SQLite::Statement size(db,"SELECT length(data) FROM state_blobs WHERE hash_blake3=?");size.bind(1,node.stateHash);
                if(!size.executeStep() || size.getColumn(0).getInt64()<=0 || size.getColumn(0).getInt64()>40LL*1024*1024)
                    throw std::runtime_error("sample state is missing or too large");
                const auto bytes=store.getStateBlob(node.stateHash);
                if(!bytes || bytes->empty() || bytes->size()>40u*1024u*1024u)throw std::runtime_error("sample state is missing or too large");
                const auto value=json_reader::fromCbor(*bytes);const auto info=device::inspectBuiltinSample(value);
                if(info.uid!=slots.getColumn(3).getString())throw std::runtime_error("sample state device UID differs");
                node.uid=info.uid;node.empty=info.empty;node.mediaHash=info.mediaHash;node.hasDerivedState=!info.empty && value.contains("derived");
                if (node.hasDerivedState && info.uid == "org.adidaw.builtin.color-cab")
                    node.colorCabResponse = colorCabResponse(value);
                node.colorCabOptions=info.colorCabOptions;

            }
            if(node.uid!=slots.getColumn(3).getString())throw std::runtime_error("sample state device UID differs");
            node.mediaId.reset();node.fileName.clear();node.missing=false;node.filePresent=false;
            if(!node.empty && node.problem.empty()) {
                const bool embedded = slots.getColumn(4).getString() == device::kPresetSampleStateHint;
                SQLite::Statement media(db,"SELECT id,rel_path,abs_path_hint,missing,orig_name FROM media_files WHERE hash_blake3=?");media.bind(1,node.mediaHash);
                if(media.executeStep()) {
                    node.mediaId=media.getColumn(0).getInt64();
                    node.fileName=media.getColumn(4).getString();
                    if(media.getColumn(3).getInt()==0 && !probeMediaFiles)node.filePresent=true;
                    else if(media.getColumn(3).getInt()==0) {
                        std::error_code ec;bool present=false;
                        const auto folder = media::projectFolder(store);
                        const bool folderIsNetwork = media::isProjectNetworkLocation(folder);
                        const std::string relRaw = media.getColumn(1).isNull() ? std::string{} : media.getColumn(1).getString();
                        const std::string hintRaw = media.getColumn(2).isNull() ? std::string{} : media.getColumn(2).getString();
                        const auto relative = relRaw.empty() ? std::filesystem::path{} : media::pathFromUtf8(relRaw);
                        const auto hint = hintRaw.empty() ? std::filesystem::path{} : media::pathFromUtf8(hintRaw);
                        if(!relRaw.empty() && !folderIsNetwork &&
                           !media::isDevicePath(relRaw) && !media::isDriveRelativePath(relRaw) &&
                           !media::isUncPath(relRaw) && !media::isAbsolutePathText(relRaw, relative) &&
                           !media::hasParentComponent(relRaw)) {
                            const auto localCand = folder / relative;
                            std::string pathErr;
                            if(media::pathAllowedFromProject(folder, localCand, relRaw, pathErr))
                                present = std::filesystem::is_regular_file(localCand, ec);
                        }
                        if(!present) {
                            std::string resolveErr;
                            const auto resolved = media::resolvePlaybackMedia(folder, relative, hint,
                                node.fileName, node.mediaHash, resolveErr);
                            if(!resolved.empty())
                                present = std::filesystem::is_regular_file(resolved, ec);
                        }
                        node.filePresent=present;
                    }
                    if (node.filePresent && node.fileName.empty()) {
                        for (const int pathColumn : {1, 2}) {
                            if (media.getColumn(pathColumn).isNull()) continue;
                            node.fileName = media::pathUtf8(media::pathFromUtf8(media.getColumn(pathColumn).getString()).filename());
                            if (!node.fileName.empty()) break;
                        }
                    }
                }
                node.missing=!node.filePresent && !embedded;
            }
        }catch(const SQLite::Exception&){throw;}
        catch(const std::exception& exception){node.problem=exception.what();node.missing=true;}
        const auto old=previousSlots.find({node.deviceId,node.slot});
        if(old!=previousSlots.end() && *old->second==node)snap->sampleSlots.push_back(old->second);
        else snap->sampleSlots.push_back(std::make_shared<const SampleSlotNode>(std::move(node)));
    }
    return snap;
}

std::shared_ptr<const Snapshot> SnapshotBuilder::withMidiClipNotes(const Store& store,
        const std::shared_ptr<const Snapshot>& previous,std::int64_t clipId) {
    if (!previous) return {};
    for (std::size_t trackIndex = 0; trackIndex < previous->tracks.size(); ++trackIndex) {
        const auto& track = previous->tracks[trackIndex];
        for (const bool take : {false,true}) {
            const auto& clips = take ? track->takeClips : track->clips;
            const auto at = std::find_if(clips.begin(), clips.end(), [&](const auto& clip) { return clip->id == clipId; });
            if (at == clips.end()) continue;
            const auto& before = (*at)->midiPreview;
            if (!before) return {};
            SQLite::Statement notes(store.db(), "SELECT data FROM event_streams WHERE clip_id=? AND stream_kind='notes' "
                                                "AND channel IS NULL AND controller IS NULL ORDER BY id LIMIT 1");
            notes.bind(1, clipId);
            auto preview = notes.executeStep() ? readMidiBars(notes.getColumn(0)) : MidiClipPreview{};
            preview.startMarker = before->startMarker;
            preview.loopStart = before->loopStart;
            preview.loopLength = before->loopLength;
            if (*before == preview) return previous;
            auto refreshed = std::make_shared<Snapshot>(*previous);
            auto targetTrack = std::make_shared<TrackNode>(*track);
            auto targetClip = std::make_shared<ClipNode>(**at);
            targetClip->midiPreview = std::make_shared<const MidiClipPreview>(std::move(preview));
            auto& targetClips = take ? targetTrack->takeClips : targetTrack->clips;
            targetClips[static_cast<std::size_t>(at - clips.begin())] = std::move(targetClip);
            refreshed->tracks[trackIndex] = std::move(targetTrack);
            return refreshed;
        }
    }
    return {};
}

std::size_t SnapshotBuilder::sharedNodeCount(const Snapshot& a, const Snapshot& b) {
    std::size_t shared = 0;
    if (a.tempo && a.tempo == b.tempo) ++shared;
    for (const auto& ta : a.tracks) {
        for (const auto& tb : b.tracks) {
            if (ta == tb) { ++shared; break; }
        }
        for (const auto* clips : {&ta->clips, &ta->takeClips})
            for (const auto& ca : *clips)
                for (const auto& tb : b.tracks)
                    if (std::find(tb->clips.begin(), tb->clips.end(), ca) != tb->clips.end() ||
                        std::find(tb->takeClips.begin(), tb->takeClips.end(), ca) != tb->takeClips.end()) {
                        ++shared;
                        break;
                    }
    }
    for (const auto& sa : a.sends)
        if (std::find(b.sends.begin(),b.sends.end(),sa)!=b.sends.end())++shared;
    for (const auto& marker : a.markers)
        if (std::find(b.markers.begin(), b.markers.end(), marker) != b.markers.end()) ++shared;
    for (const auto& lane : a.automationLanes) {
        const auto* other = b.findAutomationLane(lane->id);
        if (!other) continue;
        if (other == lane.get()) ++shared;
        for (const auto& envelope : lane->envelopes)
            if (std::find(other->envelopes.begin(), other->envelopes.end(), envelope) != other->envelopes.end()) ++shared;
    }
    for(const auto& remark:a.remarks)
        if(std::find(b.remarks.begin(),b.remarks.end(),remark)!=b.remarks.end())++shared;
    for(const auto& slot:a.sampleSlots)
        if(std::find(b.sampleSlots.begin(),b.sampleSlots.end(),slot)!=b.sampleSlots.end())++shared;
    return shared;
}

}  // namespace adi::engine
