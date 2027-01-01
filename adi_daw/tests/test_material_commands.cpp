// SPDX-License-Identifier: AGPL-3.0-or-later
#include "session_schema_fixture.hpp"
#include "older_minor_fixture.hpp"
#include "temp_directory.hpp"
#include "decode_test_cache.hpp"
#include "adi/check.hpp"
#include "adi/consolidate.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/clip_volume.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_modulation.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/session.hpp"
#include "clip_modulation_fixture.hpp"
#include <algorithm>
#include <cmath>
#include "adi/digest.hpp"
#include "adi/edit_time.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/owned_sample.hpp"
#include "adi/import_copy.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/warp_commands.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
namespace {
using namespace adi;
int checks=0,failures=0;
void check(bool ok,const char* what){++checks;if(!ok){++failures;std::printf("FAIL %s\n",what);}}
struct Project {
    test::TempDirectory temporary{"material_commands","actions"};
    std::unique_ptr<Store> store;
    Project() {
        StoreError error{};store=Store::create(temporary.path()/"song.adi",error);
        if(!store)throw std::runtime_error(toString(error));
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Audio'),(29,'master','Main')");
        std::vector<float> samples(2048);
        for(std::size_t i=0;i<samples.size();++i)samples[i]=static_cast<float>(i%31)/64;
        audio::WavWriter writer(temporary.path()/"source.wav",48000,2,audio::WavFormat::Float32);
        writer.write(samples.data(),1024);writer.close();
    }
    clip_edit::ImportOptions options()const {
        clip_edit::ImportOptions result;result.source=temporary.path()/"source.wav";result.track=21;
        result.clipId=7;result.mediaId=8;result.at={1,0};result.copyIn=true;return result;
    }
};
void importAfterMove() {
#if !defined(_WIN32)
    namespace fs = std::filesystem;
    Project song;
    const auto folder = song.temporary.path() / "Open";
    fs::create_directory(folder);
    if (!song.store->saveAs(folder / "Song.adi").ok) throw std::runtime_error("moved import fixture");
    fs::rename(folder, song.temporary.path() / "Moved");
    fs::create_directory(folder);
    const auto drop = clip_edit::prepareImportAudio(*song.store, song.options(), 48000);
    check(!drop.edit.ok && drop.edit.error == kProjectMoved && fs::is_empty(folder),
          "a drop refuses to stage files at a moved song's old location");
#endif
}
void pasteDeviceEnvelope() {
    Project source,target;
    source.store->db().exec(
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,21,'midi',0,5765760);"
        "INSERT INTO plugin_refs(id,format,uid) VALUES(1,'clap','filter'),(2,'clap','eq');"
        "INSERT INTO device_chains(id,track_id) VALUES(1,21);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id) VALUES(1,1,0,1),(2,1,1,2);"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(1,'device',1,'cutoff'),(2,'device',2,'gain');"
        "INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(1,1,7,X'01'),(2,2,7,X'02');"
        "INSERT INTO automation_segment_ranges(id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last)"
        " VALUES(1,1,7,0,0.2,0.7,0,1),(2,2,7,0,0.2,0.7,0,1)");
    const auto copy=clip_edit::copyClip(*source.store,7,48000);
    source.store.reset();
    auto& db=target.store->db();
    db.exec("INSERT INTO plugin_refs(id,format,uid) VALUES(2,'clap','unrelated'),(3,'clap','filter');"
            "INSERT INTO device_chains(id,track_id) VALUES(2,21);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id) VALUES(2,2,1,2),(3,2,0,3);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(2,'device',2,'gain'),(3,'device',3,'cutoff')");
    const auto paste=clip_edit::preparePaste(*target.store,copy,8,21,{0,0},48000);
    check(clip_edit::commitPrepared(*target.store,paste).ok && !paste.notice.empty() &&
          db.execAndGet("SELECT count(*) FROM automation_data").getInt()==1 &&
          db.execAndGet("SELECT count(*) FROM automation_segment_ranges").getInt()==1 &&
          db.execAndGet("SELECT count(*) FROM automation_data d JOIN automation_segment_ranges r ON d.id=r.data_id "
                        "WHERE d.lane_id=3 AND d.clip_id=8 AND d.data=X'01'").getInt()==1,
          "SC-190: keep the matching plug-in's envelope and trim, never target an unrelated device by ID");
}
void pasteBetweenProjects() {
    Project source, target;
    auto staged=clip_edit::prepareImportAudio(*source.store,source.options(),48000);
    check(clip_edit::commitMaterial(*source.store,staged).ok,"SC-190: import in the first project");
    source.store->db().exec("UPDATE clips SET gain_db=-4 WHERE id=7");
    const auto copy=clip_edit::copyClip(*source.store,7,48000);
    check(copy.ok,"SC-190: copy an imported audio clip");
    source.store.reset();
    auto& db=target.store->db();
    db.exec("INSERT INTO media_files(id,hash_blake3,orig_name,format) VALUES(8,'different','unrelated.wav','wav')");
    const auto paste=clip_edit::preparePaste(*target.store,copy,9,21,{0,0},48000);
    const auto committed=clip_edit::commitPrepared(*target.store,paste);
    check(committed.ok,"SC-190: import the audio with a fresh ID after the first store closes");
    if(!committed.ok)return;
    const auto file=target.temporary.path()/db.execAndGet("SELECT rel_path FROM media_files WHERE id<>8").getString();
    check(file.parent_path()==target.temporary.path()/"audio" && std::filesystem::is_regular_file(file) &&
          db.execAndGet("SELECT count(*) FROM audio_clips a JOIN clips c ON c.id=a.clip_id WHERE a.media_id<>8 AND c.gain_db=-4").getInt()==1,
          "SC-190: the receiver owns its audio and keeps the source clip gain");
    check(History(*target.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==0 &&
          db.execAndGet("SELECT count(*) FROM media_files").getInt()==1 && History(*target.store).redo().ok,
          "SC-190: one Undo and Redo for the clip and media");
}
// A receiving project shaped as a 1.28 song: without the 1.30 tables and the
// marker that 1.30 writes. A 1.28 build pastes into such a song.
void shapeAs128(SQLite::Database& db) { test::dropObjectsAddedAfter(db,28); }
// SC-210: a warped clip with a saved beat origin (1.30) still pastes into a
// project without the clip_beat_origins table, as a 1.28 song is.
void pasteBeatOriginIntoPlainProject() {
    Project source, target;
    auto& db=source.store->db();
    check(db.tableExists("clip_beat_origins"),"SC-210: a new song has the 1.30 beat origin table");
    auto staged=clip_edit::prepareImportAudio(*source.store,source.options(),48000);
    if(!clip_edit::commitMaterial(*source.store,staged).ok)throw std::runtime_error("beat origin import failed");
    db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ticks=123000,length_ns=NULL WHERE id=7");
    const std::vector<WarpMarker> markers{{0,0},{1024,123000}};
    const auto encoded=audio::writeWarpMap(markers,1024);
    if(!encoded)throw std::runtime_error("beat origin marker fixture failed");
    {
        SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=? WHERE clip_id=7");
        warp.bind(1,audio::warpModeName(audio::WarpMode::RePitch));
        warp.bind(2,encoded.bytes.data(),static_cast<int>(encoded.bytes.size()));
        warp.exec();
    }
    const auto origin=clip_edit::prepareBeatOrigin(*source.store,7,40000,48000);
    check(origin.ok && clip_edit::commitPrepared(*source.store,origin).ok &&
          db.execAndGet("SELECT origin_ticks FROM clip_beat_origins WHERE clip_id=7").getInt64()==40000,
          "SC-210: save a beat origin on a warped clip in a 1.30 project");
    const auto copy=clip_edit::copyClip(*source.store,7,48000);
    check(copy.ok && copy.image.at("children").contains("clip_beat_origins"),"SC-210: the copy carries the beat origin");
    source.store.reset();
    auto& plain=target.store->db();
    shapeAs128(plain);
    check(!plain.tableExists("clip_beat_origins"),"SC-210: the receiving project is shaped as a 1.28 song");
    const auto paste=clip_edit::preparePaste(*target.store,copy,9,21,{0,0},48000);
    if(!paste.ok)std::printf("beat origin paste: %s\n",paste.error.c_str());
    check(paste.ok && clip_edit::commitPrepared(*target.store,paste).ok &&
          plain.execAndGet("SELECT count(*) FROM audio_clips WHERE clip_id=9 AND warp_enabled=1").getInt()==1,
          "SC-210: paste a warped clip with a beat origin into a project without the beat origin table");
}
// SC-210, SC-211: Duplicate copies a clip's beat origin and its own Warp
// settings, and Undo takes the copies away. Deleting the track takes both
// rows with the clip; Undo puts them back as they were, and Redo deletes them.
void duplicateAndDeleteWarpRows() {
    Project p;
    auto& db=p.store->db();
    auto staged=clip_edit::prepareImportAudio(*p.store,p.options(),48000);
    if(!clip_edit::commitMaterial(*p.store,staged).ok)throw std::runtime_error("warp rows import failed");
    db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ticks=123000,length_ns=NULL WHERE id=7");
    const std::vector<WarpMarker> markers{{0,0},{1024,123000}};
    const auto encoded=audio::writeWarpMap(markers,1024);
    if(!encoded)throw std::runtime_error("warp rows marker fixture failed");
    {
        SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=? WHERE clip_id=7");
        warp.bind(1,audio::warpModeName(audio::WarpMode::Beats));
        warp.bind(2,encoded.bytes.data(),static_cast<int>(encoded.bytes.size()));
        warp.exec();
    }
    db.exec("INSERT INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope) VALUES(7,8,1,40)");
    const auto origin=clip_edit::prepareBeatOrigin(*p.store,7,40000,48000);
    check(origin.ok && clip_edit::commitPrepared(*p.store,origin).ok,"SC-210: save a beat origin on the warped clip");
    const auto rowsOf=[&](std::int64_t clip) {
        std::string out;
        SQLite::Statement settings(db,"SELECT preserve,loop_mode,transient_envelope FROM clip_warp_settings WHERE clip_id=?");
        settings.bind(1,clip);
        if(settings.executeStep())
            out+="w"+std::to_string(settings.getColumn(0).getInt())+"/"+std::to_string(settings.getColumn(1).getInt())+"/"+
                 std::to_string(settings.getColumn(2).getInt());
        SQLite::Statement origins(db,"SELECT origin_ticks FROM clip_beat_origins WHERE clip_id=?");
        origins.bind(1,clip);
        if(origins.executeStep())out+=" o"+std::to_string(origins.getColumn(0).getInt64());
        return out;
    };
    const std::string both="w8/1/40 o40000";
    check(rowsOf(7)==both,(std::string("SC-211: the clip holds its own Warp settings and its beat origin: ")+rowsOf(7)).c_str());
    const auto duplicate=clip_edit::prepareDuplicate(*p.store,7,9,21,{0,240000},48000);
    check(duplicate.ok && clip_edit::commitPrepared(*p.store,duplicate).ok && rowsOf(9)==both && rowsOf(7)==both,
          (std::string("SC-210, SC-211: Duplicate gives the copy the same Warp settings and beat origin: ")+duplicate.error+" "+rowsOf(9)).c_str());
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips WHERE id=9").getInt()==0 &&
          rowsOf(9).empty() && rowsOf(7)==both,
          "Undo of the Duplicate takes the copy and its two rows away, and leaves the original's");
    OpRequest remove;remove.opType="track.delete";remove.payload={{"id",21}};
    const auto deleted=OpJournal(*p.store).commit(remove);
    check(deleted.ok && rowsOf(7).empty() &&
          db.execAndGet("SELECT count(*) FROM clip_warp_settings").getInt()+db.execAndGet("SELECT count(*) FROM clip_beat_origins").getInt()==0,
          (std::string("deleting the track takes the clip's Warp settings and beat origin with it: ")+deleted.error).c_str());
    check(History(*p.store).undo().ok && rowsOf(7)==both,"Undo of the track delete puts both rows back as they were");
    check(History(*p.store).redo().ok && rowsOf(7).empty(),"Redo deletes them again");
    check(History(*p.store).undo().ok && rowsOf(7)==both && checkProject(*p.store).clean(),"and the song checks clean");
}
// Every staged clip child table stays behind when the receiving project lacks
// it, and the paste says it left settings out. clip_warp_settings has been in
// the schema since 1.30 (no fixture); its receiver is shaped as a 1.28 song.
void pasteStagedTablesIntoPlainProject() {
    struct Staged { const char* fixture; const char* table; bool midi; std::string row; };
    const std::array<Staged,4> cases{{
        {"midi-clip-program-1.33.sql","midi_clip_programs",true,"INSERT INTO midi_clip_programs(clip_id,program) VALUES(7,5)"},
        {"clip-ram-1.34.sql","clip_ram",false,"INSERT INTO clip_ram(clip_id) VALUES(7)"},
        {nullptr,"clip_warp_settings",false,"INSERT INTO clip_warp_settings(clip_id,preserve) VALUES(7,1)"},
        {"clip-pitch-edits-1.27.sql","clip_pitch_edits",false,
         "INSERT INTO clip_pitch_edits(clip_id,source_hash,sample_rate,source_frames,analysis_version,analysis_configuration,edits) "
         "VALUES(7,'"+std::string(64,'a')+"',48000,1024,1,0,X'01')"},
    }};
    for(const auto& staged:cases) try {
        Project source,target;
        auto& db=source.store->db();
        if(staged.fixture) {
            std::ifstream in(std::filesystem::path(__FILE__).parent_path().parent_path()/"docs/format/pending"/staged.fixture);
            if(!in)throw std::runtime_error(std::string("could not open the staged schema ")+staged.fixture);
            std::string schema{std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};
            // The RAM fixture's carry-over from Session clips needs the Session
            // tables; only its table is wanted here.
            if(const auto carry=schema.find("-- Preserve RAM mode"); carry!=std::string::npos)schema.resize(carry);
            db.exec(schema);
        }
        if(staged.midi)db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,21,'midi',0,5765760)");
        else {
            auto imported=clip_edit::prepareImportAudio(*source.store,source.options(),48000);
            if(!clip_edit::commitMaterial(*source.store,imported).ok)
                throw std::runtime_error(std::string("staged import failed for ")+staged.table);
        }
        db.exec(staged.row);
        const auto copy=clip_edit::copyClip(*source.store,7,48000);
        if(!copy.ok)std::printf("%s copy: %s\n",staged.table,copy.error.c_str());
        check(copy.ok && copy.image.at("children").contains(staged.table) && !copy.image.at("children").at(staged.table).empty(),
              "SC-190: the copy carries the staged clip table's row");
        source.store.reset();
        auto& plain=target.store->db();
        if(!staged.fixture)shapeAs128(plain);
        check(!plain.tableExists(staged.table),"SC-190: the receiving project has no such table");
        const auto paste=clip_edit::preparePaste(*target.store,copy,9,21,{0,0},48000);
        if(!paste.ok)std::printf("%s paste: %s\n",staged.table,paste.error.c_str());
        check(paste.ok && !paste.notice.empty() && clip_edit::commitPrepared(*target.store,paste).ok &&
              plain.execAndGet("SELECT count(*) FROM clips WHERE id=9").getInt()==1,
              "SC-190: paste a clip with a staged child table into a 1.24 project without that table");
    } catch(const std::exception& e) {
        std::printf("%s: %s\n",staged.table,e.what());
        check(false,"SC-190: paste a clip with a staged child table into a 1.24 project without that table");
    }
}
void cropAudioModulation() {
    constexpr auto beat = textproj::kPPQ;
    constexpr std::int64_t framesPerBeat = 30000;
    enum class GainCase { Linked, Unlinked, ClipLoop, Ramp, FreeLoop, Held };
    for (const auto example : {GainCase::Linked, GainCase::Unlinked, GainCase::ClipLoop,
                               GainCase::Ramp, GainCase::FreeLoop, GainCase::Held}) {
        const bool loop = example == GainCase::ClipLoop;
        const auto first = (loop ? 4 : 8) * beat;
        Project p;
        auto& store = *p.store;
        auto& db = store.db();
        test::applyClipModulation(db);
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,96)");
        const auto path = p.temporary.path() / "Stripes.wav";
        std::vector<float> samples(32 * framesPerBeat);
        for (std::size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<float>(i) / 1048576.f;
        audio::WavWriter writer(path, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
        if (!media::importMedia(store, path, 7, 100).ok) throw std::runtime_error("import crop source");
        SQLite::Statement clip(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,content_offset_ticks,"
                                   "loop_enabled,loop_start_ticks,loop_len_ticks) VALUES(11,21,'audio',0,?,?,?,?,?)");
        clip.bind(1, 32 * beat);
        clip.bind(2, loop ? 2 * beat : 0);
        clip.bind(3, loop ? 1 : 0);
        clip.bind(4, loop ? 2 * beat : 0);
        clip.bind(5, loop ? 6 * beat : 32 * beat);
        clip.exec();
        const std::array markers{WarpMarker{0, 0}, WarpMarker{12 * framesPerBeat, 12 * beat},
                                 WarpMarker{32 * framesPerBeat, 32 * beat}};
        const auto map = audio::writeWarpMap(markers, samples.size());
        SQLite::Statement source(db, "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,"
                                     "warp_mode,warp_markers) VALUES(11,7,960000,1,'beats',?)");
        source.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
        source.exec();
        clip_mod::Envelope lane;
        lane.linked = example == GainCase::Linked || loop || example == GainCase::Ramp;
        lane.end = 32 * beat;
        lane.points = {{0, 0, 0, 0, 0, 0, 1}, {(loop ? 6 : 8) * beat, 1, 0, 0, 0, 0, 2}};
        if (example == GainCase::Ramp) lane.points = {{4 * beat, .25, 0, 1, 0, 0, 1}, {20 * beat, 1, 0, 0, 0, 0, 2}};
        if (example == GainCase::FreeLoop) {
            lane.loop = true;
            lane.start = lane.loopStart = beat;
            lane.length = 3 * beat;
            lane.points[1].time = 3 * beat;
        }
        if (example == GainCase::Held) {
            lane.end = 6 * beat;
            lane.points[0].curve = 1;
        }
        OpRequest op;
        op.opType = "audioClip.setEnvelope";
        op.payload = clip_mod::edit(11, clip_mod::Gain, lane);
        if (!OpJournal(store).commit(op).ok) throw std::runtime_error("save crop Gain");
        const auto render = [&](Store& song) {
            engine::Session session;
            engine::SessionSpec spec{2, 48000, 512};
            spec.offline = true;
            session.graph().setFadeFrames(0);
            if (!session.load(song, {}, spec)) throw std::runtime_error(session.error());
            session.transport().locate((loop ? 4 : 8) * framesPerBeat + framesPerBeat / 2);
            session.transport().play();
            if (!session.clips()->prime()) throw std::runtime_error("prime crop render");
            std::array<float, 512> left{}, right{};
            float* out[]{left.data(), right.data()};
            engine::AudioIo io;
            io.out = out;
            io.numOut = 2;
            io.frames = 512;
            session.process(io);
            return left;
        };
        if (example == GainCase::Linked) {
            db.exec("SAVEPOINT invalid_lane; UPDATE clip_modulation SET data=X'0102' WHERE clip_id=11");
            const auto refused = clip_edit::prepareAudioCrop(store, 11, std::pair{first, 16 * beat});
            db.exec("ROLLBACK TO invalid_lane; RELEASE invalid_lane");
            const auto folder = p.temporary.path() / "Samples" / "Processed" / "Crop";
            check(!refused.edit.ok && refused.files.empty() && refused.edit.requests.empty() &&
                      (!std::filesystem::exists(folder) || std::filesystem::is_empty(folder)),
                  "SC-185: an unreadable modulation lane prevents crop publication");
        }
        const auto reference = render(store);
        check(*std::max_element(reference.begin(), reference.end()) > .04f, "SC-185: audible Gain before Crop");
        const auto same = [&](Store& song, const char* stage) {
            const auto output = render(song);
            const bool equal = std::equal(reference.begin(), reference.end(), output.begin(),
                [](float a, float b) { return std::abs(a - b) < 1e-6f; });
            if (!equal) std::printf("Crop Gain %d %s: %.8f became %.8f\n", static_cast<int>(example), stage, reference.back(), output.back());
            check(equal, stage);
        };
        auto crop = clip_edit::prepareAudioCrop(store, 11, std::pair{first, 16 * beat});
        if (!crop.edit.ok) throw std::runtime_error(crop.edit.error);
        if (!clip_edit::commitMaterial(store, crop).ok) throw std::runtime_error("apply crop with Gain");
        same(store, "SC-185: Crop preserves heard Gain");
        const auto saved = clip_mod::read(db, 11).at(11)[clip_mod::Gain];
        if (example == GainCase::Ramp)
            check(saved.points.size() == 2 && saved.points.front().time == 0 && saved.points.back().time == 8 * beat &&
                      saved.at(0) == .4375 && saved.at(8 * beat) == .8125,
                  "SC-185: both cropped ends keep the original interpolated values");
        if (example == GainCase::FreeLoop)
            check(!saved.linked && saved.loop && saved.start == 3 * beat &&
                      saved.loopStart == beat && saved.length == 3 * beat && saved.time(0, beat) == beat,
                  "SC-185: an independent envelope advances and wraps on its own clock");
        if (!History(store).undo().ok) throw std::runtime_error("undo crop with Gain");
        same(store, "SC-185: Undo restores heard Gain");
        if (!History(store).redo().ok) throw std::runtime_error("redo crop with Gain");
        same(store, "SC-185: Redo preserves heard Gain");
        const auto copy = p.temporary.path() / "Copy.adi";
        if (!store.saveCopy(copy, StoreFileCollision::Fail, StoreCopyPolicy::preserve).ok)
            throw std::runtime_error("save cropped project");
        StoreError error{};
        auto reopened = Store::open(copy, error);
        if (!reopened) throw std::runtime_error(toString(error));
        same(*reopened, "SC-185: saved crop preserves heard Gain");
    }
}
void cropPreservesAndClampsFades() {
    constexpr std::int64_t beat = textproj::kPPQ;
    constexpr std::int64_t bar = 4 * beat;
    // Case A: sub-range crop of a warped clip clamps its surviving fade so follow-up edits still work.
    {
        Project p;
        auto& store = *p.store;
        auto& db = store.db();
        auto options = p.options();
        constexpr std::uint32_t frames = 96000;
        std::vector<float> pcm(static_cast<std::size_t>(frames) * 2, 0.25f);
        {
            audio::WavWriter writer(options.source, 48000, 2, audio::WavFormat::Float32);
            writer.write(pcm.data(), frames);
            writer.close();
        }
        auto imported = clip_edit::prepareImportAudio(store, options, 48000);
        check(clip_edit::commitMaterial(store, imported).ok, "crop fade clamp imports warped fixture");
        db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ticks=" + std::to_string(4 * bar) +
                ",length_ns=NULL,fade_in_ticks=" + std::to_string(2 * bar) + " WHERE id=7");
        const auto map = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {static_cast<std::int64_t>(frames), 4 * bar}}, frames);
        SQLite::Statement warp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='beats',warp_markers=? WHERE clip_id=7");
        warp.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
        warp.exec();

        db.exec("UPDATE clips SET fade_out_ticks=" + std::to_string(beat) + " WHERE id=7");
        const engine::FadeShape shape{{0.,0.,0.}, {.5,.7,.25}, {1.,1.,0.}};
        clip_fade_shapes::write(db, 7, {shape,shape});
        const auto before = digestProject(store).text;
        auto crop = clip_edit::prepareAudioCrop(store, 7, std::pair<std::int64_t, std::int64_t>{0, bar});
        check(crop.edit.ok && clip_edit::commitMaterial(store, crop).ok, "sub-range crop of warped clip commits");
        check(db.execAndGet("SELECT fade_in_ticks FROM clips WHERE id=7").getInt64() == bar,
              "sub-range crop clamps surviving fade_in_ticks to the cropped clip span");
        const auto shapes = clip_fade_shapes::read(db, 7);
        check(shapes[0] == shape && shapes[1].empty(), "Crop keeps only the surviving manual fade shape");
        const auto dup = clip_edit::prepareDuplicate(store, 7, 9, 21, {0, bar}, 48000);
        check(dup.ok && clip_edit::commitPrepared(store, dup).ok,
              "cropped warped clip can be duplicated without a fade-span refusal");
        check(History(store).undo().ok && History(store).undo().ok && digestProject(store).text == before,
              "Undo Duplicate and Crop restores both manual shapes and the original length");
    }
    // Case B: whole-clip crop rebases pinned fade domains instead of erasing them.
    {
        Project p;
        auto& store = *p.store;
        auto& db = store.db();
        auto options = p.options();
        constexpr std::uint32_t frames = 96000;
        std::vector<float> pcm(static_cast<std::size_t>(frames) * 2, 0.25f);
        {
            audio::WavWriter writer(options.source, 48000, 2, audio::WavFormat::Float32);
            writer.write(pcm.data(), frames);
            writer.close();
        }
        auto imported = clip_edit::prepareImportAudio(store, options, 48000);
        check(clip_edit::commitMaterial(store, imported).ok, "crop pinned domain imports fixture");
        db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=1000000000,fade_in_ticks=0,fade_out_ticks=0 WHERE id=7;"
                "INSERT OR REPLACE INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,in_begin_ns,in_end_ns,out_begin_ns,out_end_ns) "
                "VALUES(7,500000000,1500000000,600000000,800000000,1200000000,1500000000)");
        const auto before = digestProject(store).text;
        auto crop = clip_edit::prepareAudioCrop(store, 7, std::nullopt);
        check(crop.edit.ok && clip_edit::commitMaterial(store, crop).ok, "whole-clip crop with pinned unwarped fades commits");
        check(db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND "
                            "in_begin_ns=100000000 AND in_end_ns=300000000 AND out_begin_ns=700000000 AND out_end_ns=1000000000").getInt() == 1,
              "whole-clip crop rebases unwarped pinned fade domains onto the cropped source");
        check(History(store).undo().ok && digestProject(store).text == before, "crop fade-domain undo restores exact rows");

        db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ticks=" + std::to_string(2 * beat) +
                ",length_ns=NULL,content_offset_ticks=" + std::to_string(beat) + " WHERE id=7");
        const auto map = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {static_cast<std::int64_t>(frames), bar}}, frames);
        SQLite::Statement warp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='beats',warp_markers=? WHERE clip_id=7");
        warp.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
        warp.exec();
        SQLite::Statement dom(db, "INSERT INTO clip_warp_fade_domains(clip_id,in_begin_ticks,in_end_ticks,out_begin_ticks,out_end_ticks) VALUES(7,?,?,?,?)");
        dom.bind(1, beat + beat / 4);
        dom.bind(2, 2 * beat);
        dom.bind(3, 2 * beat);
        dom.bind(4, 3 * beat);
        dom.exec();
        auto warpedCrop = clip_edit::prepareAudioCrop(store, 7, std::nullopt);
        check(warpedCrop.edit.ok && clip_edit::commitMaterial(store, warpedCrop).ok,
              "whole-clip crop with pinned warped fades commits");
        SQLite::Statement verify(db, "SELECT count(*) FROM clip_warp_fade_domains WHERE clip_id=7 AND "
                                     "in_begin_ticks=? AND in_end_ticks=? AND out_begin_ticks=? AND out_end_ticks=?");
        verify.bind(1, beat / 4);
        verify.bind(2, beat);
        verify.bind(3, beat);
        verify.bind(4, 2 * beat);
        check(verify.executeStep() && verify.getColumn(0).getInt() == 1,
              "whole-clip crop rebases warped pinned fade domains onto the cropped source");
    }
}
void cropAudioPublication() {
    Project p;
    auto& store = *p.store;
    auto& db = store.db();
    auto original = clip_edit::prepareImportAudio(store, p.options(), 48000);
    if (!clip_edit::commitMaterial(store, original).ok) throw std::runtime_error("SC-185: import the source");
    const auto crop = [&] { return clip_edit::prepareAudioCrop(store, 7, std::nullopt); };
    const auto folder = p.temporary.path() / "Samples" / "Processed" / "Crop";
    const auto before = digestProject(store).text;
    auto blocked = crop();
    if (!blocked.edit.ok) throw std::runtime_error(blocked.edit.error);
    const auto target = p.temporary.path() / media::pathFromUtf8(
        blocked.edit.requests.front().payload.at("row").at("rel_path").get<std::string>());
    check(target.parent_path() == folder && !std::filesystem::exists(target),
          "SC-185: a prepared crop leaves its public filename free");
    if (target.parent_path() != folder || std::filesystem::exists(target)) return;
    std::ofstream(target, std::ios::binary) << "occupied";
    const auto refused = clip_edit::commitMaterial(store, blocked);
    check(!refused.ok && std::filesystem::file_size(target) == 8 && digestProject(store).text == before,
          "SC-185: losing the filename race overwrites nothing and rolls back both rows");
    std::stop_source stop;
    stop.request_stop();
    check(!clip_edit::prepareAudioCrop(store, 7, std::nullopt, stop.get_token()).edit.ok &&
              digestProject(store).text == before, "SC-185: cancelled crop leaves the song alone");
    StoreError error{};
    auto capture = Store::open(store.path(), error, true);
    if (!capture) throw std::runtime_error("SC-185: cannot open read connection");
    auto first = clip_edit::prepareAudioCrop(*capture, 7, std::nullopt);
    capture.reset();
    auto stale = crop();
    check(first.edit.ok && clip_edit::commitMaterial(store, first).ok, "SC-185: crop one complete stereo sample");
    const auto path = [&] {
        return p.temporary.path() / media::pathFromUtf8(db.execAndGet(
            "SELECT rel_path FROM media_files m JOIN audio_clips a ON a.media_id=m.id WHERE a.clip_id=7").getString());
    };
    const auto saved = path();
    const auto checkpoint = digestProject(store).text;
    check(stale.edit.ok && clip_edit::commitMaterial(store, stale).stale && digestProject(store).text == checkpoint,
          "SC-185: an earlier capture cannot replace a more recent crop");
    auto second = crop();
    check(second.edit.ok && clip_edit::commitMaterial(store, second).ok && path() != saved &&
              std::filesystem::is_regular_file(saved) && std::filesystem::is_regular_file(target) &&
              audio::WavReader(path()).frames() == 1024 && audio::WavReader(path()).channels() == 2,
          "SC-185: repeated crops leave both owned WAVs and the unrelated file in place");
}
void cropAudioReleasesDecodePin(bool cancel) {
    Project p;
    auto& store = *p.store;
    const auto encoded = p.temporary.path() / "decoded-source-8bit.wav";
    test::writeDecodeFixture(encoded, cancel ? 2048u : 1024u);
    const auto hash = media::blake3File(encoded).hex;
    auto opts = p.options();
    opts.source = encoded;
    opts.copyIn = false;
    auto imported = clip_edit::prepareImportAudio(store, opts, 48000);
    check(imported.edit.ok && clip_edit::commitMaterial(store, imported).ok,
          "import a non-native WAV that decodes through DecodeCache");
    if (!imported.edit.ok)
        return;
    auto pinsFor = [&] {
        for (const auto& entry : audio::defaultDecodeCache().entries())
            if (entry.hash == hash)
                return entry.pins;
        return -1;
    };
    const std::array targets{clip_edit::AudioCropTarget{7, std::nullopt}};
    if (cancel) {
        std::stop_source stop;
        int checkpoints = 0;
        test::ScopedCheckpoint guard([&] { ++checkpoints; stop.request_stop(); });
        const auto cancelled = clip_edit::prepareAudioCrops(store, targets, stop.get_token());
        check(!cancelled.edit.ok && checkpoints == 1 && pinsFor() == -1,
              "cancelling Crop mid-decode leaves no cached file or pin");
        return;
    }
    auto cropped = clip_edit::prepareAudioCrops(store, targets);
    check(cropped.edit.ok && pinsFor() == 0,
          "prepareAudioCrops releases its DecodeCache pin after reading a decoded source");
    if (cropped.edit.ok)
        check(clip_edit::commitMaterial(store, cropped).ok && History(store).undo().ok,
              "cropped non-native audio commits and undoes cleanly");
}
void cropAudioBatch() {
    Project p;
    auto& store = *p.store;
    auto& db = store.db();
    auto firstImport = clip_edit::prepareImportAudio(store, p.options(), 48000);
    if (!clip_edit::commitMaterial(store, firstImport).ok) throw std::runtime_error("SC-185: import clip 7");
    auto secondOpts = p.options();
    secondOpts.clipId = 8;
    secondOpts.mediaId = 20;
    secondOpts.at = {0, 4 * textproj::kPPQ};
    auto secondImport = clip_edit::prepareImportAudio(store, secondOpts, 48000);
    if (!clip_edit::commitMaterial(store, secondImport).ok) throw std::runtime_error("SC-185: import clip 8");
    const std::array dup{clip_edit::AudioCropTarget{7, std::nullopt}, clip_edit::AudioCropTarget{7, std::nullopt}};
    check(!clip_edit::prepareAudioCrops(store, dup).edit.ok, "SC-185: duplicate clip ID in crop batch is refused");
    const std::array targets{clip_edit::AudioCropTarget{7, std::nullopt}, clip_edit::AudioCropTarget{8, std::nullopt}};
    auto batch = clip_edit::prepareAudioCrops(store, targets);
    check(batch.edit.ok && batch.files.size() == 2 && clip_edit::commitMaterial(store, batch).ok,
          "SC-185: prepareAudioCrops crops two clips sharing one source WAV in one atomic commit");
    const auto m7 = db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=7").getInt64();
    const auto m8 = db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=8").getInt64();
    const auto p7 = db.execAndGet("SELECT rel_path FROM media_files WHERE id=" + std::to_string(m7)).getString();
    const auto p8 = db.execAndGet("SELECT rel_path FROM media_files WHERE id=" + std::to_string(m8)).getString();
    check(m7 != 8 && m8 != 8 && m7 != m8 && p7 != p8 &&
              std::filesystem::is_regular_file(p.temporary.path() / media::pathFromUtf8(p7)) &&
              std::filesystem::is_regular_file(p.temporary.path() / media::pathFromUtf8(p8)),
          "SC-185: both cropped clips get distinct media rows and distinct WAV paths");
    check(History(store).undo().ok &&
              db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=7").getInt64() == 8 &&
              db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=8").getInt64() == 8,
          "SC-185: one Undo restores both clips in a batch crop");
}
void importFailure() {
    namespace fs = std::filesystem;
    Project song, library;
    auto& store = *song.store;
    auto options = song.options();
    options.source = library.options().source;
    const auto folder = song.temporary.path() / "audio";
    std::ofstream(folder) << "unrelated";
    auto blocked = clip_edit::prepareImportAudio(store, options, 48000);
    check(!blocked.edit.ok && fs::is_regular_file(folder) && fs::exists(options.source),
          "PD-17: a blocked audio folder refuses the import and preserves both files");
    fs::remove(folder);
    auto ready = clip_edit::prepareImportAudio(store, options, 48000);
    const auto noSpace = std::make_error_code(std::errc::no_space_on_device);
    media::injectSyncFaultsForTest({noSpace, noSpace});
    const auto failed = clip_edit::commitMaterial(store, ready);
    media::injectSyncFaultsForTest({});
    check(ready.edit.ok && !failed.ok && fs::is_empty(folder) && fs::exists(options.source) &&
              store.db().execAndGet("SELECT count(*) FROM media_files").getInt() == 0 &&
              store.db().execAndGet("SELECT count(*) FROM clips").getInt() == 0,
          "PD-17: a disk-full flush cannot commit a clip, pool row or partial file");
    check(clip_edit::commitMaterial(store, ready).ok, "PD-17: publication can retry after free space returns");
}
void defaultImport() {
    namespace fs = std::filesystem;
    Project song, library;
    auto& store = *song.store;
    clip_edit::ImportOptions options;
    options.source = library.options().source;
    options.track = 21;
    options.clipId = 7;
    options.mediaId = 8;
    auto drop = clip_edit::prepareImportAudio(store, options, 48000);
    if (!clip_edit::commitMaterial(store, drop).ok) throw std::runtime_error("default drop");
    check(store.db().execAndGet("SELECT count(*) FROM media_files WHERE rel_path LIKE 'audio/%' "
                                "AND abs_path_hint IS NULL").getInt() == 1,
          "PD-17: a core import without a settings provider copies by default");
    check(History(store).undo().ok, "PD-17: leave the imported sample only in Redo before first save");
    test::TempDirectory destination{"material_commands", "first-save"};
    const auto saved = store.saveUntitledAs(destination.path() / "Saved.adi");
    fs::remove(options.source);
    std::string why;
    check(saved.ok && History(store).redo().ok &&
              !media::resolveMedia(media::projectFolder(store), media::mediaRow(store.db(), 8), why).empty(),
          "PD-17: first save carries the Redo copy and no longer needs the library");
}
void reuseRecordedTake() {
    namespace fs = std::filesystem;
    Project song;
    auto& store = *song.store;
    const auto folder = media::projectFolder(store);
    const auto take = folder / "Samples" / "Recorded" / "Take.wav";
    fs::create_directories(take.parent_path());
    auto options = song.options();
    fs::copy_file(options.source, take);
    const auto noStage = [&] {
        for (const auto& entry : fs::directory_iterator(folder))
            if (media::pathUtf8(entry.path().filename()).starts_with(".adi-edit-")) return false;
        return true;
    };
    check(media::importMedia(store, take, 9, 1).ok && History(store).undo().ok && fs::exists(take),
          "PD-17: a recorded take remains available to the Browser after Undo");
    const auto hash = media::blake3File(take).hex;
#if !defined(_WIN32)
    test::TempDirectory links("material_commands", "aliases");
    const auto alias = links.path() / "alias";
    fs::create_directory_symlink(folder, alias);
    check(media::ownedSampleLocation(alias, take, hash), "PD-17: ownership follows an alias of the project root");
    fs::create_symlink(take, folder / "Samples" / "link.wav");
    check(!media::ownedSampleLocation(folder, folder / "Samples" / "link.wav", hash),
          "PD-17: a symlink below the project root is not an owned sample");
#endif
    {
        OpRequest request;
        const auto prepared = media::prepareImport(store, take, 10, 2, request);
        auto pending = clip_edit::stageImportCopy(store, 10, request, take, hash);
        check(prepared.ok && pending && noStage() && request.payload.at("row").at("rel_path") == "Samples/Recorded/Take.wav",
              "PD-17: a slot or clip reuses the owned source without a staging copy");
    }
    const auto external = options.source;
    options.source = take;
    auto drop = clip_edit::prepareImportAudio(store, options, 48000);
    check(drop.edit.ok && noStage(), "PD-17: a Current Project drop needs no staging space");
    check(clip_edit::commitMaterial(store, drop).ok && !fs::exists(folder / "audio") &&
              store.db().execAndGet("SELECT rel_path FROM media_files").getString() == "Samples/Recorded/Take.wav",
          "PD-17: dropping an unlisted take keeps its one existing location");
    options.source = external;
    options.clipId = 12;
    options.mediaId = 13;
    auto repeat = clip_edit::prepareImportAudio(store, options, 48000);
    check(repeat.edit.ok && noStage(), "PD-17: identical library bytes reuse the verified take without staging");
    std::ofstream(take, std::ios::binary) << "changed";
    check(!clip_edit::commitMaterial(store, repeat).ok && fs::exists(external) &&
              store.db().execAndGet("SELECT count(*) FROM clips").getInt() == 1,
          "PD-17: the owned take is rechecked at commit");
}
void importOwnership() {
    namespace fs = std::filesystem;
    Project p, outside;
    auto& store = *p.store;
    auto options = p.options();
    options.source = outside.options().source;
    const auto alternate = outside.temporary.path() / "other.WAV";
    fs::copy_file(options.source, alternate);
    auto first = clip_edit::prepareImportAudio(store, options, 48000);
    fs::remove(options.source);
    check(clip_edit::commitMaterial(store, first).ok, "PD-17: a finished capture survives removal of the source");
    const auto local = [&] {
        return media::projectFolder(store) /
            media::pathFromUtf8(store.db().execAndGet("SELECT rel_path FROM media_files").getString());
    };
    const auto original = local();
    const auto copies = [&] {
        return std::distance(fs::directory_iterator(original.parent_path()), fs::directory_iterator{});
    };
    options.source = alternate;
    options.clipId = 12;
    options.mediaId = 13;
    auto second = clip_edit::prepareImportAudio(store, options, 48000);
    check(clip_edit::commitMaterial(store, second).ok && local() == original && copies() == 1,
          "PD-17: another name and extension spelling share the original copy");
    check(store.collectAllAndSave().ok && local() == original && copies() == 1,
          "PD-17: Collect reuses the verified import instead of writing a second copy");
    check(History(store).undo().ok && History(store).undo().ok && fs::exists(original),
          "PD-17: Undo keeps the redo file");
    options.clipId = 14;
    options.mediaId = 15;
    const auto renamed = outside.temporary.path() / "renamed.wave";
    fs::rename(alternate, renamed);
    options.source = renamed;
    auto fork = clip_edit::prepareImportAudio(store, options, 48000);
    check(clip_edit::commitMaterial(store, fork).ok && local() == original && copies() == 1,
          "PD-17: a new branch with a fresh media id reuses the same bytes");
}
void imports() {
    Project p;auto& db=p.store->db();auto options=p.options();
    auto prepared=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(prepared.edit.ok && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 &&
          db.execAndGet("SELECT count(*) FROM clips").getInt()==0,"import capture hashes and stages without project writes");
    const auto committed=clip_edit::commitMaterial(*p.store,prepared);
    if(!committed.ok)std::printf("import: %s\n",committed.error.c_str());
    check(committed.ok && committed.seqs.size()==2,"media and complete playing clip share one native transaction");
    check(db.execAndGet("SELECT frames FROM media_files WHERE id=8").getInt64()==1024 &&
          db.execAndGet("SELECT sample_rate FROM media_files WHERE id=8").getInt()==48000 &&
          db.execAndGet("SELECT channels FROM media_files WHERE id=8").getInt()==2 &&
          db.execAndGet("SELECT src_len_frames FROM audio_clips").getInt64()==1024,"audio attachment has complete immutable source dimensions");
    const auto path=media::projectFolder(*p.store)/media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files").getString());
    check(std::filesystem::exists(path) && path.parent_path().filename()=="audio","copy-in publishes into the project media folder");
    check(!clip_edit::commitMaterial(*p.store,prepared).ok && std::filesystem::exists(path),"reusing a completed material result cannot delete its committed media");
    check(db.execAndGet("SELECT fade_in_ticks+fade_out_ticks FROM clips").getInt64()==0 &&
          db.execAndGet("SELECT warp_enabled FROM audio_clips").getInt()==0,"clean import defaults to no automatic fades and Warp off");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==0 &&
          db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 && std::filesystem::exists(path),"undo removes media and clip together while retaining the owned source file");
    check(History(*p.store).redo().ok && db.execAndGet("SELECT count(*) FROM audio_clips").getInt()==1,"redo needs no external source probe");
    options.clipId=9;options.mediaId=10;options.at={0,textproj::kPPQ};options.edgeFades=true;
    // Change from 120 to 60 BPM halfway through this short clip. Four milliseconds
    // is twice as many ticks at the leading edge as it is at the trailing edge.
    SQLite::Statement tempo(db,"INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(?,60)");
    tempo.bind(1,textproj::kPPQ + textproj::kPPQ / 50);tempo.exec();
    auto duplicate=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(duplicate.edit.ok && clip_edit::commitMaterial(*p.store,duplicate).ok &&
          db.execAndGet("SELECT count(*) FROM media_files").getInt()==1 &&
          db.execAndGet("SELECT fade_in_ticks FROM clips WHERE id=9").getInt64()>0,"reimport deduplicates media and explicit edge-fade choice acts");
    check(db.execAndGet("SELECT count(*) FROM clips WHERE id=9 AND fade_in_ticks=46126 AND fade_out_ticks=23063").getInt()==1,
          "SC-538–541: each imported clip edge spans 192 frames at 48 kHz, even across a tempo change");
    check(db.execAndGet("SELECT count(*) FROM clips WHERE id=9 AND fade_in_curve=4 AND fade_out_curve=4").getInt()==1,
          "SC-538–542: both default fades use the S-curve");
    options.warp=true;auto unsupported=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(!unsupported.edit.ok && unsupported.edit.error.find("source tempo")!=std::string::npos,"a short sample without a measured beat needs an explicit source tempo");
    {
        Project nonAscii;
        const auto exotic = nonAscii.temporary.path() / media::pathFromUtf8("Loop.\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E");
        std::filesystem::copy_file(nonAscii.temporary.path() / "source.wav", exotic);
        auto copyOptions = nonAscii.options();
        copyOptions.source = exotic;
        copyOptions.copyIn = true;
        auto copied = clip_edit::prepareImportAudio(*nonAscii.store, copyOptions, 48000);
        check(copied.edit.ok && clip_edit::commitMaterial(*nonAscii.store, copied).ok,
              "Copy-In import accepts valid audio files with non-ASCII extensions without path::string() failure");
        if (copied.edit.ok) {
            const auto rel = nonAscii.store->db().execAndGet("SELECT rel_path FROM media_files WHERE id=8").getString();
            const auto digest = media::blake3File(exotic);
            const auto local = media::projectFolder(*nonAscii.store) / media::pathFromUtf8(rel);
            const auto expected = std::filesystem::path("audio") / ("import-" + digest.hex + ".wav");
            check(digest && media::pathFromUtf8(rel) == expected && media::blake3File(local).hex == digest.hex,
                  "SC-889: Copy-In uses the detected WAV format and verified bytes for a non-ASCII extension");
            check(History(*nonAscii.store).undo().ok &&
                      nonAscii.store->db().execAndGet("SELECT count(*) FROM media_files WHERE id=8").getInt() == 0 &&
                      std::filesystem::exists(local) && History(*nonAscii.store).redo().ok &&
                      nonAscii.store->db().execAndGet("SELECT rel_path FROM media_files WHERE id=8").getString() == rel,
                  "SC-889: Undo removes the media row and Redo reuses the verified copy");
        }
    }
}
void refusalAndRollback() {
    Project p;auto options=p.options();auto& db=p.store->db();
    auto prepared=clip_edit::prepareImportAudio(*p.store,options,48000);
    OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","Newer"}};
    check(OpJournal(*p.store).commit(rename).ok,"intervening project edit");
    const auto stale=clip_edit::commitMaterial(*p.store,prepared);
    check(!stale.ok && stale.stale && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0,"stale import refuses before publication or any media row");
    prepared=clip_edit::prepareImportAudio(*p.store,options,48000);
    {
        auto current=prepared.edit.options.beforeCommit;
        (void)current;
        // Fail after publication, during SQL COMMIT, through a deferred FK.
        db.exec("CREATE TABLE future_deferred(id INTEGER PRIMARY KEY,parent INTEGER REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED) STRICT");
        db.exec("CREATE TRIGGER fail_import AFTER INSERT ON clips BEGIN INSERT INTO future_deferred VALUES(new.id,999);END");
        const auto result=clip_edit::commitMaterial(*p.store,prepared);
        check(!result.ok && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 &&
              db.execAndGet("SELECT count(*) FROM clips").getInt()==0,"late SQL commit failure rolls back every project row");
        bool empty=true;for(const auto& entry:std::filesystem::directory_iterator(p.temporary.path()/"audio")){(void)entry;empty=false;}
        check(empty,"late SQL failure removes only the newly published media");
        db.exec("DROP TRIGGER fail_import;DROP TABLE future_deferred");
        const auto retry=clip_edit::commitMaterial(*p.store,prepared);
        check(retry.ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,
              "same prepared material survives publication and late SQL rollback for retry");
    }
}
void externalCopyOwnership() {
    Project p;auto options=p.options();options.copyIn=false;
    auto external=clip_edit::prepareImportAudio(*p.store,options,48000);
    check(clip_edit::commitMaterial(*p.store,external).ok,"first import references external source explicitly");
    options.copyIn=true;options.clipId=10;options.mediaId=11;
    auto owned=clip_edit::prepareImportAudio(*p.store,options,48000);
    const auto copied=clip_edit::commitMaterial(*p.store,owned);
    const auto row=media::mediaRow(p.store->db(),8);std::string error;
    const auto playable=media::resolveMedia(media::projectFolder(*p.store),row,error);
    check(copied.ok && playable.parent_path().filename()=="audio" &&
          p.store->db().execAndGet("SELECT count(*) FROM media_files").getInt()==1,
          "copy-in rehomes an existing valid external media identity into owned audio");
    check(History(*p.store).undo().ok && p.store->db().execAndGet("SELECT rel_path FROM media_files WHERE id=8").getString()=="source.wav" && std::filesystem::exists(options.source),
          "undo of rehoming restores the still-existing external source path");
    Project changed;auto notCopied=changed.options();notCopied.copyIn=false;
    auto captured=clip_edit::prepareImportAudio(*changed.store,notCopied,48000);
    {std::ofstream writer(notCopied.source,std::ios::binary|std::ios::trunc);writer<<"changed after prepare";}
    const auto refused=clip_edit::commitMaterial(*changed.store,captured);
    check(!refused.ok && changed.store->db().execAndGet("SELECT count(*) FROM media_files").getInt()==0 && std::filesystem::exists(notCopied.source),
          "external material changes refuse native commit without deleting that source");
}
void writeFadesIntoAudio() {
    Project fixture;
    auto& store = *fixture.store;
    auto& db = store.db();
    auto imported = clip_edit::prepareImportAudio(store, fixture.options(), 48000);
    if (!clip_edit::commitMaterial(store, imported).ok) throw std::runtime_error("fade import fixture failed");
    db.exec("UPDATE clips SET name='Reverse take',color=8,gain_db=-6,muted=1,length_ns=10666667 WHERE id=7;"
            "UPDATE audio_clips SET src_start_frames=64,src_len_frames=896,reverse=1,channel_mode=2 WHERE clip_id=7;"
            "UPDATE clip_playback_details SET content_offset_ns=1333333,source_end_ns=20000000 WHERE clip_id=7;");
    OpRequest fades;
    fades.opType = "clip.setFades";
    fades.payload = {{"id", 7}, {"in", {{"startTicks", 6000}, {"ticks", 30000}, {"curve", 2}, {"tension", 0.25}}},
                                {"out", {{"ticks", 30000}, {"curve", 0}}}};
    if (!OpJournal(store).commit(fades).ok) throw std::runtime_error("authored fade fixture failed");
    const auto before = digestProject(store).text;
    const auto originalPath = media::projectFolder(store) /
        media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files WHERE id=8").getString());
    auto captured = clip_edit::prepareWriteFadesIntoAudio(store, 7, 9, 100);
    check(captured.edit.ok && digestProject(store).text == before,
          "fade rendering prepares in private without changing any project rows");
    const auto committed = clip_edit::commitMaterial(store, captured);
    if (!committed.ok) throw std::runtime_error(committed.error);
    const auto step = History(store).nextUndo();
    check(committed.seqs.size() == 3 && step && step->label == "Write Fades into Audio" &&
              db.execAndGet("SELECT count(*) FROM media_files").getInt() == 2 &&
              std::filesystem::exists(originalPath),
          "one named edit publishes and swaps a new file while retaining the original audio");
    check(db.execAndGet("SELECT count(*) FROM clips WHERE id=7 AND name='Reverse take' AND color=8 AND gain_db=-6 "
                        "AND muted=1 AND length_ns=10666667 AND fade_in_ticks=0 AND fade_out_ticks=0 AND fade_in_curve=2")
              .getInt() == 1 &&
          db.execAndGet("SELECT count(*) FROM audio_clips WHERE clip_id=7 AND media_id=9 AND reverse=1 AND channel_mode=2 "
                        "AND src_start_frames=64 AND src_len_frames=896").getInt() == 1 &&
          db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=7 AND content_offset_ns=1333333 "
                        "AND source_end_ns=20000000 AND in_tension=0.25 AND in_begin_ns IS NULL").getInt() == 1,
          "only the source and baked fade handles change, leaving clip and source controls editable");
    const auto targetPath = media::projectFolder(store) /
        media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files WHERE id=9").getString());
    {
        audio::WavReader oldInput(originalPath), fadedInput(targetPath);
        std::vector<float> original(2048), written(2048);
        check(oldInput.read(original.data(), 1024) == 1024 && fadedInput.read(written.data(), 1024) == 1024 &&
              fadedInput.sampleRate() == 48000 && fadedInput.channels() == 2 && fadedInput.frames() == 1024,
              "faded audio retains the original dimensions");
        const auto frameEqual = [&](std::size_t frame) {
            return written[frame*2] == original[frame*2] && written[frame*2+1] == original[frame*2+1];
        };
        const auto silence = [&](std::size_t frame) { return written[frame*2] == 0 && written[frame*2+1] == 0; };
        check(silence(895) && silence(384) && frameEqual(896) && frameEqual(383) && frameEqual(640) &&
                  original[895*2+1] > 0 && original[384*2+1] > 0,
              "both heard edges fade in the reverse source window, while hidden frames and unity-level audio stay exact");
    }
    const auto after = digestProject(store).text;
    History history(store);
    check(history.undo().ok && digestProject(store).text == before && std::filesystem::exists(originalPath) &&
              std::filesystem::exists(targetPath),
          "one Undo restores the original sample, clip controls and fade domains and keeps both files readable");
    check(history.redo().ok && digestProject(store).text == after,
          "one Redo restores the exact baked clip and media state");
    check(!clip_edit::prepareWriteFadesIntoAudio(store, 7, 10, 101).edit.ok,
          "a clip whose fades are already baked makes no further edit");
}

void writeFadesRefusals() {
    Project fixture;
    auto& store = *fixture.store;
    auto& db = store.db();
    auto options = fixture.options();
    options.copyIn = false;
    options.edgeFades = true;
    auto imported = clip_edit::prepareImportAudio(store, options, 48000);
    if (!clip_edit::commitMaterial(store, imported).ok) throw std::runtime_error("fade failure fixture failed");
    auto captured = clip_edit::prepareWriteFadesIntoAudio(store, 7, 9, 100);
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 21}, {"name", "Intervening edit"}};
    if (!OpJournal(store).commit(rename).ok) throw std::runtime_error("stale fade fixture failed");
    const auto before = digestProject(store).text;
    const auto stale = clip_edit::commitMaterial(store, captured);
    check(captured.edit.ok && !stale.ok && stale.stale && digestProject(store).text == before,
          "a stale fade capture cannot change a clip or publish a replacement");
    std::stop_source cancel;
    cancel.request_stop();
    check(!clip_edit::prepareWriteFadesIntoAudio(store, 7, 9, 103, cancel.get_token()).edit.ok &&
              db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=7").getInt64() == 8,
          "cancelling the fade render keeps the original clip attachment");
    captured = clip_edit::prepareWriteFadesIntoAudio(store, 7, 9, 101);
    check(captured.edit.ok, "capture a current fade render before losing its original");
    std::filesystem::remove(options.source);
    check(!clip_edit::commitMaterial(store, captured).ok && digestProject(store).text == before &&
              std::filesystem::is_empty(fixture.temporary.path()/"audio"),
          "missing original audio refuses at commit without exposing the baked file or clip changes");
    auto missing = clip_edit::prepareWriteFadesIntoAudio(store, 7, 9, 102);
    check(!missing.edit.ok && !clip_edit::commitMaterial(store, missing).ok && digestProject(store).text == before,
          "failed render preparation cannot create a media row or change fades");
}

void writeFadesIntoLoopingAudio() {
    Project fixture;
    auto& store = *fixture.store;
    auto& db = store.db();
    auto options = fixture.options();
    options.edgeFades = true;
    auto imported = clip_edit::prepareImportAudio(store, options, 48000);
    if (!clip_edit::commitMaterial(store, imported).ok) throw std::runtime_error("loop fade fixture failed");
    db.exec("UPDATE clips SET loop_enabled=1,loop_len_ticks=61500,length_ns=32000000,gain_db=-6 WHERE id=7;"
            "UPDATE clip_playback_details SET loop_begin_ns=0,loop_end_ns=5333333 WHERE clip_id=7;"
            "UPDATE audio_clips SET channel_mode=2 WHERE clip_id=7;");
    const auto before = digestProject(store).text;
    check(!clip_edit::prepareWriteFadesIntoAudio(store, 7, 9, 100).edit.ok && digestProject(store).text == before,
          "looping audio requires explicit permission to flatten its playback");
    clip_edit::WriteFadesOptions flatten;
    flatten.clipId = 7;
    flatten.mediaId = 9;
    flatten.importedUtc = 100;
    flatten.flattenAtSampleRate = 48000;
    const std::array curve{clip_volume::Point{0, -12, 0}, clip_volume::Point{1023, -12, 0}};
    const auto levelEdit = OpJournal(store).commit(clip_volume::set(7, curve));
    if (!levelEdit.ok) throw std::runtime_error(levelEdit.error);
    const auto blocked = clip_edit::prepareWriteFadesIntoAudio(store, flatten);
    check(!blocked.edit.ok && blocked.edit.error.find("editable volume curve") != std::string::npos,
          "flattening never bakes or silently misaligns an authored clip volume curve");
    const auto originalWithCurve = digestProject(store).text;
    auto copy = flatten;
    copy.copyOnly = true;
    copy.mediaId = 10;
    auto derivative = clip_edit::prepareWriteFadesIntoAudio(store, copy);
    const auto importedCopy = clip_edit::commitMaterial(store, derivative);
    if (!importedCopy.ok) throw std::runtime_error(importedCopy.error);
    check(importedCopy.seqs.size() == 1 && derivative.renderedMediaId == 10 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=7 AND loop_enabled=1 AND fade_in_ticks>0 "
                            "AND fade_out_ticks>0 AND gain_db=-6").getInt() == 1 &&
              db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=7").getInt64() == 8 &&
              clip_volume::read(store, 7) == clip_volume::Envelope(curve.begin(), curve.end()),
          "copy-only publishes a new pool asset in one edit and keeps the original clip's loop, fades and volume points");
    const auto copyPath = media::projectFolder(store) /
        media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files WHERE id=10").getString());
    {
        audio::WavReader playback(copyPath);
        std::vector<float> pcm(1536*2);
        check(copyPath.parent_path().filename() == "audio" && playback.read(pcm.data(), 1536) == 1536 &&
                  pcm.front() == 0 && pcm.back() == 0 && pcm[400*2] == static_cast<float>(288%31)/64.0f,
              "the owned copy contains the loop and fades without applying clip gain or the volume curve");
    }
    const auto copyHead = History(store).head();
    auto same = clip_edit::prepareWriteFadesIntoAudio(store, copy);
    check(same.renderedMediaId == 10 && clip_edit::commitMaterial(store, same).ok && History(store).head() == copyHead,
          "repeating an identical copy reaches the same pool asset without adding an Undo step");
    check(History(store).undo().ok && digestProject(store).text == originalWithCurve && std::filesystem::exists(copyPath),
          "one Undo removes the copy's media row while retaining its file and the original editable clip");
    db.exec("DELETE FROM clip_volume_envelopes WHERE clip_id=7");
    const auto restoredBefore = digestProject(store).text;
    auto rendered = clip_edit::prepareWriteFadesIntoAudio(store, flatten);
    const auto committed = clip_edit::commitMaterial(store, rendered);
    if (!committed.ok) throw std::runtime_error(committed.error);
    check(committed.seqs.size() == 2 && db.execAndGet("SELECT count(*) FROM clips WHERE id=7 AND loop_enabled=0 "
          "AND fade_in_ticks=0 AND fade_out_ticks=0 AND gain_db=-6 AND length_ns=32000000").getInt() == 1 &&
          db.execAndGet("SELECT count(*) FROM audio_clips WHERE clip_id=7 AND media_id=9 AND src_len_frames=1536 "
                        "AND channel_mode=2").getInt() == 1,
          "explicit flatten expands all loop passes without applying clip gain or changing placement and channel controls");
    const auto path = media::projectFolder(store) /
        media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files WHERE id=9").getString());
    {
        audio::WavReader playback(path);
        std::vector<float> pcm(1536*2);
        check(playback.read(pcm.data(), 1536) == 1536 && pcm.front() == 0 && pcm.back() == 0 &&
                  pcm[400*2] == pcm[656*2] && pcm[400*2+1] == pcm[656*2+1] && pcm[400*2] != pcm[400*2+1],
              "one whole-placement fade is applied after repeating the original stereo frames");
    }
    check(History(store).undo().ok && digestProject(store).text == restoredBefore && std::filesystem::exists(path),
          "one Undo brings back the exact original loop, fades and attachment");
}

void writeFadesIntoWarpedAudio() {
    Project fixture;
    auto& store = *fixture.store;
    auto& db = store.db();
    auto imported = clip_edit::prepareImportAudio(store, fixture.options(), 48000);
    if (!clip_edit::commitMaterial(store, imported).ok) throw std::runtime_error("warped fade fixture failed");
    db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ticks=123000,length_ns=NULL,"
            "fade_in_ticks=30000,fade_out_ticks=30000 WHERE id=7;");
    const std::vector<WarpMarker> markers{{0, 0}, {1024, 123000}};
    const auto encoded = audio::writeWarpMap(markers, 1024);
    if (!encoded) throw std::runtime_error("warped fade marker fixture failed");
    SQLite::Statement warp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=? WHERE clip_id=7");
    warp.bind(1, audio::warpModeName(audio::WarpMode::RePitch));
    warp.bind(2, encoded.bytes.data(), static_cast<int>(encoded.bytes.size()));
    warp.exec();
    const auto before = digestProject(store).text;
    clip_edit::WriteFadesOptions flatten;
    flatten.clipId = 7;
    flatten.mediaId = 9;
    flatten.importedUtc = 100;
    flatten.flattenAtSampleRate = 48000;
    auto rendered = clip_edit::prepareWriteFadesIntoAudio(store, flatten);
    const auto committed = clip_edit::commitMaterial(store, rendered);
    if (!committed.ok) throw std::runtime_error(committed.error);
    check(db.execAndGet("SELECT count(*) FROM audio_clips WHERE clip_id=7 AND media_id=9 AND src_len_frames=512 "
                        "AND warp_enabled=0 AND warp_markers IS NULL").getInt() == 1 &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64() == 123000,
          "explicit Warp flatten writes only the rendered placement and removes the applied Warp map");
    const auto path = media::projectFolder(store) /
        media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files WHERE id=9").getString());
    {
        audio::WavReader playback(path);
        std::vector<float> pcm(512*2);
        check(playback.read(pcm.data(), 512) == 512 && pcm.front() == 0 && pcm.back() == 0 && pcm[512] != 0,
              "the Re-Pitch-rendered PCM has both fades and a non-silent middle");
    }
    check(History(store).undo().ok && digestProject(store).text == before,
          "Undo restores the exact editable Warp map and fades");
}
void batchImports() {
    Project p;
    auto &db = p.store->db();
    auto first = p.options();
    first.at = {0, 0};
    first.track = 22;
    first.edgeFades = true;
    auto second = first;
    second.source = p.temporary.path() / "same-bytes.wav";
    std::filesystem::copy_file(first.source, second.source);
    second.clipId = 9;
    second.mediaId = 10;
    auto third = first;
    third.source = p.temporary.path() / "another.wav";
    third.clipId = 11;
    third.mediaId = 12;
    clip_edit::ImportBatch batch;
    batch.expectedHead = OpJournal(*p.store).headSeq();
    batch.consecutive = true;
    batch.imports = {first, second, third};
    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 22}, {"kind", "audio"}, {"name", "Imported"}, {"index", 1}};
    batch.createTracks.push_back(create);
    auto bad = clip_edit::prepareImportAudioBatch(*p.store, batch, 48000);
    check(!bad.edit.ok && bad.refusedImport == 2 && !clip_edit::commitMaterial(*p.store, bad).ok &&
          db.execAndGet("SELECT count(*) FROM tracks WHERE id=22").getInt() == 0 && !History(*p.store).head(),
          "SC-158: a missing last file refuses the complete batch before editing the project");
    {
        std::vector<float> samples(2048, 0.1f);
        audio::WavWriter writer(third.source, 48000, 2, audio::WavFormat::Float32);
        writer.write(samples.data(), 1024);
        writer.close();
    }
    auto ready = clip_edit::prepareImportAudioBatch(*p.store, batch, 48000);
    check(ready.edit.ok, "SC-158: prepare consecutive files, fades, copy and a new track");
    if (!ready.edit.ok) return;
    db.exec("CREATE TABLE batch_deferred(id INTEGER PRIMARY KEY,parent INTEGER REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED) STRICT");
    db.exec("CREATE TRIGGER fail_batch AFTER INSERT ON clips WHEN new.id=11 BEGIN INSERT INTO batch_deferred VALUES(new.id,999);END");
    const auto refused = clip_edit::commitMaterial(*p.store, ready);
    check(!refused.ok && std::filesystem::is_empty(p.temporary.path() / "audio") &&
          db.execAndGet("SELECT count(*) FROM tracks WHERE id=22").getInt() == 0 && !History(*p.store).head(),
          "SC-158: deferred SQL refusal retracts both new copied assets and all project rows");
    db.exec("DROP TRIGGER fail_batch;DROP TABLE batch_deferred");
    const auto before = digestProject(*p.store).text;
    const auto landed = clip_edit::commitMaterial(*p.store, ready);
    const auto after = digestProject(*p.store).text;
    check(landed.ok && db.execAndGet("SELECT count(*) FROM media_files").getInt() == 2 &&
          db.execAndGet("SELECT count(*) FROM audio_clips WHERE media_id=8").getInt() == 2 &&
          db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND fade_in_ticks>0 AND fade_out_ticks>0").getInt() == 3 &&
          db.execAndGet("SELECT b.pos_ticks=a.pos_ticks+a.length_ticks AND c.pos_ticks=b.pos_ticks+b.length_ticks "
                        "FROM clips a,clips b,clips c WHERE a.id=7 AND b.id=9 AND c.id=11").getInt() == 1,
          "SC-158: one commit preserves order and fades and deduplicates different files of the same content");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt() == 0 &&
          db.execAndGet("SELECT count(*) FROM tracks WHERE id=22").getInt() == 0 && !History(*p.store).head() &&
          History(*p.store).redo().ok && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22").getInt() == 3,
          "SC-158: one Undo and one Redo cover the complete drop");
    // Every stored row, the media pool included, not only the clips and the track.
    check(History(*p.store).undo().ok && digestProject(*p.store).text == before,
          "SC-158: Undo of the drop restores every project row, the media pool included");
    check(History(*p.store).redo().ok && digestProject(*p.store).text == after,
          "SC-158: Redo of the drop repeats every project row");
}
// SC-35: an audio file dropped on the Arrangement over a clip replaces what it
// covers, in the same Undo step as its import (arrangementPlacement).
void dropReplacesCovered() {
    Project p;
    auto &db = p.store->db();
    auto earlier = p.options();
    earlier.clipId = 5;
    earlier.mediaId = 6;
    auto seeded = clip_edit::prepareImportAudio(*p.store, earlier, 48000);
    if (!seeded.edit.ok || !clip_edit::commitMaterial(*p.store, seeded).ok) {
        check(false, "SC-35: seed the clip the drop covers");
        return;
    }
    auto dropped = p.options();
    dropped.source = p.temporary.path() / "dropped.wav";
    {
        std::vector<float> samples(2048, 0.2f);
        audio::WavWriter writer(dropped.source, 48000, 2, audio::WavFormat::Float32);
        writer.write(samples.data(), 1024);
        writer.close();
    }
    dropped.at = {1, 10000000};
    dropped.arrangementPlacement = edit_plan::EditPolicy{};
    const auto before = digestProject(*p.store).text;
    const auto head = History(*p.store).head();
    auto prepared = clip_edit::prepareImportAudio(*p.store, dropped, 48000);
    const auto landed = prepared.edit.ok ? clip_edit::commitMaterial(*p.store, prepared) : CommitResult{};
    check(prepared.edit.ok && landed.ok, ("SC-35: the drop over a clip commits: " + prepared.edit.error + landed.error).c_str());
    if (!landed.ok)
        return;
    check(db.execAndGet("SELECT count(*) FROM clips WHERE id=5 AND pos_ns=0 AND length_ns=10000000").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=7 AND pos_ns=10000000").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM media_files").getInt() == 2,
          "SC-35: the dropped file is imported and the covered part of the clip is gone");
    const auto after = digestProject(*p.store).text;
    check(History(*p.store).undo().ok && History(*p.store).head() == head && digestProject(*p.store).text == before,
          "SC-35: one Undo of the drop restores the covered clip, the media pool and every other row");
    check(History(*p.store).redo().ok && digestProject(*p.store).text == after,
          "SC-35: Redo of the drop repeats every project row");
}
void batchReplacement() {
    Project project;
    auto& db = project.store->db();
    db.exec("INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) "
            "VALUES(6,21,'midi','Original',0,1000000)");
    auto first = project.options();
    first.at = {0, 200000};
    auto second = first;
    second.clipId = 9;
    second.mediaId = 10;
    clip_edit::ImportBatch batch;
    batch.expectedHead = OpJournal(*project.store).headSeq();
    batch.consecutive = true;
    batch.placementPolicy.emplace();
    batch.imports = {first, second};
    auto prepared = clip_edit::prepareImportAudioBatch(*project.store, batch, 48000);
    const auto applied = clip_edit::commitMaterial(*project.store, prepared);
    if (!applied.ok)
        std::printf("batch replacement: %s\n", applied.error.c_str());
    check(prepared.edit.ok && applied.ok &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21").getInt() == 4 &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=6").getInt64() == 200000 &&
              db.execAndGet("SELECT count(*) FROM clips a,clips b,clips tail WHERE a.id=7 AND b.id=9 "
                            "AND tail.name='Original' AND b.pos_ticks=a.pos_ticks+a.length_ticks "
                            "AND tail.pos_ticks=b.pos_ticks+b.length_ticks "
                            "AND tail.pos_ticks+tail.length_ticks=1000000").getInt() == 1,
          "SC-35/158: consecutive files in one drop clear the same original together and preserve both faces");
    check(applied.ok && History(*project.store).undo().ok &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21").getInt() == 1 &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=6").getInt64() == 1000000,
          "SC-35/158: one Undo restores the whole original after a consecutive replacement");
}

void dropsIgnoreSessionSlots() {
    for (const bool consecutive : {false, true}) {
        Project project;
        auto& store = *project.store;
        auto& db = store.db();
        db.exec("INSERT INTO scenes(id,ord) VALUES(1,0);"
                "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(101,21,'midi',0,5765760);"
                "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(21,1,101);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain) "
                "VALUES(91,'track',21,'volume','real');");
        test::seedSessionMarker(db);
        AutomationPoint point{};
        point.time = 50000;
        point.value = -6;
        point.point_id = 1;
        const auto automation = writeStream<AutomationPoint>(FourCC::Automation, {&point, 1});
        check(store.putAutomationData(91, {}, automation), "drop fixture writes Volume automation inside the import");

        const edit_plan::EditPolicy replace{.deleteOverlaps = true, .automationFollowsClips = true};
        auto first = project.options();
        auto prepared = [&] {
            if (!consecutive) {
                first.arrangementPlacement = replace;
                return clip_edit::prepareImportAudio(store, first, 48000);
            }
            auto second = first;
            second.clipId = 9;
            second.mediaId = 10;
            clip_edit::ImportBatch batch;
            batch.imports = {first, second};
            batch.expectedHead = OpJournal(store).headSeq();
            batch.consecutive = true;
            batch.placementPolicy = replace;
            return clip_edit::prepareImportAudioBatch(store, batch, 48000);
        }();
        const auto landed = clip_edit::commitMaterial(store, prepared);
        if (!landed.ok)
            std::printf("drop with Session slot: %s\n", landed.error.c_str());
        check(landed.ok && db.execAndGet("SELECT count(*) FROM clips WHERE id IN (7,9)").getInt() ==
                  (consecutive ? 2 : 1) &&
              db.execAndGet("SELECT clip_id FROM clip_slots WHERE track_id=21 AND scene_id=1").getInt64() == 101 &&
              store.getAutomationData(91, {}) == automation,
              consecutive ? "batch drop ignores the Session slot and keeps Arrangement Volume automation"
                          : "single drop ignores the Session slot and keeps Arrangement Volume automation");
    }
}

void dryTracks() {
    Project p;
    auto& store = *p.store;
    auto& db = store.db();
    db.exec("DELETE FROM tracks WHERE kind='master'; INSERT INTO tracks(id,kind,name) VALUES(22,'audio','Other')");
    auto options = p.options();
    for (const auto id : {21,22}) {
        options.track = id;
        ++options.clipId;
        ++options.mediaId;
        auto add = clip_edit::prepareImportAudio(store,options,48000);
        if (!clip_edit::commitMaterial(store,add).ok) throw std::runtime_error("dry tracks fixture");
    }
    const auto before = digestProject(store).text;
    auto prepared = clip_edit::prepareAudioConsolidation(store,{{21,22},{1,0},{1,21333333}},48000);
    const auto committed = clip_edit::commitMaterial(store,prepared);
    check(committed.ok && db.execAndGet("SELECT count(DISTINCT track_id) FROM clips").getInt()==2 &&
          db.execAndGet("SELECT count(*) FROM media_files").getInt()==2 && History(store).undo().ok &&
          digestProject(store).text==before, "SC-178: two dry tracks share identical media and one Undo");
}
void dryTempoRamp() {
    // A pulse halfway through the source must stay at the same frame on each ramp.
    for (const auto curve : {1, 2}) {
        Project p;
        auto& store = *p.store;
        auto& db = store.db();
        constexpr auto bar = textproj::kWhole;
        constexpr std::uint32_t frames = 48000;
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,120," +
                std::to_string(curve) + ",0.65),(" + std::to_string(4 * bar) + ",60,0,0)");
        auto options = p.options();
        std::vector<float> pulse(static_cast<std::size_t>(frames) * 2, 0.0f);
        for (int d = -32; d <= 32; ++d) {
            const float v = 0.8f * (1.0f - static_cast<float>(std::abs(d)) / 33.0f);
            const auto idx = static_cast<std::size_t>(static_cast<int>(frames / 2) + d) * 2;
            pulse[idx] = pulse[idx + 1] = v;
        }
        {
            audio::WavWriter writer(options.source, 48000, 2, audio::WavFormat::Float32);
            writer.write(pulse.data(), frames);
            writer.close();
        }
        auto add = clip_edit::prepareImportAudio(store, options, 48000);
        check(clip_edit::commitMaterial(store, add).ok, "tempo ramp consolidate imports source");
        db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ns=NULL,length_ticks=" +
                std::to_string(4 * bar) + " WHERE id=7");
        const auto initMap = audio::writeWarpMap(
            std::vector<WarpMarker>{{0, 0}, {static_cast<std::int64_t>(frames), 4 * bar}}, frames);
        SQLite::Statement setWarp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=? WHERE clip_id=7");
        setWarp.bind(1, initMap.bytes.data(), static_cast<int>(initMap.bytes.size()));
        setWarp.exec();

        const auto findPeakNearBeat8 = [&] {
            const auto windowStart = std::llround(edit::TimeMap(db).seconds(2 * bar) * 48000.0) - 1024;
            constexpr int windowFrames = 2048;
            engine::Session session;
            engine::SessionSpec spec{2, 48000, 512};
            spec.offline = true;
            session.graph().setFadeFrames(0);
            if (!session.load(store, {}, spec)) throw std::runtime_error(session.error());
            session.transport().locate(windowStart);
            session.transport().play();
            std::vector<float> left(static_cast<std::size_t>(windowFrames), 0.0f);
            for (int off = 0; off < windowFrames; off += 512) {
                if (!session.clips()->prime()) throw std::runtime_error("prime tempo ramp window");
                std::array<float, 512> l{}, r{};
                float* out[]{l.data(), r.data()};
                engine::AudioIo io;
                io.out = out;
                io.numOut = 2;
                io.frames = 512;
                session.process(io);
                std::copy(l.begin(), l.end(), left.begin() + static_cast<std::ptrdiff_t>(off));
            }
            int bestIndex = 0;
            float bestLevel = 0.0f;
            for (int i = 0; i < windowFrames; ++i) {
                const float level = std::abs(left[static_cast<std::size_t>(i)]);
                if (level > bestLevel) {
                    bestLevel = level;
                    bestIndex = i;
                }
            }
            return std::pair<std::int64_t, float>{windowStart + bestIndex, bestLevel};
        };

        const auto [beforeAt, beforeLevel] = findPeakNearBeat8();
        check(beforeLevel > 0.4f, "warped pulse plays at the midpoint in musical time");

        auto dry = clip_edit::prepareAudioConsolidation(store, {{21}, {0, 0}, {0, 4 * bar}}, 48000);
        const auto committed = clip_edit::commitMaterial(store, dry);
        if (!committed.ok) std::printf("tempo ramp consolidate: %s\n", committed.error.c_str());
        check(committed.ok, "warped clip consolidates across a tempo ramp");
        if (committed.ok) {
            SQLite::Statement q(db, "SELECT src_len_frames,warp_markers FROM audio_clips WHERE clip_id<>7");
            if (!q.executeStep()) throw std::runtime_error("missing consolidated warped clip");
            const auto newFrames = static_cast<std::uint64_t>(q.getColumn(0).getInt64());
            const auto blob = q.getColumn(1);
            const auto map = audio::readWarpMap(
                std::span(static_cast<const std::byte*>(blob.getBlob()), static_cast<std::size_t>(blob.getBytes())),
                newFrames);
            check(static_cast<bool>(map) && map.markers.size() > 2,
                  "consolidated warped clip writes interior Warp markers along the tempo ramp");
            q.reset();
            const auto [afterAt, afterLevel] = findPeakNearBeat8();
            check(afterLevel > 0.4f && std::abs(afterAt - beforeAt) <= 4,
                  "consolidated warped clip keeps the pulse on-grid across the tempo ramp without double-warping");
            check(History(store).undo().ok, "tempo ramp consolidate undoes cleanly");
        }
    }

    // Case B: a tempo point sitting on time.ticks(end) with a sub-tick nanosecond end must not
    // emit duplicate ticks and fail WarpMapError::Order.
    {
        Project p;
        auto& store = *p.store;
        auto& db = store.db();
        constexpr std::int64_t eventTick = 4064;
        constexpr std::int64_t endNs = 2114752; // at 20->15 BPM, ticks(endNs)==4064 while sample(endNs)==102 > sample(nanos(4064))==101
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,20,0),(" +
                std::to_string(eventTick) + ",15,0)");
        auto add = clip_edit::prepareImportAudio(store, p.options(), 48000);
        check(clip_edit::commitMaterial(store, add).ok, "sub-tick end consolidate imports source");
        db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ns=NULL,length_ticks=" +
                std::to_string(textproj::kPPQ) + " WHERE id=7");
        const auto initMap = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {1024, textproj::kPPQ}}, 1024);
        SQLite::Statement setWarp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=? WHERE clip_id=7");
        setWarp.bind(1, initMap.bytes.data(), static_cast<int>(initMap.bytes.size()));
        setWarp.exec();
        auto dry = clip_edit::prepareAudioConsolidation(store, {{21}, {1, 0}, {1, endNs}}, 48000);
        check(dry.edit.ok && clip_edit::commitMaterial(store, dry).ok,
              "warped consolidate ending sub-tick past a tempo point commits without duplicate-tick Order error");
    }
}
void dryTempoRegions() {
    Project p;
    auto& store = *p.store;
    auto& db = store.db();
    constexpr auto bar = textproj::kWhole;
    db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(" +
            std::to_string(2 * bar) + ",240)");
    auto options = p.options();
    constexpr int frames = 96000;
    std::vector<float> tone(2 * frames);
    for (int i = 0; i < frames; ++i)
        tone.data()[2*i] = tone.data()[2*i+1] = static_cast<float>(.5 * std::sin(i * .04));
    audio::WavWriter writer(options.source,48000,2,audio::WavFormat::Float32);
    writer.write(tone.data(),frames);
    writer.close();
    auto add = clip_edit::prepareImportAudio(store,options,48000);
    if (!clip_edit::commitMaterial(store,add).ok) throw std::runtime_error("tempo region fixture");
    db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ns=NULL,length_ticks=" +
            std::to_string(bar) + " WHERE id=7");
    const auto markers = audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{frames,bar}}, frames);
    SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=? WHERE clip_id=7");
    warp.bind(1,audio::warpModeName(audio::WarpMode::RePitch));
    warp.bind(2,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
    warp.exec();
    const auto renderRange = [&](std::int64_t first, std::int64_t last) {
        auto dry = clip_edit::prepareAudioConsolidation(store,{{21},{0,first},{0,last}},48000);
        const auto committed = clip_edit::commitMaterial(store,dry);
        if (!committed.ok) throw std::runtime_error(committed.error);
        const auto relative = db.execAndGet("SELECT rel_path FROM media_files m JOIN audio_clips a ON a.media_id=m.id "
                                           "WHERE m.id<>8").getString();
        audio::WavReader wave(media::projectFolder(store) / media::pathFromUtf8(relative));
        std::vector<float> samples(2 * frames);
        if (wave.frames()!=frames || wave.read(samples.data(),frames)!=frames)
            throw std::runtime_error("tempo region range length");
        return samples;
    };
    const auto slow = renderRange(0,bar);
    check(History(store).undo().ok, "SC-178: undo the one-bar render at 120 BPM");
    db.exec("UPDATE clips SET pos_ticks=" + std::to_string(2 * bar) + " WHERE id=7");
    const auto fast = renderRange(2 * bar,4 * bar);
    const auto audible = [](float value) { return std::abs(value) > .01f; };
    check(std::any_of(slow.begin()+frames,slow.end(),audible) &&
          std::any_of(fast.begin(),fast.begin()+frames,audible) &&
          std::none_of(fast.begin()+frames,fast.end(),audible),
          "SC-178: equal-length cuts at 120 and 240 BPM have different audio and the faster cut ends in silence");
    dryTempoRamp();
}
void dryConsolidation() {
    for (const auto mode : {"gap", "fade", "warp", "cut"}) {
        Project p;
        auto& store = *p.store;
        auto& db = store.db();
        auto options = p.options();
        if (std::string_view(mode)=="warp") {
            // A band-limited tone survives the Re-Pitch downsampler. The
            // sawtooth used for exact frame checks has harmonics above Nyquist.
            std::vector<float> tone(2048);
            for (int i=0; i<1024; ++i)
                tone.data()[2*i] = tone.data()[2*i+1] = static_cast<float>(.5*std::sin(.04*i));
            audio::WavWriter writer(options.source,48000,2,audio::WavFormat::Float32);
            writer.write(tone.data(),1024);
            writer.close();
        }
        auto add = clip_edit::prepareImportAudio(store, options, 48000);
        if (!clip_edit::commitMaterial(store, add).ok) throw std::runtime_error("first audio clip");
        const bool gap = std::string_view(mode) == "gap", fade = std::string_view(mode) == "fade";
        const bool warp = std::string_view(mode) == "warp", cut = std::string_view(mode) == "cut";
        if (gap) {
            options.clipId = 9;
            options.mediaId = 10;
            options.at.value = 32000000;
            auto second = clip_edit::prepareImportAudio(store, options, 48000);
            if (!clip_edit::commitMaterial(store, second).ok) throw std::runtime_error("second audio clip");
            db.exec("UPDATE clips SET gain_db=-6 WHERE id=7");
        }
        if (fade) db.exec("UPDATE clips SET fade_in_ticks=61500 WHERE id=7");
        if (warp) {
            db.exec("UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ticks=123000,length_ns=NULL WHERE id=7");
            const auto map = audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{1024,123000}}, 1024);
            SQLite::Statement set(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=? WHERE clip_id=7");
            set.bind(1, audio::warpModeName(audio::WarpMode::RePitch));
            set.bind(2, map.bytes.data(), static_cast<int>(map.bytes.size()));
            set.exec();
        }
        db.exec("UPDATE mixer_strip SET volume_db=-30,pan=1 WHERE track_id=21");
        const auto before = digestProject(store).text;
        const auto frames = gap ? 2560u : fade ? 1024u : 512u;
        const auto first = cut ? 128 : 0;
        const clip_edit::RangeSelection range{{21},{1,std::llround(first * 1.e9 / 48000.)},
            {1,std::llround((first + static_cast<int>(frames)) * 1.e9 / 48000.)}};
        int progress = 0;
        render::Control control;
        control.progress = [&](render::JobId, std::uint64_t, std::uint64_t) { ++progress; };
        const auto prepare = [&] {
            return clip_edit::prepareAudioConsolidation(store,range,48000,control);
        };
        auto result = prepare();
        const auto committed = clip_edit::commitMaterial(store, result);
        if (!committed.ok) std::printf("consolidate: %s\n", committed.error.c_str());
        check(committed.ok, "SC-178: publish a dry range");
        if (!committed.ok) continue;
        SQLite::Statement row(db, "SELECT rel_path,gain_db,warp_enabled FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
            "JOIN media_files m ON m.id=a.media_id WHERE a.media_id<>8");
        if (!row.executeStep()) throw std::runtime_error("missing new audio");
        const auto path = media::projectFolder(store) / media::pathFromUtf8(row.getColumn(0).getString());
        const double gain = std::pow(10., row.getColumn(1).getDouble()/20.);
        check(row.getColumn(2).getInt() == static_cast<int>(warp), "SC-178: keep Warp when the contributing clip is warped");
        row.reset();
        audio::WavReader wav(path);
        std::vector<float> pcm(2 * frames);
        check(wav.read(pcm.data(), frames) == frames && wav.frames() == frames &&
              std::abs(std::abs(*std::max_element(pcm.begin(), pcm.end(), [](float x,float y){return std::abs(x)<std::abs(y);})) - 1.f) < .0001f,
              "SC-178: peak-normalized WAV spans exactly the selected range");
        const auto heard = [&](std::size_t frame) { return gain * pcm.at(2 * frame); };
        const auto sample = [](int frame) { return static_cast<double>(frame * 2 % 31) / 64.; };
        if (gap)
            check(std::abs(heard(50)-sample(50)*std::pow(10.,-.3))<.00001 && heard(1400)==0. &&
                  std::abs(heard(1586)-sample(50))<.00001, "SC-178: clip gain, silence and second clip survive before the mixer");
        if (fade)
            check(heard(1)<sample(1)*.1 && std::abs(heard(510)-sample(510))<.00001, "SC-178: print the clip fade once");
        if (warp)
            check(std::abs(heard(100)-.5*std::sin(8.))<.005, "SC-178: Warp is heard in the rendered PCM");
        if (cut)
            check(std::abs(heard(0)-sample(128))<.00001 && db.execAndGet("SELECT count(*) FROM clips").getInt()==3,
                  "SC-178: a cut starts at the selected source frame and keeps both outside pieces");
        check(History(store).undo().ok && digestProject(store).text == before, "SC-178: one Undo restores every input");
        progress = 0;
        auto again = prepare();
        check(again.edit.ok && progress == 0, "SC-178: repeat uses the verified recipe after Undo");
        if (gap) {
            const auto input = media::projectFolder(store) / media::pathFromUtf8(
                db.execAndGet("SELECT rel_path FROM media_files WHERE id=8").getString());
            std::ofstream(input,std::ios::app) << "changed";
            check(!clip_edit::commitMaterial(store,again).ok && digestProject(store).text==before,
                  "SC-178: changed input prevents publication even on a recipe hit");
        }
        if (cut) {
            std::ofstream(path,std::ios::binary) << "broken";
            auto repaired = prepare();
            check(repaired.edit.ok && progress>0 && clip_edit::commitMaterial(store,repaired).ok && std::filesystem::file_size(path)==6,
                  "SC-178: a corrupt WAV is rendered again without overwriting the damaged file");
        }
    }
}

void bounce() {
    Project p;auto& db=p.store->db();auto imported=clip_edit::prepareImportAudio(*p.store,p.options(),48000);
    check(clip_edit::commitMaterial(*p.store,imported).ok,"bounce fixture imports source");
    p.store->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain)"
                       " VALUES(91,'track',21,'volume','real')");
    AutomationPoint point{};point.time=50000;point.value=-6;point.point_id=1;
    const auto automation=writeStream<AutomationPoint>(FourCC::Automation,{&point,1});
    check(p.store->putAutomationData(91,{},automation),"Bounce in Place fixture has track Volume automation");
    clip_edit::BounceOptions options;options.job.source={21,engine::OfflineTap::PreFader};
    options.job.beginSample=127;options.job.endSample=639;options.job.session={2,48000,64};
    options.job.encoding.format=audio::WavFormat::Float32;
    options.destination=p.options();options.destination.clipId=10;options.destination.mediaId=11;options.destination.at={1,1000000000};options.destination.warp=true;
    auto material=clip_edit::prepareBounce(*p.store,options);
    if(!material.edit.ok)std::printf("bounce: %s\n",material.edit.error.c_str());
    check(material.edit.ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,"bounce renders private WAL snapshot without changing the live project");
    const auto result=clip_edit::commitMaterial(*p.store,material);
    if(!result.ok)std::printf("bounce commit: %s\n",result.error.c_str());
    check(result.ok && db.execAndGet("SELECT src_len_frames FROM audio_clips WHERE clip_id=10").getInt64()==512 &&
          db.execAndGet("SELECT warp_enabled FROM audio_clips WHERE clip_id=10").getInt()==0,"bounce publishes the exact render range with Warp off despite an import preference");
    const auto path=media::projectFolder(*p.store)/media::pathFromUtf8(db.execAndGet("SELECT rel_path FROM media_files WHERE id=11").getString());
    audio::WavReader wave(path);std::vector<float> samples(1024);const auto read=wave.read(samples.data(),512);
    bool exact=read==512;
    for(std::size_t i=0;i<samples.size();++i)exact=exact && samples[i]==static_cast<float>((i+254)%31)/64;
    check(exact,"bounce PCM matches the source range at its requested offset");
    check(History(*p.store).undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,"bounce undo restores project before rendered clip");
    std::stop_source stop;stop.request_stop();render::Control control;control.stop=stop.get_token();
    auto cancelled=clip_edit::prepareBounce(*p.store,options,{},control);
    check(!cancelled.edit.ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==1,"cancelled bounce never commits a clip");
}
void bounceInPlaceAndStale() {
    Project p;auto imported=clip_edit::prepareImportAudio(*p.store,p.options(),48000);
    check(clip_edit::commitMaterial(*p.store,imported).ok,"Bounce in Place fixture source");
    p.store->db().exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain)"
                       " VALUES(91,'track',21,'volume','real')");
    AutomationPoint point{};point.time=50000;point.value=-6;point.point_id=1;
    const auto automation=writeStream<AutomationPoint>(FourCC::Automation,{&point,1});
    check(p.store->putAutomationData(91,{},automation),"Bounce in Place fixture has track Volume automation");
    clip_edit::BounceOptions options;options.job.source={21,engine::OfflineTap::PreFader};
    options.job.beginSample=127;options.job.endSample=639;options.job.session={2,48000,64};
    options.job.encoding.format=audio::WavFormat::Float32;
    options.destination=p.options();options.destination.clipId=8;options.destination.mediaId=11;options.destination.at={1,2645833};
    options.replace=clip_edit::RangeSelection{{21},{1,2645833},{1,13312500}};
    auto material=clip_edit::prepareBounce(*p.store,options);
    const auto result=clip_edit::commitMaterial(*p.store,material);
    if(!result.ok)std::printf("bounce in place: %s\n",result.error.c_str());
    check(material.edit.ok && result.ok && p.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==3,"Bounce in Place trims crossing material and reserves the caller's next clip ID");
    auto& db = p.store->db();
    check(result.ok &&
              db.execAndGet("SELECT src_len_frames FROM audio_clips WHERE clip_id=8").getInt64()==512 &&
              db.execAndGet("SELECT min(clip_id) FROM audio_clips WHERE clip_id NOT IN (7,8)").getInt64()==9 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=7").getInt()==1,
          "the supplied next ID belongs to the bounce and the crossing source uses two other IDs");
    check(p.store->getAutomationData(91,{})==automation,"Bounce in Place leaves the live Volume envelope byte-exact");
    check(History(*p.store).undo().ok && p.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==1,"Bounce in Place undo restores the source whole");
    options.replace.reset();options.destination.clipId=20;options.destination.mediaId=21;
    bool edited=false;render::Control control;
    control.progress=[&](render::JobId,std::uint64_t,std::uint64_t) {
        if(edited)return;
        edited=true;
        OpRequest rename;rename.opType="track.rename";rename.payload={{"id",21},{"name","Changed during bounce"}};
        if(!OpJournal(*p.store).commit(rename).ok)throw std::runtime_error("concurrent bounce fixture edit");
    };
    auto stale=clip_edit::prepareBounce(*p.store,options,{},control);
    const auto refused=clip_edit::commitMaterial(*p.store,stale);
    check(edited && stale.edit.ok && !refused.ok && refused.stale &&
          p.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==1,"a project edit during render refuses its captured result before publication");
}

void dryQuietAudio() {
    Project p;
    auto& store = *p.store;
    auto& db = store.db();
    auto options = p.options();
    constexpr std::uint32_t frames = 512;
    const float quiet = static_cast<float>(std::pow(10.0, -135.0 / 20.0));
    std::vector<float> samples(static_cast<std::size_t>(frames) * 2, quiet);
    {
        audio::WavWriter writer(options.source, 48000, 2, audio::WavFormat::Float32);
        writer.write(samples.data(), frames);
        writer.close();
    }
    auto add = clip_edit::prepareImportAudio(store, options, 48000);
    check(clip_edit::commitMaterial(store, add).ok, "quiet audio fixture imports");
    const auto before = digestProject(store).text;
    const clip_edit::RangeSelection range{{21}, {1, 0}, {1, std::llround(static_cast<double>(frames) * 1.e9 / 48000.)}};
    auto dry = clip_edit::prepareAudioConsolidation(store, range, 48000);
    const auto committed = clip_edit::commitMaterial(store, dry);
    if (!committed.ok) std::printf("quiet consolidate: %s\n", committed.error.c_str());
    check(committed.ok, "consolidating audio below -120 dBFS commits cleanly");
    if (!committed.ok) return;

    const auto clipId = db.execAndGet("SELECT id FROM clips WHERE track_id=21").getInt64();
    const auto gainDb = db.execAndGet("SELECT gain_db FROM clips WHERE id=" + std::to_string(clipId)).getDouble();
    check(std::abs(gainDb - (-120.0)) < 1e-9, "quiet consolidation clamps clip gain at -120 dB");

    engine::Transport transport;
    const auto model = rows::readModel(store);
    engine::ClipPlayback playback(engine::readClipProject(store, model, false, 48000), transport, 48000, 2, 512, nullptr, true);
    check(playback.fatalProblems().empty() && !playback.clipUnavailable(clipId),
          "consolidated quiet clip stays playable and exportable");
    const auto nodes = playback.sourcesFor(21);
    check(nodes.size() == 1, "consolidated quiet track has a playback source");
    if (nodes.size() == 1) {
        transport.locate(0);
        transport.play();
        check(playback.prime(), "prime consolidated quiet clip");
        std::array<float, 2 * frames> planar{};
        float* out[]{planar.data(), planar.data() + frames};
        engine::NodeIo io;
        io.frames = static_cast<int>(frames);
        io.channels = 2;
        io.sampleRate = 48000;
        io.out = out;
        nodes.front()->process(io);
        check(std::abs(out[0][256] - quiet) < quiet * 0.01f,
              "consolidated quiet clip reproduces its original -135 dBFS signal");
    }

    check(History(store).undo().ok && digestProject(store).text == before,
          "one Undo restores the quiet audio source");
    check(History(store).redo().ok, "Redo makes the quiet consolidation playable again");
    const auto restored = digestProject(store).text;
    for (const double gain : {-135., 135.}) {
        OpRequest invalidGain;
        invalidGain.opType = "clip.setGain";
        invalidGain.payload = {{"id", clipId}, {"gain", gain}};
        check(!OpJournal(store).commit(invalidGain).ok && digestProject(store).text == restored,
              "clip.setGain rejects gains outside -120..120 dB without editing the song");
    }
}

}
int main(){test::TempDirectory home{"material_commands","home"};
    test::useDecodeTestHome(home.path());
    try{importAfterMove();dryQuietAudio();dryTempoRegions();dryTracks();dryConsolidation();pasteDeviceEnvelope();pasteBetweenProjects();pasteBeatOriginIntoPlainProject();duplicateAndDeleteWarpRows();pasteStagedTablesIntoPlainProject();imports();importFailure();defaultImport();reuseRecordedTake();importOwnership();cropAudioPublication();cropPreservesAndClampsFades();cropAudioBatch();cropAudioReleasesDecodePin(false);cropAudioReleasesDecodePin(true);cropAudioModulation();refusalAndRollback();externalCopyOwnership();writeFadesIntoAudio();writeFadesRefusals();writeFadesIntoLoopingAudio();writeFadesIntoWarpedAudio();batchImports();dropReplacesCovered();batchReplacement();dropsIgnoreSessionSlots();bounce();bounceInPlaceAndStale();}catch(const std::exception& e){check(false,e.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
