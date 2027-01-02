// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "groove_fixture.hpp"
#include "clip_modulation_fixture.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/clip_fade.hpp"
#include "adi/clip_commands.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_volume.hpp"
#include "adi/clip_modulation.hpp"
#include "adi/controller_maps.hpp"
#include "adi/edit_plan.hpp"
#include "adi/edit_rows.hpp"
#include "adi/edit_time.hpp"
#include "adi/fade_commands.hpp"
#include "adi/blob.hpp"
#include "adi/digest.hpp"
#include "adi/engine/automation.hpp"
#include "adi/engine/midi_clips.hpp"
#include "adi/engine/transport.hpp"
#include "adi/store_rows.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/engine/project_view.hpp"
#include "adi/history.hpp"
#include "adi/history_compaction.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/material_commands.hpp"
#include "adi/note_diff.hpp"
#include "adi/store.hpp"
#include "adi/textproj_store.hpp"
#include "adi/transport_settings.hpp"
#include "adi/warp_commands.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace {
using namespace adi;using namespace adi::engine;
int checks=0,failures=0;
void check(bool ok,const char* what){++checks;if(!ok){++failures;std::printf("FAIL %s\n",what);}}
struct Project {
    test::TempDirectory temporary{"clip_edit","fades"};std::unique_ptr<Store> store;
    Project(){StoreError error{};store=Store::create(temporary.path()/"song.adi",error);if(!store)throw std::runtime_error(toString(error));
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Fades')");
        store->db().exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,21,'audio',0,5765760),(8,21,'midi',0,5765760),(9,21,'audio',0,5765760)");}
    bool fade(Payload value){OpRequest request;request.opType="clip.setFades";request.payload=std::move(value);return OpJournal(*store).commit(request).ok;}
    const ClipNode& clip(const Snapshot& snapshot,std::size_t index=0){return *snapshot.tracks[0]->clips[index];}
};
void pasteGrooveAndModulation() {
    constexpr std::int64_t q = 5765760;
    Project source;
    auto& song = *source.store;
    auto& db = song.db();
    db.exec("DELETE FROM clips WHERE id<>8; UPDATE tracks SET kind='midi'");
    const auto stage = [](SQLite::Database& target) {
        test::applyGrooves(target);
        test::applyClipModulation(target);
    };
    stage(db);
    const auto addGroove = [](SQLite::Database& target, const char* name) {
        const auto data = writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>{});
        SQLite::Statement insert(target, "INSERT INTO groove_pool(id,name,length_ticks,base_ticks,data)"
                                         " VALUES(1,?,5765760,1441440,?)");
        insert.bind(1, name);
        insert.bind(2, data.data(), static_cast<int>(data.size()));
        insert.exec();
    };
    addGroove(db, "Swing");
    db.exec("INSERT INTO clip_grooves VALUES(8,1)");
    const auto clip = clip_edit::copyClip(song, 8, 48000);
    const auto range = clip_edit::copyRange(song, {{21}, {0,0}, {0,q}}, edit_plan::Options{});
    const auto time = clip_edit::copyTime(song, 0, q, 48000);
    check(clip.ok && range.ok && time.ok, "SC-228: capture groove in all three clipboards");
    const auto pastes = [](Store& dest, const clip_edit::PreparedEdit& edit) {
        if (!edit.ok) { std::printf("paste: %s\n", edit.error.c_str()); return false; }
        const auto applied = clip_edit::commitPrepared(dest, edit);
        if (!applied.ok) std::printf("paste: %s\n", applied.error.c_str());
        return applied.ok;
    };
    check(pastes(song, clip_edit::preparePaste(song, clip, 10, 21, {0,q}, 48000)) &&
              db.execAndGet("SELECT count(*) FROM clip_grooves").getInt() == 2 && History(song).undo().ok,
          "SC-228: a live local assignment survives Paste and Undo");
    for (int mode = 0; mode < 3; ++mode) {
        Project destination;
        auto& other = *destination.store;
        auto& target = other.db();
        target.exec("DELETE FROM clips; UPDATE tracks SET kind='midi'");
        if (mode) stage(target);
        if (mode == 2) addGroove(target, "Different");
        const auto paste = clip_edit::preparePaste(other, clip, 10, 21, {0,q}, 48000);
        check(pastes(other, paste) && paste.notice.find("groove") != std::string::npos &&
                  (!mode || target.execAndGet("SELECT count(*) FROM clip_grooves").getInt() == 0) &&
                  History(other).undo().ok && History(other).redo().ok,
              "SC-228: foreign groove omitted with notice for absent, empty and colliding pools");
    }
    db.exec("DELETE FROM groove_pool");
    check(pastes(song, clip_edit::preparePaste(song, clip, 10, 21, {0,q}, 48000)) &&
              pastes(song, clip_edit::preparePasteRange(song, range, {21}, {0,2*q}, edit_plan::Options{})) &&
              pastes(song, clip_edit::preparePasteRange(song, range, {21}, {0,3*q}, 48000, true)) &&
              pastes(song, clip_edit::preparePasteTime(song, time, 4*q, 48000)) &&
              db.execAndGet("SELECT count(*) FROM clip_grooves").getInt() == 0,
          "SC-228: removing a groove after Copy permits clip, range, insert and time paste");
    Project audioProject;
    auto& original = *audioProject.store;
    test::applyClipModulation(original.db());
    clip_edit::ImportOptions options;
    options.source = audioProject.temporary.path() / "modulated.wav";
    options.track = 21;
    options.clipId = 19;
    options.mediaId = 90;
    options.at = {0,q};
    {
        std::array<float, 1024> tone{};
        adi::audio::WavWriter writer(options.source, 48000, 1, adi::audio::WavFormat::Float32);
        writer.write(tone.data(), static_cast<std::uint32_t>(tone.size()));
        writer.close();
    }
    auto imported = clip_edit::prepareImportAudio(original, options, 48000);
    check(clip_edit::commitMaterial(original, imported).ok, "SC-217: import the clip with an envelope");
    const std::array<AutomationPoint,2> points{{{0,.5,0,1,0,0,1},{q,1,0,1,0,0,2}}};
    const auto bytes = writeStream<AutomationPoint>(FourCC::Automation, points);
    SQLite::Statement lane(original.db(), "INSERT INTO clip_modulation(id,clip_id,lane,domain,data,end_ticks,loop_len_ticks)"
                                         " VALUES(1,19,'gain','ratio',?,5765760,5765760)");
    lane.bind(1, bytes.data(), static_cast<int>(bytes.size()));
    lane.exec();
    const auto copied = clip_edit::copyClip(original, 19, 48000);
    for (bool supported : {false, true}) {
        Project destination;
        auto& other = *destination.store;
        if (supported) test::applyClipModulation(other.db());
        const auto edit = clip_edit::preparePaste(other, copied, 20, 21, {0,2*q}, 48000);
        check(pastes(other, edit) && (supported ?
                  other.db().execAndGet("SELECT count(*) FROM clip_modulation WHERE clip_id=20").getInt() == 1 :
                  edit.notice.find("modulation") != std::string::npos),
              "SC-217: paste audio with its envelope where supported and report its omission otherwise");
    }
}
void clipModulationEdits() {
    constexpr std::int64_t q = 5765760;
    // Unlinked clip envelopes advance in song time across Split, Delete Range and left-edge Trim.
    {
        Project modProject;
        auto& store = *modProject.store;
        auto& db = store.db();
        test::applyClipModulation(db);
        const auto wav = modProject.temporary.path() / "unlinked.wav";
        std::vector<float> samples(96000, 0.25f);
        {
            adi::audio::WavWriter writer(wav, 48000, 1, adi::audio::WavFormat::Float32);
            writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
            writer.close();
        }
        clip_edit::ImportOptions imp;
        imp.source = wav;
        imp.track = 21;
        imp.clipId = 19;
        imp.mediaId = 91;
        imp.at = {0, 0};
        auto imported = clip_edit::prepareImportAudio(store, imp, 48000);
        check(clip_edit::commitMaterial(store, imported).ok, "unlinked modulation fixture import");
        const auto map = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {96000, 4 * q}}, 96000);
        db.exec("UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=" + std::to_string(4 * q) +
                ",pos_ns=NULL,length_ns=NULL WHERE id=19");
        SQLite::Statement warp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='beats',warp_markers=? WHERE clip_id=19");
        warp.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
        warp.exec();
        const auto addLane = [&](clip_mod::Lane laneId, bool loop, std::int64_t endTicks, std::int64_t loopLen,
                                 std::vector<AutomationPoint> pts) {
            clip_mod::Envelope e;
            e.linked = false;
            e.loop = loop;
            e.start = 0;
            e.end = endTicks;
            e.loopStart = 0;
            e.length = loopLen;
            e.points = std::move(pts);
            OpRequest req;
            req.opType = "audioClip.setEnvelope";
            req.payload = clip_mod::edit(19, laneId, e);
            check(OpJournal(store).commit(req).ok, "seed unlinked clip modulation lane");
        };
        addLane(clip_mod::Gain, false, 4 * q, 4 * q, {{0, 0.0, 0, 1, 0, 0, 1}, {4 * q, 1.0, 0, 1, 0, 0, 2}});
        addLane(clip_mod::Transpose, true, 4 * q, q, {{0, 0.0, 0, 1, 0, 0, 1}, {q, 12.0, 0, 1, 0, 0, 2}});
        addLane(clip_mod::Offset, false, q, q, {{0, -4.0, 0, 1, 0, 0, 1}, {q, 6.0, 0, 1, 0, 0, 2}});
        const auto before = digestProject(store).text;
        const auto cutAt = 2 * q + q / 2;
        const auto split = clip_edit::prepareSplit(store, 19, 20, {0, cutAt}, 48000);
        check(split.ok && clip_edit::commitPrepared(store, split).ok, "split clip with unlinked modulation");
        const auto leftLanes = clip_mod::read(db, 19).at(19);
        const auto rightLanes = clip_mod::read(db, 20).at(20);
        check(leftLanes[clip_mod::Gain].start == 0 && rightLanes[clip_mod::Gain].start == cutAt &&
                  rightLanes[clip_mod::Gain].end == 4 * q,
              "split advances non-looping unlinked Gain start_ticks on the right piece");
        check(rightLanes[clip_mod::Transpose].start == q / 2 && rightLanes[clip_mod::Transpose].loop,
              "split wraps looping unlinked Transpose start_ticks modulo its loop length");
        check(rightLanes[clip_mod::Offset].start == q - 1 && rightLanes[clip_mod::Offset].end == q &&
                  rightLanes[clip_mod::Offset].points.size() == 1 &&
                  std::abs(rightLanes[clip_mod::Offset].points.front().value - 6.0) < 1e-9,
              "split past a non-looping unlinked envelope end holds its final value");
        History history(store);
        check(history.undo().ok && digestProject(store).text == before && history.redo().ok &&
                  clip_mod::read(db, 20).at(20)[clip_mod::Gain].start == cutAt,
              "Undo and Redo preserve unlinked clip modulation across split");
        check(history.undo().ok, "return to the unsplit clip before Delete Range");
        const auto del = clip_edit::prepareDeleteRange(store, {{21}, {0, 0}, {0, cutAt}}, 48000);
        check(del.ok && clip_edit::commitPrepared(store, del).ok &&
                  clip_mod::read(db, 19).at(19)[clip_mod::Gain].start == cutAt &&
                  clip_mod::read(db, 19).at(19)[clip_mod::Transpose].start == q / 2 &&
                  clip_mod::read(db, 19).at(19)[clip_mod::Offset].start == q - 1,
              "Delete Range persists advanced unlinked modulation on the surviving left-trimmed clip");
        check(history.undo().ok && digestProject(store).text == before,
              "Undo restores original unlinked modulation after Delete Range");
        const auto trim = edit_plan::prepareTrim(
            store, edit_plan::materialScope(std::array<std::int64_t, 1>{21}, edit_plan::PlacementClock::Ticks, {0, 4 * q}),
            {19, {0, cutAt}}, edit_plan::Options{48000.0, {}});
        check(trim.ok && clip_edit::commitPrepared(store, trim).ok &&
                  clip_mod::read(db, 19).at(19)[clip_mod::Gain].start == cutAt &&
                  clip_mod::read(db, 19).at(19)[clip_mod::Transpose].start == q / 2,
              "left-edge prepareTrim advances unlinked clip modulation");
        check(history.undo().ok && digestProject(store).text == before,
              "Undo restores original unlinked modulation after prepareTrim");
    }
    // Reversing a warped audio clip mirrors linked clip_modulation envelopes across the Warp span.
    {
        Project revMod;
        auto& store = *revMod.store;
        auto& db = store.db();
        test::applyClipModulation(db);
        const auto wav = revMod.temporary.path() / "reverse-mod.wav";
        std::vector<float> samples(96000, 0.25f);
        {
            adi::audio::WavWriter writer(wav, 48000, 1, adi::audio::WavFormat::Float32);
            writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
            writer.close();
        }
        clip_edit::ImportOptions imp;
        imp.source = wav;
        imp.track = 21;
        imp.clipId = 19;
        imp.mediaId = 91;
        imp.at = {0, 0};
        auto imported = clip_edit::prepareImportAudio(store, imp, 48000);
        check(clip_edit::commitMaterial(store, imported).ok, "reverse linked modulation fixture import");
        const auto map = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {96000, 4 * q}}, 96000);
        db.exec("UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=" + std::to_string(4 * q) +
                ",pos_ns=NULL,length_ns=NULL WHERE id=19");
        SQLite::Statement warp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='beats',warp_markers=? WHERE clip_id=19");
        warp.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
        warp.exec();
        clip_mod::Envelope linked;
        linked.linked = true;
        linked.end = 4 * q;
        linked.length = 4 * q;
        linked.points = {{0, 0.2, 0, 0, 0, 0, 1}, {q, 0.5, 0, 1, 0, 0, 2}, {3 * q, 1.0, 0, 0, 0, 0, 3}};
        clip_mod::Envelope unlinked;
        unlinked.linked = false;
        unlinked.end = 4 * q;
        unlinked.length = 4 * q;
        unlinked.points = {{0, 0.0, 0, 1, 0, 0, 1}, {4 * q, 12.0, 0, 1, 0, 0, 2}};
        OpRequest setGain;
        setGain.opType = "audioClip.setEnvelope";
        setGain.payload = clip_mod::edit(19, clip_mod::Gain, linked);
        OpRequest setPitch;
        setPitch.opType = "audioClip.setEnvelope";
        setPitch.payload = clip_mod::edit(19, clip_mod::Transpose, unlinked);
        check(OpJournal(store).commit(setGain).ok && OpJournal(store).commit(setPitch).ok,
              "seed linked and unlinked modulation lanes for Reverse");
        const auto before = digestProject(store).text;
        const std::array<std::int64_t, 1> clipId{19};
        const auto rev = clip_edit::prepareReverse(store, clipId, {}, 48000);
        check(rev.ok && clip_edit::commitPrepared(store, rev).ok, "reverse warped clip with linked modulation");
        const auto afterLanes = clip_mod::read(db, 19).at(19);
        const auto& revGain = afterLanes[clip_mod::Gain];
        const auto& revPitch = afterLanes[clip_mod::Transpose];
        check(std::abs(revGain.at(static_cast<double>(q / 2)) - 1.0) < 1e-9 &&
                  std::abs(revGain.at(static_cast<double>(2 * q)) - 0.75) < 1e-9 &&
                  std::abs(revGain.at(static_cast<double>(3 * q + q / 2)) - 0.2) < 1e-9 &&
                  std::abs(revPitch.at(static_cast<double>(q)) - 3.0) < 1e-9,
              "Reverse mirrors linked clip modulation across the Warp span and leaves unlinked lanes intact");
        const auto revAgain = clip_edit::prepareReverse(store, clipId, {}, 48000);
        check(revAgain.ok && clip_edit::commitPrepared(store, revAgain).ok,
              "reversing a second time commits cleanly");
        const auto backGain = clip_mod::read(db, 19).at(19)[clip_mod::Gain];
        check(std::abs(backGain.at(static_cast<double>(q / 2)) - 0.2) < 1e-9 &&
                  std::abs(backGain.at(static_cast<double>(2 * q)) - 0.75) < 1e-9 &&
                  std::abs(backGain.at(static_cast<double>(3 * q + q / 2)) - 1.0) < 1e-9,
              "reversing twice restores the original linked clip modulation curve");
        History history(store);
        check(history.undo().ok && history.undo().ok && digestProject(store).text == before,
              "Undo restores original linked clip modulation after Reverse");
    }
}
void authoredManualFadeShapes() {
    constexpr std::int64_t quarter=5765760;
    Project fixture;
    auto& store=*fixture.store;
    auto& db=store.db();
    db.exec("INSERT INTO media_files(id,hash_blake3,sample_rate,frames) VALUES(70,'fade-shapes',48000,48000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,70,48000)");
    const engine::FadeShape authored{{0,0,0}, {0.2,0.08,-0.9}, {0.4,0.5,0.5},
                                     {0.8,0.7,-0.25}, {1,1,0}};
    if(!fixture.fade({{"id",7},{"in",{{"ticks",quarter/2},{"startTicks",quarter/8}}},
                                  {"out",{{"ticks",quarter/8}}}}))
        throw std::runtime_error("prepare fixture fade handles");
    const auto pin=[&] {
        return db.execAndGet("SELECT in_begin_ns FROM clip_playback_details WHERE clip_id=7").getInt64();
    };
    const auto oldPin=pin();
    const auto before=SnapshotBuilder::fromStore(store);
    History history(store);
    check(fixture.fade({{"id",7},{"in",{{"shape",clip_fade_shapes::payload(authored)}}}}) &&
          pin()==oldPin && clip_fade_shapes::read(db,7)[0]==authored,
          "authoring several fade points preserves the existing source clock and handles");
    const auto withShape=SnapshotBuilder::fromStore(store,*before);
    check(fixture.clip(*withShape).manualFadeShapes && (*fixture.clip(*withShape).manualFadeShapes)[0]==authored &&
          fixture.clip(*withShape).fadeInHandles==fixture.clip(*before).fadeInHandles &&
          history.undo().ok && clip_fade_shapes::read(db,7)[0].empty() &&
          history.redo().ok && pin()==oldPin && clip_fade_shapes::read(db,7)[0]==authored,
          "the snapshot publishes custom fade points with exact Undo and Redo");
    // A pure curve/tension bend (without ticks, startTicks, source, or shape) must keep pinned fade clocks.
    {
        Project bendFixture;
        auto& bstore=*bendFixture.store;
        auto& bdb=bstore.db();
        bdb.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0);"
                 "INSERT INTO media_files(id,hash_blake3,sample_rate,frames) VALUES(71,'bend-pin',48000,192000);"
                 "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,71,192000);"
                 "UPDATE clips SET length_ticks=4*5765760 WHERE id=7");
        check(bendFixture.fade({{"id",7},{"in",{{"ticks",2*quarter},{"source",{{"base",1},{"begin",0},{"end",1000000000}}}}}}),
              "pin a 1.0 s fade-in at 120 BPM");
        bdb.exec("UPDATE tempo_map SET bpm=240 WHERE pos_ticks=0");
        const auto beforeBend=SnapshotBuilder::fromStore(bstore);
        check(bendFixture.clip(*beforeBend).fadeInHandles==ClipFadeHandles{0,4*quarter},
              "pinned fade expands to 4 beats at 240 BPM before curve bend");
        check(bendFixture.fade({{"id",7},{"in",{{"curve",5},{"tension",0.4}}}}),
              "bend fade curve with curve and tension only");
        const auto afterBend=SnapshotBuilder::fromStore(bstore);
        check(bdb.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND in_begin_ns=0 AND in_end_ns=1000000000").getInt()==1 &&
              bendFixture.clip(*afterBend).fadeInHandles==ClipFadeHandles{0,4*quarter} &&
              bendFixture.clip(*afterBend).fadeInTension==0.4,
              "curve/tension-only fade bend preserves pinned source nanoseconds and 4-beat handle length");
        check(History(bstore).undo().ok &&
              bdb.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND in_begin_ns=0 AND in_end_ns=1000000000").getInt()==1 &&
              !bendFixture.clip(*SnapshotBuilder::fromStore(bstore)).fadeInTension,
              "undoing the bend restores prior tension while keeping the pinned source clock");
    }
    auto bent=authored;
    bent[1].tension=0.9;
    const std::array<std::int64_t,1> selected{7};
    clip_edit::FadeChange bend;
    bend.in.emplace().shape=bent;
    const auto shaped=clip_edit::prepareSetFades(store,selected,bend);
    check(shaped.ok && clip_edit::commitPrepared(store,shaped).ok && pin()==oldPin &&
          clip_fade_shapes::read(db,7)[0]==bent &&
          engine::clipFadeShape(0.3,1,{},bent)<engine::clipFadeShape(0.3,1,{},authored) &&
          engine::clipFadeShape(0.4,1,{},bent)==0.5,
          "bending one segment changes its ramp between anchors and leaves endpoints and handles in place");
    auto invalid=bent;
    invalid[2].position=invalid[1].position;
    const auto head=OpJournal(store).headSeq();
    check(!fixture.fade({{"id",7},{"in",{{"shape",clip_fade_shapes::payload(authored)}}},
                                  {"out",{{"shape",clip_fade_shapes::payload(invalid)}}}}) &&
          OpJournal(store).headSeq()==head && clip_fade_shapes::read(db,7)[0]==bent,
          "duplicate points refuse the whole two-sided fade edit");
    const std::array<std::int64_t,1> other{9};
    const auto copy=clip_edit::copyFades(store,7);
    const auto paste=clip_edit::preparePasteFades(store,other,copy);
    check(copy.ok && paste.ok && clip_edit::commitPrepared(store,paste).ok &&
          clip_fade_shapes::read(db,9)[0]==bent && history.undo().ok,
          "Copy and Paste Fades preserve normalized custom points in one edit");
    const auto split=clip_edit::prepareSplit(store,7,18,{0,quarter/4},48000);
    check(split.ok && clip_edit::commitPrepared(store,split).ok &&
          clip_fade_shapes::read(db,7)[0]==bent && clip_fade_shapes::read(db,18)[0]==bent &&
          history.undo().ok && clip_fade_shapes::read(db,18)[0].empty(),
          "splitting within a custom fade keeps its original ramp on both source-clock pieces");
    const auto removed=clip_edit::prepareRemoveFades(store,selected,clip_edit::FadeEdge::In);
    check(removed.ok && clip_edit::commitPrepared(store,removed).ok && clip_fade_shapes::read(db,7)[0].empty() &&
          db.execAndGet("SELECT fade_out_ticks FROM clips WHERE id=7").getInt64()==quarter/8 &&
          history.undo().ok && clip_fade_shapes::read(db,7)[0]==bent,
          "Remove Fade In clears only that side and its custom ramp, which Undo restores");
}
void authoredClipVolumeEnvelope() {
    using namespace clip_volume;
    constexpr std::int64_t quarter = 5765760;
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    OpJournal journal(store);
    History history(store);
    const Envelope shape{{500, -24, 0.8}, {48500, 12}};
    {
        // A writable project always has the table since schema 1.24. A file that
        // lost it by another hand reads unit gain and refuses the write.
        Project damaged;
        damaged.store->db().exec("DROP TABLE clip_volume_envelopes");
        const auto refused = OpJournal(*damaged.store).commit(set(7, shape));
        check(readProject(*damaged.store).empty() && gain(read(*damaged.store, 7), 800) == 1.0 && !refused.ok &&
                  refused.error.find("does not support clip volume envelopes") != std::string::npos,
              "a file without the clip volume table reads unit gain and refuses the write");
    }
    check(db.tableExists(clip_volume::kTable) && readProject(store).empty() && gain(read(store, 7), 800) == 1.0,
          "a new project has the clip volume table and no curve");
    db.exec("INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
            "VALUES(70,'clip-volume-source','source.wav',48000,1,49000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,70,500,48000);"
            "INSERT INTO tracks(id,kind,name) VALUES(22,'audio','Unrelated'),(90,'master','Main');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(10,22,'audio',0,5765760);"
            "INSERT INTO extensions(id,ns,key) VALUES(40,'example.unrelated','data')");
    const auto markerCount = [&] {
        return db.execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.clip-volume' "
                             "AND key='envelopes' AND criticality='essential'").getInt();
    };
    const auto state = [&] { return history_detail::checkpointState(store); };
    const auto initial = state();
    auto invalidShape = shape;
    invalidShape[1].db = 12.1;
    const std::array invalidBatch{set(7, shape), set(10, invalidShape)};
    check(!journal.commit(invalidBatch).ok && !journal.commit(set(8, shape)).ok &&
              readProject(store).empty() && markerCount() == 0 && state() == initial,
          "a malformed envelope or non-audio target leaves the whole edit and marker unchanged");
    freeze::FingerprintSpec spec;
    spec.root = 21;
    const auto withoutVolume = freeze::fingerprint(store, spec).hash;
    const std::array editBoth{set(7, shape), set(10, shape)};
    const auto edited = journal.commit(editBoth);
    check(edited.ok && read(store, 7) == shape && readProject(store).size() == 2 &&
              markerCount() == 1 && store.essentialExtensionProblem().empty() &&
              freeze::fingerprint(store, spec).hash != withoutVolume,
          "a batch persists both source curves, one essential marker, and audible freeze provenance");
    if (!edited.ok) throw std::runtime_error(edited.error);
    const auto recorded = state();
    check(history.undo().ok && state() == initial && markerCount() == 0 &&
              history.redo().ok && state() == recorded,
          "one Undo and Redo round-trip both envelopes and the derived marker exactly");
    {
        SQLite::Transaction restore(db);
        history_detail::installCheckpoint(store, recorded);
        restore.commit();
    }
    check(state() == recorded && markerCount() == 1,
          "history checkpoint restores the original marker once, with its original id");
    check(journal.commit(set(10, {})).ok && markerCount() == 1 && readProject(store).size() == 1,
          "removing an unrelated curve keeps the clip's own volume and project marker");

    const auto duplicate = clip_edit::prepareDuplicate(store, 7, 17, 21, {0, 3*quarter}, 48000);
    check(duplicate.ok && clip_edit::commitPrepared(store, duplicate).ok &&
              read(store, 17) == shape && history.undo().ok && read(store, 17).empty(),
          "ordinary clip duplication gives the copy its own identical envelope");
    OpRequest trim;
    trim.opType = "clip.resize";
    trim.payload = {{"id", 7}, {"pos", 0}, {"length", quarter/2}};
    check(journal.commit(trim).ok && read(store, 7) == shape &&
              history.undo().ok && read(store, 7) == shape,
          "shortening and re-expanding a clip retain its hidden source points");
    const auto split = clip_edit::prepareSplit(store, 7, 18, {0, quarter/2}, 48000);
    const auto divided = clip_edit::commitPrepared(store, split);
    check(split.ok && divided.ok, "audio split journals a boundary knot beside the clip geometry");
    if (!divided.ok) throw std::runtime_error(divided.error);
    const auto first = read(store, 7);
    const auto second = read(store, 18);
    bool same = first.size() == 3 && second == first && std::abs(first[1].sourceFrame - 12500) < 1e-6 &&
                first[0].curveSlice.has_value() && first[1].curveSlice.has_value();
    for (double frame = 500; frame <= 48500; frame += 100.0)
        same = same && std::abs(decibels(shape, frame) - decibels(first, frame)) < 1e-9;
    check(same && history.undo().ok && read(store, 7) == shape && read(store, 18).empty() &&
              history.redo().ok && read(store, 7) == first && read(store, 18) == second,
          "the split preserves the complete bend on both pieces and round-trips via history");
    if (!history.undo().ok) throw std::runtime_error("could not undo fixture split");

    const std::array<std::int64_t, 1> selected{7};
    const auto reverse = clip_edit::prepareReverse(store, selected, {}, 48000);
    check(reverse.ok && clip_edit::commitPrepared(store, reverse).ok && read(store, 7) == shape &&
              db.execAndGet("SELECT reverse FROM audio_clips WHERE clip_id=7").getInt() == 1 &&
              history.undo().ok,
          "Reverse traverses the same physical points with the reversed audio");

    const std::array markers{WarpMarker{0,0}, WarpMarker{24000,quarter/4}, WarpMarker{48000,quarter}};
    const auto map = audio::writeWarpMap(markers, 48000);
    if (!map) throw std::runtime_error("could not prepare fixture Warp map");
    SQLite::Statement fixtureMap(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=? WHERE clip_id=7");
    fixtureMap.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
    fixtureMap.exec();
    const auto stretch = clip_edit::prepareStretchWarpedClip(store, 7, 0, 2*quarter, 48000);
    check(stretch.ok && clip_edit::commitPrepared(store, stretch).ok && read(store, 7) == shape &&
              history.undo().ok && read(store, 7) == shape,
          "stretching a Warp map retains the authored forward physical coordinates");
    const auto warpSplit = clip_edit::prepareSplit(store, 7, 18, {0, quarter/4}, 48000);
    const auto warped = clip_edit::commitPrepared(store, warpSplit);
    const auto warpedCurve = read(store, 18);
    check(warpSplit.ok && warped.ok && warpedCurve.size() == 3 && warpedCurve[1].sourceFrame == 24500 &&
              history.undo().ok && read(store, 7) == shape,
          "a Warp split resolves the cut through the nonuniform original marker map");
    OpRequest remove;
    remove.opType = "track.delete";
    remove.payload = {{"id", 21}};
    check(journal.commit(remove).ok && markerCount() == 0 && readProject(store).empty() &&
              history.undo().ok && read(store, 7) == shape && markerCount() == 1,
          "track deletion cascades its owned envelope and Undo restores it and the essential marker");
}
void clipVolumeThroughFirstBeatWarp() {
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    const auto file = project.temporary.path() / "leading.wav";
    constexpr std::size_t leading = 1234;
    std::vector<float> pcm(44100 + leading, 0.0f);
    for (std::size_t beat = 0; beat < 4; ++beat)
        pcm[leading + 11025 * beat] = 1.0f;
    {
        audio::WavWriter writer(file, 44100, 1, audio::WavFormat::Float32);
        writer.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
        writer.close();
    }
    clip_edit::ImportOptions import;
    import.source = file;
    import.track = 21;
    import.clipId = 19;
    import.mediaId = 90;
    import.at = {0, 5765760};
    auto preparedImport = clip_edit::prepareImportAudio(store, import, 48000);
    const auto added = clip_edit::commitMaterial(store, preparedImport);
    if (!added.ok) throw std::runtime_error(added.error);
    const clip_volume::Envelope shape{{0, -18}, {static_cast<double>(leading), -6}, {20000, -12}};
    const auto edited = OpJournal(store).commit(clip_volume::set(19, shape));
    if (!edited.ok) throw std::runtime_error(edited.error);
    clip_edit::WarpOptions warp;
    warp.analysis.tempoHint = 240;
    const auto warped = clip_edit::commitPrepared(store, clip_edit::prepareSetWarp(store, 19, warp, 48000));
    check(warped.ok && db.execAndGet("SELECT src_start_frames FROM audio_clips WHERE clip_id=19").getInt64() ==
              static_cast<std::int64_t>(leading) && clip_volume::read(store, 19) == shape &&
              clip_volume::decibels(clip_volume::read(store, 19), static_cast<double>(leading)) == -6.0 &&
              History(store).undo().ok && clip_volume::read(store, 19) == shape,
          "Auto-Warp's first-beat trim keeps both the first audible knot and hidden leading point at their file frames");
}
void selectedClipVolumeLevelMove() {
    using namespace clip_volume;
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    db.exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(5765760,60,0);"
            "INSERT INTO media_files(id,hash_blake3,sample_rate,frames) VALUES(70,'level-move',48000,49000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,70,500,48000),(9,70,1000,48000);"
            "UPDATE clips SET fade_in_ticks=200,fade_out_ticks=500 WHERE id=7;"
            "UPDATE clips SET pos_ticks=5765760 WHERE id=9;"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(11,21,'audio',1,500000000,1000);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(12,21,'audio',11531520,1000)");
    Envelope bent{{500, -18, 0.7}, {20500, 2}};
    if (!subdivide(bent, 10500)) throw std::runtime_error("could not prepare a fixture bend");
    const Envelope wide{{50, -149, -0.75}, {510, 10}};
    const std::array original{set(7, bent), set(11, wide)};
    OpJournal journal(store);
    History history(store);
    if (!journal.commit(original).ok) throw std::runtime_error("could not author fixture clip curves");

    const std::array<std::int64_t, 4> audio{9, 7, 11, 9};
    const auto move = clip_edit::prepareVolumeLevelMove(store, audio, 6);
    const auto moved = clip_edit::commitPrepared(store, move);
    const auto bentUp = read(store, 7);
    const auto clamped = read(store, 11);
    const auto unityUp = read(store, 9);
    check(moved.ok && move.requests.size() == 3 && bentUp.size() == bent.size() &&
              bentUp[0].curveSlice.has_value() && bentUp[1].curveSlice.has_value() &&
              std::abs(decibels(bentUp, 8200) - (decibels(bent, 8200) + 6.0)) < 1e-9 &&
              unityUp == Envelope{{1000, 6}} && clamped.size() == 2 && clamped.back().db == kMaxDb &&
              decibels(clamped, 200) < decibels(clamped, 400) && read(store, 12).empty() &&
              db.execAndGet("SELECT fade_in_ticks=200 AND fade_out_ticks=500 FROM clips WHERE id=7").getInt() == 1,
          "a parallel dB move preserves independent curve shapes, bounds, absolute frames, fades and unselected clips");
    if (!moved.ok) throw std::runtime_error(moved.error);
    check(history.undo().ok && read(store, 7) == bent && read(store, 11) == wide && read(store, 9).empty() &&
              history.redo().ok && read(store, 7) == bentUp && read(store, 11) == clamped && read(store, 9) == unityUp,
          "one Undo and Redo restore the full selected volume move");
    if (!history.undo().ok) throw std::runtime_error("could not reset fixture clip volume");

    const std::array<std::int64_t, 4> graded{12, 11, 7, 9};
    const auto gradedMove = clip_edit::prepareVolumeLevelMove(store, graded, -12, true);
    const auto gradedResult = clip_edit::commitPrepared(store, gradedMove);
    check(gradedResult.ok && read(store, 7) == bent && read(store, 9) == Envelope{{1000, -4}} &&
              read(store, 12) == Envelope{{0, -12}} && decibels(read(store, 11), 510) == 6.0 &&
              decibels(read(store, 11), 50) == kMinDb &&
              history.undo().ok && read(store, 7) == bent && read(store, 9).empty() &&
              read(store, 11) == wide && read(store, 12).empty(),
          "Shift uses elapsed project time across tempo changes and gives tied musical and linear starts the same delta");
    const auto stale = clip_edit::prepareVolumeLevelMove(store, audio, 1);
    const Envelope ceiling{{0, kMaxDb}};
    if (!journal.commit(set(12, ceiling)).ok) throw std::runtime_error("could not author fixture volume ceiling");
    const auto head = journal.headSeq();
    const std::array<std::int64_t, 1> ceilingClip{12};
    const auto blocked = clip_edit::prepareVolumeLevelMove(store, ceilingClip, 10);
    const std::array<std::int64_t, 2> invalid{7, 8};
    check(blocked.ok && blocked.requests.empty() && clip_edit::commitPrepared(store, blocked).ok &&
              !clip_edit::prepareVolumeLevelMove(store, invalid, 1).ok &&
              clip_edit::commitPrepared(store, stale).stale && journal.headSeq() == head && read(store, 7) == bent,
          "saturation no-op, stale preparation and non-audio targets leave the history head and other curves unchanged");
}
void copyClipVolumeWindows() {
    using namespace clip_volume;
    Project project;
    auto& store = *project.store;
    store.db().exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(11,21,'audio',0,10000);"
                    "UPDATE clips SET gain_db=-3,fade_in_ticks=200,fade_out_ticks=500 WHERE id=9");
    Envelope original{{50, -30, 0.6}, {125, -12, -0.3}, {325, 0, 0.9}, {475, 6}, {550, 12}};
    if (!subdivide(original, 275)) throw std::runtime_error("could not split the fixture bend");
    OpJournal journal(store);
    const Envelope former{{900, -5}};
    const std::array initial{set(7, original), set(9, former)};
    if (!journal.commit(initial).ok) throw std::runtime_error("could not author copy fixture curves");

    const CopyWindow source{100, 500, 1000};
    const auto atStart = copy(original, source, {1000, 1150, 500}, CopyMode::FromStart);
    const auto longer = copy(original, source, {1000, 1400, 500}, CopyMode::FromStart);
    const auto fit = copy(original, source, {2100, 1700, 500}, CopyMode::FitToClip);
    bool matches = atStart.droppedPoints == 1 && fit.droppedPoints == 0 && longer.droppedPoints == 0 &&
        atStart.points.size() == 5 && atStart.points.front().sourceFrame == 1000 &&
        atStart.points.back().sourceFrame == 1150 && longer.points.back().sourceFrame == 1200 &&
        fit.points.front().sourceFrame == 1700 && fit.points.back().sourceFrame == 2100;
    for (double frame = 100; frame <= 500; frame += 5) {
        if (frame <= 400) {
            const auto target = 1000 + 0.5 * (frame - 100);
            matches = matches && std::abs(decibels(atStart.points, target) - decibels(original, frame)) < 1e-9;
        }
        const auto reflected = 2100 - (frame - 100);
        matches = matches && std::abs(decibels(fit.points, reflected) - decibels(original, frame)) < 1e-9;
    }
    check(matches, "from-start copy keeps elapsed source distance and counts clipped knots, while fit reflects the complete bent shape");
    const std::array replacements{set(9, atStart.points), set(11, fit.points)};
    const auto pasted = journal.commit(replacements);
    History history(store);
    check(pasted.ok && read(store, 9) == atStart.points && read(store, 11) == fit.points && read(store, 7) == original &&
              store.db().execAndGet("SELECT gain_db=-3 AND fade_in_ticks=200 AND fade_out_ticks=500 FROM clips WHERE id=9").getInt() == 1 &&
              history.undo().ok && read(store, 9) == former && read(store, 11).empty() &&
              history.redo().ok && read(store, 9) == atStart.points && read(store, 11) == fit.points,
          "a single copy batch changes only destination volume envelopes and restores them together in Undo and Redo");
}
// DF-E17(a), ADR-0255 d9. Only the placement planner can clear covered material.
void rawMoveOverlap() {
    Project p;
    auto& db = p.store->db();
    constexpr std::int64_t q = 5765760;
    db.exec("DELETE FROM clips WHERE id<>8; UPDATE tracks SET kind='midi';"
            "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(10,21,'midi',11531520,5765760);"
            "INSERT INTO lanes(id,track_id,ord,name,kind) VALUES(311,21,0,'Take','take');"
            "INSERT INTO clips(id,track_id,lane_id,kind,pos_ticks,length_ticks) VALUES(11,21,311,'midi',5765760,5765760);"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(12,21,'midi',1,2000000000,500000000)");
    OpJournal journal(*p.store);
    History history(*p.store);
    const auto request = [](std::int64_t to) {
        OpRequest op;
        op.opType = "clip.move";
        op.payload = {{"id",8},{"track",21},{"to",to}};
        return op;
    };
    const auto canPlace = [&](std::int64_t to) {
        const std::array moves{edit_plan::Move{8,{21,std::nullopt},{0,to}}};
        return edit_plan::prepareMove(*p.store, moves, {}).ok;
    };
    const auto refused = [&](std::int64_t to) {
        const auto before = digestProject(*p.store).text;
        const auto count = db.execAndGet("SELECT count(*) FROM ops").getInt64();
        const auto result = journal.commit(request(to));
        if (result.ok) (void)history.undo();
        return !result.ok && result.error.find("placement") != std::string::npos &&
               db.execAndGet("SELECT count(*) FROM ops").getInt64() == count && digestProject(*p.store).text == before;
    };
    check(canPlace(2*q) && refused(2*q), "a plain move onto a clip goes through placement or refuses atomically");
    check(canPlace(4*q) && refused(4*q), "a musical move also guards a covered linear clip");
    check(journal.commit(request(q)).ok && history.undo().ok, "touching edges and another lane do not block a move");
    auto keep = request(2*q);
    keep.payload["_keepOverlap"] = true;
    check(journal.commit(keep).ok && db.execAndGet("SELECT count(*) FROM clips WHERE pos_ticks=11531520").getInt()==2 &&
          history.undo().ok && history.redo().ok && history.undo().ok, "Delete Overlaps off keeps both clips through history");
    db.exec("UPDATE tracks SET frozen=1 WHERE id=21");
    check(!canPlace(2*q) && journal.commit(request(2*q)).ok && history.undo().ok, "planner exclusions keep the overlap");
    db.exec("UPDATE tracks SET frozen=0 WHERE id=21");
    check(history.redo().ok && db.execAndGet("SELECT pos_ticks FROM clips WHERE id=8").getInt64()==2*q,
          "Redo preserves an accepted overlap when placement becomes available");
}
void nativePlacement() {
    Project p;
    auto& db = p.store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'audio','Destination');"
            "INSERT INTO lanes(id,track_id,ord,name,kind) VALUES"
            "(301,21,0,'Take','take'),(302,22,0,'Destination Take','take');"
            "DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(5765760,60,0);"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,"
            "pos_ns=250000000,length_ns=200000000,lane_id=301 WHERE id=7");
    const auto native = [&](const char* sql) { return db.execAndGet(sql).getInt64(); };
    OpJournal journal(*p.store);
    History history(*p.store);
    const auto makeRequest = [](const char* type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return request;
    };
    const auto commit = [&](const char* type, Payload payload) {
        return journal.commit(makeRequest(type, std::move(payload)));
    };
    const auto initial = SnapshotBuilder::fromStore(*p.store);
    const auto* track = initial->findTrack(21);
    if (!track) throw std::runtime_error("missing placement fixture track");
    const auto take = std::find_if(track->takeClips.begin(), track->takeClips.end(),
                                   [](const auto& clip) { return clip->id == 7; });
    check(take != track->takeClips.end() && (*take)->laneId == 301 && (*take)->posTicks == 2882880 &&
              (*take)->lengthTicks > 0, "the take row projects linear placement onto its tick clock");
    check(std::none_of(track->clips.begin(), track->clips.end(),
                       [](const auto& clip) { return clip->id == 7; }),
          "projecting the take leaves the main arrangement row free of take material");
    check(commit("clip.move", {{"id", 7}, {"to", 5765760}, {"track", 21}}).ok &&
              native("SELECT pos_ns FROM clips WHERE id=7") == 500000000 &&
              native("SELECT lane_id FROM clips WHERE id=7") == 301,
          "a same-track linear move converts ticks and keeps the take lane");
    const auto oldHead = journal.headSeq();
    check(!commit("clip.move", {{"id", 7}, {"to", 11531520}, {"track", 22}}).ok &&
              journal.headSeq() == oldHead &&
              native("SELECT track_id FROM clips WHERE id=7") == 21 &&
              native("SELECT lane_id FROM clips WHERE id=7") == 301 &&
              native("SELECT pos_ns FROM clips WHERE id=7") == 500000000,
          "a raw cross-track move of a take refuses without editing or journalling");
    const std::array moveBatch{
        makeRequest("clip.setLane", {{"id", 7}, {"lane", nullptr}}),
        makeRequest("clip.move", {{"id", 7}, {"to", 11531520}, {"track", 22}}),
        makeRequest("clip.setLane", {{"id", 7}, {"lane", 302}})
    };
    check(journal.commit(moveBatch).ok &&
              native("SELECT pos_ns FROM clips WHERE id=7") == 1500000000 &&
              native("SELECT lane_id FROM clips WHERE id=7") == 302 &&
              native("SELECT length_ns FROM clips WHERE id=7") == 200000000,
          "explicit detach, native move and attach preserve duration in one transaction");
    check(history.undo().ok && native("SELECT track_id FROM clips WHERE id=7") == 21 &&
              native("SELECT lane_id FROM clips WHERE id=7") == 301 &&
              native("SELECT pos_ns FROM clips WHERE id=7") == 500000000,
          "move Undo restores exact native time, track and lane");
    check(history.redo().ok && native("SELECT pos_ns FROM clips WHERE id=7") == 1500000000 &&
              native("SELECT lane_id FROM clips WHERE id=7") == 302,
          "move Redo restores the explicit destination lane and physical position");
    check(commit("clip.resize", {{"id", 7}, {"pos", 2882880}, {"length", 5765760}}).ok &&
              native("SELECT pos_ns FROM clips WHERE id=7") == 250000000 &&
              native("SELECT length_ns FROM clips WHERE id=7") == 750000000 &&
              native("SELECT pos_ticks IS NULL AND length_ticks IS NULL FROM clips WHERE id=7") == 1,
          "linear resize across a tempo change uses both endpoints in native units");
    check(history.undo().ok && native("SELECT pos_ns FROM clips WHERE id=7") == 1500000000 &&
              native("SELECT length_ns FROM clips WHERE id=7") == 200000000 &&
              history.redo().ok && native("SELECT length_ns FROM clips WHERE id=7") == 750000000,
          "linear resize Undo and Redo leave inactive tick columns null");
    check(!commit("clip.resize", {{"id", 7}, {"pos", INT64_MAX}, {"length", 10}}).ok &&
              native("SELECT length_ns FROM clips WHERE id=7") == 750000000,
          "overflowing resize refuses atomically");
    check(commit("clip.resize", {{"id", 7}, {"pos", 2882880}, {"length", 0}}).ok &&
              native("SELECT length_ns FROM clips WHERE id=7") == 0 &&
              history.undo().ok && native("SELECT length_ns FROM clips WHERE id=7") == 750000000,
          "raw resize keeps zero-length clips valid and restores native duration on Undo");
    db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(499,21,'midi',0,100)");
    check(commit("clip.move", {{"id", 499}, {"to", -20}, {"track", 21}}).ok &&
              native("SELECT pos_ticks FROM clips WHERE id=499") == -20 &&
              history.undo().ok && native("SELECT pos_ticks FROM clips WHERE id=499") == 0,
          "musical moves retain the signed tick domain and round-trip through Undo");

    const auto legacy = commit("clip.move", {{"id", 7}, {"to", 5765760}, {"track", 22}});
    if (!legacy.ok) throw std::runtime_error(legacy.error);
    const auto inverse = encodePayload(Payload{{"id", 7}, {"to", 0}, {"track", 22}});
    SQLite::Statement replace(db, "UPDATE ops SET inverse=? WHERE seq=?");
    replace.bind(1, inverse.data(), static_cast<int>(inverse.size()));
    replace.bind(2, legacy.seqs.back());
    replace.exec();
    db.exec("UPDATE clips SET pos_ns=250000000,pos_ticks=5765760 WHERE id=7");
    check(history.undo().ok && native("SELECT pos_ticks FROM clips WHERE id=7") == 0 &&
              history.redo().ok && native("SELECT pos_ticks FROM clips WHERE id=7") == 5765760 &&
              native("SELECT pos_ns FROM clips WHERE id=7") == 250000000,
          "a historical scalar inverse and its forward replay retain their original row effects");

    db.exec("INSERT INTO media_files(id,hash_blake3,orig_name) VALUES(70,'overflow','source.wav');"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,70,128);"
            "UPDATE clips SET pos_ns=9223372036854775800,length_ns=100,fade_out_ticks=10 WHERE id=7");
    const auto copy = clip_edit::copyClip(*p.store, 7, 48000);
    check(!copy.ok && copy.error.find("overflows signed 64-bit") != std::string::npos,
          "capturing fades from a damaged linear extent refuses before addition can overflow");
}
void stateAndSharing() {
    Project p;auto& db=p.store->db();auto old=SnapshotBuilder::fromStore(*p.store);
    check(p.clip(*old).fadeInTicks==0 && p.clip(*old).fadeOutTicks==0 && !p.clip(*old).fadeInTension,"new audio clips have no automatic fades or shape row");
    const auto unchanged=old->tracks[0]->clips[2];
    check(p.fade({{"id",7},{"in",{{"ticks",1000}}}}),"set fade-in length");auto a=SnapshotBuilder::fromStore(*p.store,*old);
    check(a->tracks[0]->clips[0]!=old->tracks[0]->clips[0] && p.clip(*a).fadeInTicks==1000 && a->tracks[0]->clips[2]==unchanged,"fade-in length changes sharing only where needed");
    check(p.fade({{"id",7},{"out",{{"ticks",2000}}}}),"set fade-out length");auto b=SnapshotBuilder::fromStore(*p.store,*a);
    check(b->tracks[0]->clips[0]!=a->tracks[0]->clips[0] && p.clip(*b).fadeOutTicks==2000,"fade-out length participates in sharing");
    check(p.fade({{"id",7},{"in",{{"curve",2}}}}),"set legacy curve without adding a continuous-shape row");auto c=SnapshotBuilder::fromStore(*p.store,*b);
    check(c->tracks[0]->clips[0]!=b->tracks[0]->clips[0] && p.clip(*c).fadeInCurve==2 && !p.clip(*c).fadeInTension,"fade-in curve participates in sharing");
    check(p.fade({{"id",7},{"out",{{"curve",4}}}}),"set fade-out curve");auto d=SnapshotBuilder::fromStore(*p.store,*c);
    check(d->tracks[0]->clips[0]!=c->tracks[0]->clips[0] && p.clip(*d).fadeOutCurve==4,"fade-out curve participates in sharing");
    check(p.fade({{"id",7},{"in",{{"tension",0.0}}}}),"explicit zero enables shared continuous evaluator");auto e=SnapshotBuilder::fromStore(*p.store,*d);
    check(e->tracks[0]->clips[0]!=d->tracks[0]->clips[0] && p.clip(*e).fadeInTension==0,"optional zero is distinct from absent shape for sharing");
    check(p.fade({{"id",7},{"out",{{"tension",-0.4}}}}),"set independent fade-out tension");auto f=SnapshotBuilder::fromStore(*p.store,*e);
    check(f->tracks[0]->clips[0]!=e->tracks[0]->clips[0] && p.clip(*f).fadeOutTension==-0.4 && p.clip(*f).fadeInTension==0,"both side tensions participate in sharing independently");
    auto same=SnapshotBuilder::fromStore(*p.store,*f);check(same->tracks[0]==f->tracks[0],"unchanged fade state reuses entire track");
    check(History(*p.store).undo().ok,"undo only last side edit");auto restored=SnapshotBuilder::fromStore(*p.store,*same);
    check(!p.clip(*restored).fadeOutTension && p.clip(*restored).fadeInTension==0,"undo retains prior other-side shape");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clip_playback_details").getInt()==0,"undo first shape restores absent row rather than writing default zero");
    check(History(*p.store).redo().ok && History(*p.store).redo().ok,"redo restores both continuous controls");
    const auto text=textproj::projectStore(*p.store).text;
    check(text.find("fadeInTension 0")!=std::string::npos && text.find("fadeOutTension -0.4")!=std::string::npos,"projection preserves explicit zero and negative shape values");
    check(p.fade({{"id",7},{"in",{{"tension",nullptr}}}}),"null switches just one side back to legacy calculation");auto legacy=SnapshotBuilder::fromStore(*p.store);
    check(!p.clip(*legacy).fadeInTension && p.clip(*legacy).fadeOutTension==-0.4,"legacy reset preserves other side's continuous shape");
    check(History(*p.store).undo().ok,"undo shape reset");
    db.exec("ALTER TABLE clip_playback_details ADD COLUMN future_blob BLOB NOT NULL DEFAULT X''");db.exec("UPDATE clip_playback_details SET future_blob=X'0001FF'");
    check(p.fade({{"id",7},{"in",{{"ticks",1234},{"tension",0.9}}},{"out",{{"curve",5},{"tension",0.3}}}}) && History(*p.store).undo().ok,"both sides are one captured undo step");
    check(db.execAndGet("SELECT hex(future_blob) FROM clip_playback_details").getString()=="0001FF" && db.execAndGet("SELECT in_tension FROM clip_playback_details").getDouble()==0 && db.execAndGet("SELECT out_tension FROM clip_playback_details").getDouble()==-0.4 && db.execAndGet("SELECT fade_in_ticks FROM clips WHERE id=7").getInt64()==1000,"inverse preserves exact full typed extension row and native fields");
    p.store.reset();StoreError error{};p.store=Store::open(p.temporary.path()/"song.adi",error);auto reopened=SnapshotBuilder::fromStore(*p.store);
    check(p.clip(*reopened).fadeInTension==0 && p.clip(*reopened).fadeOutTension==-0.4,"reopen retains shapes and zero/absence distinction");
}
void refusalAndCurves() {
    Project p;auto& db=p.store->db();const auto count=db.execAndGet("SELECT count(*) FROM ops").getInt64();
    check(!p.fade({{"id",8},{"in",{{"ticks",100}}}}) && !p.fade({{"id",999},{"in",{{"ticks",100}}}}),"MIDI and missing targets refused");
    check(!p.fade({{"id",7}}) && !p.fade({{"id",7},{"in",Payload::object()}}) && !p.fade({{"id",7},{"in",{{"typo",1}}}}),"empty and unknown fade controls refused");
    check(!p.fade({{"id",7},{"in",{{"ticks",-1}}}}) && !p.fade({{"id",7},{"in",{{"ticks",5765761}}}}) && !p.fade({{"id",7},{"in",{{"ticks",std::numeric_limits<std::uint64_t>::max()}}}}),"negative, beyond-clip and unsigned-overflow lengths refused");
    check(!p.fade({{"id",7},{"in",{{"curve",6}}}}) && !p.fade({{"id",7},{"in",{{"tension",1.01}}}}) && !p.fade({{"id",7},{"in",{{"tension",std::numeric_limits<double>::infinity()}}}}),"unsupported curves and invalid tensions refused");
    check(!p.fade({{"id",7},{"in",{{"ticks",1000},{"tension",0.2}}},{"out",{{"ticks",-2}}}}),"bad second side rolls back valid first-side write");
    check(db.execAndGet("SELECT count(*) FROM ops").getInt64()==count && db.execAndGet("SELECT fade_in_ticks FROM clips WHERE id=7").getInt64()==0 && db.execAndGet("SELECT count(*) FROM clip_playback_details").getInt()==0,"refusal leaves no partial native edit, shape row or journal row");
    check(clipFadeShape(0.5,2)==0.25 && clipFadeShape(0.5,2,0.0)==0.5,"legacy square and explicit zero's linear exponent remain distinct");
    check(clipFadeShape(-0.1,5,0.3)==0 && clipFadeShape(1.1,5,0.3)==1,"continuous endpoints clamp exactly");
    for(int curve=0;curve<=5;++curve) {
        bool same=true;for(int i=0;i<=100;++i){const double x=i/100.0;same=same && clipFadeShape(x,curve,0.4)==curveShape(static_cast<std::uint8_t>(curve),x,0.4);}
        check(same,"window and playback share every continuous curve shape");
    }
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=1000000000 WHERE id=7");
    db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(5765760,60,0)");
    check(p.fade({{"id",7},{"in",{{"ticks",8000000},{"curve",5},{"tension",0.5}}}}),"linear clip fade bound integrates variable tempo");
    check(!p.fade({{"id",7},{"in",{{"ticks",9000000}}}}),"linear clip fade refuses length beyond integrated span");
}
void manualFadeCommands() {
    using namespace adi::clip_edit;
    constexpr auto q = textproj::kPPQ;
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    db.exec("DELETE FROM clips; INSERT INTO tracks(id,kind,name) VALUES(22,'audio','Other')");
    SQLite::Statement clip(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(?,?,'audio',?,?)");
    const auto add = [&](std::int64_t id, std::int64_t track, std::int64_t at, std::int64_t span) {
        clip.bind(1, id); clip.bind(2, track); clip.bind(3, at); clip.bind(4, span);
        clip.exec(); clip.reset();
    };
    add(40, 21, 0, 8 * q);
    add(41, 21, 4 * q, 4 * q);
    add(42, 22, 4 * q, 2 * q);
    add(43, 22, 12 * q, 5 * q);
    const auto fade = [&](std::int64_t id, bool in) {
        SQLite::Statement read(db, in ? "SELECT fade_in_ticks FROM clips WHERE id=?" : "SELECT fade_out_ticks FROM clips WHERE id=?");
        read.bind(1, id);
        return read.executeStep() ? read.getColumn(0).getInt64() : std::int64_t{-1};
    };
    const auto command = [&](const PreparedEdit &edit) {
        const auto result = commitPrepared(store, edit);
        if (!result.ok) std::printf("  fade command: %s\n", result.error.c_str());
        return result.ok;
    };
    const std::array<std::int64_t, 5> selection{43, 42, 40, 41, 41};
    FadeSideEdit side;
    side.length = TimePoint{0, q};
    FadeChange change;
    change.in = side;
    const auto before = digestProject(store).text;
    check(command(prepareSetFades(store, selection, change)) && fade(40, true) == q && fade(41, true) == q &&
              fade(42, true) == q && fade(43, true) == q &&
              db.execAndGet("SELECT fade_in_curve FROM clips WHERE id=40").getInt() == 4,
          "plain fade sharing applies the same length and a smooth curve on every selected audio clip");
    const auto after = digestProject(store).text;
    History history(store);
    check(prepareSetFades(store, selection, change).requests.empty() && history.nextUndo() &&
              history.nextUndo()->opCount == 4 && history.undo().ok && digestProject(store).text == before &&
              history.redo().ok && digestProject(store).text == after && history.undo().ok,
          "duplicate picks change one side once, a no-op adds nothing, and one Undo restores all clip rows");

    change.in->length = TimePoint{0, 3 * q};
    change.relation = fadeDragRelation(true);
    check(command(prepareSetFades(store, selection, change)) && fade(40, true) == q &&
              fade(41, true) == 5 * q / 3 && fade(42, true) == 5 * q / 3 && fade(43, true) == 3 * q,
          "the factory Shift relation grades by time across tracks, with ties getting the same length");
    check(history.undo().ok, "undo graded length");
    change.gradeReversed = true;
    check(command(prepareSetFades(store, selection, change)) && fade(40, true) == 3 * q &&
              fade(41, true) == 7 * q / 3 && fade(42, true) == 2 * q && fade(43, true) == q,
          "grading toward the left reverses the end points and respects each clip's length");
    check(history.undo().ok, "undo reverse grading");
    change.gradeReversed = false;

    check(fadeDragRelation(false, FadeRelation::ToNextClip) == FadeRelation::SameLength &&
              fadeDragRelation(true, FadeRelation::ToPointer) == FadeRelation::ToPointer &&
              fadeDragRelation(true, FadeRelation::ToNextClip) == FadeRelation::ToNextClip,
          "the Shift preference affects Shift drags only and can follow the pointer or the next clip");
    change.relation = fadeDragRelation(true, FadeRelation::SameShare);
    change.in->length = TimePoint{0, q};
    check(!prepareSetFades(store, selection, change, 9999).ok && command(prepareSetFades(store, selection, change, 40)) &&
              fade(40, true) == q && fade(41, true) == q / 2 && fade(42, true) == q / 4,
          "Same Share uses the selected reference clip's fraction and validates its identity");
    check(history.undo().ok, "undo fractional fades");

    const std::array<std::int64_t, 2> tied{41, 42};
    change.relation = FadeRelation::ToPointer;
    change.pointer = TimePoint{0, 5 * q};
    change.in->start = TimePoint{0, 0};
    check(command(prepareSetFades(store, tied, change)) && fade(41, true) == q && fade(42, true) == q &&
              fade(40, true) == 0 &&
              db.execAndGet("SELECT in_begin_ns FROM clip_playback_details WHERE clip_id=41").getInt64() == 0,
          "fades to the pointer align their peak and retain each explicit zero handle");
    check(history.undo().ok, "undo the pointer fade");
    change.in->start.reset();

    const std::array<std::int64_t, 1> first{40}, last{43};
    change.out = std::exchange(change.in, std::nullopt);
    change.relation = FadeRelation::ToNextClip;
    check(command(prepareSetFades(store, first, change)) && fade(40, false) == 4 * q &&
              prepareSetFades(store, last, change).requests.empty(),
          "To Next Clip uses the following clip on the same track and skips clips without a follower");
    check(history.undo().ok, "undo fade to the next clip");

    change.relation = FadeRelation::SameLength;
    change.in = side;
    change.in->start = TimePoint{0, q / 4};
    change.in->curve = 5;
    change.in->tension = 0.3;
    change.out->length = TimePoint{0, q / 2};
    const auto stale = prepareSetFades(store, first, change);
    check(command(prepareSetFades(store, first, change)) && !commitPrepared(store, stale).ok,
          "prepared fade edits cannot overwrite a newer head");
    const auto copied = copyFades(store, 40);
    check(copied.ok && command(preparePasteFades(store, tied, copied)) && fade(41, true) == q && fade(42, false) == q / 2 &&
              db.execAndGet("SELECT in_tension FROM clip_playback_details WHERE clip_id=41").getDouble() == 0.3 &&
              db.execAndGet("SELECT in_begin_ns FROM clip_playback_details WHERE clip_id=42").getInt64() == 125000000,
          "copy/paste keeps both fades, independent handles, and the curve and tension");
    check(command(prepareRemoveFades(store, tied, FadeEdge::In)) && fade(41, true) == 0 && fade(41, false) == q / 2 &&
              history.undo().ok && fade(41, true) == q,
          "Remove Fade In leaves Fade Out intact and the whole removal is one step");
    check(command(prepareRepeatFade(store, last, change)) && fade(43, true) == q && fade(43, false) == q / 2,
          "Repeat Fade applies the saved change to a different selection");
    change.onlyWithoutFades = true;
    check(prepareSetFades(store, selection, change).requests.empty(), "only clips without fades skips previously faded clips");

    FadeChange linked;
    linked.out = side;
    linked.linkLengthsFrom = FadeEdge::Out;
    check(command(prepareSetFades(store, first, linked)) && fade(40, true) == q + q / 4 && fade(40, false) == q &&
              db.execAndGet("SELECT in_tension FROM clip_playback_details WHERE clip_id=40").getDouble() == 0.3,
          "linked lengths share the ramp width and keep independent zero handles and shapes");
    check(history.undo().ok && fade(40, true) == q && fade(40, false) == q / 2, "Undo restores both linked lengths");
    linked.out->length = TimePoint{0, 8 * q};
    check(command(prepareSetFades(store, first, linked)) && fade(40, true) >= 4 * q - 1 &&
              fade(40, true) + fade(40, false) <= 8 * q &&
              std::abs((fade(40, true) - q / 4) - fade(40, false)) <= 1,
          "linked ramp widths are jointly clamped inside the clip");
}

void manualCrossfades() {
    using namespace adi::clip_edit;
    constexpr auto q = textproj::kPPQ;
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    db.exec("DELETE FROM clips; INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
            "(40,21,'audio',0,23063040),(41,21,'audio',23063040,23063040)");
    const std::array<std::int64_t, 2> pair{41, 40};
    const auto touching = prepareCrossfade(store, pair);
    check(!touching.ok && touching.error.find("only touch") != std::string::npos && !History(store).canUndo(),
          "touching clips are diagnosed without manufacturing two separate edge fades");
    db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=1000000000,length_ns=2000000000 WHERE id=41");
    const auto before = digestProject(store).text;
    const auto crossfade = prepareCrossfade(store, pair, TimePoint{0, 8 * q});
    const auto committed = commitPrepared(store, crossfade);
    check(committed.ok && db.execAndGet("SELECT out_begin_ns FROM clip_playback_details WHERE clip_id=40").getInt64() == 1000000000 &&
              db.execAndGet("SELECT out_end_ns FROM clip_playback_details WHERE clip_id=40").getInt64() == 2000000000 &&
              db.execAndGet("SELECT in_begin_ns FROM clip_playback_details WHERE clip_id=41").getInt64() == 0 &&
              db.execAndGet("SELECT in_end_ns FROM clip_playback_details WHERE clip_id=41").getInt64() == 1000000000,
          "the two native ramps align and a longer request clamps to the real mixed-clock overlap");
    const auto after = digestProject(store).text;
    History history(store);
    check(history.nextUndo() && history.nextUndo()->opCount == 2 && history.undo().ok && digestProject(store).text == before &&
              history.redo().ok && digestProject(store).text == after && history.undo().ok,
          "one Undo and Redo restores both source intervals exactly");
    const auto shorter = prepareCrossfade(store, pair, TimePoint{1, 250000000}, 1);
    check(commitPrepared(store, shorter).ok && db.execAndGet("SELECT out_begin_ns FROM clip_playback_details WHERE clip_id=40").getInt64() == 1375000000 &&
              db.execAndGet("SELECT in_end_ns FROM clip_playback_details WHERE clip_id=41").getInt64() == 625000000,
          "a shorter fade shares the same interval inside the overlap at both clip origins");
    check(history.undo().ok, "undo the shorter crossfade");
    db.exec("INSERT INTO media_files(id,hash_blake3,sample_rate,frames) VALUES(27,'measured-edge',48000,96000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(40,27,24000),(41,27,96000)");
    const auto silent = prepareCrossfade(store, pair);
    check(!silent.ok && silent.error.find("no audio extends") != std::string::npos && silent.requests.empty(),
          "silent placement beyond a measured source edge gives a reason and no crossfade");
}

void independentFadeHandles() {
    constexpr std::int64_t q=5765760;
    Project p;auto& db=p.store->db();
    db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(5765760,60);"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'shape','audio.wav','wav');"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled) VALUES(7,1,96000,0),(9,1,96000,1);"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=250000017,length_ns=750000000 WHERE id=7;"
            "UPDATE clips SET content_offset_ticks=720720 WHERE id=9;"
            "INSERT INTO clip_playback_details(clip_id,content_offset_ns) VALUES(7,57000000)");
    const Payload both={{"in",{{"ticks",q/4},{"startTicks",q/8}}},{"out",{{"ticks",q/4},{"startTicks",q/8}}}};
    const ClipFadeHandles expected{q/8,q/4};
    const auto clipById=[](const Snapshot& frame,std::int64_t id)->const ClipNode& {
        for(const auto& clip:frame.tracks.front()->clips)
            if(clip->id==id)return *clip;
        throw std::runtime_error("missing authored fade clip");
    };
    auto linear=both;linear["id"]=7;
    check(p.fade(linear),"offset fade start and end are one edit on a linear clip");
    auto snapshot=SnapshotBuilder::fromStore(*p.store);
    check(clipById(*snapshot,7).fadeInHandles==expected && clipById(*snapshot,7).fadeOutHandles==expected,
          "linear snapshot projects both authored handle pairs across a tempo change");
    check(db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND "
          "in_begin_ns=119499983 AND in_end_ns=181999983 AND out_begin_ns=556999983 AND out_end_ns=681999983").getInt()==1,
          "linear handles pin to the existing physical source offset and exact placement clock");
    check(p.fade({{"id",7},{"in",{{"startTicks",q/16}}}}),"lower handle can move without restating the peak");
    auto moved=SnapshotBuilder::fromStore(*p.store,*snapshot);
    check(clipById(*moved,7).fadeInHandles==ClipFadeHandles{q/16,q/4} && clipById(*moved,7).fadeOutHandles==expected,
          "moving the lower handle leaves both peaks and the opposite fade fixed");
    check(History(*p.store).undo().ok,"undo lower handle by itself");
    auto restored=SnapshotBuilder::fromStore(*p.store,*moved);
    check(clipById(*restored,7).fadeInHandles==expected && clipById(*restored,7).fadeOutHandles==expected,
          "undo restores the exact lower handle and unchanged opposite fade");
    const auto head=OpJournal(*p.store).headSeq();
    check(!p.fade({{"id",7},{"in",{{"startTicks",0}}},{"out",{{"startTicks",q/4}}}}) &&
          OpJournal(*p.store).headSeq()==head && SnapshotBuilder::fromStore(*p.store,*restored)->tracks[0]==restored->tracks[0],
          "a lower handle that reaches its peak refuses the whole edit");

    auto warped=both;warped["id"]=9;
    check(p.fade(warped) && db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains WHERE clip_id=9 AND "
          "in_begin_ticks=1441440 AND in_end_ticks=2162160 AND out_begin_ticks=5045040 AND out_end_ticks=5765760").getInt()==1,
          "Warp keeps its handle pairs in the unrolled musical source clock");
    check(p.fade({{"id",9},{"out",{{"startTicks",0}}}}),"zero offset puts the selected lower handle back at the edge");
    auto atEdge=SnapshotBuilder::fromStore(*p.store);
    check(clipById(*atEdge,9).fadeInHandles==expected && clipById(*atEdge,9).fadeOutHandles==ClipFadeHandles{0,q/4},
          "resetting one Warp handle leaves its opposite bound alone");
    check(History(*p.store).undo().ok && History(*p.store).undo().ok &&
          db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains WHERE clip_id=9").getInt()==0 &&
          History(*p.store).redo().ok,"Warp history restores row absence and replays the authored bounds");
    p.store.reset();StoreError error{};p.store=Store::open(p.temporary.path()/"song.adi",error);
    if(!p.store)throw std::runtime_error(toString(error));
    const auto reopened=SnapshotBuilder::fromStore(*p.store);
    check(clipById(*reopened,9).fadeInHandles==expected && clipById(*reopened,9).fadeOutHandles==expected,
          "reopened Warp clip has both authored handle pairs");
}
void clipboardAndSplits() {
    Project p;auto& db=p.store->db();
    db.exec("ALTER TABLE clips ADD COLUMN future_root BLOB NOT NULL DEFAULT X''");
    db.exec("UPDATE clips SET future_root=X'0001FF' WHERE id=8");
    db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(51,8,'notes',X'01020304'),(100,9,'cc',X'05')");
    db.exec("INSERT INTO note_expression(id,clip_id,note_id,dimension,data) VALUES(61,8,-1,0,X'090807')");
    db.exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(91,'track',21,'pan','real'),(92,'track',21,'mute','normalized')");
    db.exec("INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(71,91,8,X'060504'),(201,92,NULL,X'03')");
    db.exec("INSERT INTO clip_playback_details(clip_id,in_tension) VALUES(8,0.4)");
    db.exec("INSERT INTO automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last) VALUES(72,71,8,0,0.2,0.7,0,1)");
    db.exec("UPDATE clips SET kind='midi',alias_of=8 WHERE id=9");
    edit_plan::Options locked;locked.policy.automationFollowsClips=false;
    const auto clipboard=clip_edit::copyClip(*p.store,8,locked);
    check(clipboard.ok,"copy captures complete opaque native clip data without decoding/re-encoding blobs");
    OpRequest remove;remove.opType="clip.delete";remove.payload={{"id",8}};
    check(OpJournal(*p.store).commit(remove).ok,"delete captures core, all native children and external alias links");
    check(db.execAndGet("SELECT count(*) FROM event_streams WHERE clip_id=8").getInt()==0 && db.execAndGet("SELECT alias_of IS NULL FROM clips WHERE id=9").getInt()!=0,"native delete cascades and detaches alias");
    check(History(*p.store).undo().ok,"undo delete restores native clip image");
    check(db.execAndGet("SELECT hex(future_root) FROM clips WHERE id=8").getString()=="0001FF" &&
          db.execAndGet("SELECT hex(data) FROM event_streams WHERE id=51").getString()=="01020304" &&
          db.execAndGet("SELECT hex(data) FROM note_expression WHERE id=61").getString()=="090807" &&
          db.execAndGet("SELECT hex(data) FROM automation_data WHERE id=71").getString()=="060504" &&
          db.execAndGet("SELECT in_tension FROM clip_playback_details WHERE clip_id=8").getDouble()==0.4 &&
          db.execAndGet("SELECT alias_of FROM clips WHERE id=9").getInt64()==8,"undo returns future bytes, every native child and aliases exactly");
    // This fixture tests opaque copying and existing alias ownership. Keep its
    // authored global lanes locked and place into free space; overlap and
    // unlocked automation have their own placement fixtures.
    const auto pasted=clip_edit::preparePaste(*p.store,clipboard,18,21,{0,11531520},locked);
    check(pasted.ok && clip_edit::commitPrepared(*p.store,pasted).ok,"paste prepared image as one independent clip");
    check(db.execAndGet("SELECT id FROM event_streams WHERE clip_id=18").getInt64()>100 &&
          db.execAndGet("SELECT id FROM automation_data WHERE clip_id=18").getInt64()>201,"child id allocation accounts for every existing row, including global automation");
    check(db.execAndGet("SELECT hex(data) FROM event_streams WHERE clip_id=18").getString()=="01020304" &&
          db.execAndGet("SELECT note_id FROM note_expression WHERE clip_id=18").getInt64()==-1 &&
          db.execAndGet("SELECT hex(future_root) FROM clips WHERE id=18").getString()=="0001FF","paste preserves opaque data, full-width note identity bit pattern and future columns");
    check(db.execAndGet("SELECT alias_of FROM clips WHERE id=9").getInt64()==8,"creating copy never rewires original's aliases");
    check(db.execAndGet("SELECT count(*) FROM automation_segment_ranges r JOIN automation_data d ON d.id=r.data_id WHERE r.clip_id=18 AND d.clip_id=18 AND r.progress_begin=0.2").getInt()==1,"clipboard remaps a curve range to the copied data parent");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips WHERE id=18").getInt()==0,"paste undo deletes just its created clip");
    check(History(*p.store).redo().ok && db.execAndGet("SELECT hex(data) FROM automation_data WHERE clip_id=18").getString()=="060504","paste redo restores captured clipboard bytes");
    const auto split=clip_edit::prepareSplit(*p.store,7,17,{0,2882880},48000);
    check(split.ok && split.options.expectHead.has_value(),"split captures expected undo head");
    check(clip_edit::commitPrepared(*p.store,split).ok && db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64()==2882880 &&
          db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=17").getInt64()==2882880,"split changes placement and material offset without auto edge fades");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64()==5765760,"split undo restores original length and identity");
    auto stale=clip_edit::prepareSplit(*p.store,7,19,{0,2882880},48000);
    OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","Other edit"}};
    check(OpJournal(*p.store).commit(rename).ok,"intervening native op changes the undo head");
    const auto refused=clip_edit::commitPrepared(*p.store,stale);
    check(!refused.ok && refused.stale && db.execAndGet("SELECT count(*) FROM clips WHERE id=19").getInt()==0,"expected-head check rejects stale split before any mutation");
    db.exec("INSERT INTO lanes(id,track_id,ord,name,kind) VALUES(301,21,0,'Comp','take')");
    db.exec("UPDATE clips SET lane_id=301 WHERE id=8");
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'audio','Destination')");
    const auto laneCopy=clip_edit::copyClip(*p.store,8,locked);
    const auto lanePaste=clip_edit::preparePaste(*p.store,laneCopy,70,22,{0,0},locked);
    check(lanePaste.ok && clip_edit::commitPrepared(*p.store,lanePaste).ok &&
          db.execAndGet("SELECT lane_id IS NULL FROM clips WHERE id=70").getInt()==1,"paste to another track clears the source track's comp lane");
    Project other;const auto foreign=clip_edit::preparePaste(*other.store,clipboard,70,21,{0,0},48000);
    check(!foreign.ok,"clipboard cannot confuse media ids from another project");
}

// SC-537, ADR-0283 d9: with Create Fades on Clip Edges on, every new audio edge
// gets #892's 4 ms S-curve, measured in time; two fades meet at a cut, never a crossfade.
// 4 ms is 46126.08 ticks at 120 BPM: #892's rule gives 46126 after an edge, 46127 before one.
void edgeFadesOnSplit() {
    constexpr std::int64_t q=5765760;
    edit_plan::Options on;on.policy.edgeFades=true;
    const auto value=[](SQLite::Database& db,const std::string& sql){return db.execAndGet(sql).getInt64();};
    {
        Project p;auto& db=p.store->db();
        db.exec("INSERT INTO media_files(id,hash_blake3,sample_rate,frames) VALUES(70,'edge-fades',48000,48000);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,70,48000)");
        const engine::FadeShape authored{{0,0,0},{0.4,0.7,0},{1,1,0}};
        check(p.fade({{"id",7},{"in",{{"ticks",200}}},{"out",{{"ticks",500}}}}) &&
              p.fade({{"id",7},{"in",{{"shape",clip_fade_shapes::payload(authored)}}},{"out",{{"shape",clip_fade_shapes::payload(authored)}}}}),
              "outer fades with authored shapes on the clip to split");
        check(clip_edit::prepareSplit(*p.store,7,17,{0,q/2},edit_plan::Options{}).requests.size()==1,
              "with the switch off a split is the split alone");
        const auto split=clip_edit::prepareSplit(*p.store,7,17,{0,q/2},on);
        check(split.ok && split.requests.size()==3 && clip_edit::commitPrepared(*p.store,split).ok,"the split and its two edge fades commit");
        check(value(db,"SELECT count(*) FROM clips WHERE id=7 AND fade_in_ticks=200 AND fade_out_ticks=46127 AND fade_out_curve=4")==1 &&
              value(db,"SELECT count(*) FROM clips WHERE id=17 AND fade_in_ticks=46126 AND fade_in_curve=4 AND fade_out_ticks=500")==1,
              "SC-537: each side of the cut gets the 4 ms S-curve; the outer fades stay");
        check(value(db,"SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND in_begin_ns IS NOT NULL AND out_begin_ns IS NULL")==1 &&
              value(db,"SELECT count(*) FROM clip_playback_details WHERE clip_id=17 AND in_begin_ns IS NULL AND out_begin_ns IS NOT NULL")==1,
              "the new fades keep no stale clock from the original's outer edges");
        check(clip_fade_shapes::read(db,7)[0]==authored && clip_fade_shapes::read(db,7)[1].empty() &&
              clip_fade_shapes::read(db,17)[0].empty() && clip_fade_shapes::read(db,17)[1]==authored,
              "the authored shapes stay on the outer edges only");
        check(History(*p.store).undo().ok && value(db,"SELECT count(*) FROM clips WHERE id=17")==0 &&
              value(db,"SELECT count(*) FROM clips WHERE id=7 AND length_ticks=5765760 AND fade_in_ticks=200 AND fade_out_ticks=500")==1 &&
              clip_fade_shapes::read(db,7)[1]==authored,"one Undo takes the split and both fades back");
        const auto bad=std::array{clip_edit::ClipSplit{7,{0,q/2},{}},clip_edit::ClipSplit{7,{0,q/4},{}}};
        const auto grouped=clip_edit::prepareSplits(*p.store,bad,on);
        check(grouped.edit.ok && grouped.refused.size()==1 && grouped.edit.requests.size()==3 &&
              std::ranges::all_of(grouped.edit.requests,[](const OpRequest& request){return request.label=="Split Clip";}) &&
              clip_edit::commitPrepared(*p.store,grouped.edit).ok && value(db,"SELECT fade_out_ticks FROM clips WHERE id=7")==46127,
              "a refused clip in a grouped split leaves the accepted split and its fades");
        const auto again=clip_edit::prepareDefaultFade(*p.store,7,false);
        check(again.ok && again.requests.empty(),"Delete on a fade that already is the default changes nothing");
        check(p.fade({{"id",7},{"out",{{"ticks",500},{"curve",1}}}}),"a drawn fade out");
        const auto reset=clip_edit::prepareDefaultFade(*p.store,7,false);
        check(reset.ok && reset.requests.size()==1 && clip_edit::commitPrepared(*p.store,reset).ok &&
              value(db,"SELECT count(*) FROM clips WHERE id=7 AND fade_out_ticks=46127 AND fade_out_curve=4 AND fade_in_ticks=200")==1,
              "SC-537: Delete on a fade puts the 4 ms S-curve back");
    }
    {
        Project p;auto& db=p.store->db();
        db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(2882880,60);"
                "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=500000000 WHERE id=9;"
                "UPDATE clips SET fade_in_ticks=20000 WHERE id=7");
        const auto linear=clip_edit::prepareSplit(*p.store,9,19,{1,250000000},on);
        check(linear.ok && clip_edit::commitPrepared(*p.store,linear).ok &&
              value(db,"SELECT count(*) FROM clips WHERE id=9 AND fade_out_ticks=46127")==1 &&
              value(db,"SELECT count(*) FROM clips WHERE id=19 AND fade_in_ticks=23063")==1,
              "SC-537: a split under a tempo change holds 4 ms in time on each side");
        const auto shortPiece=clip_edit::prepareSplit(*p.store,7,17,{0,34560},on);
        check(shortPiece.ok && clip_edit::commitPrepared(*p.store,shortPiece).ok &&
              value(db,"SELECT count(*) FROM clips WHERE id=7 AND fade_in_ticks=20000 AND fade_out_ticks=14560")==1 &&
              value(db,"SELECT count(*) FROM clips WHERE id=17 AND fade_in_ticks=46126")==1,
              "a piece under 8 ms gets at most half of it, within what its outer fade leaves");
        const auto midi=clip_edit::prepareSplit(*p.store,8,18,{0,q/2},on);
        check(midi.ok && midi.requests.size()==1 && clip_edit::commitPrepared(*p.store,midi).ok,"a MIDI split writes no fade");
    }
    {
        Project p;auto& db=p.store->db();
        const engine::FadeShape authored{{0,0,0},{0.4,0.7,0},{1,1,0}};
        check(p.fade({{"id",9},{"out",{{"ticks",500},{"shape",clip_fade_shapes::payload(authored)}}}}),"an authored fade out to trim away");
        const auto erased=clip_edit::prepareDeleteRange(*p.store,{{21},{0,q/2},{0,q}},on);
        check(erased.ok && clip_edit::commitPrepared(*p.store,erased).ok &&
              value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND length_ticks=2882880 AND fade_out_ticks=46127 AND fade_out_curve=4")==2,
              "SC-537: a range Delete leaves the 4 ms fade on each survivor's new edge");
        check(clip_fade_shapes::read(db,9)[1].empty(),"the trimmed clip's new fade out has no authored shape");
    }
    {
        // A ramp from 60 to 180 BPM over bars 1-8: Delete Time and Insert Silence move its end point.
        for(const bool insert:{false,true}) {
            Project p;auto& db=p.store->db();
            db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,1),(184504320,180,0);"
                    "UPDATE clips SET length_ticks=161441280 WHERE id=7");
            const auto edited=insert?clip_edit::prepareInsertSilence(*p.store,4*q,4*q,on):clip_edit::prepareDeleteTime(*p.store,4*q,24*q,on);
            check(edited.ok && clip_edit::commitPrepared(*p.store,edited).ok,"a time edit inside a tempo ramp");
            const edit::TimeMap after(db);
            const auto right=insert?8*q:4*q;
            const auto fadeIn=after.ticks(after.nanos(right)+4'000'000)-right,fadeOut=4*q-after.ticks(after.nanos(4*q)-4'000'000);
            check(value(db,"SELECT fade_out_ticks FROM clips WHERE id=7")==fadeOut &&
                  value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND pos_ticks="+std::to_string(right)+
                           " AND fade_in_ticks="+std::to_string(fadeIn))==1,
                  "SC-537: each piece's fade is 4 ms on the tempo map the edit leaves");
        }
    }
    {
        Project p;auto& db=p.store->db();
        db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(5765760,240)");
        const auto inserted=clip_edit::prepareInsertSilence(*p.store,q/2,q,on);
        check(inserted.ok && clip_edit::commitPrepared(*p.store,inserted).ok &&
              value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND pos_ticks=0 AND fade_out_ticks=46127")==2 &&
              value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND pos_ticks=8648640 AND fade_in_ticks=46126")==2,
              "SC-537: Insert Silence measures each right piece's fade where it lands");
    }
    {
        Project p;auto& db=p.store->db();
        const auto removed=clip_edit::prepareDeleteTime(*p.store,q/4,q/2,on);
        check(removed.ok && clip_edit::commitPrepared(*p.store,removed).ok &&
              value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND pos_ticks=0 AND fade_out_ticks=46127")==2 &&
              value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND pos_ticks=1441440 AND fade_in_ticks=46126")==2,
              "SC-537: Delete Time gives both sides of the join their own fade");
    }
}

// SC-537: new clips get the same 4 ms fade in their own rows: the cut edges of a
// copied or moved piece and of a comp copy, with the clips the comp cuts.
void edgeFadesOnNewClips() {
    constexpr std::int64_t q=5765760;
    edit_plan::Options on;on.policy.edgeFades=true;
    const auto value=[](SQLite::Database& db,const std::string& sql){return db.execAndGet(sql).getInt64();};
    {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips WHERE id<>7;INSERT INTO media_files(id,hash_blake3,sample_rate,frames) VALUES(70,'edge-copies',48000,48000);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,70,48000)");
        const engine::FadeShape authored{{0,0,0},{0.4,0.7,0},{1,1,0}};
        check(p.fade({{"id",7},{"in",{{"ticks",200},{"tension",0.5}}},{"out",{{"ticks",500},{"tension",0.5}}}}) &&
              p.fade({{"id",7},{"in",{{"shape",clip_fade_shapes::payload(authored)}}},{"out",{{"shape",clip_fade_shapes::payload(authored)}}}}),
              "outer fades with tension and authored shapes on the clip to copy");
        const clip_edit::RangeSelection tail{{21},{0,q/2},{0,q}};
        const auto bare=clip_edit::copyRange(*p.store,tail,edit_plan::Options{});
        check(bare.ok && bare.images.size()==1 && bare.images[0].at("row").at("fade_in_ticks")==0,
              "with the switch off a copied piece keeps its bare cut");
        const auto copied=clip_edit::copyRange(*p.store,tail,on);
        check(copied.ok && copied.images.size()==1,"the switch on still copies the piece");
        const auto off=clip_edit::preparePasteRange(*p.store,copied,{21},{0,2*q},edit_plan::Options{});
        check(off.ok && clip_edit::commitPrepared(*p.store,off).ok &&
              value(db,"SELECT fade_in_ticks FROM clips WHERE pos_ticks=11531520")==0 && History(*p.store).undo().ok,
              "SC-537: a paste with the switch off writes no fade, wherever the copy was made");
        const auto over=clip_edit::preparePasteRange(*p.store,bare,{21},{0,2*q},48000,false,true);
        check(over.ok && clip_edit::commitPrepared(*p.store,over).ok &&
              value(db,"SELECT count(*) FROM clips WHERE pos_ticks=11531520 AND fade_in_ticks=46126 AND fade_in_curve=4")==1 &&
              History(*p.store).undo().ok,"SC-537: a range pasted without its time takes the switch too");
        const auto pasted=clip_edit::preparePasteRange(*p.store,bare,{21},{0,2*q},on);
        check(pasted.ok && clip_edit::commitPrepared(*p.store,pasted).ok &&
              value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND pos_ticks=11531520 AND fade_in_ticks=46126 "
                       "AND fade_in_curve=4 AND fade_out_ticks=500")==1,
              "SC-537: a paste with the switch on gives the piece's cut edge the 4 ms S-curve");
        const auto pastedId=value(db,"SELECT coalesce(max(id),0) FROM clips WHERE pos_ticks=11531520");
        check(clip_fade_shapes::read(db,pastedId)[0].empty() && clip_fade_shapes::read(db,pastedId)[1]==authored &&
              value(db,"SELECT count(*) FROM clip_playback_details WHERE clip_id="+std::to_string(pastedId)+
                       " AND in_begin_ns IS NULL AND out_begin_ns IS NOT NULL AND in_tension IS NULL AND out_tension=0.5")==1,
              "the cut edge loses the authored shape, clock and tension; the outer edge keeps them");
        const auto moved=clip_edit::prepareMoveRange(*p.store,{{21},{0,q/4},{0,q/2}},{0,3*q},on);
        check(moved.ok && clip_edit::commitPrepared(*p.store,moved).ok &&
              value(db,"SELECT count(*) FROM clips WHERE kind='audio' AND pos_ticks=17297280 AND fade_in_ticks=46126 "
                       "AND fade_out_ticks=46127 AND fade_in_curve=4 AND fade_out_curve=4")==1,
              "SC-537: a moved time selection's pieces get the fade on both cut edges");
    }
    {
        // 120 BPM up to bar 3, 60 BPM after it: the moved piece's fades are 4 ms where it lands.
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips WHERE id<>7;UPDATE clips SET length_ticks=23063040 WHERE id=7;"
                "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(46126080,60);"
                "INSERT INTO media_files(id,hash_blake3,sample_rate,frames) VALUES(70,'edge-tempo',48000,48000);"
                "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,70,48000)");
        const auto moved=clip_edit::prepareMoveRange(*p.store,{{21},{0,q},{0,2*q}},{0,10*q},on);
        check(moved.ok && clip_edit::commitPrepared(*p.store,moved).ok &&
              value(db,"SELECT count(*) FROM clips WHERE pos_ticks=57657600 AND fade_in_ticks=23063 AND fade_out_ticks BETWEEN 23063 AND 23064")==1,
              "SC-537: a piece moved onto another tempo gets 4 ms fades measured there");
    }
    {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips;INSERT INTO lanes(id,track_id,ord,name,kind) VALUES(301,21,0,'Take 1','take');"
                "INSERT INTO clips(id,track_id,lane_id,kind,pos_ticks,length_ticks) VALUES"
                "(40,21,301,'audio',0,23063040),(41,21,NULL,'audio',0,5765760)");
        const auto comp=clip_edit::prepareTakeToMain(*p.store,21,301,{0,q/2},{0,3*q},48000,true);
        check(comp.ok && clip_edit::commitPrepared(*p.store,comp).ok &&
              value(db,"SELECT count(*) FROM clips WHERE id=41 AND length_ticks=2882880 AND fade_out_ticks=46127 AND fade_out_curve=4")==1 &&
              value(db,"SELECT count(*) FROM clips WHERE lane_id IS NULL AND pos_ticks=2882880 AND fade_in_ticks=46126 "
                       "AND fade_out_ticks=46127 AND fade_in_curve=4 AND fade_out_curve=4")==1 &&
              value(db,"SELECT fade_in_ticks+fade_out_ticks FROM clips WHERE id=40")==0,
              "SC-537: a comp copy and the clip it cuts get the fade; the take stays as it was");
    }
}

// SC-537: Cut, Paste and Duplicate Time, and a range pasted with its time, give each new
// audio edge the 4 ms fade in the same Undo: the clips cut at the insert point or the range
// edges, and the pasted pieces' cut edges, measured on the tempo map the edit leaves.
void edgeFadesOnTimeEdits() {
    constexpr std::int64_t q=5765760;
    const auto value=[](SQLite::Database& db,const std::string& sql){return db.execAndGet(sql).getInt64();};
    const auto count=[&](SQLite::Database& db,const std::string& where){return value(db,"SELECT count(*) FROM clips WHERE "+where);};
    const auto labelled=[](const clip_edit::PreparedEdit& prepared,const std::string& label) {
        return prepared.ok && prepared.requests.size()>1 &&
               std::ranges::all_of(prepared.requests,[&](const OpRequest& request){return request.label==label;});
    };
    const auto midiBare=[&](SQLite::Database& db){return count(db,"kind='midi' AND fade_in_ticks+fade_out_ticks>0")==0;};
    {
        Project p;auto& db=p.store->db();
        const auto off=clip_edit::prepareCutTime(*p.store,q/4,q/2,48000);
        check(off.edit.ok && off.edit.requests.size()==1,"with the switch off Cut Time is the splice alone");
        const auto cut=clip_edit::prepareCutTime(*p.store,q/4,q/2,48000,true);
        check(cut.copy.ok && labelled(cut.edit,"Cut Time") && clip_edit::commitPrepared(*p.store,cut.edit).ok &&
              count(db,"kind='audio' AND pos_ticks=0 AND length_ticks=1441440 AND fade_out_ticks=46127 AND fade_out_curve=4")==2 &&
              count(db,"kind='audio' AND pos_ticks=1441440 AND fade_in_ticks=46126 AND fade_in_curve=4")==2 && midiBare(db),
              "SC-537: Cut Time gives both sides of the join the 4 ms S-curve; MIDI gets nothing");
        check(History(*p.store).undo().ok && count(db,"1")==3 && count(db,"fade_in_ticks+fade_out_ticks>0")==0,
              "one Undo takes Cut Time and its fades back");
        const auto copy=clip_edit::copyTime(*p.store,q/4,q/2,48000);
        check(clip_edit::preparePasteTime(*p.store,copy,3*q/4,48000).requests.size()==1,
              "with the switch off Paste Time is the splice alone");
        const auto pasted=clip_edit::preparePasteTime(*p.store,copy,3*q/4,48000,true);
        check(labelled(pasted,"Paste Time") && clip_edit::commitPrepared(*p.store,pasted).ok &&
              count(db,"kind='audio' AND pos_ticks=0 AND length_ticks=4324320 AND fade_out_ticks=46127")==2 &&
              count(db,"kind='audio' AND pos_ticks=4324320 AND length_ticks=1441440 AND fade_in_ticks=46126 "
                       "AND fade_out_ticks=46127 AND fade_in_curve=4 AND fade_out_curve=4")==2 &&
              count(db,"kind='audio' AND pos_ticks=5765760 AND fade_in_ticks=46126 AND fade_out_ticks=0")==2 && midiBare(db),
              "SC-537: Paste Time inside a clip fades the clip's cut and both cut edges of the pasted piece");
        check(History(*p.store).undo().ok && count(db,"1")==3 && count(db,"fade_in_ticks+fade_out_ticks>0")==0,
              "one Undo takes Paste Time and its fades back");
        const auto twice=clip_edit::prepareDuplicateTime(*p.store,q/4,q/2,48000,true);
        check(labelled(twice,"Duplicate Time") && clip_edit::commitPrepared(*p.store,twice).ok &&
              count(db,"kind='audio' AND pos_ticks=0 AND length_ticks=2882880 AND fade_out_ticks=46127")==2 &&
              count(db,"kind='audio' AND pos_ticks=2882880 AND fade_in_ticks=46126 AND fade_out_ticks=46127")==2 &&
              count(db,"kind='audio' AND pos_ticks=4324320 AND fade_in_ticks=46126 AND fade_out_ticks=0")==2 && midiBare(db),
              "SC-537: Duplicate Time fades the clips it cuts at the selection's end and the copy's cut edges");
        check(History(*p.store).undo().ok && count(db,"1")==3,"one Undo takes Duplicate Time back");
        const auto range=clip_edit::copyRange(*p.store,{{21},{0,q/4},{0,q/2}},edit_plan::Options{});
        check(clip_edit::preparePasteRange(*p.store,range,{21},{0,3*q/4},48000,true).requests.size()==1,
              "with the switch off a range pasted with its time is the splice alone");
        const auto inserted=clip_edit::preparePasteRange(*p.store,range,{21},{0,3*q/4},48000,true,true);
        check(labelled(inserted,"Paste Time") && clip_edit::commitPrepared(*p.store,inserted).ok &&
              count(db,"kind='audio' AND pos_ticks=0 AND length_ticks=4324320 AND fade_out_ticks=46127")==2 &&
              count(db,"kind='audio' AND pos_ticks=4324320 AND fade_in_ticks=46126 AND fade_out_ticks=46127")==2 &&
              count(db,"kind='audio' AND pos_ticks=5765760 AND fade_in_ticks=46126")==2 && midiBare(db),
              "SC-537: a range pasted with its time fades the clips it cuts and the pieces' cut edges");
        check(History(*p.store).undo().ok && count(db,"1")==3,"one Undo takes the range paste back");
        const auto bare=clip_edit::prepareCompleteFragmentaryBar(*p.store,q/2,q,48000);
        check(bare.ok && clip_edit::commitPrepared(*p.store,bare).ok && count(db,"fade_in_ticks+fade_out_ticks>0")==0 &&
              History(*p.store).undo().ok,"with the switch off Complete Fragmentary Bar writes no fade");
        const auto completed=clip_edit::prepareCompleteFragmentaryBar(*p.store,q/2,q,48000,true);
        check(completed.ok && clip_edit::commitPrepared(*p.store,completed).ok &&
              count(db,"kind='audio' AND pos_ticks=0 AND length_ticks=2882880 AND fade_out_ticks=46127 AND fade_out_curve=4")==2 &&
              count(db,"kind='audio' AND pos_ticks=8648640 AND fade_in_ticks=46126 AND fade_in_curve=4")==2 && midiBare(db),
              "SC-537: Complete Fragmentary Bar fades both edges of the clips it splits");
        check(History(*p.store).undo().ok && count(db,"1")==3,"one Undo takes Complete Fragmentary Bar back");
    }
    {
        // 120 BPM, then 60 BPM from beat 5: a piece copied at 60 BPM and pasted at 120 BPM takes its tempo along.
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips WHERE id=9;UPDATE clips SET length_ticks=46126080 WHERE id=7;"
                "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(23063040,60)");
        const auto copy=clip_edit::copyTime(*p.store,5*q,6*q,48000);
        const auto pasted=clip_edit::preparePasteTime(*p.store,copy,2*q,48000,true);
        check(pasted.ok && clip_edit::commitPrepared(*p.store,pasted).ok,"Paste Time of a 60 BPM beat into 120 BPM");
        const edit::TimeMap after(db);
        const auto fadeIn=after.ticks(after.nanos(2*q)+4'000'000)-2*q,fadeOut=3*q-after.ticks(after.nanos(3*q)-4'000'000);
        check(fadeIn<40000 && count(db,"kind='audio' AND pos_ticks=11531520 AND fade_in_ticks="+std::to_string(fadeIn)+
                                       " AND fade_out_ticks="+std::to_string(fadeOut))==1 &&
              count(db,"kind='audio' AND pos_ticks=0 AND fade_out_ticks=46127")==1 &&
              count(db,"kind='audio' AND pos_ticks=17297280 AND fade_in_ticks=46126")==1 && midiBare(db),
              "SC-537: the pasted piece's fades are 4 ms on the tempo it brought; the clip it cuts keeps 4 ms at 120 BPM");
    }
}

void silenceAndCurves() {
    constexpr std::int64_t q=5765760;
    for(int curve=0;curve<=5;++curve) {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips WHERE id<>8;UPDATE clips SET length_ticks=23063040 WHERE id=8");
        db.exec("UPDATE project SET length_ticks=34594560");
        db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(5,0,120),(2,11531520,60),(9,23063040,90)");
        db.exec("INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) VALUES(11,11531520,3,4)");
        db.exec("INSERT INTO key_map(id,pos_ticks,root) VALUES(12,11531520,5)");
        db.exec("INSERT INTO markers(id,pos_ticks,length_ticks,kind) VALUES(13,0,23063040,'cycle'),(14,11531520,NULL,'position')");
        db.exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(91,'track',21,'pan','real')");
        const std::string loop=Payload({{"on",true},{"start",0},{"end",4*q},{"future","kept"}}).dump();
        SQLite::Statement loopRow(db,"INSERT INTO session_state(key,value) VALUES('transport.loop',?)");loopRow.bind(1,loop);loopRow.exec();
        AutomationPoint a{},b{};a.time=0;a.value=-1;a.curve=static_cast<std::uint8_t>(curve);a.tension=0.4f;a.point_id=std::numeric_limits<std::uint64_t>::max();
        b.time=4*q;b.value=1;b.point_id=17;
        const auto bytes=writeStream<AutomationPoint>(FourCC::Automation,std::vector<AutomationPoint>{a,b});
        check(p.store->putAutomationData(91,{},bytes),"write source automation");
        AutomationProgram old(rows::readModel(*p.store),48000);
        const auto prepared=clip_edit::prepareInsertSilence(*p.store,q,q,48000);
        if(!prepared.ok)std::printf("prepare silence: %s\n",prepared.error.c_str());
        const auto committed=clip_edit::commitPrepared(*p.store,prepared);
        if(!committed.ok)std::printf("commit silence: %s\n",committed.error.c_str());
        check(prepared.ok && committed.ok,"Insert Silence is one prepared native undo step");
        check(db.execAndGet("SELECT count(*) FROM clips").getInt()==2 &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=8").getInt64()==q &&
              db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id<>8").getInt64()==q &&
              db.execAndGet("SELECT pos_ticks FROM clips WHERE id<>8").getInt64()==2*q,"crossing MIDI clip splits and keeps material after a silent gap");
        check(db.execAndGet("SELECT pos_ticks FROM tempo_map WHERE id=2").getInt64()==3*q &&
              db.execAndGet("SELECT pos_ticks FROM time_signature_map WHERE id=11").getInt64()==3*q &&
              db.execAndGet("SELECT pos_ticks FROM key_map WHERE id=12").getInt64()==3*q &&
              db.execAndGet("SELECT length_ticks FROM markers WHERE id=13").getInt64()==5*q &&
              db.execAndGet("SELECT pos_ticks FROM markers WHERE id=14").getInt64()==3*q &&
              db.execAndGet("SELECT length_ticks FROM project").getInt64()==7*q,"maps, spanning cycles, locators and declared project end shift");
        AutomationProgram next(rows::readModel(*p.store),48000);
        bool same=old.problems().empty() && next.problems().empty();
        for(std::int64_t sample=0;sample<144000;sample+=13) {
            const auto shifted=sample<24000?sample:sample+24000;
            same=same && std::abs(valueAt(*old.lane(91),sample)-valueAt(*next.lane(91),shifted))<1e-12;
        }
        check(same,"every curve retains its original shape on both sides of the insertion");
        bool held=true;
        for(std::int64_t sample=24000;sample<48000;sample+=11)
            held=held && valueAt(*next.lane(91),sample)==valueAt(*old.lane(91),24000);
        check(held,"automation holds the exact cut value throughout the inserted time");
        const auto movedRow=arranger_loop::loopRow(db);
        const auto movedLoop=movedRow ? arranger_loop::parseLoopData(*movedRow) : std::nullopt;
        check(movedLoop && movedLoop->at("end")==5*q && movedLoop->at("future")=="kept",
              "Insert Silence extends the saved transport loop in extensions and retains future JSON fields");
        const auto after=*p.store->getAutomationData(91,{});
        StreamReader<AutomationPoint> reader(after,FourCC::Automation);
        check(reader.count()==4 && reader.at(0)->point_id==a.point_id && reader.at(3)->point_id==b.point_id,"surgery preserves full-width point identities and allocates separate boundary points");
        check(History(*p.store).undo().ok && *p.store->getAutomationData(91,{})==bytes &&
              db.execAndGet("SELECT count(*) FROM automation_segment_ranges").getInt()==0 &&
              db.execAndGet("SELECT count(*) FROM clips").getInt()==1,"undo restores original automation bytes, curve-row absence and clips");
        check(!arranger_loop::loopRow(db) && db.execAndGet("SELECT value FROM session_state WHERE key='transport.loop'").getString()==loop,
              "undo removes the journaled loop row and leaves legacy session_state bytes untouched");
        check(History(*p.store).redo().ok && *p.store->getAutomationData(91,{})==after,"redo applies captured bytes and curve ranges");
        const auto again=clip_edit::prepareInsertSilence(*p.store,3*q,q/2,48000);
        check(again.ok && clip_edit::commitPrepared(*p.store,again).ok,"a second insert trims an already sliced curve");
        AutomationProgram twice(rows::readModel(*p.store),48000);
        same=twice.problems().empty();
        for(std::int64_t sample=0;sample<144000;sample+=17) {
            auto shifted=sample<24000?sample:sample+24000;
            if(shifted>=72000)shifted+=12000; // hold 120 BPM before the boundary event
            same=same && std::abs(valueAt(*old.lane(91),sample)-valueAt(*twice.lane(91),shifted))<2e-12;
        }
        check(same,"repeated insert retains the original nonlinear source curve");
    }
}

void rangeCommands() {
    Project p;auto& db=p.store->db();
    db.exec("DELETE FROM clips WHERE id<>8;UPDATE clips SET length_ticks=1000 WHERE id=8");
    db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'010203')");
    clip_edit::RangeSelection selection{{21},{0,200},{0,800}};
    const auto copy=clip_edit::copyRange(*p.store,selection,48000);
    check(copy.ok && copy.images.size()==1 && copy.images[0].at("row").at("length_ticks")==600 &&
          copy.images[0].at("row").at("content_offset_ticks")==200,"range clipboard trims both crossing edges and captures the material offset");
    const auto cut=clip_edit::prepareCutRange(*p.store,selection,48000);
    check(cut.copy.ok && cut.edit.ok && cut.copy.images==copy.images,"Cut captures its clipboard and deletion in one read snapshot");
    check(clip_edit::commitPrepared(*p.store,cut.edit).ok,"Cut range commits one native packet");
    check(db.execAndGet("SELECT count(*) FROM clips").getInt()==2 &&
          db.execAndGet("SELECT length_ticks FROM clips WHERE id=8").getInt64()==200 &&
          db.execAndGet("SELECT pos_ticks FROM clips WHERE id<>8").getInt64()==800 &&
          db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id<>8").getInt64()==800,"delete leaves both outside pieces on the original timeline");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1 &&
          db.execAndGet("SELECT hex(data) FROM event_streams").getString()=="010203","range delete undo restores exact original content");
    const auto paste=clip_edit::preparePasteRange(*p.store,copy,{21},{0,100},48000);
    check(paste.ok && clip_edit::commitPrepared(*p.store,paste).ok,"range paste replaces intersecting destination material");
    check(db.execAndGet("SELECT count(*) FROM clips").getInt()==3 &&
          db.execAndGet("SELECT content_offset_ticks FROM clips WHERE pos_ticks=100").getInt64()==200 &&
          db.execAndGet("SELECT content_offset_ticks FROM clips WHERE pos_ticks=700").getInt64()==700,"paste replaces exactly its span and preserves source-relative material clocks");
    check(History(*p.store).undo().ok,"undo paste as one step");
    const auto duplicate=clip_edit::prepareDuplicateRange(*p.store,selection,48000,true);
    check(duplicate.ok && clip_edit::commitPrepared(*p.store,duplicate).ok,"Duplicate Time inserts a gap and the clipped material in one step");
    check(db.execAndGet("SELECT content_offset_ticks FROM clips WHERE pos_ticks=800").getInt64()==200 &&
          db.execAndGet("SELECT content_offset_ticks FROM clips WHERE pos_ticks=1400").getInt64()==800,"Duplicate Time moves the original tail and places an independent copy");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT length_ticks FROM clips").getInt64()==1000 &&
          History(*p.store).redo().ok,"Duplicate Time undo/redo retains one-step semantics");
    const auto bad=clip_edit::preparePasteRange(*p.store,copy,{}, {0,0},48000);
    check(!bad.ok,"paste refuses a mismatched track mapping");
}

void copySchemaWork() {
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    db.exec("UPDATE tracks SET kind='midi'; UPDATE clips SET kind='midi',pos_ticks=(id-7)*5765760");
    const clip_edit::RangeSelection range{{21},{0,0},{0,3*5765760}};
    const std::array<std::int64_t,3> ids{7,8,9};
    const auto tables = db.execAndGet("SELECT count(*) FROM sqlite_master WHERE type='table'").getInt();
    int queries = 0;
    sqlite3_trace_v2(db.getHandle(), SQLITE_TRACE_STMT, [](unsigned, void* out, void*, void* sql) {
        if (std::string_view(static_cast<const char*>(sql)).find("pragma_foreign_key_list") != std::string_view::npos)
            ++*static_cast<int*>(out);
        return 0;
    }, &queries);
    const auto copied = clip_edit::copySelectedClips(store,range,ids,{});
    sqlite3_trace_v2(db.getHandle(),0,nullptr,nullptr);
    std::printf("SC-1101: %d foreign key queries for %d tables\n",queries,tables);
    check(copied.ok && copied.images.size()==3 && queries<=tables,
          "SC-1101: one schema walk covers the complete clip selection");
    db.exec("CREATE TABLE future_child(id INTEGER PRIMARY KEY, owner INTEGER REFERENCES clips(id) ON DELETE CASCADE);"
            "INSERT INTO future_child VALUES(1,9)");
    const auto blocked = clip_edit::copySelectedClips(store,range,ids,{});
    check(!blocked.ok && blocked.error.find("future_child")!=std::string::npos,
          "SC-1101: a new unknown cascade on the last selected clip still refuses");
}
void copyLinkWork() {
    Project p;
    auto& db = p.store->db();
    db.exec("DELETE FROM clips; UPDATE tracks SET kind='midi';"
            "WITH RECURSIVE c(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM c WHERE i<64) "
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) SELECT i,21,'midi',(i-1)*100,100 FROM c");
    int steps = 0;
    sqlite3_trace_v2(db.getHandle(),SQLITE_TRACE_PROFILE,[](unsigned,void* out,void* raw,void*) {
        auto* stmt = static_cast<sqlite3_stmt*>(raw);
        const std::string_view sql(sqlite3_sql(stmt));
        if (sql.find("alias_of")!=sql.npos)
            *static_cast<int*>(out) += sqlite3_stmt_status(stmt,SQLITE_STMTSTATUS_FULLSCAN_STEP,1);
        return 0;
    },&steps);
    const clip_edit::RangeSelection range{{21},{0,0},{0,1600}};
    const auto copy = clip_edit::copyRange(*p.store,range,48000);
    sqlite3_trace_v2(db.getHandle(),0,nullptr,nullptr);
    std::printf("SC-1102: %d scan steps looking for clip links\n",steps);
    check(copy.ok && copy.images.size()==16 && steps<=64,"SC-1102: one pass proves there are no clip links");
    db.exec("UPDATE clips SET alias_of=16 WHERE id=64");
    const auto linked = clip_edit::copyRange(*p.store,range,48000);
    check(linked.ok && linked.images.size()==16 && linked.images.back().at("alias_links")==Payload::array({64}),
          "SC-1102: a new link from beyond the selection is still captured");
}
void selectedTrackWork() {
    Project p;
    auto& db = p.store->db();
    db.exec("DELETE FROM clips WHERE id<>8; UPDATE tracks SET kind='midi';"
            "INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Other');"
            "WITH RECURSIVE c(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM c WHERE i<512) "
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) SELECT i+8,22,'midi',i*100,100 FROM c");
    int steps = 0;
    sqlite3_trace_v2(db.getHandle(),SQLITE_TRACE_PROFILE,[](unsigned,void* out,void* raw,void*) {
        auto* stmt = static_cast<sqlite3_stmt*>(raw);
        const std::string_view sql(sqlite3_sql(stmt));
        if (sql.find("SELECT id FROM clips WHERE track_id=")!=sql.npos)
            *static_cast<int*>(out) += sqlite3_stmt_status(stmt,SQLITE_STMTSTATUS_VM_STEP,1);
        return 0;
    },&steps);
    const auto copy = clip_edit::copyRange(*p.store,{{21},{0,0},{0,5765760}},48000);
    const auto paste = clip_edit::preparePasteRange(*p.store,copy,{21},{0,11531520},48000);
    sqlite3_trace_v2(db.getHandle(),0,nullptr,nullptr);
    std::printf("SC-1103: %d VM steps selecting clips for one track\n",steps);
    check(copy.ok && copy.images.size()==1 && paste.ok && steps>0 && steps<512,
          "SC-1103: copy and paste do not walk every other track on the same lane");
}
void sparseClipboardAutomation() {
    Project project;
    auto& store=*project.store;
    auto& db=store.db();
    db.exec("DELETE FROM clips;"
            "UPDATE tracks SET kind='midi' WHERE id=21;"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
            "(7,21,'midi',0,5765760),(8,21,'midi',5765760,11531520),"
            "(9,21,'midi',17297280,5765760),(10,21,'midi',51891840,11531520);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,default_value) "
            "VALUES(91,'track',21,'pan',0.0)");
    constexpr std::int64_t q=5765760;
    const auto point=[](std::int64_t time,double value,std::uint64_t id) {
        AutomationPoint result{};
        result.time=time;result.value=value;result.point_id=id;
        return result;
    };
    const auto first=point(q/2,0.125,11), sourceGap=point(2*q,0.375,12), second=point(7*q/2,0.75,13);
    const auto destinationGap=point(10*q,0.5,15);
    const auto authored=writeStream<AutomationPoint>(FourCC::Automation,std::array{
        first,sourceGap,second,point(17*q/2,0.25,14),destinationGap,point(23*q/2,0.625,16),
    });
    check(store.putAutomationData(91,{},authored),"SC-179 seed automation on both picked clips and their gaps");
    const auto hasPoint=[&](std::int64_t time,double value,std::optional<std::uint64_t> id={}) {
        const auto bytes=store.getAutomationData(91,{});
        if(!bytes)return false;
        const auto points=StreamReader<AutomationPoint>(*bytes,FourCC::Automation).all();
        return points && std::any_of(points->begin(),points->end(),[&](const auto& record) {
            return record.time==time && record.value==value && (!id || record.point_id==*id);
        });
    };
    const clip_edit::RangeSelection selection{{21},{0,0},{0,4*q}};
    const std::array<std::int64_t,2> picked{7,9};
    const edit_plan::Options options{48000,{}};
    const auto clipboard=clip_edit::copySelectedClips(store,selection,picked,options);
    const auto paste=clip_edit::preparePasteRange(store,clipboard,{21},{0,8*q},options);
    const auto pasted=clip_edit::commitPrepared(store,paste);
    check(pasted.ok && hasPoint(8*q+first.time,first.value) && hasPoint(8*q+second.time,second.value) &&
          hasPoint(destinationGap.time,destinationGap.value,destinationGap.point_id) &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id=10").getInt()==1,
          "SC-179 sparse Paste carries both picked envelopes and keeps the destination gap intact");
    check(pasted.ok && History(store).undo().ok && store.getAutomationData(91,{})==authored &&
          db.execAndGet("SELECT count(*) FROM clips").getInt()==4,
          "SC-179 one Undo restores the original automation bytes and clips after sparse Paste");

    const auto cut=clip_edit::prepareCutClips(store,selection,picked,options);
    check(cut.copy.ok && edit_plan::describe(cut.edit).ok,"SC-179 sparse Cut retains its placement description");
    const auto cutResult=clip_edit::commitPrepared(store,cut.edit);
    check(cutResult.ok && !hasPoint(first.time,first.value) && !hasPoint(second.time,second.value) &&
          hasPoint(sourceGap.time,sourceGap.value,sourceGap.point_id) &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id IN (7,9)").getInt()==0 &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id=8").getInt()==1,
          "SC-179 sparse Cut removes the picked clips and their automation while retaining the source gap");
    check(cutResult.ok && History(store).undo().ok && store.getAutomationData(91,{})==authored &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id IN (7,8,9,10)").getInt()==4,
          "SC-179 one Undo restores the original automation bytes and clip identities after sparse Cut");
}

void rangeMoveRefusalsAndNoOps() {
    Project project;
    auto& store=*project.store;
    auto& db=store.db();
    db.exec("DELETE FROM clips;"
            "UPDATE tracks SET kind='midi' WHERE id=21;"
            "INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Alias');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,alias_of) VALUES"
            "(8,21,'midi',0,5765760,NULL),(9,22,'midi',0,5765760,8);"
            "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'010203')");
    constexpr std::int64_t beat=5765760;
    const edit_plan::Options options{48000,{}};
    const auto head=OpJournal(store).headSeq();
    const clip_edit::RangeSelection whole{{21},{0,0},{0,beat}};
    const clip_edit::RangeSelection middle{{21},{0,beat/4},{0,3*beat/4}};
    const auto empty=clip_edit::prepareMoveRange(store,{{21},{0,beat},{0,2*beat}},{0,0},options);
    check(empty.ok && empty.requests.empty() && clip_edit::commitPrepared(store,empty).ok,
          "SC-180 moving empty time over a clip does not clear it");
    const auto same=clip_edit::prepareMoveRange(store,middle,middle.begin,options);
    check(same.ok && same.requests.empty() && clip_edit::commitPrepared(store,same).ok,
          "SC-180 moving to the original position does not split the source");

    const auto ownsAlias=clip_edit::prepareMoveRange(store,whole,{0,2*beat},options);
    const auto crossesAliasSource=clip_edit::prepareMoveRange(store,middle,{0,2*beat},options);
    const auto alias=clip_edit::prepareMoveRange(store,{{22},whole.begin,whole.end},{0,2*beat},options);
    check(!ownsAlias.ok && ownsAlias.error.find("linked clips")!=std::string::npos &&
          !crossesAliasSource.ok && crossesAliasSource.error.find("linked clips")!=std::string::npos &&
          !alias.ok && alias.error.find("linked clips")!=std::string::npos,
          "SC-180 refuses incoming and outgoing alias links before copying or splitting");
    check(OpJournal(store).headSeq()==head && db.execAndGet("SELECT count(*) FROM clips").getInt()==2 &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id=8 AND pos_ticks=0 AND length_ticks=5765760").getInt()==1 &&
          db.execAndGet("SELECT alias_of FROM clips WHERE id=9").getInt64()==8 &&
          db.execAndGet("SELECT hex(data) FROM event_streams WHERE id=61 AND clip_id=8").getString()=="010203",
          "SC-180 no-ops and refusals leave the original rows, note bytes, and journal intact");
}

void rangeMoveAutomation() {
    Project project;
    auto& store=*project.store;
    auto& db=store.db();
    db.exec("DELETE FROM clips;"
            "UPDATE tracks SET kind='midi' WHERE id=21;"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
            "(7,21,'midi',5765760,5765760),(9,21,'midi',23063040,5765760);"
            "DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,default_value) "
            "VALUES(91,'track',21,'pan',0.0)");
    constexpr std::int64_t q=5765760;
    constexpr std::int64_t samplesPerQuarter=24000;
    AutomationPoint first{},gap{},second{},outside{};
    first.time=3*q/2;first.value=0.125;first.point_id=11;
    gap.time=5*q/2;gap.value=0.375;gap.point_id=12;
    second.time=9*q/2;second.value=0.75;second.point_id=13;
    outside.time=8*q;outside.value=0.875;outside.point_id=14;
    const auto envelope=writeStream<AutomationPoint>(FourCC::Automation,std::array{first,gap,second,outside});
    check(store.putAutomationData(91,{},envelope),"SC-180 seed automation within and between the clips");

    const clip_edit::RangeSelection selection{{21},{0,q},{0,5*q}};
    const edit_plan::Options options{48000,{}};
    const auto move=clip_edit::prepareMoveRange(store,selection,{0,3*q},options);
    const auto moved=clip_edit::commitPrepared(store,move);
    check(moved.ok && move.requests.size()==1 && move.requests.front().label=="Move Material" &&
          db.execAndGet("SELECT count(*) FROM clips WHERE pos_ticks IN (17297280,34594560) AND length_ticks=5765760").getInt()==2,
          "SC-180 moves the overlapping range as one packet with a gap between the moved clips");
    const AutomationProgram program(rows::readModel(store),48000);
    const auto* lane=program.lane(91);
    check(lane && program.problems().empty() && valueAt(*lane,3*samplesPerQuarter/2)==0.0 &&
          valueAt(*lane,7*samplesPerQuarter/2)==first.value && valueAt(*lane,9*samplesPerQuarter/2)==gap.value &&
          valueAt(*lane,13*samplesPerQuarter/2)==second.value && valueAt(*lane,8*samplesPerQuarter)==outside.value,
          "SC-180 clears source automation before placing the overlapping destination, including automation in the clip gap");
    check(moved.ok && History(store).undo().ok && store.getAutomationData(91,{})==envelope &&
          db.execAndGet("SELECT count(*) FROM clips WHERE (id=7 AND pos_ticks=5765760) OR (id=9 AND pos_ticks=23063040)").getInt()==2,
          "SC-180 one Undo restores the original clip identities and exact automation bytes");
}

void clockSharing() {
    Project p;auto& db=p.store->db();auto previous=SnapshotBuilder::fromStore(*p.store);
    db.exec("INSERT INTO clip_playback_details(clip_id) VALUES(7)");
    const std::array<const char*,10> edits={
        "content_offset_ns=0","source_end_ns=0","loop_begin_ns=0,loop_end_ns=3","loop_begin_ns=1","loop_end_ns=4",
        "in_begin_ns=0,in_end_ns=3","in_begin_ns=1","in_end_ns=4",
        "out_begin_ns=0,out_end_ns=3","out_begin_ns=1,out_end_ns=4"};
    for(const auto* fields:edits) {
        db.exec(std::string("UPDATE clip_playback_details SET ")+fields+" WHERE clip_id=7");
        auto next=SnapshotBuilder::fromStore(*p.store,*previous);
        check(next->tracks[0]->clips[0]!=previous->tracks[0]->clips[0] &&
              next->tracks[0]->clips[1]==previous->tracks[0]->clips[1],"each source/fade clock changes only its clip's structural sharing");
        previous=std::move(next);
    }
    const auto text=textproj::projectStore(*p.store).text;
    check(text.find("contentOffsetNs 0")!=std::string::npos && text.find("fadeInBeginNs 1")!=std::string::npos,"projection preserves source clocks and retained fade domains");
    p.store.reset();StoreError error{};p.store=Store::open(p.temporary.path()/"song.adi",error);
    const auto reopened=SnapshotBuilder::fromStore(*p.store);
    check(reopened->tracks[0]->clips[0]->contentOffsetNs==0 &&
          reopened->tracks[0]->clips[0]->fadeClockNs[3]==4,"reopen preserves exact optional clocks");
}

void pureLoopAndCut() {
    Project p;auto& db=p.store->db();
    const auto cut=clip_edit::prepareCutClip(*p.store,8,48000);
    check(cut.copy.ok && cut.edit.ok && clip_edit::commitPrepared(*p.store,cut.edit).ok &&
          History(*p.store).undo().ok,"Cut Clip captures a coherent clipboard and one undoable deletion");
    db.exec("DELETE FROM clips");
    const auto before=Payload({{"on",false},{"start",0},{"end",5765760}}).dump();
    SQLite::Statement insert(db,"INSERT INTO session_state(key,value) VALUES('transport.loop',?)");insert.bind(1,before);insert.exec();
    const auto silence=clip_edit::prepareInsertSilence(*p.store,0,5765760,48000);
    check(silence.ok && silence.requests.size()==1 && silence.requests[0].payload.at("changes").size()==1 &&
          silence.requests[0].payload.at("changes")[0].at("table")=="extensions" &&
          clip_edit::commitPrepared(*p.store,silence).ok &&
          readTransportSettings(*p.store).loopStartTicks==5765760 &&
          readTransportSettings(*p.store).loopEndTicks==2*5765760,
          "Insert Silence can shift a saved loop with no other arrangement rows");
    check(History(*p.store).undo().ok && !arranger_loop::loopRow(db) &&
          db.execAndGet("SELECT value FROM session_state WHERE key='transport.loop'").getString()==before &&
          readTransportSettings(*p.store).loopStartTicks==0 &&
          History(*p.store).redo().ok && readTransportSettings(*p.store).loopStartTicks==5765760,
          "a loop-only time insertion has exact undo and redo");
    Project other;
    for(const char* side:{"in","out"}) {
        bool rejected=false;
        try {other.store->db().exec(std::string("INSERT INTO clip_playback_details(clip_id,")+side+"_begin_ns) VALUES(7,0)");}
        catch(const std::exception&){rejected=true;}
        check(rejected,"schema refuses a retained fade begin without its end");
    }
}

// Switching Loop outside Undo must not block Undo/Redo of a time edit that moved
// the journaled brace, while a journaled brace move invalidates a stale time edit.
void loopSetAfterTimeEdit() {
    Project p;auto& db=p.store->db();
    db.exec("DELETE FROM clips WHERE id<>8;UPDATE clips SET length_ticks=1000 WHERE id=8");
    const std::int64_t bar=5765760;
    const auto loopIs=[&](bool on,std::int64_t start,std::int64_t end) {
        const auto value=readTransportSettings(*p.store);
        return value.loopEnabled==on && value.loopStartTicks==start && value.loopEndTicks==end;
    };
    const auto setLoop=[&](Payload payload) {
        OpRequest request;request.opType="transport.setLoop";request.payload=std::move(payload);
        return OpJournal(*p.store).commit(request).ok;
    };
    const auto setRange=[&](std::int64_t start,std::int64_t end) {
        OpRequest request;request.opType="arranger.setLoopRange";request.payload={{"start",start},{"end",end}};
        return OpJournal(*p.store).commit(request).ok;
    };
    check(setLoop({{"on",true},{"start",bar},{"end",2*bar}}) && loopIs(true,bar,2*bar),"the loop brace is set by its transport command");
    const auto before=digestProject(*p.store).text;
    const auto silence=clip_edit::prepareInsertSilence(*p.store,0,bar,48000);
    check(silence.ok && clip_edit::commitPrepared(*p.store,silence).ok && loopIs(true,2*bar,3*bar) &&
          db.execAndGet("SELECT pos_ticks FROM clips WHERE id=8").getInt64()==bar,"Insert Silence moves the clip and the loop brace");
    const auto after=digestProject(*p.store).text;

    check(setLoop({{"on",false}}) && loopIs(false,2*bar,3*bar),"the Loop switch goes off with no Undo step");
    const auto undone=History(*p.store).undo();
    check(undone.ok,("Undo of the time edit goes through after the Loop switch: "+undone.error).c_str());
    check(digestProject(*p.store).text==before,"Undo restores every project row after the Loop switch");
    check(loopIs(false,bar,2*bar),"Undo puts the brace back and leaves the switch as it was set");
    const auto redone=History(*p.store).redo();
    check(redone.ok,("Redo of the time edit goes through after the Loop switch: "+redone.error).c_str());
    check(digestProject(*p.store).text==after,"Redo repeats the time edit after the Loop switch");
    check(loopIs(false,2*bar,3*bar),"Redo moves the brace again and leaves the switch as it was set");

    check(setRange(4*bar,6*bar) && loopIs(false,4*bar,6*bar),"moving the brace authors an undoable step");
    const auto undoneRange=History(*p.store).undo();
    check(undoneRange.ok && digestProject(*p.store).text==after && loopIs(false,2*bar,3*bar),
          "Undo of the brace move restores the time-edited brace");
    const auto undoneEdit=History(*p.store).undo();
    check(undoneEdit.ok && digestProject(*p.store).text==before && loopIs(false,bar,2*bar),
          "Undo of the time edit restores the project rows and prior brace");

    // A new edit prepared before a journaled loop range edit is refused whole.
    const auto stale=clip_edit::prepareInsertSilence(*p.store,0,bar,48000);
    check(stale.ok && setRange(4*bar,6*bar),"author a new loop brace after preparation");
    const auto rows=digestProject(*p.store).text;
    check(!clip_edit::commitPrepared(*p.store,stale).ok &&
          digestProject(*p.store).text==rows && loopIs(false,4*bar,6*bar),
          "an edit prepared before the loop changed is refused whole");
}

void arrangementTimeLoop() {
    constexpr auto q = textproj::kPPQ;
    constexpr auto defaultEnd = 4 * textproj::kWhole;
    const auto switchLoop = [](Store &store, bool on) {
        OpRequest request;
        request.opType = "transport.setLoopEnabled";
        request.payload = {{"on", on}};
        return OpJournal(store).commit(request).ok;
    };
    const auto is = [](Store &store, bool on, std::int64_t start, std::int64_t end) {
        const auto t = readTransportSettings(store);
        return t.loopEnabled == on && t.loopStartTicks == start && t.loopEndTicks == end;
    };
    const auto hasBrace = [](Store &store) {
        return arranger_loop::loopRow(store.db()).has_value();
    };
    const auto splice = [](Payload before, Payload after) {
        OpRequest request;
        request.opType = "arranger.splice";
        request.payload = {{"id", 0}, {"changes", Payload::array()},
                           {"loop", {{"before", std::move(before)}, {"after", std::move(after)}}}};
        return request;
    };
    {
        Project p;
        auto &store = *p.store;
        store.db().exec("DELETE FROM clips");
        History history(store);
        const auto insert = [&] { return clip_edit::prepareInsertSilence(store, q, q, 48000); };
        const auto off = insert();
        check(off.ok && off.requests.empty() && !hasBrace(store),
              "time edits in an empty Set leave the inactive default brace implicit");
        check(switchLoop(store, true) && !hasBrace(store), "turning on the default Loop still leaves the geometry implicit");
        const auto active = insert();
        check(active.ok && switchLoop(store, false) && clip_edit::commitPrepared(store, active).ok &&
                  hasBrace(store) && is(store, false, 0, defaultEnd + q),
              "Insert Silence captures the active default brace and moves it after an intervening switch");
        check(switchLoop(store, true) && history.undo().ok && !hasBrace(store) && is(store, true, 0, defaultEnd),
              "Undo restores the implicit default brace and leaves the latest Loop switch on");
        check(switchLoop(store, false) && history.redo().ok && hasBrace(store) && is(store, false, 0, defaultEnd + q),
              "Redo moves the captured brace without re-enabling Loop");

        check(history.undo().ok && switchLoop(store, true), "return to the active implicit brace before time pasting");
        const auto range = clip_edit::copyRange(store, {{21}, {0, 0}, {0, q}}, 48000);
        const auto pasted = clip_edit::preparePasteRange(store, range, {21}, {0, q}, 48000, true);
        check(pasted.ok && clip_edit::commitPrepared(store, pasted).ok && is(store, true, 0, defaultEnd + q) &&
                  history.undo().ok && !hasBrace(store),
              "inserting empty copied time still moves the brace as one undoable Paste Time");
        const auto duplicate = clip_edit::prepareDuplicateTime(store, 0, q, 48000);
        check(duplicate.ok && clip_edit::commitPrepared(store, duplicate).ok && is(store, true, 0, defaultEnd + q) &&
                  history.undo().ok && !hasBrace(store),
              "whole-Set Duplicate Time carries the same implicit brace through its merged splice packet");

        const auto stale = insert();
        OpRequest rangeEdit;
        rangeEdit.opType = "arranger.setLoopRange";
        rangeEdit.payload = {{"start", q}, {"end", 3 * q}};
        check(stale.ok && OpJournal(store).commit(rangeEdit).ok && !clip_edit::commitPrepared(store, stale).ok &&
                  is(store, true, q, 3 * q),
              "a prepared insertion refuses a brace authored after it captured absence");
    }
    {
        Project p;
        auto &store = *p.store;
        store.db().exec("DELETE FROM clips");
        OpRequest punch;
        punch.opType = "transport.setPunch";
        punch.payload = {{"in", false}, {"out", true}};
        check(OpJournal(store).commit(punch).ok && !hasBrace(store) && is(store, false, 0, defaultEnd),
              "Punch-Out alone uses the implicit default brace");
        const auto insert = clip_edit::prepareInsertSilence(store, q, q, 48000);
        History history(store);
        check(insert.ok && clip_edit::commitPrepared(store, insert).ok && is(store, false, 0, defaultEnd + q) &&
                  readTransportSettings(store).punchOut,
              "Insert Silence moves the active Punch-Out position with Loop off");
        check(history.undo().ok && !hasBrace(store) && is(store, false, 0, defaultEnd) &&
                  readTransportSettings(store).punchOut && history.redo().ok &&
                  is(store, false, 0, defaultEnd + q) && readTransportSettings(store).punchOut,
              "Undo and Redo restore the Punch-Out position and keep the Punch and Loop switches");
    }
    for (const bool separateSwitch : {false, true}) {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        db.exec("DELETE FROM clips");
        SQLite::Statement row(db, "INSERT INTO session_state(key,value) VALUES('transport.loop',?)");
        row.bind(1, Payload{{"on", !separateSwitch}, {"start", q}, {"end", 2 * q}}.dump());
        row.exec();
        check((!separateSwitch || switchLoop(store, true)) && is(store, true, q, 2 * q),
              "a saved brace can be active with or without the independent switch key");
        const auto removed = clip_edit::prepareDeleteTime(store, 0, 2 * q, 48000);
        History history(store);
        check(removed.ok && clip_edit::commitPrepared(store, removed).ok && is(store, false, 0, q) &&
                  history.nextUndo() && history.nextUndo()->opCount == 1,
              "Delete Time preserves a positive brace and disables Loop in the same accepted edit");
        check(history.undo().ok && is(store, false, q, 2 * q),
              "Undo restores a fully removed brace without reenabling Loop, including in an older Set");
        check(switchLoop(store, true) && history.redo().ok && is(store, true, 0, q),
              "Redo restores the brace and preserves a later manual Loop switch");
    }
    {
        Project p;
        auto &store = *p.store;
        store.db().exec("DELETE FROM clips WHERE id<>8; UPDATE clips SET pos_ticks=11531520 WHERE id=8");
        check(switchLoop(store, true), "enable the default brace above one musical MIDI clip");
        ProjectView view;
        view.refresh(store);
        const auto edit = clip_edit::prepareInsertSilence(store, q, q, 48000);
        check(edit.ok && edit.requests.size() == 1 && edit.requests.front().payload.at("changes").size() == 2,
              "one splice captures the MIDI move and the brace move");
        if (!edit.requests.empty()) {
            auto clipOnly = edit.requests.front();
            Payload onlyClip = Payload::array();
            for (const auto &change : clipOnly.payload.at("changes"))
                if (change.at("table") == "clips") onlyClip.push_back(change);
            clipOnly.payload["changes"] = std::move(onlyClip);
            check(view.prepareLocalEdit(store, clipOnly) && !view.prepareLocalEdit(store, edit.requests.front()),
                  "a splice changing the brace requires a full view refresh even with only one clip move");
        }
    }
    {
        Project p;
        auto &store = *p.store;
        OpJournal journal(store);
        const auto head = journal.headSeq();
        const auto legacyBefore = Payload{{"on", true}, {"start", q}, {"end", 2 * q}}.dump();
        const auto before = Payload{{"on", false}, {"start", q}, {"end", 2 * q}}.dump();
        const auto after = Payload{{"on", false}, {"start", 0}, {"end", q}}.dump();
        const auto forgedImplicit = journal.commit(splice(nullptr, legacyBefore));
        check(!forgedImplicit.ok && forgedImplicit.error.find("cannot change the Loop switch") != std::string::npos &&
                  journal.headSeq() == head && !hasBrace(store) && is(store, false, 0, defaultEnd),
              "a raw splice cannot turn on Loop when the brace is absent");
        const auto setLegacy = [&](const std::string &value) {
            SQLite::Statement row(store.db(), "INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.loop',?)");
            row.bind(1, value);
            row.exec();
        };
        setLegacy(legacyBefore);
        const auto forgedAuthored = journal.commit(splice(legacyBefore, after));
        check(!forgedAuthored.ok && forgedAuthored.error.find("cannot change the Loop switch") != std::string::npos &&
                  journal.headSeq() == head && is(store, true, q, 2 * q),
              "a raw splice cannot turn off the Loop switch in a legacy-only project");

        setLegacy(before);
        const auto committed = journal.commit(splice(before, after));
        if (!committed.ok) throw std::runtime_error(committed.error);
        // Reconstruct the pre-change operation and inverse on the recorded history row.
        const auto historical = encodePayload(splice(legacyBefore, after).payload);
        const auto inverse = encodePayload(splice(after, legacyBefore).payload);
        SQLite::Statement replace(store.db(), "UPDATE ops SET payload=?,inverse=? WHERE seq=?");
        replace.bind(1, historical.data(), static_cast<int>(historical.size()));
        replace.bind(2, inverse.data(), static_cast<int>(inverse.size()));
        replace.bind(3, committed.seqs.front());
        replace.exec();
        History history(store);
        check(is(store, false, 0, q) && history.undo().ok && is(store, false, q, 2 * q) &&
                  history.redo().ok && is(store, false, 0, q),
              "a historical splice with a legacy switch change still undoes and redoes only its saved positions");
    }
}

// SC-186: both repairs of a fragmentary bar are one time edit each. A 3/4 bar
// at beat 4 is cut short by a 4/4 marker at beat 6; a clip, a tempo change and
// a locator sit across it. Undo and Redo compare every stored row.
void fragmentaryBarRepair() {
    constexpr std::int64_t q=5765760;
    for(const bool complete:{true,false}) {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips WHERE id<>8;UPDATE clips SET pos_ticks=17297280,length_ticks=23063040 WHERE id=8;"
                "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'010203');"
                "DELETE FROM time_signature_map;INSERT INTO time_signature_map(id,pos_ticks,numerator,denominator) "
                "VALUES(1,0,4,4),(2,23063040,3,4),(3,34594560,4,4);"
                "DELETE FROM tempo_map;INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120),(2,23063040,90);"
                "INSERT INTO markers(id,pos_ticks,kind) VALUES(91,28828800,'position');"
                "UPDATE project SET length_ticks=46126080");
        const auto meter=[&](std::int64_t id) {
            SQLite::Statement row(db,"SELECT pos_ticks FROM time_signature_map WHERE id=?");row.bind(1,id);
            return row.executeStep()?row.getColumn(0).getInt64():-1;
        };
        const auto before=digestProject(*p.store).text;const auto head=History(*p.store).head();
        const auto edit=complete?clip_edit::prepareCompleteFragmentaryBar(*p.store,4*q,q,48000)
                                :clip_edit::prepareDeleteTime(*p.store,4*q,6*q,48000);
        const auto committed=edit.ok?clip_edit::commitPrepared(*p.store,edit):CommitResult{};
        check(edit.ok && committed.ok,(std::string(complete?"Complete":"Delete")+" Fragmentary Bar commits: "+
                                       edit.error+committed.error).c_str());
        if(!committed.ok)continue;
        if(complete)
            check(meter(1)==0 && meter(2)==4*q && meter(3)==7*q,
                  "Complete Fragmentary Bar keeps the short bar's meter and moves the next one a beat later");
        else
            check(meter(1)==0 && meter(2)==-1 && meter(3)==4*q,
                  "Delete Fragmentary Bar Time removes the short bar and its meter");
        const auto after=digestProject(*p.store).text;
        check(History(*p.store).undo().ok && History(*p.store).head()==head && digestProject(*p.store).text==before,
              complete?"one Undo of Complete Fragmentary Bar restores every project row":
                       "one Undo of Delete Fragmentary Bar Time restores every project row");
        check(History(*p.store).redo().ok && digestProject(*p.store).text==after,
              complete?"Redo of Complete Fragmentary Bar repeats every project row":
                       "Redo of Delete Fragmentary Bar Time repeats every project row");
    }
}

// Delete Clip takes the lanes the clip itself owns (owner_kind 'clip'), which
// no foreign key removes; Undo and Redo compare every stored row. A split
// keeps the lane on the left piece. A clip.delete logged before such lanes were
// captured keeps its recorded meaning: its Redo leaves them, so its Undo can
// still restore everything.
void clipOwnedLaneDeletion() {
    const auto orphans=[](Store& store) {
        return store.db().execAndGet("SELECT COUNT(*) FROM automation_lanes WHERE owner_kind='clip' AND "
                                     "owner_id NOT IN (SELECT id FROM clips)").getInt();
    };
    const auto lane=[](std::int64_t id,std::int64_t clip) {
        OpRequest request;request.opType="automation.createLane";
        request.payload={{"id",id},{"row",{{"id",id},{"owner_kind","clip"},{"owner_id",clip},{"param_ref","gain"},
            {"param_name","Gain"},{"time_base",0},{"value_domain","normalized"},{"unit",""},{"default_value",0.5},
            {"min_value",nullptr},{"max_value",nullptr},{"enabled",1},{"visible",0},{"height",0}}}};
        return request;
    };
    const auto deletion=[](std::int64_t clip) {
        OpRequest request;request.opType="clip.delete";request.payload={{"id",clip}};return request;
    };
    {
        Project p;
        check(OpJournal(*p.store).commit(lane(501,8)).ok,"a lane owned by a clip is created");
        p.store->db().exec("INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(601,501,NULL,X'00')");
        const auto before=digestProject(*p.store).text;
        check(OpJournal(*p.store).commit(deletion(8)).ok && orphans(*p.store)==0,
              "Delete Clip takes the lanes the clip owns with it");
        const auto after=digestProject(*p.store).text;
        check(History(*p.store).undo().ok && digestProject(*p.store).text==before,
              "Undo of Delete Clip brings back the clip and its own lane, row for row");
        check(History(*p.store).redo().ok && digestProject(*p.store).text==after && orphans(*p.store)==0,
              "Redo of Delete Clip takes them again, row for row");
    }
    {
        Project p;
        check(OpJournal(*p.store).commit(lane(502,7)).ok,"a lane owned by a clip is created");
        const auto split=clip_edit::prepareSplit(*p.store,7,17,{0,2882880},48000);
        check(split.ok && clip_edit::commitPrepared(*p.store,split).ok &&
              p.store->db().execAndGet("SELECT owner_id FROM automation_lanes WHERE id=502").getInt64()==7 &&
              p.store->db().execAndGet("SELECT COUNT(*) FROM automation_lanes").getInt()==1,
              "a split keeps the clip's own lane on the left piece and gives the right piece none");
    }
    {
        // A log written before: its recorded inverse has no lanes.
        Project p;
        check(OpJournal(*p.store).commit(lane(503,8)).ok,"a lane owned by a clip is created");
        const auto before=digestProject(*p.store).text;
        const auto removed=OpJournal(*p.store).commit(deletion(8));
        check(removed.ok,"Delete Clip commits");
        if(!removed.ok)return;
        auto& db=p.store->db();
        SQLite::Statement read(db,"SELECT inverse FROM ops WHERE seq=?");read.bind(1,removed.seqs.back());
        check(read.executeStep(),"the deletion's inverse is logged");
        const auto* bytes=static_cast<const std::byte*>(read.getColumn(0).getBlob());
        std::string error;const std::span<const std::byte> logged(bytes,static_cast<std::size_t>(read.getColumn(0).getBytes()));
        auto inverse=decodeFromLog(logged,error);
        read.reset();
        check(inverse && inverse->contains("owned_lanes"),"the inverse records the clip's own lane");
        if(!inverse)return;
        inverse->erase("owned_lanes");
        // The deletion of an older build left the lane where it was.
        check(History(*p.store).undo().ok,"Undo before writing the older log");
        const auto legacy=encodePayload(*inverse);
        SQLite::Statement replace(db,"UPDATE ops SET inverse=? WHERE seq=?");
        replace.bind(1,legacy.data(),static_cast<int>(legacy.size()));replace.bind(2,removed.seqs.back());replace.exec();
        check(History(*p.store).redo().ok && db.execAndGet("SELECT COUNT(*) FROM automation_lanes WHERE id=503").getInt()==1,
              "Redo of an older Delete Clip leaves the lane its Undo cannot restore");
        check(History(*p.store).undo().ok && digestProject(*p.store).text==before,
              "and its Undo still restores every stored row");
    }
    // A MIDI mapping that targets the clip (MIDI Learn on a clip's own lane
    // makes one) goes with it, as a deleted track takes its clips' mappings.
    const auto mapping=[](std::int64_t id,std::int64_t clip) {
        OpRequest request;request.opType="controller.bind";
        request.payload={{"id",id},{"binding",{{"device_name","Port"},{"protocol","midi"},{"channel",1},
            {"msg_type","cc"},{"msg_num",20},{"osc_path",nullptr},{"target_kind","clip"},{"target_id",clip},
            {"target_param","gain"},{"mode",0},{"takeover",0},{"range_min",0.0},{"range_max",1.0},{"enabled",true}}}};
        return request;
    };
    const auto mapped=[](Store& store) {
        return store.db().execAndGet("SELECT COUNT(*) FROM controller_maps WHERE target_kind='clip' AND "
                                     "target_id NOT IN (SELECT id FROM clips)").getInt();
    };
    {
        Project p;
        check(OpJournal(*p.store).commit(lane(504,8)).ok && OpJournal(*p.store).commit(mapping(71,8)).ok &&
              OpJournal(*p.store).commit(mapping(72,7)).ok,"two clips get a mapping each");
        const auto before=digestProject(*p.store).text;
        const auto liveBefore=readControllerBindings(*p.store);
        check(liveBefore.size()==2,"both mappings are live before the delete");
        check(OpJournal(*p.store).commit(deletion(8)).ok && mapped(*p.store)==0 && orphans(*p.store)==0 &&
              p.store->db().execAndGet("SELECT COUNT(*) FROM controller_maps WHERE id=72").getInt()==1,
              "Delete Clip takes the mapping that targets it, and no other");
        const auto liveAfterDelete=readControllerBindings(*p.store);
        check(liveAfterDelete.size()==1 && liveAfterDelete[0].id==72,
              "the live bindings no longer dispatch the deleted clip's mapping");
        const auto after=digestProject(*p.store).text;
        check(History(*p.store).undo().ok && digestProject(*p.store).text==before,
              "Undo of Delete Clip brings back its mapping, row for row");
        const auto liveAfterUndo=readControllerBindings(*p.store);
        check(liveAfterUndo.size()==2 && liveAfterUndo[0].id==71 && liveAfterUndo[0].binding==liveBefore[0].binding &&
              liveAfterUndo[1].id==72 && liveAfterUndo[1].binding==liveBefore[1].binding,
              "Undo of Delete Clip restores the live binding, not only the row");
        check(History(*p.store).redo().ok && digestProject(*p.store).text==after && mapped(*p.store)==0,
              "Redo of Delete Clip takes the mapping again, row for row");
        const auto liveAfterRedo=readControllerBindings(*p.store);
        check(liveAfterRedo.size()==1 && liveAfterRedo[0].id==72,
              "Redo of Delete Clip removes the live binding again");
    }
    {
        Project p;
        check(OpJournal(*p.store).commit(mapping(73,7)).ok,"a clip gets a mapping");
        const auto split=clip_edit::prepareSplit(*p.store,7,17,{0,2882880},48000);
        check(split.ok && clip_edit::commitPrepared(*p.store,split).ok &&
              p.store->db().execAndGet("SELECT target_id FROM controller_maps WHERE id=73").getInt64()==7 &&
              p.store->db().execAndGet("SELECT COUNT(*) FROM controller_maps").getInt()==1,
              "a split keeps the mapping on the left piece and gives the right piece none");
    }
    {
        // A log written before mappings were captured: Redo leaves the mapping.
        Project p;
        check(OpJournal(*p.store).commit(mapping(74,8)).ok,"a clip gets a mapping");
        const auto before=digestProject(*p.store).text;
        const auto removed=OpJournal(*p.store).commit(deletion(8));
        check(removed.ok,"Delete Clip commits");
        if(!removed.ok)return;
        auto& db=p.store->db();
        SQLite::Statement read(db,"SELECT inverse FROM ops WHERE seq=?");read.bind(1,removed.seqs.back());
        check(read.executeStep(),"the deletion's inverse is logged");
        const auto* bytes=static_cast<const std::byte*>(read.getColumn(0).getBlob());
        std::string error;const std::span<const std::byte> logged(bytes,static_cast<std::size_t>(read.getColumn(0).getBytes()));
        auto inverse=decodeFromLog(logged,error);
        read.reset();
        check(inverse && inverse->contains("controller_maps"),"the inverse records the clip's mapping");
        if(!inverse)return;
        inverse->erase("controller_maps");
        check(History(*p.store).undo().ok,"Undo before writing the older log");
        const auto legacy=encodePayload(*inverse);
        SQLite::Statement replace(db,"UPDATE ops SET inverse=? WHERE seq=?");
        replace.bind(1,legacy.data(),static_cast<int>(legacy.size()));replace.bind(2,removed.seqs.back());replace.exec();
        check(History(*p.store).redo().ok && db.execAndGet("SELECT COUNT(*) FROM controller_maps WHERE id=74").getInt()==1,
              "Redo of an older Delete Clip leaves the mapping its Undo cannot restore");
        check(History(*p.store).undo().ok && digestProject(*p.store).text==before,
              "and its Undo still restores every stored row");
    }
    {
        // Same-project copy/cut/paste and Move Material drop streams owned
        // by the source clip's private lane even though captureClipTargets ran.
        Project p;
        auto& db=p.store->db();
        db.exec("DELETE FROM clips WHERE id<>8");
        check(OpJournal(*p.store).commit(lane(505,8)).ok,"a clip-owned lane is created for same-project copy tests");
        db.exec("INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(605,505,8,X'00')");
        const auto before=digestProject(*p.store).text;

        const auto copied=clip_edit::copyClip(*p.store,8,48000);
        check(copied.ok && copied.image.contains("clipTargets"),"copyClip captures clipTargets alongside clip-owned data");
        const auto pasted=clip_edit::preparePaste(*p.store,copied,18,21,{0,5765760},48000);
        check(pasted.ok && clip_edit::commitPrepared(*p.store,pasted).ok &&
              db.execAndGet("SELECT COUNT(*) FROM automation_data WHERE clip_id=18").getInt()==0 &&
              db.execAndGet("SELECT COUNT(*) FROM pragma_foreign_key_check").getInt()==0,
              "same-project paste drops automation_data belonging to the source clip's owned lane");
        check(OpJournal(*p.store).commit(deletion(8)).ok &&
              db.execAndGet("SELECT COUNT(*) FROM automation_lanes WHERE id=505").getInt()==0 &&
              db.execAndGet("SELECT COUNT(*) FROM pragma_foreign_key_check").getInt()==0,
              "deleting the original after same-project paste leaves no dangling reference on the copy");
        History history(*p.store);
        check(history.undo().ok && history.undo().ok && digestProject(*p.store).text==before,
              "Undo restores the clip and its owned lane after same-project copy/paste and delete");

        const auto cut=clip_edit::prepareCutClip(*p.store,8,48000);
        check(cut.edit.ok && clip_edit::commitPrepared(*p.store,cut.edit).ok,"cut clip with owned lane commits");
        const auto repasted=clip_edit::preparePaste(*p.store,cut.copy,19,21,{0,5765760},48000);
        check(repasted.ok && clip_edit::commitPrepared(*p.store,repasted).ok &&
              db.execAndGet("SELECT COUNT(*) FROM clips WHERE id=19").getInt()==1 &&
              db.execAndGet("SELECT COUNT(*) FROM automation_data WHERE clip_id=19").getInt()==0 &&
              db.execAndGet("SELECT COUNT(*) FROM pragma_foreign_key_check").getInt()==0,
              "pasting after Cut Clip succeeds without referencing the deleted owned lane");
        check(history.undo().ok && history.undo().ok && digestProject(*p.store).text==before,
              "Undo restores the clip and its owned lane after Cut and Paste");

        const auto moved=clip_edit::prepareMoveRange(*p.store,{{21},{0,0},{0,5765760}},{0,5765760},
                                                     edit_plan::Options{48000.0,{}});
        check(moved.ok && clip_edit::commitPrepared(*p.store,moved).ok &&
              db.execAndGet("SELECT COUNT(*) FROM clips WHERE track_id=21 AND pos_ticks=5765760").getInt()==1 &&
              db.execAndGet("SELECT COUNT(*) FROM automation_data").getInt()==0 &&
              db.execAndGet("SELECT COUNT(*) FROM pragma_foreign_key_check").getInt()==0,
              "Move Material on a clip with an owned lane succeeds without foreign-key failure");
        check(history.undo().ok && digestProject(*p.store).text==before,
              "Undo restores the clip, owned lane and stream after Move Material");
    }
}

void reusedMediaIds() {
    Project p;auto& db=p.store->db();const std::string original(64,'a'),replacement(64,'b');
    SQLite::Statement media(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(300,?,'original.wav','wav')");
    media.bind(1,original);media.exec();
    db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,0,1024)");
    const auto copy=clip_edit::copyClip(*p.store,7,48000);
    check(copy.ok && copy.image.at("mediaKeys")[0].at("hash")==original,"audio clipboard captures pooled content identity without reading media bytes");
    SQLite::Statement changed(db,"UPDATE media_files SET hash_blake3=? WHERE id=300");changed.bind(1,replacement);changed.exec();
    const auto wrong=clip_edit::preparePaste(*p.store,copy,17,21,{0,5765760},48000);
    check(!wrong.ok && wrong.error.find("media identity")!=std::string::npos,"reused media ID cannot make an old clipboard play another file");
    changed.reset();changed.bind(1,original);changed.exec();
    db.exec("UPDATE media_files SET rel_path='relocated.wav',missing=1 WHERE id=300");
    check(clip_edit::preparePaste(*p.store,copy,17,21,{0,5765760},48000).ok,"same content remains compatible with relocation and a missing-file status change");
    const auto range=clip_edit::copyRange(*p.store,{{21},{0,0},{0,5765760}},48000);
    changed.reset();changed.bind(1,replacement);changed.exec();
    const auto wrongRange=clip_edit::preparePasteRange(*p.store,range,{21},{0,5765760},48000);
    check(range.ok && !wrongRange.ok && wrongRange.error.find("media identity")!=std::string::npos,"range clipboard checks every referenced media identity too");
    db.exec("UPDATE media_files SET hash_blake3='' WHERE id=300");
    const auto legacy=clip_edit::copyClip(*p.store,7,48000);
    db.exec("UPDATE media_files SET rel_path='different-legacy.wav' WHERE id=300");
    check(legacy.ok && !clip_edit::preparePaste(*p.store,legacy,17,21,{0,5765760},48000).ok,"legacy unhashed media retains locator/dimension identity");
}

// Compare every typed cell, including extension columns and absent optional rows.
// Journal metadata is checked separately because successful undo retains its log.
Payload splitRows(Store& store) {
    constexpr std::array<std::pair<const char*,const char*>,9> tables={{
        {"clips","id"},{"event_streams","id"},{"note_expression","id"},
        {"audio_clips","clip_id"},{"automation_data","id"},{"automation_segment_ranges","id"},
        {"clip_properties","clip_id"},{"clip_playback_details","clip_id"},{"clip_warp_fade_domains","clip_id"}
    }};
    Payload result=Payload::object();
    for(const auto& [table,key]:tables) {
        auto& rows=result[table];rows=Payload::array();
        SQLite::Statement query(store.db(),std::string("SELECT * FROM ")+table+" ORDER BY "+key);
        while(query.executeStep()) {
            Payload row=Payload::object();
            for(int column=0;column<query.getColumnCount();++column) {
                const auto cell=query.getColumn(column);Payload value;
                if(cell.isInteger())value=cell.getInt64();
                else if(cell.isFloat())value=cell.getDouble();
                else if(cell.isText())value=cell.getString();
                else if(cell.isBlob()) {
                    std::vector<std::uint8_t> bytes;
                    const auto size=static_cast<std::size_t>(cell.getBytes());
                    if(size!=0) {
                        const auto* data=static_cast<const std::uint8_t*>(cell.getBlob());
                        bytes.assign(data,data+size);
                    }
                    value=Payload::binary(bytes);
                }
                row[query.getColumnName(column)]=Payload::array({cell.getType(),value});
            }
            rows.push_back(std::move(row));
        }
    }
    return result;
}
struct SplitState {
    Payload rows;
    std::int64_t ops=0;
    std::optional<std::int64_t> head;
    int changes=0;
};
SplitState splitState(Store& store) {
    return {splitRows(store),OpJournal(store).count(),OpJournal(store).headSeq(),sqlite3_total_changes(store.db().getHandle())};
}
bool sameSplitState(Store& store,const SplitState& before,bool noWrites) {
    return splitRows(store)==before.rows && OpJournal(store).count()==before.ops &&
        OpJournal(store).headSeq()==before.head &&
        (!noWrites || sqlite3_total_changes(store.db().getHandle())==before.changes);
}
bool splitSpan(SQLite::Database& db,std::int64_t id,int base,std::int64_t position,
               std::int64_t length,std::int64_t offset,bool muted) {
    SQLite::Statement row(db,"SELECT time_base,pos_ticks,length_ticks,pos_ns,length_ns,content_offset_ticks,muted FROM clips WHERE id=?");
    row.bind(1,id);
    if(!row.executeStep() || row.getColumn(0).getInt()!=base || row.getColumn(5).getInt64()!=offset ||
       row.getColumn(6).getInt()!=(muted?1:0))return false;
    const int at=base==0?1:3,absent=base==0?3:1;
    return row.getColumn(at).getInt64()==position && row.getColumn(at+1).getInt64()==length &&
        row.getColumn(absent).isNull() && row.getColumn(absent+1).isNull();
}

void twoPointGeometryAndMute() {
    constexpr std::int64_t q=5765760;
    for(const int storedBase:{0,1})for(const int inputBase:{0,1}) {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0)");
        db.exec("INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(300,'split-source','source.wav','wav',48000,2,240000)");
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,300,240000)");
        if(storedBase==0)
            db.exec("UPDATE clips SET pos_ticks=5765760,length_ticks=23063040,content_offset_ticks=2882880 WHERE id=7");
        else
            db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=500000000,length_ns=2000000000,content_offset_ticks=2882880 WHERE id=7");
        const auto before=splitState(*p.store);
        const clip_edit::TimePoint begin{inputBase,inputBase==0?2*q:1000000000};
        const clip_edit::TimePoint end{inputBase,inputBase==0?4*q:2000000000};
        auto edit=clip_edit::prepareSplit(*p.store,7,17,18,begin,end,48000);
        check(edit.ok && edit.requests.size()==1 && edit.options.expectHead.has_value() &&
              edit.options.expectHead.value()==before.head && sameSplitState(*p.store,before,true),
              "two cuts prepare one operation in either input/stored clock without writing rows, history or optional details");
        if(!edit.ok || edit.requests.size()!=1)continue;
        OpRequest mute;mute.opType="clip.setMute";mute.payload={{"id",17},{"muted",true}};mute.label="Mute selected span";
        edit.requests.push_back(std::move(mute));
        const auto committed=clip_edit::commitPrepared(*p.store,edit);
        check(committed.ok,"caller appends mute for the known middle piece and commits both cuts atomically");
        if(!committed.ok)continue;
        const auto unit=storedBase==0?q:500000000;
        check(splitSpan(db,7,storedBase,unit,unit,q/2,false) &&
              splitSpan(db,17,storedBase,2*unit,2*unit,3*q/2,true) &&
              splitSpan(db,18,storedBase,4*unit,unit,7*q/2,false) &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND content_offset_ns=250000000").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=17 AND content_offset_ns=750000000").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=18 AND content_offset_ns=1750000000").getInt()==1,
              "three contiguous spans keep the source id, nonzero musical offset and pinned audio clock; only the selected middle is muted");
        const auto step=History(*p.store).nextUndo();
        check(step && step->opCount==2 && step->label=="Split Clip" &&
              db.execAndGet("SELECT count(DISTINCT txn_id) FROM ops WHERE tags<>'ephemeral'").getInt()==1,
              "two-cut split and appended mute have one transaction and the split label");
        const auto after=splitRows(*p.store);
        check(History(*p.store).undo().ok && splitRows(*p.store)==before.rows &&
              db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id IN (7,17,18)").getInt()==0,
              "one undo restores exact typed source rows and the original absence of optional playback details");
        check(History(*p.store).redo().ok && splitRows(*p.store)==after,
              "one redo restores every captured row and the muted middle exactly");
    }
}

void twoPointOpaqueChildren() {
    Project p;auto& db=p.store->db();
    db.exec("UPDATE clips SET pos_ticks=5765760,length_ticks=23063040,content_offset_ticks=2882880 WHERE id=8");
    db.exec("ALTER TABLE clips ADD COLUMN future_root BLOB NOT NULL DEFAULT X''");
    db.exec("UPDATE clips SET future_root=X'0001FF' WHERE id=8");
    db.exec("ALTER TABLE event_streams ADD COLUMN future_blob BLOB NOT NULL DEFAULT X''");
    db.exec("ALTER TABLE event_streams ADD COLUMN future_null TEXT");
    db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data,future_blob) VALUES(51,8,'notes',X'01020304',X'00FF'),(1000,9,'cc',X'05',X'')");
    db.exec("INSERT INTO note_expression(id,clip_id,note_id,dimension,data) VALUES(61,8,-1,0,X'090807')");
    db.exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(91,'track',21,'pan','real'),(92,'track',21,'mute','normalized')");
    db.exec("INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(71,91,8,X'060504'),(901,92,NULL,X'03')");
    db.exec("INSERT INTO automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last) VALUES(72,71,8,0,0.2,0.7,0,1)");
    db.exec("INSERT INTO clip_properties(clip_id,end_marker_ticks,signature_numerator,signature_denominator) VALUES(8,28828800,3,4)");
    db.exec("INSERT INTO clip_playback_details(clip_id,in_tension) VALUES(8,0.4)");
    db.exec("INSERT INTO clip_warp_fade_domains(clip_id,in_begin_ticks,in_end_ticks) VALUES(8,0,5765760)");
    db.exec("UPDATE clips SET kind='midi',alias_of=8 WHERE id=9");
    const auto before=splitState(*p.store);
    const auto edit=clip_edit::prepareSplit(*p.store,8,17,18,{0,11531520},{0,23063040},48000);
    check(edit.ok && sameSplitState(*p.store,before,true),
          "two-cut preparation captures opaque native children and future columns without decoding or changing the source");
    if(!edit.ok)return;
    const auto committed=clip_edit::commitPrepared(*p.store,edit);
    check(committed.ok,"one shared child allocator makes both independently owned split pieces committable");
    if(!committed.ok)return;
    check(db.execAndGet("SELECT count(*) FROM clips WHERE id IN (8,17,18) AND hex(future_root)='0001FF'").getInt()==3 &&
          db.execAndGet("SELECT count(*) FROM event_streams WHERE clip_id IN (8,17,18) AND hex(data)='01020304' AND hex(future_blob)='00FF' AND future_null IS NULL").getInt()==3 &&
          db.execAndGet("SELECT count(*) FROM note_expression WHERE clip_id IN (8,17,18) AND note_id=-1 AND hex(data)='090807'").getInt()==3 &&
          db.execAndGet("SELECT count(*) FROM clip_properties WHERE clip_id IN (8,17,18) AND end_marker_ticks=28828800 AND signature_numerator=3 AND scale_id IS NULL").getInt()==3 &&
          db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id IN (8,17,18) AND in_tension=0.4 AND out_tension IS NULL AND content_offset_ns IS NULL").getInt()==3 &&
          db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains WHERE clip_id IN (8,17,18) AND in_begin_ticks=0 AND in_end_ticks=5765760 AND out_begin_ticks IS NULL").getInt()==3,
          "all three pieces retain complete opaque stream/expression bytes, future BLOB/NULL cells and optional native properties");
    check(db.execAndGet("SELECT count(DISTINCT id) FROM event_streams WHERE clip_id IN (8,17,18)").getInt()==3 &&
          db.execAndGet("SELECT count(DISTINCT id) FROM note_expression WHERE clip_id IN (8,17,18)").getInt()==3 &&
          db.execAndGet("SELECT count(DISTINCT d.id) FROM automation_segment_ranges r JOIN automation_data d ON d.id=r.data_id WHERE r.clip_id IN (8,17,18) AND d.clip_id=r.clip_id AND hex(d.data)='060504' AND r.progress_begin=0.2 AND r.progress_end=0.7").getInt()==3 &&
          db.execAndGet("SELECT alias_of FROM clips WHERE id=9").getInt64()==8 &&
          db.execAndGet("SELECT count(*) FROM clips WHERE alias_of IN (17,18)").getInt()==0,
          "both new child identity sets are distinct, curve ranges point to their own copied automation, and external aliases still name the original");
    const auto after=splitRows(*p.store);
    check(History(*p.store).undo().ok && splitRows(*p.store)==before.rows,
          "joining both pieces restores every original typed child row, absent field and alias exactly");
    check(History(*p.store).redo().ok && splitRows(*p.store)==after,
          "two-piece redo reuses the captured child identities and bytes");
}

void twoPointAtomicRefusals() {
    constexpr std::int64_t q=5765760;
    for(const bool withHead:{false,true}) {
        Project p;
        OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","First"}};
        if(withHead && !OpJournal(*p.store).commit(rename).ok)throw std::runtime_error("prepare non-null split head");
        const auto head=OpJournal(*p.store).headSeq();
        const auto edit=clip_edit::prepareSplit(*p.store,8,17,18,{0,q/4},{0,3*q/4},48000);
        check(edit.ok && edit.options.expectHead.has_value() && edit.options.expectHead.value()==head,
              "two-cut preparation captures both null and non-null expected heads");
        if(!edit.ok)continue;
        rename.payload["name"]="Intervening";
        if(!OpJournal(*p.store).commit(rename).ok)throw std::runtime_error("advance split fixture head");
        const auto before=splitState(*p.store);
        const auto refused=clip_edit::commitPrepared(*p.store,edit);
        check(!refused.ok && refused.stale && sameSplitState(*p.store,before,true),
              "stale null or non-null head refuses both cuts before any write");
    }
    Project p,other;
    auto edit=clip_edit::prepareSplit(*p.store,8,17,18,{0,q/4},{0,3*q/4},48000);
    check(edit.ok,"atomic refusal fixture prepares a valid two-cut packet");
    if(!edit.ok)return;
    const auto foreignBefore=splitState(*other.store);
    check(!clip_edit::commitPrepared(*other.store,edit).ok && sameSplitState(*other.store,foreignBefore,true),
          "a prepared two-cut packet cannot mutate a different project with matching row identities");
    const auto before=splitState(*p.store);
    OpRequest bad;bad.opType="clip.setMute";bad.payload={{"id",999999},{"muted",true}};
    edit.requests.push_back(std::move(bad));
    check(!clip_edit::commitPrepared(*p.store,edit).ok && sameSplitState(*p.store,before,false),
          "a bad appended operation rolls back both cuts, all new children, the journal and its head");

    const auto refusalBefore=splitState(*p.store);
    const std::array<std::pair<clip_edit::TimePoint,clip_edit::TimePoint>,9> cuts={{
        {{0,q/4},{1,375000000}},{{2,q/4},{2,3*q/4}},{{0,-1},{0,q/2}},
        {{0,3*q/4},{0,q/4}},{{0,q/2},{0,q/2}},{{0,0},{0,q/2}},
        {{0,q/2},{0,q}},{{0,q/2},{0,2*q}},{{1,50000001},{1,50000002}}
    }};
    bool refused=true;
    for(const auto& [begin,end]:cuts)
        refused=refused && !clip_edit::prepareSplit(*p.store,8,17,18,begin,end,48000).ok &&
            sameSplitState(*p.store,refusalBefore,true);
    check(refused,"two cuts refuse mixed/unknown clocks, reversed or equal points, edges, outside spans and conversion-collapsed interior points");
    const std::array<std::pair<std::int64_t,std::int64_t>,5> identities={{{8,17},{17,8},{17,17},{7,17},{17,9}}};
    bool distinct=true;
    for(const auto& [middle,right]:identities)
        distinct=distinct && !clip_edit::prepareSplit(*p.store,8,middle,right,{0,q/4},{0,3*q/4},48000).ok &&
            sameSplitState(*p.store,refusalBefore,true);
    check(distinct,"two-cut preparation refuses repeated source/piece identities and occupied middle or right IDs without partial edits");
}


// Typed snapshots include future columns and distinguish NULL, BLOB and REAL.
Payload rangeTable(SQLite::Database& db,const char* table,const char* suffix="") {
    Payload rows=Payload::array();
    SQLite::Statement query(db,std::string("SELECT * FROM ")+table+" "+suffix+" ORDER BY 1");
    while(query.executeStep()) {
        Payload row=Payload::object();
        for(int column=0;column<query.getColumnCount();++column) {
            const auto cell=query.getColumn(column);Payload value;
            if(cell.isInteger())value=cell.getInt64();
            else if(cell.isFloat())value=cell.getDouble();
            else if(cell.isText())value=cell.getString();
            else if(cell.isBlob()) {
                std::vector<std::uint8_t> bytes;
                if(cell.getBytes()>0) {
                    const auto* data=static_cast<const std::uint8_t*>(cell.getBlob());
                    bytes.assign(data,data+cell.getBytes());
                }
                value=Payload::binary(bytes);
            }
            row[query.getColumnName(column)]=Payload::array({cell.getType(),value});
        }
        rows.push_back(std::move(row));
    }
    return rows;
}
Payload rangeRows(Store& store) {
    Payload rows=Payload::object();
    for(const char* table:{"clips","event_streams","note_expression","audio_clips","automation_data",
        "automation_segment_ranges","clip_properties","clip_playback_details","clip_warp_fade_domains",
        "tracks","lanes","project","tempo_map","time_signature_map","key_map","markers"})
        rows[table]=rangeTable(store.db(),table);
    return rows;
}
bool rangeSpan(SQLite::Database& db,std::int64_t id,int base,std::int64_t at,std::int64_t length,std::int64_t offset) {
    SQLite::Statement row(db,base==0?
        "SELECT count(*) FROM clips WHERE id=? AND time_base=0 AND pos_ticks=? AND length_ticks=? AND content_offset_ticks=?":
        "SELECT count(*) FROM clips WHERE id=? AND time_base=1 AND pos_ns=? AND length_ns=? AND content_offset_ticks=?");
    row.bind(1,id);row.bind(2,at);row.bind(3,length);row.bind(4,offset);
    return row.executeStep() && row.getColumn(0).getInt()==1;
}
void rangeSurvivorRelations() {
    constexpr std::int64_t q=5765760;
    // Source [2,6): disjoint, touching, whole, prefix, suffix and interior erase.
    const std::array<std::pair<int,int>,9> intervals={{{0,1},{7,8},{0,2},{6,7},{2,6},{1,3},{5,7},{3,5},{2,3}}};
    for(const int base:{0,1})for(const auto& [begin,end]:intervals) {
        Project p;auto& db=p.store->db();const std::int64_t unit=base==0?q:500000000;
        db.exec("DELETE FROM clips WHERE id<>8;DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        if(base==0)db.exec("UPDATE clips SET pos_ticks=11531520,length_ticks=23063040,content_offset_ticks=2882880 WHERE id=8");
        else db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=1000000000,length_ns=2000000000,content_offset_ticks=2882880 WHERE id=8");
        db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'00FF01')");
        const auto before=rangeRows(*p.store);const int writes=sqlite3_total_changes(db.getHandle());
        const auto edit=clip_edit::prepareDeleteRange(*p.store,{{21},{base,begin*unit},{base,end*unit}},48000);
        check(edit.ok && rangeRows(*p.store)==before && sqlite3_total_changes(db.getHandle())==writes,
              "range relation preparation is read-only for tick and ns clips");
        if(!edit.ok)continue;
        const bool intersects=begin<6 && end>2;
        if(!intersects) {
            check(edit.requests.empty() && rangeRows(*p.store)==before,"disjoint and touching half-open ranges make no operation or zero-length survivor");
            continue;
        }
        check(edit.requests.size()==1 && clip_edit::commitPrepared(*p.store,edit).ok,"intersecting range erase is one captured operation");
        const int leftEnd=std::min(begin,6),rightBegin=std::max(end,2);
        const bool left=begin>2,right=end<6;const int count=(left?1:0)+(right?1:0);
        bool geometry=db.execAndGet("SELECT count(*) FROM clips").getInt()==count &&
            db.execAndGet("SELECT count(*) FROM event_streams").getInt()==count;
        if(left || right) {
            const int first=left?2:rightBegin,last=left?leftEnd:6;
            geometry=geometry && rangeSpan(db,8,base,first*unit,(last-first)*unit,q/2+(first-2)*q) &&
                db.execAndGet("SELECT count(*) FROM event_streams WHERE id=61 AND clip_id=8 AND hex(data)='00FF01'").getInt()==1;
        }
        if(left && right) {
            SQLite::Statement tail(db,"SELECT id FROM clips WHERE id<>8");
            const bool found=tail.executeStep();
            geometry=geometry && found;
            if(found)geometry=geometry && rangeSpan(db,tail.getColumn(0).getInt64(),base,rightBegin*unit,(6-rightBegin)*unit,q/2+(rightBegin-2)*q);
        }
        check(geometry,"sole survivors keep original clip and child IDs; two survivors keep the left ID and one offset-correct new tail");
        const auto after=rangeRows(*p.store);
        check(History(*p.store).undo().ok && rangeRows(*p.store)==before &&
              History(*p.store).redo().ok && rangeRows(*p.store)==after,
              "every intersecting range relation restores exact typed rows and captured identities through undo/redo");
    }
}
void rangeTailChildrenAndClocks() {
    constexpr std::int64_t q=5765760;
    for(const int base:{0,1})for(const bool pinned:{false,true}) {
        Project p;auto& db=p.store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'audio','External alias');UPDATE clips SET track_id=22,alias_of=7 WHERE id=9");
        db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(11531520,60)");
        db.exec("UPDATE clips SET pos_ticks=5765760,length_ticks=23063040,content_offset_ticks=2882880,fade_in_ticks=11531520,fade_out_ticks=11531520,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=23063040 WHERE id IN (7,8)");
        if(base==1)db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=500000000,length_ns=3500000000 WHERE id IN (7,8)");
        db.exec("ALTER TABLE clips ADD COLUMN future_root BLOB NOT NULL DEFAULT X'';UPDATE clips SET future_root=X'0001FF' WHERE id IN (7,8)");
        db.exec("ALTER TABLE event_streams ADD COLUMN future_blob BLOB;INSERT INTO event_streams(id,clip_id,stream_kind,data,future_blob) VALUES(61,8,'notes',X'010203',X'00FF')");
        db.exec("INSERT INTO note_expression(id,clip_id,note_id,dimension,data) VALUES(62,8,-1,0,X'040506')");
        db.exec("INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) VALUES(300,'range-audio','range.wav','wav',44100,1,441000)");
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(7,300,17,400000)");
        db.exec("INSERT INTO clip_properties(clip_id,end_marker_ticks,signature_numerator,signature_denominator) VALUES(7,34594560,3,4),(8,34594560,3,4)");
        db.exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) VALUES(91,'track',21,'pan','real')");
        db.exec("INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(71,91,8,X'070809')");
        db.exec("INSERT INTO automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last) VALUES(72,71,8,0,0.2,0.7,0,1)");
        db.exec("INSERT INTO clip_warp_fade_domains(clip_id,in_begin_ticks,in_end_ticks,out_begin_ticks,out_end_ticks) VALUES(7,2882880,14414400,14414400,25945920)");
        if(pinned)db.exec("INSERT INTO clip_playback_details(clip_id,in_tension,out_tension,content_offset_ns,in_begin_ns,in_end_ns,out_begin_ns,out_end_ns) VALUES(7,0.4,-0.2,0,0,1500000000,1500000000,3500000000)");
        const auto before=rangeRows(*p.store);const int writes=sqlite3_total_changes(db.getHandle());
        edit_plan::Options locked;locked.policy.automationFollowsClips=false;
        const auto edit=clip_edit::prepareDeleteRange(*p.store,{{21},{0,0},{0,3*q}},locked);
        check(edit.ok && rangeRows(*p.store)==before && sqlite3_total_changes(db.getHandle())==writes,
              "sole-tail preparation captures audio/MIDI children and source clocks without writes");
        if(!edit.ok)continue;
        const bool committed=clip_edit::commitPrepared(*p.store,edit).ok;
        check(committed,"sole-tail audio/MIDI erase commits with external aliases and opaque children");
        if(!committed)continue;
        const auto after=rangeRows(*p.store);
        bool children=true;
        for(const char* table:{"event_streams","note_expression","audio_clips","automation_data","automation_segment_ranges","clip_properties","clip_warp_fade_domains"})
            children=children && after.at(table)==before.at(table);
        check(children && db.execAndGet("SELECT count(*) FROM clips WHERE id=9 AND alias_of=7").getInt()==1 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id IN (7,8) AND hex(future_root)='0001FF'").getInt()==2,
              "sole-tail trimming retains every child ID/byte/parent, future root BLOB, fade domain and external alias");
        const std::int64_t at=base==0?3*q:2000000000,length=base==0?2*q:2000000000;
        SQLite::Statement clock(db,"SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND content_offset_ns=? AND loop_begin_ns=0 AND loop_end_ns=3500000000 AND source_end_ns=5500000000");
        clock.bind(1,static_cast<std::int64_t>(pinned?1500000000:1750000000));
        bool clocks=clock.executeStep() && clock.getColumn(0).getInt()==1;
        if(pinned)clocks=clocks && db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND in_tension=0.4 AND out_tension=-0.2 AND in_begin_ns=0 AND in_end_ns=1500000000 AND out_begin_ns=1500000000 AND out_end_ns=3500000000").getInt()==1;
        check(rangeSpan(db,7,base,at,length,5*q/2) && rangeSpan(db,8,base,at,length,5*q/2) && clocks,
              "retained tail advances source phase across tempo change, treats pinned zero as present and retains loop/end/fade clocks");
        check(History(*p.store).undo().ok && rangeRows(*p.store)==before &&
              History(*p.store).redo().ok && rangeRows(*p.store)==after,
              "sole-tail undo/redo restores exact typed rows, aliases and optional clock-row absence");
    }
}
void ordinaryRangeLaneScope() {
    constexpr std::int64_t q=5765760;
    for(const int action:{0,1,2,3}) {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips;DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Unselected');INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take')");
        db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,lane_id) VALUES(8,21,'midi',0,5765760,NULL),(9,21,'midi',5765760,5765760,NULL),(80,21,'midi',0,17297280,301),(81,21,'video',0,NULL,301),(99,22,'midi',0,17297280,NULL)");
        db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,8,'notes',X'010203'),(62,80,'notes',X'040506'),(63,99,'notes',X'070809')");
        const auto before=rangeRows(*p.store);const auto protectedRows=rangeTable(db,"clips","WHERE lane_id IS NOT NULL OR track_id<>21");
        const auto protectedChildren=rangeTable(db,"event_streams","WHERE clip_id IN (80,81,99)");
        const int writes=sqlite3_total_changes(db.getHandle());
        const clip_edit::RangeSelection selection{{21},{0,0},{0,q}};
        const auto copy=clip_edit::copyRange(*p.store,selection,48000);
        check(copy.ok && copy.images.size()==1 && copy.images[0].at("row").at("id")==8 &&
              rangeRows(*p.store)==before && sqlite3_total_changes(db.getHandle())==writes,
              "ordinary range reader captures only selected main material and ignores unsupported nonfinite take metadata");
        if(!copy.ok)continue;
        clip_edit::PreparedEdit edit;
        if(action==0) {
            const auto cut=clip_edit::prepareCutRange(*p.store,selection,48000);
            check(cut.copy.ok && cut.copy.images==copy.images,"ordinary Cut uses the same main-lane clipboard as Copy");
            edit=cut.edit;
        } else if(action==1)edit=clip_edit::prepareDeleteRange(*p.store,selection,48000);
        else if(action==2)edit=clip_edit::preparePasteRange(*p.store,copy,{21},{0,q},48000);
        else edit=clip_edit::prepareDuplicateRange(*p.store,selection,48000);
        check(edit.ok && rangeRows(*p.store)==before && sqlite3_total_changes(db.getHandle())==writes,
              "ordinary Cut/Delete/Paste/Duplicate preparation leaves every lane and global row untouched");
        if(!edit.ok)continue;
        const bool committed=clip_edit::commitPrepared(*p.store,edit).ok;
        check(committed,"ordinary Cut/Delete/Paste/Duplicate succeeds despite an unsupported take on the selected track");
        if(!committed)continue;
        const auto after=rangeRows(*p.store);bool globals=true;
        for(const char* table:{"tracks","lanes","project","tempo_map","time_signature_map","key_map","markers"})
            globals=globals && after.at(table)==before.at(table);
        const int expectedMain=action<2?1:2;
        const bool material=action<2?
            db.execAndGet("SELECT count(*) FROM clips WHERE id=8").getInt()==0 && rangeSpan(db,9,0,q,q,0):
            rangeSpan(db,8,0,0,q,0) && db.execAndGet("SELECT count(*) FROM clips WHERE id=9").getInt()==0 &&
            db.execAndGet("SELECT count(*) FROM clips c JOIN event_streams e ON e.clip_id=c.id WHERE c.track_id=21 AND c.lane_id IS NULL AND c.pos_ticks=5765760 AND c.length_ticks=5765760 AND hex(e.data)='010203'").getInt()==1;
        check(material && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND lane_id IS NULL").getInt()==expectedMain &&
              rangeTable(db,"clips","WHERE lane_id IS NOT NULL OR track_id<>21")==protectedRows &&
              rangeTable(db,"event_streams","WHERE clip_id IN (80,81,99)")==protectedChildren && globals,
              "ordinary range commands affect only main-lane material, preserving independent takes, unselected tracks and global maps");
        check(History(*p.store).undo().ok && rangeRows(*p.store)==before &&
              History(*p.store).redo().ok && rangeRows(*p.store)==after,
              "ordinary main-lane range commands retain exact one-step captured undo/redo");
    }
}

// SC-252: Copy Take to Main Lane is one edit: the take stays, the main lane
// takes the copy and gives up what it covers.
void takeToMainRoundTrip() {
    constexpr std::int64_t q=5765760;
    Project p;auto& db=p.store->db();
    db.exec("DELETE FROM clips;INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Takes');"
            "INSERT INTO lanes(id,track_id,ord,name,kind) VALUES(301,22,0,'Take 1','take');"
            "INSERT INTO clips(id,track_id,lane_id,kind,pos_ticks,length_ticks,name) VALUES"
            "(40,22,301,'midi',0,23063040,'Take'),(41,22,NULL,'midi',11531520,23063040,'Main');"
            "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(61,40,'notes',X'010203'),(62,41,'notes',X'040506')");
    const auto take=rangeTable(db,"clips","WHERE lane_id IS NOT NULL");
    const auto before=digestProject(*p.store).text;const auto head=History(*p.store).head();
    const auto edit=clip_edit::prepareTakeToMain(*p.store,22,301,{0,q},{0,3*q},48000);
    const auto committed=edit.ok?clip_edit::commitPrepared(*p.store,edit):CommitResult{};
    check(edit.ok && committed.ok,("Copy Take to Main Lane commits: "+edit.error+committed.error).c_str());
    if(!committed.ok)return;
    const auto step = History(*p.store).nextUndo();
    check(step && step->label == "Copy Selection to Main Lane", "SC-531: the take range copy names its undo step");
    check(rangeTable(db,"clips","WHERE lane_id IS NOT NULL")==take &&
          db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND lane_id IS NULL AND pos_ticks=5765760 AND length_ticks=11531520").getInt()==1,
          "the take stays on its lane and the main lane holds the copied range");
    const auto after=digestProject(*p.store).text;
    check(History(*p.store).undo().ok && History(*p.store).head()==head && digestProject(*p.store).text==before,
          "one Undo of Copy Take to Main Lane restores every project row");
    check(History(*p.store).redo().ok && digestProject(*p.store).text==after,
          "Redo of Copy Take to Main Lane repeats every project row");
}

void rangeSurvivorExhaustedIds() {
    constexpr std::int64_t q=5765760,maximum=std::numeric_limits<std::int64_t>::max();
    for(const int mode:{0,1,2,3}) {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips");
        if(mode==3) {
            db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(9223372036854775806,21,'midi',0,23063040)");
            db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(9223372036854775806,9223372036854775806,'notes',X'0001FF')");
        } else {
            db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(9223372036854775807,21,'midi',0,23063040)");
            db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(9223372036854775807,9223372036854775807,'notes',X'0001FF')");
        }
        const auto before=rangeRows(*p.store);const int writes=sqlite3_total_changes(db.getHandle());
        const auto head=OpJournal(*p.store).headSeq();const auto ops=OpJournal(*p.store).count();
        const clip_edit::RangeSelection selection{{21},{0,mode==0?0:mode==1?3*q:q},{0,mode==0?q:mode==1?4*q:3*q}};
        const auto edit=clip_edit::prepareDeleteRange(*p.store,selection,48000);
        const bool unchanged=rangeRows(*p.store)==before && sqlite3_total_changes(db.getHandle())==writes &&
            OpJournal(*p.store).headSeq()==head && OpJournal(*p.store).count()==ops;
        if(mode==2) {
            check(!edit.ok && unchanged,"two surviving pieces refuse exhausted new IDs atomically");
            continue;
        }
        if(mode==3) {
            check(edit.ok && unchanged,"two survivors prepare with exactly one clip and material-child identity remaining");
            if(!edit.ok)continue;
            const bool committed=clip_edit::commitPrepared(*p.store,edit).ok;
            check(committed && rangeSpan(db,maximum-1,0,0,q,0) && rangeSpan(db,maximum,0,3*q,q,3*q) &&
                  db.execAndGet("SELECT count(*) FROM clips").getInt()==2 &&
                  db.execAndGet("SELECT count(*) FROM event_streams WHERE id=clip_id AND id IN(9223372036854775806,9223372036854775807) AND hex(data)='0001FF'").getInt()==2,
                  "interior erase creates exactly one independent right piece using the sole remaining clip and child IDs");
            if(!committed)continue;
            const auto after=rangeRows(*p.store);
            check(History(*p.store).undo().ok && rangeRows(*p.store)==before &&
                  History(*p.store).redo().ok && rangeRows(*p.store)==after,
                  "one-slot interior erase has exact captured undo/redo without discarded-middle identities");
            continue;
        }
        check(edit.ok && unchanged,"a sole left or right survivor prepares with exhausted clip and material-child IDs");
        if(!edit.ok)continue;
        const bool committed=clip_edit::commitPrepared(*p.store,edit).ok;
        check(committed && rangeSpan(db,maximum,0,mode==0?q:0,3*q,mode==0?q:0) &&
              rangeRows(*p.store).at("event_streams")==before.at("event_streams"),
              "sole-side trimming needs no fresh identity and retains the maximum existing root and child IDs");
        if(!committed)continue;
        const auto after=rangeRows(*p.store);
        check(History(*p.store).undo().ok && rangeRows(*p.store)==before &&
              History(*p.store).redo().ok && rangeRows(*p.store)==after,
              "exhausted-ID sole survivors retain exact captured undo/redo");
    }
}

void rangeTimeLaneScope() {
    constexpr std::int64_t q=5765760;
    for(int mode=0;mode<4;++mode) {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips;DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(23,'group','Group')");
        db.exec("INSERT INTO tracks(id,parent_id,kind,name) VALUES(22,23,'midi','Grouped')");
        db.exec("INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,22,'take')");
        db.exec("INSERT INTO clips(id,track_id,lane_id,kind,pos_ticks,length_ticks) VALUES"
                "(8,21,NULL,'midi',8648640,8648640),(9,21,301,'midi',8648640,8648640)");
        db.exec("INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ns,length_ns) VALUES(10,22,302,'midi',1,750000000,750000000)");
        db.exec("INSERT INTO markers(id,pos_ticks,kind) VALUES(91,17297280,'position');UPDATE project SET length_ticks=23063040");
        const auto before=rangeRows(*p.store);const int writes=sqlite3_total_changes(db.getHandle());
        const auto head=OpJournal(*p.store).headSeq();const auto ops=OpJournal(*p.store).count();
        if(mode==0) {
            const auto copy=clip_edit::copyTime(*p.store,q,2*q,48000);
            check(copy.ok && copy.material.images.size()==3 && copy.ticks==q && copy.nanos==500000000 &&
                  rangeRows(*p.store)==before && sqlite3_total_changes(db.getHandle())==writes && OpJournal(*p.store).headSeq()==head && OpJournal(*p.store).count()==ops,
                  "Copy Time reads main and take material on every track in both clocks without writing");
        }
        clip_edit::PreparedEdit edit;bool captured=true;
        if(mode==0)edit=clip_edit::prepareDeleteTime(*p.store,q,2*q,48000);
        else if(mode==1) {
            const auto cut=clip_edit::prepareCutTime(*p.store,q,2*q,48000);
            captured=cut.copy.ok && cut.copy.material.images.size()==3;edit=cut.edit;
        } else if(mode==2)edit=clip_edit::prepareInsertSilence(*p.store,q,q,48000);
        else {
            const auto copy=clip_edit::copyRange(*p.store,{{21},{0,q},{0,2*q}},48000);
            captured=copy.ok && copy.images.size()==1;
            edit=clip_edit::preparePasteRange(*p.store,copy,{21},{0,0},48000,true);
        }
        check(captured && edit.ok && edit.requests.size()==1 && rangeRows(*p.store)==before && sqlite3_total_changes(db.getHandle())==writes &&
              OpJournal(*p.store).headSeq()==head && OpJournal(*p.store).count()==ops,
              "Time clearing and insertion prepare one read-only packet; Range insertion captures selected main-lane material only");
        if(!captured || !edit.ok || edit.requests.size()!=1)continue;
        const auto committed=clip_edit::commitPrepared(*p.store,edit);
        check(committed.ok,"all-lane Time operation commits its captured packet");
        if(!committed.ok)continue;
        const bool lanes=db.execAndGet("SELECT count(*) FROM clips WHERE (id=9 AND lane_id=301) OR (id=10 AND lane_id=302)").getInt()==2;
        bool geometry=false;
        if(mode<=1) {
            geometry=db.execAndGet("SELECT count(*) FROM clips WHERE id IN(8,9) AND pos_ticks=5765760 AND length_ticks=5765760 AND content_offset_ticks=2882880").getInt()==2 &&
                db.execAndGet("SELECT count(*) FROM clips WHERE id=10 AND pos_ns=500000000 AND length_ns=500000000 AND content_offset_ticks=2882880").getInt()==1 &&
                db.execAndGet("SELECT count(*) FROM clips").getInt()==3 &&
                db.execAndGet("SELECT count(*) FROM markers WHERE id=91 AND pos_ticks=11531520").getInt()==1;
        } else {
            geometry=db.execAndGet("SELECT count(*) FROM clips WHERE id IN(8,9) AND pos_ticks=14414400 AND length_ticks=8648640 AND content_offset_ticks=0").getInt()==2 &&
                db.execAndGet("SELECT count(*) FROM clips WHERE id=10 AND pos_ns=1250000000 AND length_ns=750000000 AND content_offset_ticks=0").getInt()==1 &&
                db.execAndGet("SELECT count(*) FROM clips").getInt()==(mode==2?3:4) &&
                db.execAndGet("SELECT count(*) FROM markers WHERE id=91 AND pos_ticks=23063040").getInt()==1;
            if(mode==3)geometry=geometry && db.execAndGet("SELECT count(*) FROM clips WHERE id NOT IN(8,9,10) AND track_id=21 AND lane_id IS NULL AND pos_ticks=2882880 AND length_ticks=2882880").getInt()==1;
        }
        check(lanes && geometry,mode<=1?
              "Delete and Cut Time trim every lane, keep each sole-tail identity, relocate both clocks and retain original take lanes":
              "Time insertion shifts main and independent take originals on every track; Range insertion pastes only its main-lane clipboard");
        const auto after=rangeRows(*p.store);
        check(History(*p.store).undo().ok && rangeRows(*p.store)==before &&
              History(*p.store).redo().ok && rangeRows(*p.store)==after,
              "Time lane edits undo and redo exact captured rows, original identities, lane links and global placement");
    }
    for(int mode=0;mode<3;++mode) {
        Project p;auto& db=p.store->db();
        db.exec("DELETE FROM clips;DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(23,'group','Group')");
        db.exec("INSERT INTO tracks(id,parent_id,kind,name) VALUES(22,23,'midi','Grouped')");
        db.exec("INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,22,'take')");
        db.exec("INSERT INTO clips(id,track_id,lane_id,kind,pos_ticks,length_ticks) VALUES"
                "(8,21,NULL,'midi',0,2*5765760),(9,21,301,'midi',0,2*5765760)");
        db.exec("INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ns,length_ns) VALUES(10,22,302,'midi',1,0,1000000000)");
        clip_edit::PreparedEdit edit;
        if(mode==0) {
            edit=clip_edit::prepareDuplicateTime(*p.store,0,2*q,48000);
        } else {
            const auto copy=clip_edit::copyTime(*p.store,0,2*q,48000);
            check(copy.ok && copy.material.images.size()==3,"Copy Time captures main and take clips before Paste Time");
            if(mode==2)db.exec("DELETE FROM clips WHERE lane_id=301;DELETE FROM lanes WHERE id=301");
            edit=clip_edit::preparePasteTime(*p.store,copy,2*q,48000);
        }
        const auto before=rangeRows(*p.store);
        const auto committed=clip_edit::commitPrepared(*p.store,edit);
        check(edit.ok && committed.ok,"Duplicate Time and Paste Time commit cleanly with take lanes");
        if(!committed.ok)continue;
        const int mainTrack21=db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND lane_id IS NULL").getInt();
        const int take301=db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND lane_id=301").getInt();
        const int take302=db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND lane_id=302").getInt();
        check(mainTrack21==2 && take301==(mode==2?0:2) && take302==2,
              mode==2 ? "Paste Time skips clips whose take lane was deleted instead of dumping them onto the main lane"
                      : "Duplicate Time and Paste Time keep take-lane copies on their own take lanes without stacking on main");
        const auto followOn=clip_edit::prepareMoveRange(*p.store,{{21},{0,2*q},{0,4*q}},{0,4*q},edit_plan::Options{48000,{}});
        check(followOn.ok,"a follow-on range move across the pasted main lane succeeds with no overlap error");
        const auto after=rangeRows(*p.store);
        check(History(*p.store).undo().ok && rangeRows(*p.store)==before &&
              History(*p.store).redo().ok && rangeRows(*p.store)==after,
              "Duplicate Time and Paste Time take-lane edits undo and redo exactly");
    }
}

// Since schema 1.25 every song has Session View's tables. A slotted MIDI clip
// sits at zero with no lane, but it is not Arrangement material: Consolidate
// neither refuses it as an unselected clip nor copies its notes.
void consolidateMidiLeavesSlotClips() {
    Project project;
    auto &store = *project.store;
    auto &db = store.db();
    constexpr auto beat = 5765760;
    db.exec("DELETE FROM clips;"
            "INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Keys');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
            "(41,22,'midi',0,5765760),(42,22,'midi',5765760,5765760),(43,22,'midi',11531520,5765760);"
            "INSERT INTO scenes(id,ord) VALUES(11,0);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(22,11,41);"
            "INSERT INTO extensions(ns,key,criticality,min_reader) "
            "VALUES('org.adidaw.session','clip_slots','essential',1025);");
    const auto slotNote = writeStream<NoteRecord>(FourCC::Notes, std::array{
        NoteRecord{0,beat/4,1,60,100,64,1,0,10000,0.f,0}});
    const auto arrangementNote = writeStream<NoteRecord>(FourCC::Notes, std::array{
        NoteRecord{0,beat/4,1,72,100,64,1,0,10000,0.f,0}});
    check(store.putEventStream(41, "notes", slotNote) && store.putEventStream(42, "notes", arrangementNote) &&
              store.putEventStream(43, "notes", arrangementNote),
          "Consolidate fixture: a slotted MIDI clip at zero and two Arrangement clips after it");
    const clip_edit::RangeSelection range{{22},{0,0},{0,3*beat}};
    const edit_plan::Options options{48000,{}};
    const std::array<std::int64_t,2> picked{42,43};
    const auto withPick = clip_edit::prepareMidiConsolidation(store, range, picked, options);
    check(withPick.edit.ok,
          ("Consolidate over a slotted clip's span does not call the slot clip unselected: " + withPick.edit.error).c_str());
    const auto prepared = clip_edit::prepareMidiConsolidation(store, range, {}, options);
    check(prepared.edit.ok, ("Consolidate with no pick prepares: " + prepared.edit.error).c_str());
    if (!prepared.edit.ok)
        return;
    const auto slotBefore = db.execAndGet("SELECT hex(data) FROM event_streams WHERE clip_id=41").getString();
    const auto committed = clip_edit::commitPrepared(store, prepared.edit);
    check(committed.ok, ("Consolidate commits: " + committed.error).c_str());
    const auto model = rows::readModel(store);
    bool onlyArrangementNote = model.clips.size() == 1 && !model.notes.empty();
    for (const auto& note : model.notes)
        onlyArrangementNote = onlyArrangementNote && note.clipId != 41 && note.key == 72;
    check(onlyArrangementNote && model.slotClips.size() == 1 && model.slotClips.front().id == 41,
          "Consolidate copies none of the slot clip's notes into the Arrangement");
    check(db.execAndGet("SELECT count(*) FROM clip_slots WHERE clip_id=41 AND scene_id=11").getInt() == 1 &&
              db.execAndGet("SELECT hex(data) FROM event_streams WHERE clip_id=41").getString() == slotBefore,
          "the slot clip keeps its slot and its notes");
}

void consolidateCompedMidi() {
    Project project;
    auto& store = *project.store;
    auto& db = store.db();
    constexpr std::int64_t beat = 5765760;
    constexpr int pressure = static_cast<int>(ExpressionDim::Pressure);
    constexpr int timbre = static_cast<int>(ExpressionDim::Timbre);
    db.exec("DELETE FROM clips;"
            "INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Keys');"
            "INSERT INTO lanes(id,track_id,ord,kind,name) VALUES(301,22,0,'take','Take 1'),(302,22,1,'take','Take 2');"
            "INSERT INTO clips(id,track_id,lane_id,kind,pos_ticks,length_ticks) VALUES"
            "(81,22,301,'midi',0,11531520),(82,22,302,'midi',0,11531520);");
    const auto takeOne = writeStream<NoteRecord>(FourCC::Notes, std::array{
        NoteRecord{beat / 4, beat / 4, 1, 60, 100, 64, 1, NoteFlags::HasExpression, 10000, 0.f, 0},
        NoteRecord{beat + beat / 4, beat / 4, 2, 62, 100, 64, 1, NoteFlags::HasExpression, 10000, 0.f, 0},
    });
    const auto takeTwo = writeStream<NoteRecord>(FourCC::Notes, std::array{
        NoteRecord{beat / 4, beat / 4, 1, 64, 100, 64, 1, NoteFlags::HasExpression, 10000, 0.f, 0},
        NoteRecord{beat / 2, beat / 2, 3, 65, 100, 64, 1, 0, 10000, 0.f, 0},
        NoteRecord{beat + beat / 2, beat / 4, 2, 67, 105, 64, 1, NoteFlags::HasExpression, 10000, 0.f, 0},
    });
    ExpressionPoint point{};
    point.value = 0.25f;
    const auto keptPressure = writeStream<ExpressionPoint>(FourCC::Expression, std::array{point});
    point.value = 0.50f;
    const auto droppedPressure = writeStream<ExpressionPoint>(FourCC::Expression, std::array{point});
    point.value = 0.75f;
    const auto droppedTimbre = writeStream<ExpressionPoint>(FourCC::Expression, std::array{point});
    point.value = 0.875f;
    const auto keptTimbre = writeStream<ExpressionPoint>(FourCC::Expression, std::array{point});
    check(store.putEventStream(81, "notes", takeOne) && store.putEventStream(82, "notes", takeTwo) &&
              store.putNoteExpression(81, 1, pressure, keptPressure) &&
              store.putNoteExpression(81, 2, pressure, droppedPressure) &&
              store.putNoteExpression(82, 1, timbre, droppedTimbre) &&
              store.putNoteExpression(82, 2, timbre, keptTimbre),
          "comped MIDI fixture populates two full takes with notes and expression outside each comp slice");
    const auto firstSlice = clip_edit::prepareTakeToMain(store, 22, 301, {0, 0}, {0, beat}, 48000);
    const bool firstCommitted = firstSlice.ok && clip_edit::commitPrepared(store, firstSlice).ok;
    check(firstCommitted, "comp the first MIDI slice onto the main lane");
    if (!firstCommitted) return;
    const auto secondSlice = clip_edit::prepareTakeToMain(store, 22, 302, {0, beat}, {0, 2 * beat}, 48000);
    const bool secondCommitted = secondSlice.ok && clip_edit::commitPrepared(store, secondSlice).ok;
    check(secondCommitted, "comp the second MIDI slice onto the main lane");
    if (!secondCommitted) return;
    const clip_edit::RangeSelection range{{22}, {0, 0}, {0, 2 * beat}};
    const edit_plan::Options options{48000, {}};
    const auto prepared = clip_edit::prepareMidiConsolidation(store, range, {}, options);
    check(prepared.edit.ok && prepared.edit.requests.size() == 1,
          ("Consolidate accepts comped MIDI clips whose out-of-window notes lie outside the clip slice: " +
           prepared.edit.error).c_str());
    if (!prepared.edit.ok)
        return;
    const auto rowsBefore = digestProject(store).text;
    const auto committed = clip_edit::commitPrepared(store, prepared.edit);
    const auto rowsAfter = digestProject(store).text;
    check(committed.ok, ("Consolidate commits comped MIDI slices: " + committed.error).c_str());
    if (!committed.ok)
        return;
    const auto merged = notes::captureNotes(store, prepared.clip);
    std::string error;
    const auto records = merged.records();
    const auto first = records.size() == 2 ? notes::values(records[0], error) : std::nullopt;
    const auto second = records.size() == 2 ? notes::values(records[1], error) : std::nullopt;
    check(merged.ok && first && second && first->key == 60 && first->start == beat / 4 &&
              second->key == 67 && second->start == beat + beat / 2,
          "Consolidate keeps only audible notes inside each comp slice and drops outside take notes");
    SQLite::Statement exprCount(db, "SELECT count(*) FROM note_expression WHERE clip_id=?");
    exprCount.bind(1, prepared.clip);
    const bool twoExpressions = exprCount.executeStep() && exprCount.getColumn(0).getInt() == 2;
    check(first && second && twoExpressions && store.getNoteExpression(prepared.clip, first->id, pressure) == keptPressure &&
              store.getNoteExpression(prepared.clip, second->id, timbre) == keptTimbre,
          "Consolidate keeps expression only for retained notes and drops out-of-window expression");
    check(History(store).undo().ok && digestProject(store).text == rowsBefore,
          "one Undo of comped MIDI Consolidate restores every project row");
    check(History(store).redo().ok && digestProject(store).text == rowsAfter,
          "one Redo of comped MIDI Consolidate repeats every project row");
    const bool restored = History(store).undo().ok;
    check(restored, "restore the comped MIDI slices to verify boundary-straddling refusal");
    if (!restored)
        return;
    const auto secondCompId = db.execAndGet("SELECT id FROM clips WHERE track_id=22 AND lane_id IS NULL AND pos_ticks=5765760").getInt64();
    const auto straddling = writeStream<NoteRecord>(FourCC::Notes, std::array{
        NoteRecord{beat / 4, beat / 4, 1, 64, 100, 64, 1, NoteFlags::HasExpression, 10000, 0.f, 0},
        NoteRecord{beat / 2, beat, 9, 69, 100, 64, 1, 0, 10000, 0.f, 0},
        NoteRecord{beat + beat / 2, beat / 4, 2, 67, 105, 64, 1, NoteFlags::HasExpression, 10000, 0.f, 0},
    });
    check(store.putEventStream(secondCompId, "notes", straddling), "add a note straddling the comp slice start");
    const auto refused = clip_edit::prepareMidiConsolidation(store, range, {}, options);
    check(!refused.edit.ok && refused.edit.error.find("trim notes at a source boundary") != std::string::npos,
          "Consolidate still refuses a note that crosses a comp slice boundary");
}

void consolidateMidi() {
    Project project;
    auto &store = *project.store;
    auto &db = store.db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Keys');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
            "(71,22,'midi',5765760,5765760),(72,22,'midi',17297280,5765760),"
            "(73,22,'midi',23063040,5765760);");
    constexpr auto beat = 5765760;
    constexpr int pressure = static_cast<int>(ExpressionDim::Pressure);
    constexpr int timbre = static_cast<int>(ExpressionDim::Timbre);
    constexpr auto sharedId = std::numeric_limits<std::uint64_t>::max();
    const auto first = writeStream<NoteRecord>(FourCC::Notes, std::array{
        NoteRecord{beat/4,beat/4,sharedId,60,100,64,1,NoteFlags::HasExpression,10000,12.f,0},
    });
    const auto second = writeStream<NoteRecord>(FourCC::Notes, std::array{
        NoteRecord{beat/2,beat/4,sharedId,62,105,64,1,NoteFlags::HasExpression,10000,0.f,0},
        NoteRecord{3*beat/4,beat/4,1,64,110,64,1,0,10000,0.f,0},
    });
    ExpressionPoint point{};
    point.value = 0.375f;
    const auto firstPressure = writeStream<ExpressionPoint>(FourCC::Expression, std::array{point});
    point.value = 0.625f;
    const auto secondPressure = writeStream<ExpressionPoint>(FourCC::Expression, std::array{point});
    point.time_ticks = beat/8;
    point.value = 0.25f;
    const auto secondTimbre = writeStream<ExpressionPoint>(FourCC::Expression, std::array{point});
    check(store.putEventStream(71, "notes", first) && store.putEventStream(72, "notes", second) &&
              store.putNoteExpression(71, sharedId, pressure, firstPressure) &&
              store.putNoteExpression(72, sharedId, pressure, secondPressure) &&
              store.putNoteExpression(72, sharedId, timbre, secondTimbre),
          "SC-178 sources share a clip-local note ID but carry distinct expression curves");
    const clip_edit::RangeSelection range{{22},{0,beat},{0,4*beat}};
    const edit_plan::Options options{48000,{}};
    const std::array<std::int64_t,2> picked{71,72};
    const auto originalHead = OpJournal(store).headSeq();
    db.exec("UPDATE clips SET loop_enabled=1,loop_len_ticks=2882880 WHERE id=71");
    const auto repeated = clip_edit::prepareMidiConsolidation(store, range, picked, options);
    check(!repeated.edit.ok && repeated.edit.error.find("repeated") != std::string::npos,
          "SC-178 refuses a clip whose loop would repeat a note");
    db.exec("UPDATE clips SET loop_enabled=1,loop_len_ticks=5765760 WHERE id=71");
    const std::array<std::int64_t,2> skipMiddle{71,73};
    check(!clip_edit::prepareMidiConsolidation(store, {{22},{0,beat},{0,5*beat}}, skipMiddle, options).edit.ok,
          "SC-178 refuses replacing an unpicked clip in the gap");
    const auto prepared = clip_edit::prepareMidiConsolidation(store, range, picked, options);
    check(prepared.edit.ok && prepared.edit.requests.size() == 1 &&
              prepared.edit.requests.front().label == "Consolidate" && OpJournal(store).headSeq() == originalHead,
          "SC-178 prepares one operation for two single-pass MIDI clips without changing the journal");
    if (!prepared.edit.ok)
        throw std::runtime_error(prepared.edit.error);
    const auto rowsBefore = digestProject(store).text;
    const auto committed = clip_edit::commitPrepared(store, prepared.edit);
    const auto rowsAfter = digestProject(store).text;
    check(committed.ok && db.execAndGet("SELECT count(*) FROM clips WHERE id IN (71,72,73)").getInt() == 1,
          "SC-178 removes both sources and keeps the clip touching the right boundary");
    if (!committed.ok)
        throw std::runtime_error(committed.error);
    const auto merged = notes::captureNotes(store, prepared.clip);
    std::string error;
    const auto records = merged.records();
    const auto earlier = records.size() == 3 ? notes::values(records[0], error) : std::nullopt;
    const auto later = records.size() == 3 ? notes::values(records[1], error) : std::nullopt;
    const auto unique = records.size() == 3 ? notes::values(records[2], error) : std::nullopt;
    check(merged.ok && earlier && later && unique && earlier->id == sharedId && earlier->start == beat/4 &&
              earlier->cents == 12.f && later->id == 2 && later->start == 2*beat+beat/2 && unique->id == 1,
          "SC-178 keeps the first and unique IDs and remaps the collision without closing the gap");
    check(store.getNoteExpression(prepared.clip, sharedId, pressure) == firstPressure &&
              !store.getNoteExpression(prepared.clip, sharedId, timbre) &&
              store.getNoteExpression(prepared.clip, 2, pressure) == secondPressure &&
              store.getNoteExpression(prepared.clip, 2, timbre) == secondTimbre,
          "SC-178 both notes retain their exact expression curves at their output IDs");
    const auto undone = History(store).undo();
    check(undone.ok && undone.txnId == committed.txnId && store.getEventStream(71, "notes") == first &&
              store.getEventStream(72, "notes") == second && !store.getEventStream(prepared.clip, "notes") &&
              store.getNoteExpression(71, sharedId, pressure) == firstPressure &&
              store.getNoteExpression(72, sharedId, pressure) == secondPressure &&
              store.getNoteExpression(72, sharedId, timbre) == secondTimbre &&
              !store.getNoteExpression(prepared.clip, 2, pressure),
          "SC-178 one Undo restores both original streams and their clip-local expression");
    check(digestProject(store).text == rowsBefore, "SC-178 one Undo of Consolidate restores every project row");
    check(History(store).redo().ok && notes::captureNotes(store, prepared.clip).records().size() == 3 &&
              store.getNoteExpression(prepared.clip, 2, pressure) == secondPressure &&
              store.getNoteExpression(prepared.clip, 2, timbre) == secondTimbre,
          "SC-178 Redo restores the consolidated clip and exact remapped expression");
    check(digestProject(store).text == rowsAfter, "SC-178 Redo of Consolidate repeats every project row");
    // MIDI Consolidate preserves a shared Groove Pool assignment and refuses mixed grooves.
    {
        Project grooved;
        auto& gstore = *grooved.store;
        auto& gdb = gstore.db();
        test::applyGrooves(gdb);
        gdb.exec("DELETE FROM clips;"
                 "INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Drums');"
                 "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
                 "(71,22,'midi',0,5765760),(72,22,'midi',5765760,5765760);");
        const auto note = writeStream<NoteRecord>(FourCC::Notes, std::array{
            NoteRecord{0, beat / 4, 1, 36, 100, 64, 0, 0, 10000, 0.f, 0}});
        for (const auto& [gid, gname] : {std::pair{1, "Swing A"}, std::pair{2, "Swing B"}}) {
            SQLite::Statement insert(gdb, "INSERT INTO groove_pool(id,name,length_ticks,base_ticks,data)"
                                          " VALUES(?,?,5765760,1441440,?)");
            insert.bind(1, gid);
            insert.bind(2, gname);
            insert.bind(3, note.data(), static_cast<int>(note.size()));
            insert.exec();
        }
        gdb.exec("INSERT INTO clip_grooves(clip_id,groove_id) VALUES(71,1),(72,1);");
        check(gstore.putEventStream(71, "notes", note) && gstore.putEventStream(72, "notes", note),
              "seed grooved MIDI clips for Consolidate");
        const auto beforeGroove = digestProject(gstore).text;
        const auto shared = clip_edit::prepareMidiConsolidation(gstore, {{22}, {0, 0}, {0, 2 * beat}}, {}, {48000, {}});
        check(shared.edit.ok && clip_edit::commitPrepared(gstore, shared.edit).ok &&
                  gdb.execAndGet("SELECT count(*) FROM clip_grooves WHERE groove_id=1 AND clip_id=" + std::to_string(shared.clip)).getInt64() == 1,
              "Consolidate preserves a shared Groove Pool assignment on the merged MIDI clip");
        History ghistory(gstore);
        check(ghistory.undo().ok && digestProject(gstore).text == beforeGroove &&
                  ghistory.redo().ok &&
                  gdb.execAndGet("SELECT count(*) FROM clip_grooves WHERE groove_id=1 AND clip_id=" + std::to_string(shared.clip)).getInt64() == 1,
              "Undo and Redo restore exact MIDI clip_grooves rows across Consolidate");
        check(ghistory.undo().ok, "restore source grooves before testing mismatched assignments");
        gdb.exec("UPDATE clip_grooves SET groove_id=2 WHERE clip_id=72");
        const auto mixed = clip_edit::prepareMidiConsolidation(gstore, {{22}, {0, 0}, {0, 2 * beat}}, {}, {48000, {}});
        check(!mixed.edit.ok && mixed.edit.error.find("groove") != std::string::npos,
              "Consolidate refuses MIDI clips assigned to different grooves");
        gdb.exec("DELETE FROM clip_grooves WHERE clip_id=72");
        const auto partial = clip_edit::prepareMidiConsolidation(gstore, {{22}, {0, 0}, {0, 2 * beat}}, {}, {48000, {}});
        check(!partial.edit.ok && partial.edit.error.find("groove") != std::string::npos,
              "Consolidate refuses mixing a grooved MIDI clip with an ungrooved MIDI clip");
    }
}
} // namespace
namespace {
void twoPointSplitPayloadBounds() {
    struct Forgery {int kind;std::int64_t piece;const char* label;};
    constexpr std::array<Forgery,10> forgeries{{
        {0,0,"captured split refuses a third created root with its bounded-piece diagnostic"},
        {1,0,"captured split refuses a repeated new identity with its distinct-piece diagnostic"},
        {2,17,"captured split refuses a middle piece on a different existing track"},
        {2,18,"captured split refuses a right piece on a different existing track"},
        {3,17,"captured split refuses a middle piece of a different valid clip kind"},
        {3,18,"captured split refuses a right piece of a different valid clip kind"},
        {4,17,"captured split refuses a SQL-valid linear-clock middle piece"},
        {4,18,"captured split refuses a SQL-valid linear-clock right piece"},
        {5,0,"captured split refuses a copied child owned by an unrelated existing clip"},
        {6,0,"captured split refuses a rewrite of the original MIDI material"}}};
    for(const auto& forgery:forgeries) {
        Project project;auto& db=project.store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'audio','Other track'); INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(51,8,'notes',X'01020304')");
        const auto original=clip_edit::copyClip(*project.store,8,48000);
        check(original.ok,"payload-bound fixture captures its populated original MIDI image");
        if(!original.ok)continue;
        const auto head=OpJournal(*project.store).headSeq();
        const auto opCount=db.execAndGet("SELECT count(*) FROM ops").getInt64();
        auto prepared=clip_edit::prepareSplit(*project.store,8,17,18,{0,1921920},{0,3843840},48000);
        const bool packet=prepared.ok && prepared.requests.size()==1 &&
            prepared.requests[0].opType=="clip.split" && prepared.requests[0].payload.is_object() &&
            prepared.requests[0].payload.contains("changes") && prepared.requests[0].payload.at("changes").is_array();
        check(packet,"payload-bound fixture has exactly one captured two-point split request");
        if(!packet)continue;
        auto& changes=prepared.requests[0].payload.at("changes");
        auto root=[&](std::int64_t id)->Payload* {
            for(auto& change:changes) {
                if(change.is_object() && change.contains("table") && change.at("table")=="clips" &&
                   change.contains("id") && change.at("id")==id && change.contains("before") &&
                   change.contains("after") && change.at("after").is_object())return &change;
            }
            return nullptr;
        };
        auto* source=root(8);auto* middle=root(17);auto* right=root(18);
        Payload* child=nullptr;
        for(auto& change:changes) {
            if(change.is_object() && change.contains("table") && change.at("table")=="event_streams" &&
               change.contains("before") && change.at("before").is_null() && change.contains("after") &&
               change.at("after").is_object() && change.at("after").contains("clip_id") &&
               change.at("after").at("clip_id")==17) {
                child=&change;break;
            }
        }
        const bool shape=source && middle && right && child && source->at("before").is_object() &&
            middle->at("before").is_null() && right->at("before").is_null();
        check(shape,"payload-bound fixture contains its source, both new roots and copied MIDI child");
        if(!shape)continue;
        const char* reason="split must keep the track, kind and time base";
        if(forgery.kind==0) {
            auto extra=*middle;extra["id"]=20;extra["after"]["id"]=20;
            changes.push_back(extra);
            reason="split needs one or two distinct new clip identities";
        } else if(forgery.kind==1) {
            (*right)["id"]=17;(*right)["after"]["id"]=17;
            reason="split needs one or two distinct new clip identities";
        } else if(forgery.kind>=2 && forgery.kind<=4) {
            auto& row=(forgery.piece==17?*middle:*right).at("after");
            if(forgery.kind==2)row["track_id"]=22;
            if(forgery.kind==3)row["kind"]="audio";
            if(forgery.kind==4) {
                // Coherent alternate clock: deleting the validator's time_base
                // comparison must not be hidden by a SQLite clock CHECK failure.
                row["time_base"]=1;row["pos_ticks"]=nullptr;row["length_ticks"]=nullptr;
                row["pos_ns"]=1000000000;row["length_ns"]=200000000;
            }
        } else if(forgery.kind==5) {
            (*child)["after"]["clip_id"]=9;
            reason="split child belongs to another clip";
        } else {
            // The copied row contains all original typed columns. Only its
            // generated key/owner differ; restore those to forge a real update.
            auto before=child->at("after");before["id"]=51;before["clip_id"]=8;
            auto after=before;
            after["data"]=Payload::binary(std::vector<std::uint8_t>{0x04,0x03,0x02,0x01});
            changes.push_back(Payload{{"table","event_streams"},{"id",51},{"before",before},{"after",after}});
            reason="split cannot rewrite the original material";
        }
        const auto committed=clip_edit::commitPrepared(*project.store,prepared);
        check(!committed.ok && committed.error.find(reason)!=std::string::npos,forgery.label);
        const auto remaining=clip_edit::copyClip(*project.store,8,48000);
        check(OpJournal(*project.store).headSeq()==head &&
              db.execAndGet("SELECT count(*) FROM ops").getInt64()==opCount &&
              db.execAndGet("SELECT count(*) FROM clips").getInt64()==3 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id IN (17,18,20)").getInt64()==0 &&
              db.execAndGet("SELECT count(*) FROM event_streams").getInt64()==1 &&
              db.execAndGet("SELECT count(*) FROM event_streams WHERE clip_id=9").getInt64()==0 &&
              remaining.ok && remaining.image==original.image,
              "captured-payload refusal leaves every original row, child, undo head and journal unchanged");
    }
    // The schema permits these caller-provided identities. Extending the
    // two-point validator must retain the existing one-cut ID domain.
    for(const std::int64_t newId:{0,-17}) {
        Project project;auto& db=project.store->db();
        db.exec("INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(51,8,'notes',X'01020304')");
        const auto head=OpJournal(*project.store).headSeq();
        const auto prepared=clip_edit::prepareSplit(*project.store,8,newId,{0,2882880},48000);
        check(prepared.ok && prepared.requests.size()==1,"one-cut compatibility accepts zero and negative new clip IDs");
        if(!prepared.ok || prepared.requests.size()!=1)continue;
        const auto committed=clip_edit::commitPrepared(*project.store,prepared);
        check(committed.ok && committed.seqs.size()==1,"one-cut zero/negative identity commits as one operation");
        if(!committed.ok || committed.seqs.size()!=1)continue;
        auto retained=[&]() {
            SQLite::Statement row(db,"SELECT c.pos_ticks,c.length_ticks,c.content_offset_ticks,hex(e.data) FROM clips c JOIN event_streams e ON e.clip_id=c.id WHERE c.id=?");
            row.bind(1,newId);
            return row.executeStep() && row.getColumn(0).getInt64()==2882880 &&
                row.getColumn(1).getInt64()==2882880 && row.getColumn(2).getInt64()==2882880 &&
                row.getColumn(3).getString()=="01020304";
        };
        check(retained(),"one-cut zero/negative identity keeps its source material and placement");
        const auto undone=History(*project.store).undo();
        SQLite::Statement absent(db,"SELECT count(*) FROM clips WHERE id=?");absent.bind(1,newId);
        const bool removed=absent.executeStep() && absent.getColumn(0).getInt64()==0;
        check(undone.ok && undone.opsApplied==1 && undone.txnId==committed.txnId && removed &&
              OpJournal(*project.store).headSeq()==head &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=8").getInt64()==5765760,
              "one undo restores the source and removes the zero/negative split identity");
        if(!undone.ok)continue;
        const auto redone=History(*project.store).redo();
        check(redone.ok && redone.opsApplied==1 && redone.txnId==committed.txnId && retained() &&
              OpJournal(*project.store).headSeq()==committed.seqs[0],
              "one redo restores the same zero/negative identity and copied material");
    }
}
void groupedSplits() {
    constexpr std::int64_t q=5765760;
    using clip_edit::ClipSplit;
    using clip_edit::TimePoint;
    Project p;auto& db=p.store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Notes');"
            "INSERT INTO media_files(id,hash_blake3,format) VALUES(1,'split','wav');"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(7,1,48000);"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=500000000 WHERE id=7;"
            "UPDATE clips SET track_id=22 WHERE id=8;"
            "UPDATE clips SET alias_of=8,kind='midi',track_id=22 WHERE id=9;"
            "INSERT INTO event_streams(id,clip_id,stream_kind,data) VALUES(51,7,'cc',X'0102'),(61,8,'notes',X'0AFE');");
    const std::array cuts{
        ClipSplit{7,{1,125000000},{}},
        ClipSplit{9,{0,q/2},{}},
        ClipSplit{8,{0,q/4},TimePoint{0,3*q/4}},
        ClipSplit{8,{0,q/2},{}},
    };
    const auto prepared=clip_edit::prepareSplits(*p.store,cuts,48000);
    check(prepared.edit.ok && prepared.edit.requests.size()==2 && prepared.edit.options.expectHead &&
          prepared.refused.size()==2 && prepared.refused[0].clipId==9 && prepared.refused[1].clipId==8,
          "batch captures valid one- and two-point splits and reports alias and duplicate clip refusals");
    check(db.execAndGet("SELECT count(*) FROM clips").getInt()==3 && db.execAndGet("SELECT count(*) FROM event_streams").getInt()==2,
          "grouped split preparation leaves every native row unchanged");
    const auto committed=clip_edit::commitPrepared(*p.store,prepared.edit);
    check(committed.ok && committed.seqs.size()==2,
          "both split captures commit together without colliding root or child identities");
    if(!committed.ok)return;
    check(db.execAndGet("SELECT count(*) FROM clips").getInt()==6 &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id=9 AND alias_of=8 AND length_ticks=5765760").getInt()==1,
          "batch only creates its three accepted pieces and leaves the refused alias alone");
    check(db.execAndGet("SELECT count(*) FROM clips c JOIN clip_playback_details d ON c.id=d.clip_id "
          "WHERE c.id>9 AND c.track_id=21 AND c.pos_ns=125000000 AND c.length_ns=375000000 AND d.content_offset_ns=125000000").getInt()==1 &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id>9 AND track_id=22 AND pos_ticks IN (1441440,4324320)").getInt()==2,
          "grouped split retains the separate physical and musical sections and source clocks");
    check(db.execAndGet("SELECT count(*) FROM event_streams WHERE id>61 AND "
          "((stream_kind='cc' AND hex(data)='0102') OR (stream_kind='notes' AND hex(data)='0AFE'))").getInt()==3,
          "each new piece receives its own native child ID and exact source bytes");
    const auto children=db.execAndGet("SELECT group_concat(id || ':' || clip_id) FROM (SELECT * FROM event_streams ORDER BY id)").getString();
    const auto undone=History(*p.store).undo();
    check(undone.ok && undone.opsApplied==2 && undone.txnId==committed.txnId &&
          db.execAndGet("SELECT count(*) FROM clips").getInt()==3 && db.execAndGet("SELECT count(*) FROM event_streams").getInt()==2,
          "one Undo restores both originals and removes their new children");
    const auto redone=History(*p.store).redo();
    check(redone.ok && redone.opsApplied==2 && redone.txnId==committed.txnId &&
          db.execAndGet("SELECT group_concat(id || ':' || clip_id) FROM (SELECT * FROM event_streams ORDER BY id)").getString()==children,
          "one Redo restores both clips with the same captured child identities");
    const auto onlyAlias=clip_edit::prepareSplits(*p.store,std::span(cuts).subspan(1,1),48000);
    check(!onlyAlias.edit.ok && onlyAlias.refused.size()==1 && onlyAlias.edit.requests.empty() &&
          !clip_edit::commitPrepared(*p.store,onlyAlias.edit).ok,"an entirely refused split group records no edit");

    check(History(*p.store).undo().ok,"reset grouped split to verify expected-head publication");
    const auto stale=clip_edit::prepareSplits(*p.store,cuts,48000);
    OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","Another edit"}};
    const auto newer=OpJournal(*p.store).commit(rename);
    check(newer.ok && !clip_edit::commitPrepared(*p.store,stale.edit).ok &&
          db.execAndGet("SELECT count(*) FROM clips").getInt()==3,"a stale grouped split cannot publish a subset of its pieces");

    db.exec("UPDATE clips SET id=9223372036854775806 WHERE id=9;");
    const std::array nearLimit{ClipSplit{9223372036854775806LL,{0,q/2},{}},ClipSplit{8,{0,q/2},{}}};
    const auto finalId=clip_edit::prepareSplits(*p.store,nearLimit,48000);
    check(finalId.edit.ok && finalId.refused.size()==1 && clip_edit::commitPrepared(*p.store,finalId.edit).ok &&
          db.execAndGet("SELECT count(*) FROM clips WHERE id=9223372036854775807 AND track_id=22").getInt()==1,
          "a refused clip leaves the last available identity for the next valid split");
}
void loopedMidiSplitWrapsStartMarker() {
    constexpr std::int64_t q = 5765760;
    Project p;
    auto& db = p.store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(22,'midi','Keys');"
            "UPDATE clips SET track_id=22,kind='midi',pos_ticks=0,length_ticks=" + std::to_string(16 * q) +
            ",loop_enabled=1,loop_start_ticks=0,loop_len_ticks=" + std::to_string(4 * q) +
            ",content_offset_ticks=0 WHERE id=8;"
            "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(8," + std::to_string(2 * q) + ");");
    NoteRecord n{};
    n.note_id = 1;
    n.start_ticks = 0;
    n.dur_ticks = 3 * q;
    n.key = 60;
    n.vel_on = 100;
    n.probability = 10000;
    check(p.store->putEventStream(8, "notes", writeStream<NoteRecord>(FourCC::Notes, std::array{n}, 1, StreamFlags::SortedByTime)),
          "seed looped MIDI clip with an End marker");
    const auto before = digestProject(*p.store).text;
    const auto split = clip_edit::prepareSplit(*p.store, 8, 18, {0, 6 * q}, 48000);
    check(split.ok && clip_edit::commitPrepared(*p.store, split).ok,
          "splitting a looped MIDI clip past its first repeat commits");
    check(db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=18").getInt64() == 2 * q,
          "the right piece wraps its Start marker into the active loop window");
    check(db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=18").getInt64() == 4 * q,
          "the right piece keeps End strictly past its wrapped Start marker");
    OpRequest unloop;
    unloop.opType = "clip.setLoop";
    unloop.payload = {{"id", 18}, {"on", false}};
    unloop.label = "Deactivate Loop";
    check(OpJournal(*p.store).commit(unloop).ok, "turning Loop off on the split piece succeeds");
    engine::Transport transport;
    const auto clips = engine::MidiClips(rows::readModel(*p.store), transport, 48000, engine::makeMidiClipState());
    check(clips.problems().empty() && !clips.clipUnavailable(18),
          "turning Loop off on the split looped MIDI clip leaves it valid and audible");
    check(History(*p.store).undo().ok && History(*p.store).undo().ok && digestProject(*p.store).text == before,
          "Undo restores the original looped clip and its End marker");
    const auto del = clip_edit::prepareDeleteRange(*p.store, {{22}, {0, 0}, {0, 6 * q}}, 48000);
    check(del.ok && clip_edit::commitPrepared(*p.store, del).ok &&
              db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=8").getInt64() == 2 * q &&
              db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=8").getInt64() == 4 * q,
          "left-trimming a looped MIDI clip via Delete Range wraps Start and raises End");
    check(History(*p.store).undo().ok && digestProject(*p.store).text == before,
          "Undo restores the looped clip after Delete Range");
    const auto trim = edit_plan::prepareTrim(
        *p.store,
        edit_plan::materialScope(std::array<std::int64_t, 1>{22}, edit_plan::PlacementClock::Ticks, {0, 16 * q}),
        {8, {0, 6 * q}}, edit_plan::Options{48000.0, {}});
    check(trim.ok && clip_edit::commitPrepared(*p.store, trim).ok &&
              db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=8").getInt64() == 2 * q &&
              db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=8").getInt64() == 4 * q,
          "left-trimming a looped MIDI clip via prepareTrim wraps Start and raises End");
    OpRequest unloopTrim;
    unloopTrim.opType = "clip.setLoop";
    unloopTrim.payload = {{"id", 8}, {"on", false}};
    unloopTrim.label = "Deactivate Loop";
    check(OpJournal(*p.store).commit(unloopTrim).ok, "turning Loop off after left-edge trim succeeds");
    const auto afterTrim = engine::MidiClips(rows::readModel(*p.store), transport, 48000, engine::makeMidiClipState());
    check(afterTrim.problems().empty() && !afterTrim.clipUnavailable(8),
          "turning Loop off after left-edge trim leaves the looped MIDI clip valid and audible");
    check(History(*p.store).undo().ok && History(*p.store).undo().ok && digestProject(*p.store).text == before,
          "Undo restores the looped clip after left-edge trim");
}
} // namespace

int main(){try{pasteGrooveAndModulation();clipModulationEdits();loopedMidiSplitWrapsStartMarker();authoredClipVolumeEnvelope();authoredManualFadeShapes();clipVolumeThroughFirstBeatWarp();selectedClipVolumeLevelMove();copyClipVolumeWindows();rawMoveOverlap();nativePlacement();stateAndSharing();refusalAndCurves();independentFadeHandles();manualFadeCommands();manualCrossfades();clipboardAndSplits();edgeFadesOnSplit();edgeFadesOnNewClips();edgeFadesOnTimeEdits();silenceAndCurves();rangeCommands();copySchemaWork();copyLinkWork();selectedTrackWork();sparseClipboardAutomation();rangeMoveRefusalsAndNoOps();rangeMoveAutomation();consolidateMidi();consolidateCompedMidi();consolidateMidiLeavesSlotClips();clockSharing();pureLoopAndCut();loopSetAfterTimeEdit();arrangementTimeLoop();fragmentaryBarRepair();reusedMediaIds();twoPointGeometryAndMute();twoPointOpaqueChildren();twoPointAtomicRefusals();twoPointSplitPayloadBounds();groupedSplits();rangeSurvivorRelations();rangeTailChildrenAndClocks();ordinaryRangeLaneScope();takeToMainRoundTrip();rangeSurvivorExhaustedIds();rangeTimeLaneScope();clipOwnedLaneDeletion();}catch(const std::exception& error){check(false,error.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
