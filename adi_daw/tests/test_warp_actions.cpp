// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/warp_commands.hpp"
#include "adi/clip_image.hpp"
#include "adi/clip_commands.hpp"
#include "adi/groove.hpp"
#include "adi/groove_edit.hpp"
#include "groove_fixture.hpp"
#include "adi/material_commands.hpp"
#include "decode_test_cache.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/digest.hpp"
#include "adi/edit_rows.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <stop_token>
#include <utility>
namespace {
using namespace adi;using namespace adi::engine;constexpr std::int64_t q=textproj::kPPQ;
int checks=0,failures=0;
void check(bool ok,const char* what){++checks;if(!ok){++failures;std::printf("FAIL %s\n",what);}}
struct Fixture {
    test::TempDirectory temporary{"warp_actions","project"};std::unique_ptr<Store> store;
    explicit Fixture(bool beats=true) {
        StoreError error{};store=Store::createEmpty(temporary.path()/"song.adi",error);if(!store)throw std::runtime_error(toString(error));
        store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Warp'),(9,'master','Main')");
        std::vector<float> input(beats ? 44100+1234 : 44100,0);
        if(beats)for(std::size_t beat=0;beat<4;++beat)input[1234+11025*beat]=1;
        {audio::WavWriter writer(temporary.path()/"source.wav",44100,1,audio::WavFormat::Float32);writer.write(input.data(),static_cast<std::uint32_t>(input.size()));writer.close();}
        clip_edit::ImportOptions options;options.copyIn=false;options.source=temporary.path()/"source.wav";options.track=1;options.clipId=7;options.mediaId=8;options.at={0,q};
        auto imported=clip_edit::prepareImportAudio(*store,options,48000);const auto committed=clip_edit::commitMaterial(*store,imported);
        if(!committed.ok)throw std::runtime_error(committed.error);
    }
    clip_edit::WarpOptions options()const {clip_edit::WarpOptions value;value.analysis.tempoHint=240;return value;}
};
bool apply(Fixture& f,const clip_edit::PreparedEdit& edit,const char* label) {
    if(!edit.ok){std::printf("%s: %s\n",label,edit.error.c_str());check(false,label);return false;}
    const auto committed=clip_edit::commitPrepared(*f.store,edit);if(!committed.ok)std::printf("%s: %s\n",label,committed.error.c_str());check(committed.ok,label);return committed.ok;
}
void replaceClipSource() {
    Fixture fixture;
    auto& db=fixture.store->db();
    db.exec("INSERT INTO media_files(id,hash_blake3,frames,sample_rate,channels,format) VALUES(18,'replacement',45334,44100,1,'wav')");
    const auto before=digestProject(*fixture.store).text;
    auto source=adi::detail::captureRow(db,"audio_clips","clip_id",7);
    if(!source)throw std::runtime_error("capture original audio clip source");
    (*source)["media_id"]=18;
    edit::RowEdits rows(db);
    rows.set("audio_clips",7,*source);
    OpRequest replacement;
    replacement.opType="audioClip.setSource";
    replacement.payload={{"id",7},{"changes",rows.changes()}};
    const auto result=OpJournal(*fixture.store).commit(replacement);
    check(result.ok && db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=7").getInt64()==18,
          "a captured replacement changes only the chosen audio clip's media identity");
    if(result.ok) {
        History history(*fixture.store);
        check(history.undo().ok && digestProject(*fixture.store).text==before,
              "source replacement undo restores the original project exactly");
    }
}
void replaceWarpedSource() {
    Fixture fixture;
    auto& store=*fixture.store;
    auto& db=store.db();
    constexpr std::int64_t frames=45334;
    const auto map=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{22000,q},{frames,3*q}},frames);
    SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode='complex',warp_markers=?,"
                              "transpose_semis=2.5 WHERE clip_id=7");
    warp.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));warp.exec();
    db.exec("UPDATE clips SET gain_db=-7 WHERE id=7;"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(12,1,'audio',0,10);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(12,8,45334);"
            "INSERT INTO media_files(id,hash_blake3,frames,sample_rate,channels,format) VALUES(18,'equal',45334,44100,1,'wav')");
    const auto before=digestProject(store).text;
    const auto originalMap=db.execAndGet("SELECT hex(warp_markers) FROM audio_clips WHERE clip_id=7").getString();
    if(!apply(fixture,clip_edit::prepareSetSource(store,7,18,frames,44100),"swap in a different file of equal duration"))return;
    check(db.execAndGet("SELECT media_id=18 AND warp_enabled=1 AND warp_mode='complex' AND transpose_semis=2.5 FROM audio_clips WHERE clip_id=7").getInt()==1 &&
          db.execAndGet("SELECT hex(warp_markers) FROM audio_clips WHERE clip_id=7").getString()==originalMap &&
          db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=12").getInt64()==8 &&
          std::abs(db.execAndGet("SELECT gain_db FROM clips WHERE id=7").getDouble() + 7.0) < 1e-6,
          "equal-duration replacement retains exact marker bytes and settings and leaves the other clip alone");
    History history(store);
    check(history.undo().ok && digestProject(store).text==before,"undo restores the original source and every clip property");

    const auto file=fixture.temporary.path()/"shorter.wav";
    std::vector<float> samples(22050,.25f);
    {audio::WavWriter writer(file,44100,1,audio::WavFormat::Float32);writer.write(samples.data(),22050);writer.close();}
    OpRequest imported;
    const auto captured=media::prepareImport(store,file,19,1,imported);
    check(captured.ok && captured.audio,"read a new replacement file without writing its pool row");
    if(!captured.ok || !captured.audio)return;
    if(!apply(fixture,clip_edit::prepareSetSource(store,7,captured.mediaId,captured.audio->frames,captured.audio->sampleRate,
                                                  std::move(imported)),"commit import and unequal-duration replacement as one edit"))return;
    check(db.execAndGet("SELECT count(*) FROM media_files WHERE id=19 AND rel_path LIKE 'audio/%' "
                        "AND abs_path_hint IS NULL").getInt() == 1 && std::filesystem::exists(file),
          "PD-17: replacing a clip sample commits a verified copy and keeps the source");
    SQLite::Statement current(db,"SELECT warp_markers FROM audio_clips WHERE clip_id=7");
    current.executeStep();
    const auto bytes=current.getColumn(0);
    const auto newMap=audio::readWarpMap(std::span(static_cast<const std::byte*>(bytes.getBlob()),
                                                   static_cast<std::size_t>(bytes.getBytes())),22050);
    check(newMap && newMap.markers==std::vector<WarpMarker>{{0,0},{22050,3*q}},
          "a new duration resets hand-aligned markers and keeps the clip's Warp span");
    current.reset();
    check(history.undo().ok && digestProject(store).text==before &&
          db.execAndGet("SELECT count(*) FROM media_files WHERE id=19").getInt()==0,
          "one undo restores the sample and removes the newly imported media row");
}
void replaceUnwarpedSourcePastStart() {
    for(const bool pinned:{false,true}) {
        Fixture fixture(false);
        auto& store=*fixture.store;
        auto& db=store.db();
        db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),("+std::to_string(q)+",60);"
                "UPDATE clips SET time_base=1,pos_ns=500000000,length_ns=500000000,pos_ticks=NULL,length_ticks=NULL,"
                "content_offset_ticks="+std::to_string(pinned?q/4:3*q/8)+" WHERE id=7;"
                "UPDATE audio_clips SET transpose_semis=12 WHERE clip_id=7;");
        SQLite::Statement clock(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns) VALUES(7,?)"
                                   " ON CONFLICT(clip_id) DO UPDATE SET content_offset_ns=excluded.content_offset_ns");
        if(pinned)clock.bind(1,375000000);
        else clock.bind(1);
        clock.exec();
        OpContext context{store,db};
        const auto before=clip_edit::captureImage(context,7);
        const auto head=OpJournal(store).headSeq();
        const auto replacement=[&](const char* name,std::uint32_t frames) {
            const auto file=fixture.temporary.path()/name;
            const std::vector<float> samples(frames,.25f);
            {audio::WavWriter writer(file,48000,1,audio::WavFormat::Float32);writer.write(samples.data(),frames);writer.close();}
            OpRequest imported;
            const auto captured=media::prepareImport(store,file,19,1,imported);
            if(!captured.ok || !captured.audio)throw std::runtime_error("could not stage the replacement WAV");
            return clip_edit::prepareSetSource(store,7,captured.mediaId,captured.audio->frames,captured.audio->sampleRate,
                                               std::move(imported));
        };
        // At +12 semitones the replacement plays in half its native time.
        const auto tooShort=replacement("too-short.wav",pinned?36000U:32000U);
        const auto refused=clip_edit::commitPrepared(store,tooShort);
        check(!tooShort.ok && tooShort.requests.empty() && !refused.ok && tooShort.error.find("Start")!=std::string::npos,
              pinned?"a pitched replacement ending exactly at the pinned Start is refused"
                    :"a pitched replacement ending before the legacy Start at the clip's tempo is refused");
        check(OpJournal(store).headSeq()==head && db.execAndGet("SELECT count(*) FROM media_files WHERE id=19").getInt()==0 &&
              clip_edit::captureImage(context,7)==before,
              "refusing the replacement leaves no new media row, history entry or changed clip");
        if(refused.ok)continue;

        const auto shortTail=replacement("short-tail.wav",42000U);
        if(!apply(fixture,shortTail,"accept a replacement that plays some audio after Start"))continue;
        const auto after=clip_edit::captureImage(context,7);
        const auto& source=after.at("children").at("audio_clips").front();
        check(source.at("media_id")==19 && source.at("src_len_frames")==42000 && source.at("transpose_semis")==12 &&
              after.at("row")==before.at("row") &&
              after.at("children").at("clip_playback_details")==before.at("children").at("clip_playback_details"),
              "the shorter audible replacement keeps Start and Pitch and leaves the Arrangement extent intact");
    }
}
std::vector<float> render(Fixture& f) {
    Session session;SessionSpec spec{2,48000,1024};session.graph().setFadeFrames(0);
    if(!session.load(*f.store,{},spec) || !session.problems().empty())throw std::runtime_error("load Warp action audio");
    session.transport().play();std::vector<float> result(128000);std::array<float,2048> output{};float* channels[]={output.data(),output.data()+1024};
    for(std::size_t first=0;first<result.size();) {
        if(!session.clips()->prime(std::chrono::seconds(5)))throw std::runtime_error("prime Warp action audio");
        const auto count=static_cast<std::int32_t>(std::min<std::size_t>(1024,result.size()-first));AudioIo io;io.frames=count;io.numOut=2;io.out=channels;session.process(io);
        std::copy_n(output.begin(),count,result.begin()+static_cast<std::ptrdiff_t>(first));first+=static_cast<std::size_t>(count);
    }
    return result;
}
void actionAndHistory() {
    Fixture f;auto& db=f.store->db();const auto before=digestProject(*f.store).text;
    const auto pending=clip_edit::prepareSetWarp(*f.store,7,f.options(),48000);
    check(pending.ok && pending.options.expectHead && digestProject(*f.store).text==before,"Warp button analyzes a clean existing import without a project write");
    if(!apply(f,pending,"commit existing-clip Auto-Warp as one captured edit"))return;
    check(db.execAndGet("SELECT warp_enabled FROM audio_clips").getInt()==1 && db.execAndGet("SELECT src_start_frames FROM audio_clips").getInt64()==1234 &&
          db.execAndGet("SELECT src_len_frames FROM audio_clips").getInt64()==44100 && db.execAndGet("SELECT length_ticks FROM clips").getInt64()==4*q,
          "Auto-Warp captures first-beat trim, map and musical source length on the original identity");
    const auto enabled=digestProject(*f.store).text;const auto heard=render(f);bool beatGrid=true;
    for(std::ptrdiff_t beat=0;beat<4;++beat)beatGrid=beatGrid && *std::max_element(heard.begin()+24000+beat*24000-2,heard.begin()+24000+beat*24000+3)>0.5f;
    check(beatGrid,"the existing clip's analyzed attacks are heard on the project beat grid");
    History history(*f.store);check(history.undo().ok && digestProject(*f.store).text==before,"Warp enable undo restores exact original source and physical pins");
    check(history.redo().ok && digestProject(*f.store).text==enabled && render(f)==heard,"Warp redo restores captured bytes and heard audio without analysis");
    auto off=f.options();off.enabled=false;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,off,48000),"disable Warp with a captured physical source clock"))return;
    check(db.execAndGet("SELECT warp_enabled FROM audio_clips").getInt()==0 && db.execAndGet("SELECT source_end_ns FROM clip_playback_details").getInt64()==1000000000 &&
          db.execAndGet("SELECT length_ticks FROM clips").getInt64()==2*q,"Warp off restores the actual one-second source duration instead of retaining the stretched extent");
    const auto unwarped=render(f);bool physicalGrid=true;
    for(std::ptrdiff_t beat=0;beat<4;++beat)physicalGrid=physicalGrid && *std::max_element(unwarped.begin()+24000+beat*12000-2,unwarped.begin()+24000+beat*12000+3)>0.5f;
    check(physicalGrid && std::all_of(unwarped.begin()+72000,unwarped.end(),[](float x){return x==0;}),"disabled Warp is heard at physical source speed and ends at its new boundary");
    check(history.undo().ok && digestProject(*f.store).text==enabled && render(f)==heard,"undo Warp off restores the complete stretched clip and its PCM");
}
// A drag that stretches a warped clip by its edge (prepareStretchWarpedClip,
// 27 Nov) is one edit: one Undo restores every stored row, Redo repeats them.
void stretchHistory() {
    for(const bool left:{false,true}) {
        Fixture f;auto& db=f.store->db();
        if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,f.options(),48000),"warp the clip before stretching it"))return;
        const auto position=db.execAndGet("SELECT pos_ticks FROM clips WHERE id=7").getInt64();
        const auto length=db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64();
        const auto before=digestProject(*f.store).text;History history(*f.store);const auto head=history.head();
        const auto begin=left?position-q/2:position;
        if(!apply(f,clip_edit::prepareStretchWarpedClip(*f.store,7,begin,length+q/2,48000),
                  left?"stretch the warped clip by its left edge":"stretch the warped clip by its right edge"))continue;
        check(db.execAndGet("SELECT pos_ticks FROM clips WHERE id=7").getInt64()==begin &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64()==length+q/2,
              "the stretched clip takes the dragged extent");
        const auto after=digestProject(*f.store).text;
        check(history.undo().ok && history.head()==head && digestProject(*f.store).text==before,
              left?"one Undo of a left-edge Warp stretch restores every project row":
                   "one Undo of a right-edge Warp stretch restores every project row");
        check(history.redo().ok && digestProject(*f.store).text==after,
              left?"Redo of a left-edge Warp stretch repeats every project row":
                   "Redo of a right-edge Warp stretch repeats every project row");
    }
}
void editedSourceWindow() {
    Fixture f;
    auto& db=f.store->db();
    OpRequest resize;
    resize.opType="clip.resize";
    resize.payload={{"id",7},{"pos",q},{"length",q}};
    if(!OpJournal(*f.store).commit(resize).ok) {
        check(false,"trim the unwarped clip's right edge before switching Warp");
        return;
    }
    if(!apply(f,clip_edit::prepareSplit(*f.store,7,11,{0,q+q/2},48000),
              "split the trimmed audio clip"))return;
    auto on=f.options();
    on.analysis.sourceBpm=240;
    on.analysis.fromFirstBeat=false;
    on.shortSample=audio::ShortSampleWarpInput{"unwarpedOneShot",{},std::string(64,'a')};
    for(const auto id:{7,11}) {
        if(!apply(f,clip_edit::prepareSetWarp(*f.store,id,on,48000),
                  "enable Warp on an edited interval without applying a whole-file policy"))return;
    }
    check(db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64()==q &&
              db.execAndGet("SELECT length_ticks FROM clips WHERE id=11").getInt64()==q &&
              db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=11").getInt64()==q,
          "both trimmed windows become one beat at 240 source BPM, the second at the next source beat");
    OpRequest start;
    start.opType="clip.setStartMarker";
    start.payload={{"id",11},{"ticks",q+q/2}};
    if(!OpJournal(*f.store).commit(start).ok) {
        check(false,"move the warped clip's Start marker");
        return;
    }
    auto off=on;
    off.enabled=false;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,11,off,48000),
              "disable Warp after moving the split piece's Start"))return;
    check(db.execAndGet("SELECT warp_enabled FROM audio_clips WHERE clip_id=11").getInt()==0 &&
              std::llabs(db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=11").getInt64()-375'000'000)<22'676 &&
              db.execAndGet("SELECT pos_ticks FROM clips WHERE id=11").getInt64()==q+q/2,
          "Warp off keeps the sample position and the clip's Arrangement start");
}
void explicitSourceTempo() {
    Fixture f(false);
    check(!clip_edit::prepareSetWarp(*f.store,7,f.options(),48000).ok,
          "silence contains no beat for Auto-Warp");
    auto manual=f.options();
    manual.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,manual,48000),
              "an explicit source BPM enables Warp without a detected beat"))return;
    auto& db=f.store->db();
    check(db.execAndGet("SELECT src_start_frames FROM audio_clips WHERE clip_id=7").getInt64()==0 &&
          db.execAndGet("SELECT src_len_frames FROM audio_clips WHERE clip_id=7").getInt64()==44100 &&
          db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64()==2*q,
          "a manual source tempo covers the complete sample from frame zero");
}
void correctWarpedSourceTempo() {
    Fixture f;
    auto& db=f.store->db();
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,f.options(),48000),
              "prepare a warped one-second source with a detected 240 BPM"))return;

    const auto request=[](const char* type,Payload payload){
        OpRequest op;
        op.opType=type;
        op.payload=std::move(payload);
        return op;
    };
    const std::array edits{
        request("clip.resize",{{"id",7},{"pos",q},{"length",2*q}}),
        request("clip.setStartMarker",{{"id",7},{"ticks",q}}),
        request("clip.setEndMarker",{{"id",7},{"ticks",3*q}}),
        request("clip.setLoop",{{"id",7},{"on",true},{"start",q},{"length",q}})
    };
    if(!OpJournal(*f.store).commit(edits).ok){
        check(false,"prepare a trimmed and looped warped clip");
        return;
    }

    const auto original=digestProject(*f.store).text;
    auto manual=f.options();
    manual.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,manual,48000),
              "halve the source tempo of an existing warped clip"))return;
    const auto get=[&](const char* sql){return db.execAndGet(sql).getInt64();};
    check(get("SELECT pos_ticks FROM clips WHERE id=7")==q &&
          get("SELECT src_start_frames FROM audio_clips WHERE clip_id=7")==1234 &&
          get("SELECT src_len_frames FROM audio_clips WHERE clip_id=7")==44100,
          "a tempo correction keeps the song start and immutable source window");
    check(get("SELECT content_offset_ticks FROM clips WHERE id=7")==q/2 &&
          get("SELECT length_ticks FROM clips WHERE id=7")==q &&
          get("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=7")==3*q/2 &&
          get("SELECT loop_start_ticks FROM clips WHERE id=7")==q/2 &&
          get("SELECT loop_len_ticks FROM clips WHERE id=7")==q/2,
          "the new tempo projects the same physical Start, End, trim and loop boundaries");
    const auto half=digestProject(*f.store).text;
    History history(*f.store);
    check(history.undo().ok && digestProject(*f.store).text==original &&
          history.redo().ok && digestProject(*f.store).text==half,
          "tempo correction Undo and Redo restore the captured map and clip bounds");
    manual.analysis.sourceBpm=240;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,manual,48000),
              "double the source tempo of an existing warped clip"))return;
    check(digestProject(*f.store).text==original,
          "halving then doubling an exact clock restores all clip and marker data");
}
void disableWarpOnLoop() {
    Fixture f;
    auto on = f.options();
    if (!apply(f, clip_edit::prepareSetWarp(*f.store, 7, on, 48000), "warp audio before enabling its loop"))
        return;
    OpRequest loop;
    loop.opType = "clip.setLoop";
    loop.payload = {{"id", 7}, {"on", true}, {"start", q}, {"length", 2 * q}};
    if (!OpJournal(*f.store).commit(loop).ok) {
        check(false, "loop the middle two beats of the warped source");
        return;
    }
    auto& db = f.store->db();
    // An Arrangement piece split during a repeat can start beyond the file's first pass.
    db.exec("UPDATE clips SET content_offset_ticks=" + std::to_string(6 * q) + " WHERE id=7");
    const auto before = digestProject(*f.store).text;
    auto off = on;
    off.enabled = false;
    if (!apply(f, clip_edit::prepareSetWarp(*f.store, 7, off, 48000), "disable Warp on a looped repeat"))
        return;
    check(db.execAndGet("SELECT loop_enabled FROM clips WHERE id=7").getInt() == 0 &&
              db.execAndGet("SELECT warp_enabled FROM audio_clips WHERE clip_id=7").getInt() == 0 &&
              db.execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=7").getInt64() == 500'000'000,
          "Warp off disables Loop and keeps the repeat's first audible source sample");
    History history(*f.store);
    check(history.undo().ok && digestProject(*f.store).text == before,
          "one Undo restores Warp, the enabled loop and its unrolled playback offset");
    check(history.redo().ok, "redo stops the loop with Warp again");
    if (!apply(f, clip_edit::prepareSetWarp(*f.store, 7, on, 48000), "re-enable Warp with its saved source map"))
        return;
    check(db.execAndGet("SELECT loop_enabled FROM clips WHERE id=7").getInt() == 0 &&
              db.execAndGet("SELECT loop_start_ticks FROM clips WHERE id=7").getInt64() == q &&
              db.execAndGet("SELECT loop_len_ticks FROM clips WHERE id=7").getInt64() == 2 * q,
          "re-enabling Warp leaves the saved loop brace valid and the switch off");
}
void changePlacedWarpMode() {
    Fixture f;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,f.options(),48000),"warp the placed clip before changing mode"))return;
    OpRequest loop;
    loop.opType="clip.setLoop";
    loop.payload={{"id",7},{"on",true},{"start",q},{"length",q}};
    if(!OpJournal(*f.store).commit(loop).ok ||
       !apply(f,clip_edit::prepareSplit(*f.store,7,11,{0,2*q},48000),"split the looped clip before changing mode"))return;
    f.store->db().exec("UPDATE audio_clips SET transpose_semis=3 WHERE clip_id=11");
    OpContext context{*f.store,f.store->db()};
    const auto before=clip_edit::captureImage(context,11);
    const auto project=digestProject(*f.store).text;
    // A different rendering algorithm has no need to decode or reanalyse the sample.
    std::filesystem::remove(f.temporary.path()/"source.wav");
    auto options=f.options();
    options.mode=audio::WarpMode::RePitch;
    const auto mode=clip_edit::prepareSetWarp(*f.store,11,options,48000);
    check(mode.ok && mode.requests.size()==1 && digestProject(*f.store).text==project,
          "a placed warped clip can prepare a mode-only edit with the source offline");
    if(!apply(f,mode,"change the Warp mode in one captured edit"))return;
    auto expected=before;
    expected["children"]["audio_clips"][0]["warp_mode"]="re-pitch";
    check(clip_edit::captureImage(context,11)==expected,
          "changing the algorithm preserves the marker bytes, placement, trim, loop and stored pitch");
    History history(*f.store);
    check(history.undo().ok && digestProject(*f.store).text==project && history.redo().ok &&
          clip_edit::captureImage(context,11)==expected,"Undo and Redo restore the two algorithms without reanalysis");
}
void turnTransientsIntoMarkers() {
    Fixture f(false);
    auto options=f.options();
    options.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,options,48000),"warp the source before promoting transients"))return;
    OpContext context{*f.store,f.store->db()};
    const auto map=[&] {
        const auto image=clip_edit::captureImage(context,7);
        const auto& bytes=image.at("children").at("audio_clips").front().at("warp_markers").get_binary();
        return audio::readWarpMap(std::span(reinterpret_cast<const std::byte*>(bytes.data()),bytes.size()),44100).markers;
    };
    const auto before=map();
    const std::array<std::uint64_t,7> onsets{0,11025,11025,22050,44099,44100,99999};
    const auto promotion=clip_edit::prepareWarpMarkersAtTransients(*f.store,7,onsets,48000);
    check(promotion.ok && promotion.requests.size()==1,"one captured edit promotes all interior transients");
    if(!apply(f,promotion,"promote cached file transients without reading PCM"))return;
    const auto after=map();
    check(after.size()==5 && after.front()==before.front() && after.back()==before.back() &&
          after[1]==WarpMarker{11025,q/2} && after[2]==WarpMarker{22050,q} && after[3].sourceFrame==44099,
          "transients become positions on the existing clock, with endpoints and duplicate frames deduplicated");
    History history(*f.store);
    check(history.undo().ok && map()==before && history.redo().ok && map()==after,
          "promoting transients restores captured Warp map bytes on Undo and Redo");
}
void warpFromHere() {
    Fixture f(false);
    auto warp=f.options();
    warp.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"seed a Warp From Here source"))return;
    for(const auto point:{WarpMarker{8820,q/2},WarpMarker{17640,3*q/2}})
        if(!apply(f,clip_edit::prepareWarpMarkerEdit(*f.store,7,clip_edit::WarpMarkerChange::Add,point,48000),
                  "seed an interior Warp marker"))return;
    OpContext context{*f.store,f.store->db()};
    const auto map=[&] {
        const auto image=clip_edit::captureImage(context,7);
        const auto& bytes=image.at("children").at("audio_clips").front().at("warp_markers").get_binary();
        return audio::readWarpMap(std::span(reinterpret_cast<const std::byte*>(bytes.data()),bytes.size()),44100).markers;
    };
    const auto before=map();
    if(before.size()!=4){check(false,"Warp From Here fixture has both interior anchors");return;}
    History markerHistory(*f.store);
    const auto inserted = markerHistory.nextUndo();
    check(inserted && inserted->label == "Insert Warp Marker(s)", "SC-527: inserting a Warp marker names the undo step");
    auto moved = before[1];
    ++moved.tick;
    if (!apply(f, clip_edit::prepareWarpMarkerEdit(*f.store, 7, clip_edit::WarpMarkerChange::Move, moved, 48000),
               "move the interior Warp marker")) return;
    const auto movedStep = markerHistory.nextUndo();
    check(movedStep && movedStep->label == "Move Warp Marker(s)", "SC-527: moving a Warp marker names the undo step");
    if (!markerHistory.undo().ok) { check(false, "restore the Warp marker before inferring the map"); return; }
    // The already-detected file onsets remain usable when the media goes offline.
    f.store->db().exec("UPDATE media_files SET rel_path='unavailable.wav',abs_path_hint=NULL,missing=1 WHERE id=8");
    const std::array<std::uint64_t,10> onsets{100,4410,14553,18963,23373,27783,32193,36603,41013,44100};
    audio::AutoWarpOptions analysis;
    const auto suffix=clip_edit::prepareWarpFromHere(*f.store,7,q,onsets,analysis,48000);
    check(suffix.ok && suffix.requests.size()==1,"cached transients stage one Warp From Here edit without media access");
    if(!apply(f,suffix,"commit the inferred right-side map"))return;
    const auto after=map();
    check(after.size()>=4 && after[0]==before[0] && after[1]==before[1] && after[2]==WarpMarker{13230,q} &&
          after.back().sourceFrame==before.back().sourceFrame && after.back().tick!=before.back().tick &&
          std::ranges::find(after,before[2].sourceFrame,&WarpMarker::sourceFrame)==after.end(),
          "the left anchors and the new boundary survive, with the previous right anchor removed");
    History history(*f.store);
    check(history.undo().ok && map()==before && history.redo().ok && map()==after,
          "Undo and Redo restore exact captured Warp From Here marker bytes");
    if(!history.undo().ok){check(false,"restore the original map for the Set BPM case");return;}
    check(!clip_edit::prepareWarpFromHere(*f.store,7,q,{},analysis,48000).ok && map()==before,
          "an inferred Warp From Here without cached transients leaves the map intact");
    analysis.sourceBpm=60;
    if(!apply(f,clip_edit::prepareWarpFromHere(*f.store,7,q,{},analysis,48000),
              "use the Set BPM with no detected transients"))return;
    const std::vector<WarpMarker> expected{before[0],before[1],{13230,q},{44100,17*q/10}};
    check(map()==expected,"the explicit BPM variant makes a straight suffix through the source endpoint");
}
void warpFromHereClampsBounds() {
    Fixture f(false);
    auto& db=f.store->db();
    auto warp=f.options();
    warp.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"seed looped clip for Warp From Here"))return;
    if(!apply(f,clip_edit::prepareBeatOrigin(*f.store,7,3*q/2,48000),"set 1.1.1 inside suffix"))return;
    {
        SQLite::Statement setLoop(db,"UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=?,fade_out_ticks=? WHERE id=7");
        setLoop.bind(1,2*q);setLoop.bind(2,q/2);setLoop.exec();
        SQLite::Statement setEnd(db,"INSERT OR REPLACE INTO clip_properties(clip_id,end_marker_ticks) VALUES(7,?)");
        setEnd.bind(1,2*q);setEnd.exec();
        SQLite::Statement setFade(db,"INSERT OR REPLACE INTO clip_warp_fade_domains(clip_id,out_begin_ticks,out_end_ticks) VALUES(7,?,?)");
        setFade.bind(1,3*q/2);setFade.bind(2,2*q);setFade.exec();
    }
    const auto before=digestProject(*f.store).text;
    audio::AutoWarpOptions analysis;
    analysis.sourceBpm=60;
    if(!apply(f,clip_edit::prepareWarpFromHere(*f.store,7,q,{},analysis,48000),
              "shrink Warp suffix via Warp From Here Set BPM"))return;
    const auto newEnd=3*q/2;
    check(db.execAndGet("SELECT loop_len_ticks FROM clips WHERE id=7").getInt64()==newEnd &&
          db.execAndGet("SELECT fade_out_ticks FROM clips WHERE id=7").getInt64()==q/2 &&
          db.execAndGet("SELECT end_marker_ticks FROM clip_properties WHERE clip_id=7").getInt64()==newEnd &&
          db.execAndGet("SELECT out_begin_ticks FROM clip_warp_fade_domains WHERE clip_id=7").getInt64()==3*q/2 &&
          db.execAndGet("SELECT out_end_ticks FROM clip_warp_fade_domains WHERE clip_id=7").getInt64()==2*q &&
          db.execAndGet("SELECT origin_ticks FROM clip_beat_origins WHERE clip_id=7").getInt64()==5*q/4,
          "shrinking Warp From Here clamps loop and end marker, remaps 1.1.1 and keeps a looped clip's unrolled fade");
    Session session;
    session.graph().setFadeFrames(0);
    check(session.load(*f.store,{},{2,48000,256}) && session.clips() &&
          !session.clips()->clipUnavailable(7) && session.problems().empty() &&
          session.exportBlockingProblems().empty(),
          "shrunk looped clip remains playable and exportable without out-of-window error");
    const auto after=digestProject(*f.store).text;
    History history(*f.store);
    check(history.undo().ok && digestProject(*f.store).text==before &&
          history.redo().ok && digestProject(*f.store).text==after,
          "Undo and Redo restore exact Warp From Here bounds and beat origin");
    // On a non-looped clip, playback ends at newEnd so a fade starting at or past newEnd is cleared.
    if(!history.undo().ok)return;
    db.exec("UPDATE clips SET loop_enabled=0 WHERE id=7");
    if(!apply(f,clip_edit::prepareWarpFromHere(*f.store,7,q,{},analysis,48000),
              "shrink non-looped Warp suffix via Warp From Here Set BPM"))return;
    check(db.execAndGet("SELECT fade_out_ticks FROM clips WHERE id=7").getInt64()==0 &&
          db.execAndGet("SELECT out_begin_ticks IS NULL AND out_end_ticks IS NULL FROM clip_warp_fade_domains WHERE clip_id=7").getInt()!=0,
          "shrinking a non-looped clip clears a fade domain that starts at or past the new End");
}
void warpFromHerePreservesLoopedFadeAndSplitOffset() {
    // 1. Multi-repeat looped clip: fade-out straddling newEnd must not silence the loop tail.
    {
        Fixture f(false);
        auto& db=f.store->db();
        db.exec("DELETE FROM clips WHERE id=7");
        const auto exactWav=f.temporary.path()/"exact-beats.wav";
        std::vector<float> input(44100,0.0f);
        for(std::size_t beat=0;beat<4;++beat)input[11025*beat]=1.0f;
        {audio::WavWriter writer(exactWav,44100,1,audio::WavFormat::Float32);writer.write(input.data(),static_cast<std::uint32_t>(input.size()));writer.close();}
        clip_edit::ImportOptions imp;imp.copyIn=false;imp.source=exactWav;imp.track=1;imp.clipId=17;imp.mediaId=18;imp.at={0,q};
        auto imported=clip_edit::prepareImportAudio(*f.store,imp,48000);
        const bool importedOk=imported.edit.ok && clip_edit::commitMaterial(*f.store,imported).ok;
        check(importedOk,"import exact 1-second audible clip for looped fade check");
        if(!importedOk)return;
        auto warp=f.options();
        warp.analysis.sourceBpm=120;
        if(!apply(f,clip_edit::prepareSetWarp(*f.store,17,warp,48000),"warp clip for looped fade check"))return;
        SQLite::Statement setLoop(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,"
                                     "loop_len_ticks=?,fade_out_ticks=? WHERE id=17");
        setLoop.bind(1,4*q);setLoop.bind(2,2*q);setLoop.bind(3,3*q);setLoop.exec();
        SQLite::Statement setFade(db,"INSERT OR REPLACE INTO clip_warp_fade_domains(clip_id,out_begin_ticks,out_end_ticks) VALUES(17,?,?)");
        setFade.bind(1,q);setFade.bind(2,4*q);setFade.exec();
        const auto before=digestProject(*f.store).text;
        audio::AutoWarpOptions analysis;
        analysis.sourceBpm=60;
        if(!apply(f,clip_edit::prepareWarpFromHere(*f.store,17,q,{},analysis,48000),
                  "shrink looped clip whose fade-out straddles newEnd"))return;
        check(db.execAndGet("SELECT loop_len_ticks FROM clips WHERE id=17").getInt64()==3*q/2 &&
              db.execAndGet("SELECT out_begin_ticks FROM clip_warp_fade_domains WHERE clip_id=17").getInt64()==q &&
              db.execAndGet("SELECT out_end_ticks FROM clip_warp_fade_domains WHERE clip_id=17").getInt64()==4*q,
              "Warp From Here keeps a looped clip's unrolled fade-out domain past newEnd");
        const auto heard=render(f);
        // Clip starts at pos_ticks=q (24000 frames); newEnd=3*q/2 lands at 60000 frames.
        // The second loop repetition begins at 60000 with an impulse and must stay audible.
        const auto peakAfter=std::max_element(heard.begin()+60000,heard.begin()+96000,[](float a,float b){return std::abs(a)<std::abs(b);});
        check(peakAfter!=heard.end() && std::abs(*peakAfter)>0.05f,
              "looped clip remains audible after newEnd instead of being silenced by a clamped fade-out");
        History history(*f.store);
        check(history.undo().ok && digestProject(*f.store).text==before,
              "Undo restores the looped clip and its fade-out domain");
    }
    // 2. Split-repeat looped clip: unrolled content_offset_ticks folds to its loop phase and shifts fades.
    {
        Fixture f(false);
        auto& db=f.store->db();
        auto warp=f.options();
        warp.analysis.sourceBpm=120;
        if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"warp clip before splitting a loop repeat"))return;
        SQLite::Statement setLoop(db,"UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,"
                                     "loop_len_ticks=?,fade_out_ticks=? WHERE id=7");
        setLoop.bind(1,4*q);setLoop.bind(2,2*q);setLoop.bind(3,q/2);setLoop.exec();
        SQLite::Statement setFade(db,"INSERT OR REPLACE INTO clip_warp_fade_domains(clip_id,out_begin_ticks,out_end_ticks) VALUES(7,?,?)");
        setFade.bind(1,7*q/2);setFade.bind(2,4*q);setFade.exec();
        // Clip 7 sits at [q, 5*q]. Splitting at 7*q/2 gives clip 11 an unrolled offset of 5*q/2 (phase q/2).
        if(!apply(f,clip_edit::prepareSplit(*f.store,7,11,{0,7*q/2},48000),"split looped clip inside its second repeat"))return;
        check(db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=11").getInt64()==5*q/2,
              "splitting a looped audio clip stores an unrolled offset past oldEnd");
        const auto before=digestProject(*f.store).text;
        audio::AutoWarpOptions analysis;
        analysis.sourceBpm=60;
        if(!apply(f,clip_edit::prepareWarpFromHere(*f.store,11,q,{},analysis,48000),
                  "Warp From Here on split-repeat looped clip"))return;
        check(db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=11").getInt64()==q/2 &&
              db.execAndGet("SELECT loop_len_ticks FROM clips WHERE id=11").getInt64()==3*q/2 &&
              db.execAndGet("SELECT out_begin_ticks FROM clip_warp_fade_domains WHERE clip_id=11").getInt64()==3*q/2 &&
              db.execAndGet("SELECT out_end_ticks FROM clip_warp_fade_domains WHERE clip_id=11").getInt64()==2*q,
              "split-repeat offset folds to its pre-anchor loop phase q/2 and shifts the fade-out domain with it");
        Session session;
        check(session.load(*f.store,{},{2,48000,256}) && session.clips() &&
              !session.clips()->clipUnavailable(11) && session.problems().empty(),
              "shrunk split-repeat looped clip stays playable");
        const auto after=digestProject(*f.store).text;
        History history(*f.store);
        check(history.undo().ok && digestProject(*f.store).text==before &&
              history.redo().ok && digestProject(*f.store).text==after,
              "Undo and Redo restore the split-repeat offset and fade domain exactly");
    }
}
void warpFromHereMovesLateStart() {
    Fixture f(false);
    auto warp=f.options();
    warp.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"seed late loop for Warp From Here"))return;
    auto& db=f.store->db();
    SQLite::Statement late(db,"UPDATE clips SET content_offset_ticks=?,loop_enabled=1,"
                              "loop_start_ticks=?,loop_len_ticks=? WHERE id=7");
    late.bind(1,7*q/4);late.bind(2,7*q/4);late.bind(3,q/4);late.exec();
    const auto before=digestProject(*f.store).text;
    audio::AutoWarpOptions analysis;
    analysis.sourceBpm=60;
    if(!apply(f,clip_edit::prepareWarpFromHere(*f.store,7,q,{},analysis,48000),
              "shorten the suffix past both Start and loop start"))return;
    const auto offset=db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=7").getInt64();
    const auto start=db.execAndGet("SELECT loop_start_ticks FROM clips WHERE id=7").getInt64();
    const auto length=db.execAndGet("SELECT loop_len_ticks FROM clips WHERE id=7").getInt64();
    // 7/4 beats at 120 BPM lands at source frame 38587.5, rounded to 38588.
    constexpr auto expected=q+(16538*q+22050)/44100;
    check(offset==start && start==expected && length==3*q/2-expected,
          "late loop and Start stay together inside the shortened suffix");
    Session session;
    check(session.load(*f.store,{},{2,48000,256}) && session.clips() &&
          !session.clips()->clipUnavailable(7) && session.exportBlockingProblems().empty(),
          "the shortened late loop retains a playable sample span");
    const auto after=digestProject(*f.store).text;
    History history(*f.store);
    check(history.undo().ok && digestProject(*f.store).text==before &&
          history.redo().ok && digestProject(*f.store).text==after,
          "late Start and loop survive Undo and Redo");
}
void warpFromHereClampsSubFrameLoop() {
    const auto exercise=[](std::int64_t start,std::int64_t length,double bpm,std::int64_t expectedLength,
                           bool fast,bool moveOffset,const char* label) {
        Fixture f(false);
        auto warp=f.options();
        warp.analysis.sourceBpm=120;
        if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),label))return;
        auto& db=f.store->db();
        if(fast)db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),("+std::to_string(q)+
                        ",300),("+std::to_string(3*q/2)+",120)");
        SQLite::Statement setLoop(db,"UPDATE clips SET pos_ticks=0,content_offset_ticks=?,loop_enabled=1,"
                                     "loop_start_ticks=?,loop_len_ticks=? WHERE id=7");
        setLoop.bind(1,moveOffset?start:0);setLoop.bind(2,start);setLoop.bind(3,length);setLoop.exec();
        const auto playable=[&] {
            auto session=std::make_unique<Session>();
            return session->load(*f.store,{},{2,48000,256}) && session->clips() &&
                   !session->clips()->clipUnavailable(7) && session->problems().empty() &&
                   session->exportBlockingProblems().empty();
        };
        check(playable(),"the original loop is playable before shortening the map");
        const auto before=digestProject(*f.store).text;
        audio::AutoWarpOptions analysis;
        analysis.sourceBpm=bpm;
        if(!apply(f,clip_edit::prepareWarpFromHere(*f.store,7,q,{},analysis,48000),label))return;
        check(db.execAndGet("SELECT loop_start_ticks FROM clips WHERE id=7").getInt64()==q &&
              db.execAndGet("SELECT loop_len_ticks FROM clips WHERE id=7").getInt64()==expectedLength &&
              db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=7").getInt64()==(moveOffset?q:0),label);
        check(playable(),"shortening the map keeps a playable and exportable loop");
        const auto after=digestProject(*f.store).text;
        History history(*f.store);
        check(history.undo().ok && digestProject(*f.store).text==before &&
              history.redo().ok && digestProject(*f.store).text==after && playable(),
              "Undo and Redo restore the exact loop state and playback");
    };
    exercise(3*q/2-5,q/2,60,q/2,false,false,"loop just inside the new End rounds to End");
    exercise(3*q/2-5,q/2,60,q/2,false,true,"clip Start and loop both round to End");
    // At 120 BPM, 300 ticks span 1.25 output frames. Mapping the last
    // source frame into a 30 BPM suffix leaves less than half a frame.
    exercise(2*q-300,300,30,300,false,false,"remapped late loop rounds to End");
    // At the fallback point 300 BPM puts the first sample boundary at tick 301.
    exercise(2*q-300,300,30,301,true,false,"fast fallback keeps the shortest playable loop");
}
void warpWholeSampleAsLoop() {
    Fixture f(false);
    auto warp=f.options();
    warp.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"seed a whole-sample loop source"))return;
    OpContext context{*f.store,f.store->db()};
    const auto before=clip_edit::captureImage(context,7);
    f.store->db().exec("UPDATE media_files SET rel_path='unavailable.wav',abs_path_hint=NULL,missing=1 WHERE id=8");
    constexpr auto length=6*q;
    check(!clip_edit::prepareWarpAsLoop(*f.store,7,clip_edit::WarpLoopSelection{q,q},length,48000).ok &&
          clip_edit::captureImage(context,7)==before,"an empty selection refuses without changing the clip");
    const auto loop=clip_edit::prepareWarpAsLoop(*f.store,7,std::nullopt,length,48000);
    check(loop.ok && loop.requests.size()==1,"the captured map alone prepares a two-bar loop in three-quarter time");
    if(!apply(f,loop,"commit Warp Sample as Loop"))return;
    const auto after=clip_edit::captureImage(context,7);
    const auto& row=after.at("row");
    const auto& bytes=after.at("children").at("audio_clips").front().at("warp_markers").get_binary();
    const auto map=audio::readWarpMap(std::span(reinterpret_cast<const std::byte*>(bytes.data()),bytes.size()),44100);
    check(map && map.markers==std::vector<WarpMarker>{{0,0},{44100,length}} && row.at("loop_enabled")==1 &&
          row.at("loop_start_ticks")==0 && row.at("loop_len_ticks")==length && row.at("content_offset_ticks")==0 &&
          row.at("pos_ticks")==before.at("row").at("pos_ticks") && row.at("length_ticks")==before.at("row").at("length_ticks"),
          "the full sample fits the requested loop while its Arrangement position and length are retained");
    History history(*f.store);
    check(history.undo().ok && clip_edit::captureImage(context,7)==before &&
          history.redo().ok && clip_edit::captureImage(context,7)==after,
          "Undo and Redo restore both captured map and loop state");
}
void warpAsLoopClearsExpiredSplitFade() {
    Fixture f(false);
    auto& db=f.store->db();
    auto warp=f.options();
    warp.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"warp clip before adding fade-in and splitting"))return;
    OpRequest fade;
    fade.opType="clip.setFades";
    fade.payload={{"id",7},{"in",{{"ticks",q/2}}}};
    check(OpJournal(*f.store).commit(fade).ok,"add a fade-in before splitting the warped clip");
    if(!apply(f,clip_edit::prepareSplit(*f.store,7,11,{0,2*q},48000),"split past the fade-in"))return;
    check(db.execAndGet("SELECT content_offset_ticks FROM clips WHERE id=11").getInt64()==q &&
          db.execAndGet("SELECT fade_in_ticks FROM clips WHERE id=11").getInt64()==0,
          "split piece starts at source tick q with zero visible fade-in");
    {
        SQLite::Statement dom(db,"SELECT in_begin_ticks,in_end_ticks FROM clip_warp_fade_domains WHERE clip_id=11");
        check(dom.executeStep() && dom.getColumn(0).getInt64()==0 && dom.getColumn(1).getInt64()==q/2,
              "split piece retains the expired fade-in domain from before the cut");
    }
    const auto before=digestProject(*f.store).text;
    const auto loop=clip_edit::prepareWarpAsLoop(*f.store,11,std::nullopt,4*q,48000);
    check(loop.ok,loop.ok?"Warp Sample as Loop accepts a split clip whose retained fade-in already ended":loop.error.c_str());
    if(!loop.ok || !apply(f,loop,"commit Warp Sample as Loop on split piece"))return;
    check(db.execAndGet("SELECT loop_enabled=1 AND loop_start_ticks=0 AND content_offset_ticks=0 FROM clips WHERE id=11").getInt()==1 &&
          db.execAndGet("SELECT loop_len_ticks FROM clips WHERE id=11").getInt64()==4*q &&
          db.execAndGet("SELECT in_begin_ticks IS NULL AND in_end_ticks IS NULL FROM clip_warp_fade_domains WHERE clip_id=11").getInt()!=0,
          "Warp Sample as Loop clears the expired fade-in domain and creates the loop cleanly");
    const auto after=digestProject(*f.store).text;
    History history(*f.store);
    check(history.undo().ok && digestProject(*f.store).text==before &&
          history.redo().ok && digestProject(*f.store).text==after,
          "Undo and Redo restore the split piece and its retained fade domain");

    // A live fade-in that is still active past content_offset_ticks must still be refused.
    if(!history.undo().ok)return;
    {
        SQLite::Statement live(db,"UPDATE clip_warp_fade_domains SET in_begin_ticks=0,in_end_ticks=? WHERE clip_id=11");
        live.bind(1,3*q/2);
        live.exec();
    }
    check(!clip_edit::prepareWarpAsLoop(*f.store,11,std::nullopt,4*q,48000).ok,
          "Warp Sample as Loop still refuses when a live fade-in would shift before source start");
}
// 1.1.1 stays on its sound when an edit rescales the source map.
void beatOriginFollowsTheMap() {
    Fixture f;auto& db=f.store->db();History history(*f.store);
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,f.options(),48000),"warp a clip for its beat origin"))return;
    if(!apply(f,clip_edit::prepareBeatOrigin(*f.store,7,q,48000),"set 1.1.1 on the second beat"))return;
    const auto origin=[&]{return db.execAndGet("SELECT origin_ticks FROM clip_beat_origins WHERE clip_id=7").getInt64();};
    const auto follows=[&](const clip_edit::PreparedEdit& edit,std::int64_t expected,const char* label) {
        const auto before=origin();
        if(!apply(f,edit,label))return;
        const auto after=origin();
        check(after==expected,label);
        check(history.undo().ok && origin()==before && history.redo().ok && origin()==after,
              "Undo and Redo carry the beat origin with the map");
    };
    const auto tempo=[&](double bpm){auto o=f.options();o.analysis.sourceBpm=bpm;return clip_edit::prepareSetWarp(*f.store,7,o,48000);};
    follows(tempo(480),2*q,"doubling the source tempo keeps 1.1.1 on its sound");
    follows(tempo(240),q,"halving it again brings 1.1.1 back");
    const auto position=db.execAndGet("SELECT pos_ticks FROM clips WHERE id=7").getInt64();
    const auto length=db.execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64();
    follows(clip_edit::prepareStretchWarpedClip(*f.store,7,position,2*length,48000),2*q,
            "stretching the clip by its edge keeps 1.1.1 on its sound");
    follows(clip_edit::prepareWarpAsLoop(*f.store,7,clip_edit::WarpLoopSelection{0,4*q},2*q,48000),q,
            "Warp Selection as Loop scales a 1.1.1 inside it");
    follows(clip_edit::prepareWarpAsLoop(*f.store,7,clip_edit::WarpLoopSelection{0,q/2},q,48000),q+q/2,
            "Warp Selection as Loop shifts a 1.1.1 behind it");
}
// 1.1.1 stays on its sound (its source frame) through every edit that rewrites
// the map under it: Warp marker edits, Commit Groove, Warp From Here, Reverse,
// a fresh Auto-Warp and Write Fades into Audio. Each edit is one Undo step.
struct OriginProbe {
    Fixture& f;History history{*f.store};
    std::vector<WarpMarker> map() {
        SQLite::Statement row(f.store->db(),"SELECT warp_markers,src_len_frames FROM audio_clips WHERE clip_id=7");
        if(!row.executeStep() || row.getColumn(0).isNull())return {};
        const auto bytes=row.getColumn(0);
        auto read=audio::readWarpMap(std::span(static_cast<const std::byte*>(bytes.getBlob()),static_cast<std::size_t>(bytes.getBytes())),
                                     static_cast<std::uint64_t>(row.getColumn(1).getInt64()));
        return read?read.markers:std::vector<WarpMarker>{};
    }
    // -1 when the clip has no 1.1.1 row.
    std::int64_t origin() {
        SQLite::Statement row(f.store->db(),"SELECT origin_ticks FROM clip_beat_origins WHERE clip_id=7");
        return row.executeStep()?row.getColumn(0).getInt64():-1;
    }
    bool reversed(){return f.store->db().execAndGet("SELECT reverse FROM audio_clips WHERE clip_id=7").getInt()!=0;}
    // The source frame a clip tick plays, by the test's own interpolation.
    static double frameOf(const std::vector<WarpMarker>& markers,std::int64_t tick,bool reverse) {
        double at=static_cast<double>(reverse?markers.back().tick-tick:tick);
        for(std::size_t i=1;i<markers.size();++i)
            if(at<=static_cast<double>(markers[i].tick)) {
                const auto& a=markers[i-1];const auto& b=markers[i];
                return static_cast<double>(a.sourceFrame)+(at-static_cast<double>(a.tick))*
                       static_cast<double>(b.sourceFrame-a.sourceFrame)/static_cast<double>(b.tick-a.tick);
            }
        return static_cast<double>(markers.back().sourceFrame);
    }
    double heard(){return frameOf(map(),origin(),reversed());}
    // Applies the edit; 1.1.1 must play the same frame after it, and Undo and Redo must carry both.
    void stays(const clip_edit::PreparedEdit& edit,const std::string& label,bool mustMove=true) {
        const auto beforeMap=map();const auto beforeOrigin=origin();const auto frame=heard();
        if(!apply(f,edit,label.c_str()))return;
        const auto afterMap=map();const auto afterOrigin=origin();
        check(afterMap!=beforeMap,(label+": the edit rewrites the map").c_str());
        if(mustMove)check(afterOrigin!=beforeOrigin,(label+": the rewritten map moves the sound under 1.1.1").c_str());
        const auto now=heard();
        if(std::abs(now-frame)>=0.01)std::printf("%s: 1.1.1 %lld -> %lld, frame %.3f -> %.3f\n",label.c_str(),
            static_cast<long long>(beforeOrigin),static_cast<long long>(afterOrigin),frame,now);
        check(std::abs(now-frame)<0.01 && afterOrigin>=0 && afterOrigin<afterMap.back().tick,(label+": 1.1.1 stays on its sound").c_str());
        check(history.undo().ok && map()==beforeMap && origin()==beforeOrigin,(label+": Undo puts the map and 1.1.1 back").c_str());
        check(history.redo().ok && map()==afterMap && origin()==afterOrigin,(label+": Redo repeats both").c_str());
    }
};
void beatOriginStaysOnItsSound() {
    Fixture f(false);auto& db=f.store->db();OriginProbe probe{f};
    auto warp=f.options();warp.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"warp the clip at 120 BPM"))return;
    const auto marker=[&](clip_edit::WarpMarkerChange change,WarpMarker at){return clip_edit::prepareWarpMarkerEdit(*f.store,7,change,at,48000);};
    for(const auto at:{WarpMarker{11025,q/2},WarpMarker{22050,q},WarpMarker{33075,3*q/2}})
        if(!apply(f,marker(clip_edit::WarpMarkerChange::Add,at),"seed an interior Warp marker on the line"))return;
    if(!apply(f,clip_edit::prepareBeatOrigin(*f.store,7,3*q/4,48000),"set 1.1.1 between two markers"))return;

    probe.stays(marker(clip_edit::WarpMarkerChange::Move,{22050,q+q/4}),"moving the Warp marker after 1.1.1");
    probe.stays(marker(clip_edit::WarpMarkerChange::Add,{13000,11*q/16}),"inserting a Warp marker off the line before 1.1.1");
    probe.stays(marker(clip_edit::WarpMarkerChange::Remove,{13000,0}),"deleting that Warp marker");
    const std::array<std::uint64_t,3> onsets{5000,16000,40000};
    probe.stays(clip_edit::prepareWarpMarkersAtTransients(*f.store,7,onsets,48000),"adding Warp markers at transients",false);
    check(db.execAndGet("SELECT origin_ticks FROM clip_beat_origins WHERE clip_id=7").getInt64()!=0,"1.1.1 is still set");

    // Warp From Here, each variant, from the marker before 1.1.1.
    audio::AutoWarpOptions straight;straight.sourceBpm=60;
    probe.stays(clip_edit::prepareWarpFromHere(*f.store,7,q/2,{},straight,48000),"Warp 60 BPM From Here");
    if(!probe.history.undo().ok){check(false,"undo Warp 60 BPM From Here");return;}
    const std::array<std::uint64_t,10> beats{100,4410,14553,18963,23373,27783,32193,36603,41013,44100};
    for(const bool changes:{true,false}) {
        audio::AutoWarpOptions inferred;inferred.detectTempoChanges=changes;
        const auto edit=clip_edit::prepareWarpFromHere(*f.store,7,q/2,beats,inferred,48000);
        probe.stays(edit,changes?"Warp From Here":"Warp From Here (Straight)");
        if(edit.ok && !probe.history.undo().ok){check(false,"undo Warp From Here");return;}
    }
    // Warp From Here leaves the music before its point alone: a 1.1.1 at or
    // before the point keeps its tick, even where the new anchor is rounded
    // to a whole source frame, so Quantize after Warp From Here at 1.1.1 has
    // nothing to move.
    {
        Fixture g(false);OriginProbe kept{g};
        if(!apply(g,clip_edit::prepareSetWarp(*g.store,7,warp,48000),"warp a second clip at 120 BPM"))return;
        for(const auto at:{WarpMarker{11025,q/2},WarpMarker{22050,q},WarpMarker{33075,3*q/2}})
            if(!apply(g,clip_edit::prepareWarpMarkerEdit(*g.store,7,clip_edit::WarpMarkerChange::Add,at,48000),
                      "seed an interior Warp marker on the second clip"))return;
        if(!apply(g,clip_edit::prepareBeatOrigin(*g.store,7,q/4,48000),"set 1.1.1 before the Warp From Here points"))return;
        const auto origin=kept.origin();
        for(const auto& [from,where]:{std::pair{q/2,"on a marker"},std::pair{3*q/8,"between markers"},std::pair{q/4,"at 1.1.1"}}) {
            const auto label=std::string("Warp 60 BPM From Here ")+where;
            if(!apply(g,clip_edit::prepareWarpFromHere(*g.store,7,from,{},straight,48000),label.c_str()))return;
            if(kept.origin()!=origin)std::printf("%s: 1.1.1 %lld -> %lld\n",label.c_str(),
                static_cast<long long>(origin),static_cast<long long>(kept.origin()));
            check(kept.origin()==origin,(label+": a 1.1.1 at or before the point keeps its tick").c_str());
            if(from==q/4) {
                const auto quantize=clip_edit::prepareQuantizeWarpMarkers(*g.store,7,q/4,48000,{});
                check(quantize.ok && quantize.requests.empty(),"Quantize after Warp From Here at 1.1.1 has nothing to move");
            }
            if(!kept.history.undo().ok || kept.origin()!=origin){check(false,"undo Warp From Here on the second clip");return;}
        }
    }
    // The probe that found the gap: 1.1.1 near the end, and Warp From Here
    // shortens the map to end before it.
    if(!apply(f,clip_edit::prepareBeatOrigin(*f.store,7,7*q/4,48000),"set 1.1.1 near the end of the sample"))return;
    probe.stays(clip_edit::prepareWarpFromHere(*f.store,7,q/2,{},straight,48000),"Warp From Here that ends before the old 1.1.1");
    check(probe.origin()<probe.map().back().tick,"1.1.1 is inside the shortened map");
    if(!probe.history.undo().ok || !probe.history.undo().ok){check(false,"go back to 1.1.1 between two markers");return;}

    // Commit Groove moves the interior markers to the groove's timing.
    test::applyGrooves(db);
    OpRequest add;add.opType="groove.set";add.payload=groove::edit(1,groove::swings().at(-5));
    if(!OpJournal(*f.store).commit(add).ok){check(false,"add a groove");return;}
    db.exec("INSERT INTO clip_grooves VALUES(7,1)");
    probe.stays(clip_edit::prepareCommitGroove(*f.store,7,48000),"Commit Groove");
    if(!probe.history.undo().ok){check(false,"undo Commit Groove");return;}
    db.exec("DELETE FROM clip_grooves");

    // Reverse plays the map from its end; 1.1.1 counts in the clip's direction.
    const auto start=digestProject(*f.store).text;
    const std::array<std::int64_t,1> clip{7};
    {
        const auto beforeOrigin=probe.origin();const auto frame=probe.heard();
        if(apply(f,clip_edit::prepareReverse(*f.store,clip,std::nullopt,48000),"reverse the warped clip")) {
            const auto afterOrigin=probe.origin();
            check(probe.reversed() && afterOrigin==probe.map().back().tick-beforeOrigin && std::abs(probe.heard()-frame)<0.01,
                  "Reverse keeps 1.1.1 on its sound, counted from the other end");
            check(probe.history.undo().ok && probe.origin()==beforeOrigin && !probe.reversed() &&
                  probe.history.redo().ok && probe.origin()==afterOrigin && probe.reversed(),
                  "Undo and Redo of Reverse carry 1.1.1");
            probe.stays(marker(clip_edit::WarpMarkerChange::Move,{22050,q+q/8}),"moving a Warp marker of the reversed clip");
            // Warp From Here rewrites the map after the point; a reversed clip counts 1.1.1 from the other end.
            probe.stays(clip_edit::prepareWarpFromHere(*f.store,7,q/2,{},straight,48000),"Warp From Here on the reversed clip");
            if(!apply(f,clip_edit::prepareReverse(*f.store,clip,std::nullopt,48000),"reverse the clip back"))return;
            check(!probe.reversed() && std::abs(probe.heard()-frame)<0.01,"reversing back brings 1.1.1 to the same sound");
            for(int step=0;step<4;++step)
                if(!probe.history.undo().ok){check(false,"undo the reverses");return;}
        }
    }
    check(digestProject(*f.store).text==start,"after the Undo steps the song is as it was before Reverse");

    // Split keeps the one map in both pieces, so both keep 1.1.1.
    if(apply(f,clip_edit::prepareSplit(*f.store,7,11,{0,2*q},48000),"split the warped clip")) {
        check(db.execAndGet("SELECT count(*) FROM clip_beat_origins WHERE clip_id IN (7,11) AND origin_ticks="+std::to_string(probe.origin())).getInt()==2 &&
              db.execAndGet("SELECT count(DISTINCT warp_markers) FROM audio_clips WHERE clip_id IN (7,11)").getInt()==1,
              "Split gives both pieces the same map and 1.1.1");
        if(!probe.history.undo().ok){check(false,"undo Split");return;}
    }

    // Crop cuts a new sample from the kept range and its part of the map.
    {
        const auto frame=probe.heard();
        const auto cropFirst=db.execAndGet("SELECT pos_ticks FROM clips WHERE id=7").getInt64()+q/2;
        auto crop=clip_edit::prepareAudioCrop(*f.store,7,std::pair{cropFirst,cropFirst+q});
        const auto cropped=clip_edit::commitMaterial(*f.store,crop);
        if(!cropped.ok)std::printf("crop: %s %s\n",crop.edit.error.c_str(),cropped.error.c_str());
        check(cropped.ok,"crop the warped clip around 1.1.1");
        // The kept range starts half a beat, 11025 frames, into the source.
        check(cropped.ok && std::abs(probe.heard()+11025-frame)<1,"Crop keeps 1.1.1 on its sound inside the kept range");
        if(cropped.ok && !probe.history.undo().ok){check(false,"undo Crop");return;}
    }

    // Write Fades into Audio renders a new sample without a map: 1.1.1 names no sound in it.
    OpRequest fades;fades.opType="clip.setFades";fades.payload={{"id",7},{"in",{{"ticks",q/8}}}};
    if(!OpJournal(*f.store).commit(fades).ok){check(false,"give the warped clip a fade");return;}
    clip_edit::WriteFadesOptions flatten;flatten.clipId=7;flatten.mediaId=30;flatten.importedUtc=100;flatten.flattenAtSampleRate=48000;
    auto written=clip_edit::prepareWriteFadesIntoAudio(*f.store,flatten);
    const auto beforeFlatten=probe.origin();
    const auto committed=clip_edit::commitMaterial(*f.store,written);
    if(!committed.ok)std::printf("flatten: %s %s\n",written.edit.error.c_str(),committed.error.c_str());
    check(committed.ok && probe.map().empty() && probe.origin()==-1,"Write Fades into Audio takes 1.1.1 away with the map");
    check(probe.history.undo().ok && probe.origin()==beforeFlatten && !probe.map().empty() &&
          probe.history.redo().ok && probe.origin()==-1,"Undo brings 1.1.1 back with the map, Redo takes both away");
    if(!probe.history.undo().ok || !probe.history.undo().ok){check(false,"undo the flatten and the fade");return;}

    // Replacing the sample of an unwarped clip with one of another length
    // drops the map. A fresh Auto-Warp then drops the 1.1.1 left from it.
    auto off=warp;off.enabled=false;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,off,48000),"turn Warp off"))return;
    const auto file=f.temporary.path()/"longer.wav";
    {std::vector<float> samples(66150,0.f);audio::WavWriter writer(file,44100,1,audio::WavFormat::Float32);writer.write(samples.data(),66150);writer.close();}
    OpRequest imported;
    const auto longer=media::prepareImport(*f.store,file,19,1,imported);
    if(!longer.ok || !longer.audio){check(false,"stage a longer sample");return;}
    if(!apply(f,clip_edit::prepareSetSource(*f.store,7,longer.mediaId,longer.audio->frames,longer.audio->sampleRate,std::move(imported)),
              "replace the unwarped clip's sample with a longer one"))return;
    check(probe.map().empty() && probe.origin()>0,"the replacement drops the map and leaves the old 1.1.1");
    const auto stale=probe.origin();
    if(apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"warp the new sample afresh")) {
        check(!probe.map().empty() && probe.origin()==-1,"a fresh Auto-Warp drops the 1.1.1 of a map that is gone");
        check(probe.history.undo().ok && probe.origin()==stale && probe.history.redo().ok && probe.origin()==-1,
              "Undo and Redo of the fresh Auto-Warp carry the 1.1.1 row");
    }
}
// Quantize Audio counts its grid from 1.1.1, so 1.1.1 keeps its tick:
// a second Quantize changes nothing.
void quantizeKeepsItsGrid() {
    Fixture f(false);OriginProbe probe{f};
    auto warp=f.options();warp.analysis.sourceBpm=120;
    if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,warp,48000),"warp the clip for Quantize"))return;
    for(const auto at:{WarpMarker{11025,q/2+q/10},WarpMarker{22050,q+q/7},WarpMarker{33075,3*q/2-q/9}})
        if(!apply(f,clip_edit::prepareWarpMarkerEdit(*f.store,7,clip_edit::WarpMarkerChange::Add,at,48000),"seed an off-grid Warp marker"))return;
    if(!apply(f,clip_edit::prepareBeatOrigin(*f.store,7,3*q/4+q/13,48000),"set 1.1.1 off the markers"))return;
    const auto origin=probe.origin();
    if(!apply(f,clip_edit::prepareQuantizeWarpMarkers(*f.store,7,q/8,48000,{}),"quantize the markers to 32nds"))return;
    const auto once=probe.map();
    check(probe.origin()==origin,"Quantize keeps the tick its grid counts from");
    const auto again=clip_edit::prepareQuantizeWarpMarkers(*f.store,7,q/8,48000,{});
    check(again.ok && again.requests.empty(),"a second Quantize has nothing to move");
}
void modesAndGuards() {
    Fixture f;auto& db=f.store->db();
    for(const auto mode:{audio::WarpMode::Beats,audio::WarpMode::Tones,audio::WarpMode::Texture,audio::WarpMode::RePitch,audio::WarpMode::Complex,audio::WarpMode::ComplexPro}) {
        auto options=f.options();options.mode=mode;
        if(!apply(f,clip_edit::prepareSetWarp(*f.store,7,options,48000),"capture any of the six Warp mode selections"))return;
        check(db.execAndGet("SELECT warp_mode FROM audio_clips").getString()==audio::warpModeName(mode) && History(*f.store).undo().ok,"selected mode is captured and its change undoes");
    }
    check(!clip_edit::prepareSetWarp(*f.store,999,f.options(),48000).ok,"missing clip refuses");
    db.exec("UPDATE clips SET loop_enabled=1,loop_len_ticks=5765760");check(!clip_edit::prepareSetWarp(*f.store,7,f.options(),48000).ok,"source loop refuses the clean-import producer");db.exec("UPDATE clips SET loop_enabled=0");
}
void futureMapRefusesRewrite() {
    Fixture f;auto markers=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{45334,4*q}},45334);
    StreamHeader header{};std::memcpy(&header,markers.bytes.data(),sizeof header);header.version=2;std::memcpy(markers.bytes.data(),&header,sizeof header);
    {SQLite::Statement write(f.store->db(),"UPDATE audio_clips SET warp_markers=?");write.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size()));write.exec();}
    const auto before=digestProject(*f.store).text;
    check(!clip_edit::prepareSetWarp(*f.store,7,f.options(),48000).ok && digestProject(*f.store).text==before,"Auto-Warp refuses to rewrite unknown future marker fields instead of discarding them");
}
void cancellationAndCaptureGuards() {
    Fixture f;const auto original=digestProject(*f.store).text;std::stop_source stop;auto options=f.options();options.stop=stop.get_token();
    auto pending=clip_edit::prepareSetWarp(*f.store,7,options,48000);stop.request_stop();
    check(pending.ok && !clip_edit::commitPrepared(*f.store,pending).ok && digestProject(*f.store).text==original,"cancel after analysis rejects all rows in the captured commit");
    check(!clip_edit::prepareSetWarp(*f.store,7,options,48000).ok,"pre-cancelled Warp edit does no analysis");
    pending=clip_edit::prepareSetWarp(*f.store,7,f.options(),48000);OpRequest rename;rename.opType="track.rename";rename.payload={{"id",1},{"name","New edit"}};
    check(OpJournal(*f.store).commit(rename).ok && !clip_edit::commitPrepared(*f.store,pending).ok,"a journal edit after Warp analysis rejects the stale result");
    pending=clip_edit::prepareSetWarp(*f.store,7,f.options(),48000);const auto before=digestProject(*f.store).text;
    {std::ofstream changed(f.temporary.path()/"source.wav",std::ios::binary|std::ios::app);changed<<"changed";}
    check(pending.ok && !clip_edit::commitPrepared(*f.store,pending).ok && digestProject(*f.store).text==before,"a changed source file after analysis rolls back the entire edit");
}
void decodeCancellation() {
    test::TempDirectory temporary{"warp_actions", "decode-cancel"};
    StoreError error{};
    auto store = Store::createEmpty(temporary.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Warp'),(9,'master','Main')");
    const auto encoded = temporary.path() / "beats-8bit.wav";
    test::writeDecodeFixture(encoded, 48000);
    const auto hash = media::blake3File(encoded).hex;
    clip_edit::ImportOptions importOptions;
    importOptions.source = encoded;
    importOptions.track = 1;
    importOptions.clipId = 7;
    importOptions.mediaId = 8;
    importOptions.at = {0, q};
    importOptions.copyIn = false;
    importOptions.warp = false;
    auto imported = clip_edit::prepareImportAudio(*store, importOptions, 48000);
    check(imported.edit.ok && clip_edit::commitMaterial(*store, imported).ok,
          "import unwarped 8-bit WAV without populating DecodeCache");
    const auto cached = [&] {
        for (const auto& entry : audio::defaultDecodeCache().entries())
            if (entry.hash == hash)
                return true;
        return false;
    };
    std::stop_source midStop;
    int checkpoints = 0;
    clip_edit::WarpOptions warpOptions;
    warpOptions.analysis.tempoHint = 120;
    warpOptions.stop = midStop.get_token();
    clip_edit::PreparedEdit cancelled;
    {
        test::ScopedCheckpoint guard([&] { ++checkpoints; midStop.request_stop(); });
        cancelled = clip_edit::prepareSetWarp(*store, 7, warpOptions, 48000);
    }
    check(!cancelled.ok && checkpoints == 1 && !cached(),
          "prepareSetWarp interrupts playableFile mid-decode when stop_token fires");
}
}
int main() {
    test::TempDirectory home{"warp_actions", "home"};
    test::useDecodeTestHome(home.path());
    try {
        actionAndHistory();
        warpFromHereClampsBounds();
        warpFromHerePreservesLoopedFadeAndSplitOffset();
        warpFromHereMovesLateStart();
        warpFromHereClampsSubFrameLoop();
        stretchHistory();
        beatOriginFollowsTheMap();
        beatOriginStaysOnItsSound();
        quantizeKeepsItsGrid();
        replaceClipSource();
        replaceWarpedSource();
        replaceUnwarpedSourcePastStart();
        editedSourceWindow();
        explicitSourceTempo();
        correctWarpedSourceTempo();
        disableWarpOnLoop();
        changePlacedWarpMode();
        turnTransientsIntoMarkers();
        warpFromHere();
        warpWholeSampleAsLoop();
        modesAndGuards();
        futureMapRefusesRewrite();
        cancellationAndCaptureGuards();
        decodeCancellation();
        warpAsLoopClearsExpiredSplitFade();
    } catch (const std::exception& e) {
        check(false, e.what());
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
