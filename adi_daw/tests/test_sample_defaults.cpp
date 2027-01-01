// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/sample_defaults.hpp"
#include "adi/clip_modulation.hpp"
#include "clip_modulation_fixture.hpp"
#include "adi/material_commands.hpp"
#include "adi/clip_commands.hpp"
#include "adi/library/index.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/edit_plan.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <numbers>
namespace {std::atomic<unsigned> allocations{0},frees{0};}
namespace {
// MSVC's Debug CRT (_ITERATOR_DEBUG_LEVEL 2) allocates an iterator proxy whenever a
// std::string or std::vector is constructed and frees it when that container is
// destroyed, so an empty result returned from the callback path costs one allocation
// and one free per container there and none on the other CRTs. The refusal check
// below allows exactly what the empty results cost on this CRT, measured once before
// the baseline is read.
struct ResultCost {unsigned allocated=0,freed=0;};
template<class Result> ResultCost emptyResultCost(){const auto a=allocations.load(),f=frees.load();{adi::audio::CallbackScope scope;Result empty;(void)empty;}return {allocations.load()-a,frees.load()-f};}
}
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#define ADI_TEST_COUNT_REPLACED_DELETE
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(adi::audio::onAudioThread)++allocations;
}
void adi::test::countReplacedDelete(void* p) noexcept {
    if(p && adi::audio::onAudioThread)++frees;
}
namespace {
using namespace adi;using namespace adi::engine;namespace fs=std::filesystem;constexpr auto q=textproj::kPPQ;
int checks=0,failures=0;
void check(bool good,const char* label){++checks;if(!good){++failures;std::printf("FAIL: %s\n",label);}}
struct Project {
    test::TempDirectory temp{"sample_defaults","project"};std::unique_ptr<Store> store;
    Project(){StoreError error{};store=Store::createEmpty(temp.path()/"song.adi",error);if(!store)throw std::runtime_error("project");store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Audio',0),(9,'master','Main',1)");}
    fs::path source()const{return temp.path()/"source.wav";}
    clip_edit::ImportOptions options(const fs::path& path)const{clip_edit::ImportOptions out;out.source=path;out.track=1;out.clipId=7;out.mediaId=8;out.importedUtc=123;out.at={1,0};return out;}
};
void sourceWave(const fs::path& path){std::vector<float> samples(96000*2);for(std::size_t i=0;i<96000;++i){samples[i*2]=static_cast<float>(.3*std::sin(2*std::numbers::pi*1000*static_cast<double>(i)/48000));samples[i*2+1]=static_cast<float>(.2*std::sin(2*std::numbers::pi*1500*static_cast<double>(i)/48000));}audio::WavWriter writer(path,48000,2,audio::WavFormat::Float32);writer.write(samples.data(),96000);writer.close();}
void original(Project& p,bool warp=false){sourceWave(p.source());auto edit=clip_edit::prepareImportAudio(*p.store,p.options(p.source()),48000);if(!edit.edit.ok || !clip_edit::commitMaterial(*p.store,edit).ok)throw std::runtime_error("source import");
    p.store->db().exec("UPDATE clips SET length_ns=750000000,gain_db=-6.020599913279624,content_offset_ticks=576576,fade_in_ticks=576576,fade_out_ticks=576576,fade_in_curve=3,fade_out_curve=5; UPDATE audio_clips SET src_start_frames=2400,src_len_frames=48000; UPDATE clip_playback_details SET content_offset_ns=50000000,source_end_ns=800000000,in_tension=0.25,out_tension=-0.4; INSERT INTO clip_properties(clip_id,signature_numerator,signature_denominator) VALUES(7,255,128)");
    if(warp){const std::array<WarpMarker,2> points{WarpMarker{0,0},WarpMarker{48000,2*q}};auto map=audio::writeWarpMap(points,48000);StreamHeader header{};std::memcpy(&header,map.bytes.data(),sizeof header);header.version=2;header.rec_size=24;std::vector<std::byte> future(sizeof header+48+1,std::byte{0xa5});std::memcpy(future.data(),&header,sizeof header);for(std::size_t i=0;i<2;++i)std::memcpy(future.data()+sizeof header+i*24,&points[i],sizeof(WarpMarker));
        p.store->db().exec("UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=0,length_ticks=11531520,content_offset_ticks=0,fade_in_ticks=0,fade_out_ticks=0; UPDATE clip_playback_details SET content_offset_ns=NULL,source_end_ns=NULL,in_tension=NULL,out_tension=NULL");SQLite::Statement update(p.store->db(),"UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=? WHERE clip_id=7");update.bind(1,future.data(),static_cast<int>(future.size()));update.exec();}
}
std::vector<double> render(Store& store,double rate,Precision precision,std::size_t frames){Session session;session.graph().setFadeFrames(0);SessionSpec spec{2,rate,512};spec.precision=precision;if(!session.load(store,{},spec))throw std::runtime_error(session.error());if(!session.problems().empty())throw std::runtime_error(session.problems().front());session.transport().play();std::vector<double> out(frames*2);std::array<float,1024> narrow{};std::array<double,1024> wide{};float* channels[]{narrow.data(),narrow.data()+512};double* wideChannels[]{wide.data(),wide.data()+512};
    const auto io=audio::callbackFileIo.load(),a=allocations.load(),f=frees.load();for(std::size_t first=0;first<frames;first+=512){const auto count=static_cast<std::int32_t>(std::min<std::size_t>(512,frames-first));if(!session.clips()->prime(std::chrono::seconds(10)))throw std::runtime_error("prime sample defaults");AudioIo block{channels,nullptr,2,0,count,0};if(precision==Precision::Float64)block.out64=wideChannels;{audio::CallbackScope callback;session.process(block);}for(std::size_t i=0;i<static_cast<std::size_t>(count);++i){out[(first+i)*2]=precision==Precision::Float64?wide[i]:narrow[i];out[(first+i)*2+1]=precision==Precision::Float64?wide[512+i]:narrow[512+i];}}
    check(session.clips()->readErrors()==0 && session.clips()->underrunSamples()==0 && io==audio::callbackFileIo.load() && a==allocations.load() && f==frees.load(),"actual Session callbacks preserve ready PCM with zero allocation/free/file I/O");return out;
}
void ordinary() {
    Project source,target,replay;original(source);test::TempDirectory home{"sample_defaults","library"};std::string error;auto index=library::Index::open(home.path()/"data/library.sqlite",error,false);if(!index)throw std::runtime_error(error);const auto before=source.store->db().execAndGet("SELECT count(*) FROM ops").getInt64();StoreError openError{};auto readonly=Store::open(source.store->path(),openError,true);if(!readonly)throw std::runtime_error("read-only source");
    auto captured=clip_edit::captureSampleDefaults(*readonly,7,48000);if(!captured.ok)std::printf("capture: %s\n",captured.error.c_str());check(captured.ok && captured.settings->sourceStart==2400 && captured.settings->sourceLength==48000 && captured.settings->signatureNumerator==255 && captured.settings->signatureDenominator==128,"actual native clip capture keeps source window and complete native signature bounds");if(!captured.ok)return;
    check(captured.settings->fadeClockNs[0].has_value() && captured.settings->fadeClockNs[2].has_value(),"existing native clip-copy logic freezes legacy fades into intrinsic source clocks");
    check(clip_edit::saveSampleDefaults(*readonly,7,48000,*index,error)==library::SampleSettingsProblem::None && source.store->db().execAndGet("SELECT count(*) FROM ops").getInt64()==before,"a read-only project can save authored defaults without music/history writes");
    const auto saved=index->sampleSettings(captured.hash);check(saved && *saved.data==*captured.settings,"native Save persists exactly the captured clip settings by actual source hash");
    fs::create_directories(home.path()/"cache/analysed");{std::ofstream cache(home.path()/"cache/analysed/derived");cache<<"temporary";}fs::remove_all(home.path()/"cache");index.reset();index=library::Index::open(home.path()/"data/library.sqlite",error,false);check(index && index->sampleSettings(captured.hash).data==saved.data,"actual persistent library reopens with authored data after cache cleanup");
    target.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,0)");auto options=target.options(source.source());options.warp=true;options.warpAnalysis.tempoHint=0;auto prepared=clip_edit::prepareImportAudio(*target.store,options,48000,index.get());if(!prepared.edit.ok)std::printf("recall: %s\n",prepared.edit.error.c_str());check(prepared.edit.ok && target.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==0,"library-aware import captures authored defaults instead of automatic Warp, with no project writes");if(!prepared.edit.ok)return;
    check(index->clearSampleSettings(captured.hash,error)==library::SampleSettingsProblem::None,"library can change after import capture");index.reset();check(clip_edit::commitMaterial(*target.store,prepared).ok,"native import commit owns its values after the library closes");
    check(target.store->db().execAndGet("SELECT src_start_frames=2400 AND src_len_frames=48000 AND warp_enabled=0 FROM audio_clips WHERE clip_id=7").getInt()==1 && target.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64()==750000000,"recalled source trim and source-end offset define the native playing clip");
    check(target.store->db().execAndGet("SELECT count(*) FROM clip_properties WHERE clip_id=7 AND signature_numerator=255 AND signature_denominator=128").getInt()==1,"native recalled signature properties survive actual project rows");
    for(const auto rate:{48000.0,44100.0})for(const auto width:{Precision::Float32,Precision::Float64}){const auto frames=static_cast<std::size_t>(rate*.8);const auto expected=render(*source.store,rate,width,frames),heard=render(*target.store,rate,width,frames);check(expected==heard && std::any_of(heard.begin(),heard.end(),[](double x){return x!=0;}),"saved source window, gain and curved fades play identically at both widths/rates across project tempo");}
    std::vector<OpRequest> requests;SQLite::Statement logged(target.store->db(),"SELECT op_type,payload FROM ops ORDER BY seq");while(logged.executeStep()){OpRequest request;request.opType=logged.getColumn(0).getString();const auto blob=logged.getColumn(1);const auto* bytes=static_cast<const std::uint8_t*>(blob.getBlob());request.payload=Payload::from_cbor(bytes,bytes+blob.getBytes());requests.push_back(std::move(request));}
    // The journal holds the project-relative reference. Give the independent
    // replay the song's media folder and take the original library file away.
    fs::copy(target.temp.path() / "audio", replay.temp.path() / "audio");
    fs::remove(source.source());
    check(OpJournal(*replay.store).commit(requests).ok,"actual journal CBOR replays the import with no sample library");
    History history(*target.store);check(history.undo().ok && target.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==0,"one native undo removes the recalled import");check(history.redo().ok && target.store->db().execAndGet("SELECT src_start_frames FROM audio_clips WHERE clip_id=7").getInt64()==2400,"native redo restores source defaults without consulting a library");
    check(render(*replay.store,48000,Precision::Float64,38000)==render(*target.store,48000,Precision::Float64,38000),"journal replay and redo produce the same actual native PCM");
}
void warped() {
    Project source,target;original(source,true);test::TempDirectory home{"sample_defaults","warp_library"};std::string error;auto index=library::Index::open(home.path()/"library.sqlite",error,false);if(!index)throw std::runtime_error(error);const auto captured=clip_edit::captureSampleDefaults(*source.store,7,48000);if(!captured.ok)std::printf("warp capture: %s\n",captured.error.c_str());check(captured.ok && audio::readWarpMap(*captured.settings->warpMarkers,48000).futureLayout,"native authored capture retains readable future Warp records");if(!captured.ok)return;
    check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::None,"native warped clip saves authored source mapping");target.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,0)");auto edit=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());if(!edit.edit.ok)std::printf("warp recall: %s\n",edit.edit.error.c_str());check(edit.edit.ok && clip_edit::commitMaterial(*target.store,edit).ok,"saved Warp is recalled through normal native material import at a new tempo");if(!edit.edit.ok)return;
    SQLite::Statement map(target.store->db(),"SELECT warp_markers FROM audio_clips WHERE clip_id=7");const bool hasMap=map.executeStep() && !map.getColumn(0).isNull();if(!hasMap){check(false,"recalled native Warp marker attachment exists");return;}const auto blob=map.getColumn(0);const auto* raw=static_cast<const std::byte*>(blob.getBlob());check(std::vector<std::byte>(raw,raw+blob.getBytes())==*captured.settings->warpMarkers,"future native Warp bytes reach actual project CBOR/rows unchanged");
    check(target.store->db().execAndGet("SELECT length_ticks FROM clips WHERE id=7").getInt64()==2*q,"initial warped clip has the authored musical source span");for(const auto width:{Precision::Float32,Precision::Float64}){const auto heard=render(*target.store,48000,width,97000);unsigned crossings=0;for(std::size_t i=24001;i<72000;++i)if(heard[(i-1)*2]<=0 && heard[i*2]>0)++crossings;check(crossings>=498 && crossings<=502 && std::all_of(heard.begin()+96000*2,heard.end(),[](double x){return x==0;}),"actual Re-Pitch recall follows the new tempo, halves tone frequency and ends at authored duration");}
}
void loopsAndMarkers() {
    Project source,target;original(source);test::TempDirectory home{"sample_defaults","loops"};std::string error;auto index=library::Index::open(home.path()/"library.sqlite",error,false);if(!index)throw std::runtime_error(error);
    source.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=1153152,loop_len_ticks=3459456; UPDATE clip_playback_details SET loop_begin_ns=100000000,loop_end_ns=400000000");
    const auto captured=clip_edit::captureSampleDefaults(*source.store,7,48000);check(captured.ok && captured.settings->loopBeginNs==100000000 && captured.settings->loopEndNs==400000000,"native loop capture retains the source-clock region");if(!captured.ok)return;
    auto onlyNs=*captured.settings;onlyNs.loopStartTicks=0;onlyNs.loopLengthTicks.reset();check(index->saveSampleSettings(captured.hash,onlyNs,error)==library::SampleSettingsProblem::None,"authored fixed-clock loop can be recalled without a legacy musical length");
    target.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,0)");auto prepared=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());if(!prepared.edit.ok)std::printf("loop recall: %s\n",prepared.edit.error.c_str());check(prepared.edit.ok && clip_edit::commitMaterial(*target.store,prepared).ok,"fixed-clock loop imports through native material operations at another tempo");if(!prepared.edit.ok)return;
    check(target.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64()==350000000 && target.store->db().execAndGet("SELECT loop_len_ticks>0 FROM clips WHERE id=7").getInt()==1,"initial loop span ends at its source loop boundary and has usable legacy handle coordinates");
    // Arrangement extension is deliberately a separate project edit; sample
    // defaults contain intrinsic ranges, not the old arrangement rectangle.
    target.store->db().exec("UPDATE clips SET length_ns=750000000 WHERE id=7");
    for(const auto width:{Precision::Float32,Precision::Float64})check(render(*source.store,48000,width,38000)==render(*target.store,48000,width,38000),"extending the recalled loop repeats exact source PCM and retained source fades at both widths");
    Project markerSource,markerTarget;original(markerSource);markerSource.store->db().exec("UPDATE clip_properties SET end_marker_ticks=8072064 WHERE clip_id=7; UPDATE clip_playback_details SET source_end_ns=NULL WHERE clip_id=7");const auto marker=clip_edit::captureSampleDefaults(*markerSource.store,7,48000);
    check(marker.ok && marker.settings->sourceEndNs==700000000 && !marker.settings->endMarkerTicks,"legacy musical End is frozen into its actual fixed source time for an unwarped sample");if(!marker.ok)return;
    check(index->saveSampleSettings(marker.hash,*marker.settings,error)==library::SampleSettingsProblem::None,"canonical source End persists as authored sample data");markerTarget.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,60,0)");auto recalled=clip_edit::prepareImportAudio(*markerTarget.store,markerTarget.options(markerSource.source()),48000,index.get());check(recalled.edit.ok && clip_edit::commitMaterial(*markerTarget.store,recalled).ok,"fixed source End recalls without double-applying the old project tempo");if(!recalled.edit.ok)return;
    check(markerTarget.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64()==650000000,"recalled initial source End subtracts the saved content offset exactly");
    check(render(*markerSource.store,48000,Precision::Float64,38000)==render(*markerTarget.store,48000,Precision::Float64,38000),"actual native playback preserves the old End marker's audible boundary across tempo");

    markerSource.store->db().exec("UPDATE clip_playback_details SET source_end_ns=800000000 WHERE clip_id=7");
    const auto pinned = clip_edit::captureSampleDefaults(*markerSource.store, 7, 48000);
    check(pinned.ok && pinned.settings->sourceEndNs == 800000000 && !pinned.settings->endMarkerTicks,
          "sample defaults keep the physical pin when a legacy tick marker disagrees");
    if (!pinned.ok) return;
    check(index->saveSampleSettings(pinned.hash, *pinned.settings, error) == library::SampleSettingsProblem::None,
          "save the effective physical source End as authored sample data");
    Project pinTarget;
    pinTarget.store->db().exec("INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,240,0)");
    auto imported = clip_edit::prepareImportAudio(*pinTarget.store, pinTarget.options(markerSource.source()),
                                                  48000, index.get());
    check(imported.edit.ok && clip_edit::commitMaterial(*pinTarget.store, imported).ok,
          "recall the source pin at double tempo");
    if (!imported.edit.ok) return;
    check(pinTarget.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64() == 750000000 &&
          render(*markerSource.store,48000,Precision::Float64,38000) ==
              render(*pinTarget.store,48000,Precision::Float64,38000),
          "the physical End and nonzero source offset round trip with identical PCM");
}
void pinnedEndAndSignedTrim() {
    Project source,target;original(source);
    source.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,240);"
                           "UPDATE clip_properties SET end_marker_ticks=5765760 WHERE clip_id=7");
    // A clip moved to a faster tempo keeps its independent 800ms End pin;
    // the old tick display marker must not become a second 250ms limit.
    const auto captured=clip_edit::captureSampleDefaults(*source.store,7,48000);
    check(captured.ok && captured.settings->sourceEndNs==800000000 && !captured.settings->endMarkerTicks,
          "sample capture retains a pre-existing source End pin instead of re-timing it from display ticks");
    if(!captured.ok)return;
    test::TempDirectory home{"sample_defaults","pinned_end"};std::string error;
    auto index=library::Index::open(home.path()/"library.sqlite",error,false);if(!index)throw std::runtime_error(error);
    check(index->saveSampleSettings(captured.hash,*captured.settings,error)==library::SampleSettingsProblem::None,
          "authoritative source End persists in the existing sample-defaults format");
    target.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,60)");
    auto recalled=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());
    check(recalled.edit.ok && clip_edit::commitMaterial(*target.store,recalled).ok,
          "pinned End defaults recall at another tempo through native material operations");
    const auto expected=render(*source.store,48000,Precision::Float64,38000);
    const auto actual=render(*target.store,48000,Precision::Float64,38000);
    check(expected==actual && std::any_of(actual.begin(),actual.end(),[](double value){return value!=0;}),
          "saved pinned End retains exact audible PCM after tempo-changing recall");
    Project signedSource;original(signedSource);
    signedSource.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(5765760,240);"
                                 "UPDATE clips SET pos_ns=750000000 WHERE id=7");
    const std::array<std::int64_t,1> tracks{1};edit_plan::Options options;options.policy.automationFollowsClips=false;
    const auto trim=edit_plan::prepareTrim(*signedSource.store,
        edit_plan::materialScope(tracks,edit_plan::PlacementClock::Nanoseconds,{0,2000000000}),{7,{1,0}},options);
    check(trim.ok && clip_edit::commitPrepared(*signedSource.store,trim).ok &&
              signedSource.store->db().execAndGet("SELECT content_offset_ticks FROM clips WHERE id=7").getInt64()<0,
          "native source-zero extension creates the tempo-relocated signed display offset");
    const auto before=signedSource.store->db().execAndGet("SELECT count(*) FROM ops").getInt64();
    const auto canonical=clip_edit::captureSampleDefaults(*signedSource.store,7,48000);
    check(canonical.ok && canonical.settings->contentOffsetTicks==0 && canonical.settings->contentOffsetNs==0 &&
              signedSource.store->db().execAndGet("SELECT content_offset_ticks FROM clips WHERE id=7").getInt64()<0 &&
              signedSource.store->db().execAndGet("SELECT count(*) FROM ops").getInt64()==before,
          "portable defaults canonicalize only the unused negative tick fallback without writing the project");
}
void signedTrimRounding() {
    // Source-zero clips whose start ns rounds down: the tick fallback must not
    // derive -1 from rounded ns and truncated ticks.
    auto capture=[](bool ticks,const char* tempo,std::int64_t position) {
        Project p;original(p);auto& db=p.store->db();
        db.exec(std::string("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES")+tempo);
        if(ticks)db.exec("UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks="+std::to_string(position)+",length_ticks=5765760,content_offset_ticks=-5 WHERE id=7");
        else db.exec("UPDATE clips SET pos_ns="+std::to_string(position)+",content_offset_ticks=-5 WHERE id=7");
        db.exec("UPDATE clip_playback_details SET content_offset_ns=0 WHERE clip_id=7");
        return clip_edit::captureSampleDefaults(*p.store,7,48000);
    };
    const auto tick=capture(true,"(0,120),(11531520,240)",11532002);
    check(tick.ok && tick.settings->contentOffsetTicks==0,"tick clip at source zero captures a zero tick fallback despite the ns round trip");
    const auto linear=capture(false,"(0,120),(5765760,240)",700041667);
    check(linear.ok && linear.settings->contentOffsetTicks==0,"linear clip at source zero measures its tick fallback from its exact ns start");
}
void guards() {
    Project source,target;original(source);test::TempDirectory home{"sample_defaults","guards"};std::string error;auto index=library::Index::open(home.path()/"library.sqlite",error,false);if(!index)throw std::runtime_error(error);const auto captured=clip_edit::captureSampleDefaults(*source.store,7,48000);if(!captured.ok)throw std::runtime_error(captured.error);auto wrong=*captured.settings;wrong.frames++;if(index->saveSampleSettings(captured.hash,wrong,error)!=library::SampleSettingsProblem::None)throw std::runtime_error(error);
    auto rejected=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());check(!rejected.edit.ok && target.store->db().execAndGet("SELECT count(*) FROM ops").getInt()==0 && target.store->db().execAndGet("SELECT count(*) FROM media_files").getInt()==0,"mismatched authored dimensions refuse without native rows or history");
    // The refused capture returns one empty SampleDefaultsCapture and the refused import one empty MaterialEdit; the refused save returns only its enum.
    const auto captureCost=emptyResultCost<clip_edit::SampleDefaultsCapture>(),importCost=emptyResultCost<clip_edit::MaterialEdit>();
    const auto io=audio::callbackFileIo.load(),a=allocations.load(),f=frees.load();error="keep";bool capturedAudio=false,importedAudio=false;library::SampleSettingsProblem savedAudio{};const auto options=target.options(source.source());
    {audio::CallbackScope callback;capturedAudio=clip_edit::captureSampleDefaults(*source.store,7,48000).ok;savedAudio=clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error);importedAudio=clip_edit::prepareImportAudio(*target.store,options,48000,index.get()).edit.ok;}
    check(!capturedAudio && !importedAudio && savedAudio==library::SampleSettingsProblem::Realtime && error=="keep" && io==audio::callbackFileIo.load() && a+captureCost.allocated+importCost.allocated==allocations.load() && f+captureCost.freed+importCost.freed==frees.load(),"native Save/capture/import callback boundaries allocate, free, query and read nothing");
    source.store->db().exec("ALTER TABLE audio_clips ADD COLUMN future_control BLOB NOT NULL DEFAULT X'00FF'");check(!clip_edit::captureSampleDefaults(*source.store,7,48000).ok,"capturing defaults refuses unknown authored native source fields instead of dropping them");
}
void atomicRecall() {
    Project source,target;original(source);test::TempDirectory home{"sample_defaults","atomic"};std::string error;const auto libraryPath=home.path()/"library.sqlite";auto index=library::Index::open(libraryPath,error,false);if(!index)throw std::runtime_error(error);
    const auto captured=clip_edit::captureSampleDefaults(*source.store,7,48000);if(!captured.ok)throw std::runtime_error(captured.error);if(index->saveSampleSettings(captured.hash,*captured.settings,error)!=library::SampleSettingsProblem::None)throw std::runtime_error(error);
    auto options=target.options(source.source());options.copyIn=true;auto prepared=clip_edit::prepareImportAudio(*target.store,options,48000,index.get());check(prepared.edit.ok,"authored recall prepares an owned copy through the native material path");if(!prepared.edit.ok)return;
    auto& db=target.store->db();db.exec("CREATE TABLE late_failure(id INTEGER PRIMARY KEY,parent INTEGER REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED) STRICT; CREATE TRIGGER fail_recall AFTER INSERT ON clips BEGIN INSERT INTO late_failure VALUES(new.id,999);END");
    const auto failed=clip_edit::commitMaterial(*target.store,prepared);bool empty=true;for(const auto& entry:fs::directory_iterator(media::projectFolder(*target.store)/"audio")){(void)entry;empty=false;}
    check(!failed.ok && db.execAndGet("SELECT count(*) FROM clips").getInt()==0 && db.execAndGet("SELECT count(*) FROM media_files").getInt()==0 && db.execAndGet("SELECT count(*) FROM ops").getInt()==0 && empty,"a late COMMIT failure rolls back authored recall and retires only its published copy");
    check(index->sampleSettings(captured.hash).data==captured.settings && fs::exists(source.source()),"failed recall leaves persistent authored defaults and original source intact");
    db.exec("DROP TRIGGER fail_recall;DROP TABLE late_failure");check(clip_edit::commitMaterial(*target.store,prepared).ok && db.execAndGet("SELECT src_start_frames=2400 AND src_len_frames=48000 FROM audio_clips").getInt()==1,"the same captured authored import retries successfully after late SQL rollback");
    options.clipId=17;options.mediaId=18;auto reused=clip_edit::prepareImportAudio(*target.store,options,48000,index.get());check(reused.edit.ok && clip_edit::commitMaterial(*target.store,reused).ok && db.execAndGet("SELECT count(*) FROM media_files").getInt()==1 && db.execAndGet("SELECT src_start_frames FROM audio_clips WHERE clip_id=17").getInt64()==2400,"deduplicated existing native media resolves defaults by its stored content identity");
    auto future=library::encodeSampleSettings(*captured.settings);future["version"]=2;Payload payload={{"sample_settings",future}};const auto text=payload.dump();{SQLite::Database native(media::pathUtf8(libraryPath),SQLite::OPEN_READWRITE);SQLite::Statement put(native,"UPDATE annotations SET payload=? WHERE hash=?");put.bind(1,text);put.bind(2,captured.hash);put.exec();}
    Project other;auto refused=clip_edit::prepareImportAudio(*other.store,other.options(source.source()),48000,index.get());check(!refused.edit.ok && other.store->db().execAndGet("SELECT count(*) FROM ops").getInt()==0,"unsupported authored library versions refuse a new import rather than silently discarding settings");
    {SQLite::Database native(media::pathUtf8(libraryPath),SQLite::OPEN_READONLY);SQLite::Statement get(native,"SELECT payload FROM annotations WHERE hash=?");get.bind(1,captured.hash);check(get.executeStep() && get.getColumn(0).getString()==text,"failed future-data recall preserves the original opaque annotation bytes");}
    auto legacy=clip_edit::prepareImportAudio(*other.store,other.options(source.source()),48000);check(legacy.edit.ok && clip_edit::commitMaterial(*other.store,legacy).ok && other.store->db().execAndGet("SELECT src_start_frames=0 AND src_len_frames=96000 FROM audio_clips").getInt()==1,"explicit import without a library retains the established original-source workflow");
}
void envelopeDefaults() {
    Project source, target;
    original(source, true);
    auto& db = source.store->db();
    test::applyClipModulation(db);
    std::string error;
    auto index = library::Index::open(source.temp.path()/"library.sqlite", error, false);
    if (!index) throw std::runtime_error(error);
    const auto savedGain = db.execAndGet("SELECT gain_db FROM clips WHERE id=7").getDouble();
    check(clip_edit::saveSampleDefaults(*source.store, 7, 48000, *index, error) == library::SampleSettingsProblem::None,
          "SC-217: a clip without envelopes still saves with the staged table present");
    db.exec("UPDATE clips SET gain_db=-12 WHERE id=7");
    clip_mod::Envelope envelope;
    envelope.end = envelope.length = 2*q;
    envelope.points = {{0, 0, 0, 0, 0, 0, 1}, {q, 1, 0, 0, 0, 0, 2}};
    for (const auto lane : {clip_mod::Offset, clip_mod::Gain}) {
        OpRequest op;
        op.opType = "audioClip.setEnvelope";
        op.payload = clip_mod::edit(7, lane, envelope);
        check(OpJournal(*source.store).commit(op).ok, "SC-217: draw an envelope before Save Default Clip");
        error.clear();
        check(clip_edit::saveSampleDefaults(*source.store, 7, 48000, *index, error) == library::SampleSettingsProblem::Invalid &&
                  error.find("envelope") != std::string::npos,
              "SC-217: name the envelopes that Save Default Clip cannot keep, with one or several lanes");
    }
    auto drop = clip_edit::prepareImportAudio(*target.store, target.options(source.source()), 48000, index.get());
    check(drop.edit.ok && clip_edit::commitMaterial(*target.store, drop).ok &&
              std::abs(target.store->db().execAndGet("SELECT gain_db FROM clips WHERE id=7").getDouble() - savedGain) < 1e-9,
          "SC-217: a new drop recalls the previous default after a refused envelope save");
}
void sessionRamDefaults() {
    // Pre-1.34 songs store Session clip RAM mode in clip_launch.ram_mode without a clip_ram table.
    Project source, target;
    original(source, true);
    auto& db = source.store->db();
    OpRequest scene;
    scene.opType = "scene.create";
    scene.payload = {{"id", 1}, {"ord", 0}, {"name", "Scene 1"}};
    OpRequest assign;
    assign.opType = "session.setSlotClip";
    assign.payload = {{"track", 1}, {"scene", 1}, {"clip", 7}};
    check(OpJournal(*source.store).commit(scene).ok && OpJournal(*source.store).commit(assign).ok,
          "SC-2012: place audio clip in a Session slot without the staged clip_ram table");
    std::string error;
    auto index = library::Index::open(source.temp.path()/"library.sqlite", error, false);
    if (!index) throw std::runtime_error(error);
    const auto savedGain = db.execAndGet("SELECT gain_db FROM clips WHERE id=7").getDouble();
    check(clip_edit::saveSampleDefaults(*source.store, 7, 48000, *index, error) == library::SampleSettingsProblem::None,
          "SC-2012: a Session clip with RAM off still saves defaults");
    db.exec("UPDATE clips SET gain_db=-12 WHERE id=7");
    OpRequest ram;
    ram.opType = "session.setLaunchSettings";
    ram.payload = {{"clip", 7}, {"ram", true}};
    check(OpJournal(*source.store).commit(ram).ok && !db.tableExists("clip_ram") &&
              db.execAndGet("SELECT ram_mode FROM clip_launch WHERE clip_id=7").getInt() == 1,
          "SC-2012: enable RAM mode in clip_launch without clip_ram table");
    error.clear();
    check(clip_edit::saveSampleDefaults(*source.store, 7, 48000, *index, error) == library::SampleSettingsProblem::Invalid &&
              error.find("RAM") != std::string::npos,
          "SC-2012: Save Default Clip refuses Session RAM mode stored in clip_launch");
    StoreError openError{};
    auto readonly = Store::open(source.store->path(), openError, true);
    error.clear();
    check(readonly && clip_edit::saveSampleDefaults(*readonly, 7, 48000, *index, error) == library::SampleSettingsProblem::Invalid &&
              error.find("RAM") != std::string::npos,
          "SC-2012: Save Default Clip refuses Session RAM mode on a read-only song too");
    auto drop = clip_edit::prepareImportAudio(*target.store, target.options(source.source()), 48000, index.get());
    check(drop.edit.ok && clip_edit::commitMaterial(*target.store, drop).ok &&
              std::abs(target.store->db().execAndGet("SELECT gain_db FROM clips WHERE id=7").getDouble() - savedGain) < 1e-9,
          "SC-2012: a new drop recalls the earlier default after refusing Session RAM mode");
}
// Format 1.30: Save Default Clip keeps the clip's own Warp controls and its 1.1.1
// position, and a dropped sample gets them back with Undo. A default written
// before them still loads exactly as it did.
// The nine columns of `clip_warp_settings`. Its real values are compared with a tolerance.
struct WarpRow {std::int64_t preserve,loopMode,transientEnvelope;double tonesGrain,textureGrain,fluctuation,formants;std::int64_t envelope,seed;};
bool nearlyEqual(double a,double b){return std::abs(a-b)<1e-9;}
void putWarpRow(Store& store,std::int64_t clip,const WarpRow& w) {
    SQLite::Statement put(store.db(),"INSERT OR REPLACE INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope,tones_grain,texture_grain,fluctuation,formants,envelope,seed) VALUES(?,?,?,?,?,?,?,?,?,?)");
    put.bind(1,clip);put.bind(2,w.preserve);put.bind(3,w.loopMode);put.bind(4,w.transientEnvelope);put.bind(5,w.tonesGrain);put.bind(6,w.textureGrain);
    put.bind(7,w.fluctuation);put.bind(8,w.formants);put.bind(9,w.envelope);put.bind(10,w.seed);put.exec();
}
bool hasWarpRow(Store& store,std::int64_t clip,const WarpRow& w) {
    SQLite::Statement get(store.db(),"SELECT preserve,loop_mode,transient_envelope,tones_grain,texture_grain,fluctuation,formants,envelope,seed FROM clip_warp_settings WHERE clip_id=?");
    get.bind(1,clip);if(!get.executeStep())return false;
    for(int i=0;i<9;++i)if(get.getColumn(i).isNull())return false;
    const bool same=get.getColumn(0).getInt64()==w.preserve && get.getColumn(1).getInt64()==w.loopMode && get.getColumn(2).getInt64()==w.transientEnvelope &&
        nearlyEqual(get.getColumn(3).getDouble(),w.tonesGrain) && nearlyEqual(get.getColumn(4).getDouble(),w.textureGrain) && nearlyEqual(get.getColumn(5).getDouble(),w.fluctuation) &&
        nearlyEqual(get.getColumn(6).getDouble(),w.formants) && get.getColumn(7).getInt64()==w.envelope && get.getColumn(8).getInt64()==w.seed;
    return same && !get.executeStep();
}
bool sameControls(const std::optional<library::SampleWarpControls>& c,const WarpRow& w) {
    return c && c->preserve==w.preserve && c->loopMode==w.loopMode && c->transientEnvelope==w.transientEnvelope && c->tonesGrain && nearlyEqual(*c->tonesGrain,w.tonesGrain) &&
        c->textureGrain && nearlyEqual(*c->textureGrain,w.textureGrain) && c->fluctuation && nearlyEqual(*c->fluctuation,w.fluctuation) && c->formants && nearlyEqual(*c->formants,w.formants) &&
        c->envelope==w.envelope && c->seed==w.seed;
}
void warpValuesTravel() {
    Project source;original(source,true);auto& db=source.store->db();
    const WarpRow all{8,2,37,45.123456789012,201.987654321,12.3456789,40.0000001,96,3};
    putWarpRow(*source.store,7,all);
    db.exec("INSERT INTO clip_beat_origins(clip_id,origin_ticks) VALUES(7,"+std::to_string(q/2)+")");
    const auto captured=clip_edit::captureSampleDefaults(*source.store,7,48000);if(!captured.ok)std::printf("warp values: %s\n",captured.error.c_str());
    check(captured.ok && sameControls(captured.settings->warpControls,all) && captured.settings->beatOriginTicks==q/2,"Save Default Clip takes all nine Warp controls and the 1.1.1 position");
    if(!captured.ok)return;
    test::TempDirectory home{"sample_defaults","warp_values"};std::string error;const auto libraryPath=home.path()/"library.sqlite";auto index=library::Index::open(libraryPath,error,false);if(!index)throw std::runtime_error(error);
    check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::None && index->sampleSettings(captured.hash).data==captured.settings,"the Library keeps them with the sample");

    const auto recall=[&](Project& target,const char* what) {
        auto prepared=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());if(!prepared.edit.ok)std::printf("%s: %s\n",what,prepared.edit.error.c_str());
        return prepared.edit.ok && clip_edit::commitMaterial(*target.store,prepared).ok;
    };
    // Each Warp mode keeps the whole row, whichever controls it shows.
    const std::array<std::pair<audio::WarpMode,WarpRow>,4> modes{{
        {audio::WarpMode::Beats,{4,1,63,10.5,1.25,0.75,99.875,8,0}},
        {audio::WarpMode::Tones,{0,0,0,999.999,1000,100,0,256,9007199254740993}},
        {audio::WarpMode::Texture,{32,2,100,1,333.333333333,55.5555555,12.125,128,17}},
        {audio::WarpMode::ComplexPro,{1,0,12,77.7,88.8,0,66.6666666667,77,42}}}};
    for(const auto& [mode,row]:modes) {
        {SQLite::Statement setMode(db,"UPDATE audio_clips SET warp_mode=? WHERE clip_id=7");setMode.bind(1,audio::warpModeName(mode));setMode.exec();}
        putWarpRow(*source.store,7,row);
        const auto modeCapture=clip_edit::captureSampleDefaults(*source.store,7,48000);
        check(modeCapture.ok && modeCapture.settings->warpMode==audio::warpModeName(mode) && sameControls(modeCapture.settings->warpControls,row),"each Warp mode captures all nine controls");
        check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::None,"each Warp mode saves its default");
        Project modeTarget;
        check(recall(modeTarget,audio::warpModeName(mode)) && modeTarget.store->db().execAndGet("SELECT warp_mode FROM audio_clips WHERE clip_id=7").getString()==audio::warpModeName(mode) &&
              hasWarpRow(*modeTarget.store,7,row),"a dropped sample gets the saved Warp mode and all nine controls");
    }
    {SQLite::Statement setMode(db,"UPDATE audio_clips SET warp_mode='re-pitch' WHERE clip_id=7");setMode.exec();}
    putWarpRow(*source.store,7,all);
    check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::None && index->sampleSettings(captured.hash).data==captured.settings,"the first default is saved again");

    Project target;
    check(recall(target,"recall"),"an import of the same sample uses its saved default");
    auto& to=target.store->db();
    const auto originRow="SELECT count(*) FROM clip_beat_origins WHERE clip_id=7 AND origin_ticks="+std::to_string(q/2);
    check(hasWarpRow(*target.store,7,all),"the new clip gets all nine saved Warp controls");
    check(to.execAndGet(originRow).getInt()==1,"the new clip gets the saved 1.1.1 position");
    History history(*target.store);
    check(history.undo().ok && to.execAndGet("SELECT count(*) FROM clip_warp_settings").getInt()==0 && to.execAndGet("SELECT count(*) FROM clip_beat_origins").getInt()==0 && to.execAndGet("SELECT count(*) FROM clips").getInt()==0,"one Undo takes the clip away with its Warp controls and 1.1.1 position");
    check(history.redo().ok && hasWarpRow(*target.store,7,all) && to.execAndGet(originRow).getInt()==1,"Redo brings them back without the Library");

    // A default in the version 1 shape, as every saved default was before this change.
    auto older=*captured.settings;older.warpControls.reset();older.beatOriginTicks.reset();
    const auto oldJson=library::encodeSampleSettings(older);
    check(oldJson.at("version")==1 && oldJson.size()==34 && !oldJson.contains("clip_warp_settings") && !oldJson.contains("beat_origin_ticks"),"the older default is in the version 1 shape");
    const auto put=[&](const std::string& text){SQLite::Database native(media::pathUtf8(libraryPath),SQLite::OPEN_READWRITE);SQLite::Statement update(native,"UPDATE annotations SET payload=? WHERE hash=?");update.bind(1,text);update.bind(2,captured.hash);update.exec();};
    put(Payload{{"tags",Payload::array()},{"bpm",nullptr},{"rating",nullptr},{"sample_settings",oldJson}}.dump());
    Project legacy;
    check(recall(legacy,"older default"),"an older saved default still loads");
    auto& was=legacy.store->db();
    check(was.execAndGet("SELECT count(*) FROM clip_warp_settings").getInt()==0 && was.execAndGet("SELECT count(*) FROM clip_beat_origins").getInt()==0,"an older saved default adds no Warp controls and no 1.1.1 position");
    const auto image=[](Store& store) {
        auto copied=clip_edit::copyClip(store,7,48000.0);if(!copied.ok)throw std::runtime_error(copied.error);
        copied.image["children"].erase("clip_warp_settings");copied.image["children"].erase("clip_beat_origins");
        if(copied.image.contains("audioSource"))copied.image["audioSource"].erase("folder"); // each project's own folder
        return copied.image;
    };
    check(image(*legacy.store)==image(*target.store),"apart from those two rows, the older default makes the same clip");

    // The saved default checks the 1.1.1 position by the rule of the song's
    // `clip_beat_origins` table, not by the rule of the Set 1.1.1 Here command
    // (a point before the end of the map). A position the table takes past the
    // end of the map is saved and recalled as the clip holds it.
    {
        Project late;original(late,true);
        late.store->db().exec("INSERT INTO clip_beat_origins(clip_id,origin_ticks) VALUES(7,"+std::to_string(3*q)+")");
        const auto past=clip_edit::captureSampleDefaults(*late.store,7,48000);
        check(past.ok && past.settings->warpMarkers && past.settings->beatOriginTicks==3*q,"a 1.1.1 position past the end of the Warp map is saved as the clip holds it");
        check(past.ok && clip_edit::saveSampleDefaults(*late.store,7,48000,*index,error)==library::SampleSettingsProblem::None,"the Library takes it");
        Project lateTarget;
        check(recall(lateTarget,"late origin") && lateTarget.store->db().execAndGet("SELECT count(*) FROM clip_beat_origins WHERE clip_id=7 AND origin_ticks="+std::to_string(3*q)).getInt()==1,"a dropped sample gets it back");
    }

    // A default from a newer ADI is refused in a plain sentence and kept as it is.
    auto newer=library::encodeSampleSettings(*captured.settings);newer["clip_future"]=1;
    const auto text=Payload{{"sample_settings",newer}}.dump();put(text);
    Project other;auto refused=clip_edit::prepareImportAudio(*other.store,other.options(source.source()),48000,index.get());
    check(!refused.edit.ok && refused.edit.error=="its saved default holds a setting this ADI does not know." && other.store->db().execAndGet("SELECT count(*) FROM ops").getInt()==0,"a default with a field this ADI does not know is refused in a plain sentence");
    {SQLite::Database native(media::pathUtf8(libraryPath),SQLite::OPEN_READONLY);SQLite::Statement get(native,"SELECT payload FROM annotations WHERE hash=?");get.bind(1,captured.hash);check(get.executeStep() && get.getColumn(0).getString()==text,"the newer default stays in the Library byte for byte");}
    // A Warp control this ADI does not know is a newer setting too.
    auto newerControl=library::encodeSampleSettings(*captured.settings);newerControl["clip_warp_settings"]["grain_future"]=1;
    put(Payload{{"sample_settings",newerControl}}.dump());
    Project another;auto refusedControl=clip_edit::prepareImportAudio(*another.store,another.options(source.source()),48000,index.get());
    check(!refusedControl.edit.ok && refusedControl.edit.error=="its saved default holds a setting this ADI does not know." && another.store->db().execAndGet("SELECT count(*) FROM ops").getInt()==0,
          "a default with a Warp control this ADI does not know is refused in the same plain sentence");
    check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::Unsupported && error=="This sample already has a saved default from a newer ADI. Nothing was saved.",
          "Save Default Clip does not write over a default with a Warp control this ADI does not know");
}
// One rule for Save Default Clip: the clip's own Warp controls and 1.1.1
// position are kept, while clip envelopes and RAM mode (also a Session clip's
// RAM mode in clip_launch) refuse the whole save and keep the earlier default,
// Warp controls and all.
void warpWithRefusals() {
    Project source,target;original(source,true);auto& db=source.store->db();
    test::applyClipModulation(db);
    OpRequest scene;scene.opType="scene.create";scene.payload={{"id",1},{"ord",0},{"name","Scene 1"}};
    OpRequest assign;assign.opType="session.setSlotClip";assign.payload={{"track",1},{"scene",1},{"clip",7}};
    check(OpJournal(*source.store).commit(scene).ok && OpJournal(*source.store).commit(assign).ok,"the Warp clip sits in a Session slot");
    const WarpRow first{8,2,37,45.5,201.25,12.5,40.125,96,3},second{4,1,63,10.5,1.25,0.75,99.875,8,0};
    putWarpRow(*source.store,7,first);
    db.exec("INSERT INTO clip_beat_origins(clip_id,origin_ticks) VALUES(7,"+std::to_string(q/2)+")");
    test::TempDirectory home{"sample_defaults","warp_refusals"};std::string error;auto index=library::Index::open(home.path()/"library.sqlite",error,false);if(!index)throw std::runtime_error(error);
    const auto captured=clip_edit::captureSampleDefaults(*source.store,7,48000);
    check(captured.ok && clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::None,"a Warp clip without envelopes or RAM mode saves its default");
    if(!captured.ok)return;
    const auto keptFirst=[&] {
        const auto kept=index->sampleSettings(captured.hash);
        return kept.data && sameControls(kept.data->warpControls,first) && kept.data->beatOriginTicks==q/2;
    };
    check(keptFirst(),"the saved default holds the clip's own Warp controls and 1.1.1 position");
    putWarpRow(*source.store,7,second);
    db.exec("UPDATE clip_beat_origins SET origin_ticks="+std::to_string(q)+" WHERE clip_id=7");
    clip_mod::Envelope envelope;envelope.end=envelope.length=2*q;envelope.points={{0,0,0,0,0,0,1},{q,1,0,0,0,0,2}};
    OpRequest draw;draw.opType="audioClip.setEnvelope";draw.payload=clip_mod::edit(7,clip_mod::Gain,envelope);
    check(OpJournal(*source.store).commit(draw).ok,"draw an envelope on the Warp clip");
    error.clear();
    check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::Invalid && error.find("envelope")!=std::string::npos && keptFirst(),
          "an envelope refuses the save of a clip with its own Warp controls, and the earlier default keeps its own");
    db.exec("DELETE FROM clip_modulation");
    OpRequest ram;ram.opType="session.setLaunchSettings";ram.payload={{"clip",7},{"ram",true}};
    check(OpJournal(*source.store).commit(ram).ok,"turn on RAM mode for the Session clip");
    error.clear();
    check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::Invalid && error.find("RAM")!=std::string::npos && keptFirst(),
          "RAM mode refuses the save of a clip with its own Warp controls, and the earlier default keeps its own");
    auto drop=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());
    check(drop.edit.ok && clip_edit::commitMaterial(*target.store,drop).ok && hasWarpRow(*target.store,7,first) &&
              target.store->db().execAndGet("SELECT count(*) FROM clip_beat_origins WHERE clip_id=7 AND origin_ticks="+std::to_string(q/2)).getInt()==1,
          "after both refusals a drop gets the earlier Warp controls and 1.1.1 position");
    ram.payload={{"clip",7},{"ram",false}};
    error.clear();
    const auto later=OpJournal(*source.store).commit(ram).ok?clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error):library::SampleSettingsProblem::Invalid;
    const auto now=index->sampleSettings(captured.hash);
    check(later==library::SampleSettingsProblem::None && now.data && sameControls(now.data->warpControls,second) && now.data->beatOriginTicks==q,
          "with RAM mode off again the save keeps the new Warp controls and 1.1.1 position");
}
void unwarpedTransposed() {
    // A 1 s source window pitched down 12 semitones plays for 2 s; a Start or Loop
    // past 1 s must recall cleanly and preserve the pitched duration.
    test::TempDirectory home{"sample_defaults","unwarped_transposed"};
    std::string error;
    auto index=library::Index::open(home.path()/"library.sqlite",error,false);
    if(!index)throw std::runtime_error(error);
    {
        Project source,target;original(source);
        source.store->db().exec("UPDATE audio_clips SET transpose_semis=-12 WHERE clip_id=7;"
                                "UPDATE clips SET content_offset_ticks=13837824,length_ns=800000000,fade_in_ticks=0,fade_out_ticks=0 WHERE id=7;"
                                "UPDATE clip_playback_details SET content_offset_ns=1200000000,source_end_ns=2000000000,"
                                "in_begin_ns=NULL,in_end_ns=NULL,out_begin_ns=NULL,out_end_ns=NULL WHERE clip_id=7");
        check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::None,
              "save unwarped pitched-down sample defaults starting past unpitched length");
        auto recalled=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());
        if(!recalled.edit.ok)std::printf("pitch recall: %s\n",recalled.edit.error.c_str());
        check(recalled.edit.ok && clip_edit::commitMaterial(*target.store,recalled).ok,
              "pitched-down sample defaults starting past 1 s recall instead of refusing every drop");
        if(recalled.edit.ok) {
            check(target.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64()==800000000,
                  "recalled pitched-down clip keeps its full 800 ms extent after the 1.2 s Start");
            const auto expected=render(*source.store,48000,Precision::Float64,38400);
            const auto actual=render(*target.store,48000,Precision::Float64,38400);
            check(expected==actual && std::any_of(actual.begin(),actual.end(),[](double x){return x!=0;}),
                  "recalled pitched-down clip plays identical non-silent PCM to the saved clip");
        }
    }
    {
        Project source,target;original(source);
        source.store->db().exec("UPDATE audio_clips SET transpose_semis=-12 WHERE clip_id=7;"
                                "UPDATE clips SET loop_enabled=1,loop_start_ticks=5765760,loop_len_ticks=11531520,"
                                "content_offset_ticks=0,length_ns=1500000000,fade_in_ticks=0,fade_out_ticks=0 WHERE id=7;"
                                "UPDATE clip_playback_details SET content_offset_ns=0,source_end_ns=2000000000,"
                                "loop_begin_ns=500000000,loop_end_ns=1500000000 WHERE clip_id=7");
        const auto saved=clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error);
        if(saved!=library::SampleSettingsProblem::None)std::printf("loop save: %s\n",error.c_str());
        check(saved==library::SampleSettingsProblem::None,"save unwarped pitched-down loop extending past unpitched length");
        auto recalled=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());
        if(!recalled.edit.ok)std::printf("pitch recall: %s\n",recalled.edit.error.c_str());
        check(recalled.edit.ok && clip_edit::commitMaterial(*target.store,recalled).ok &&
                  target.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64()==1500000000,
              "pitched-down loop defaults recall cleanly with full loop end");
    }
    {
        Project source,target;original(source);
        source.store->db().exec("UPDATE audio_clips SET transpose_semis=12 WHERE clip_id=7;"
                                "UPDATE clips SET content_offset_ticks=0,length_ns=500000000,fade_in_ticks=0,fade_out_ticks=0 WHERE id=7;"
                                "UPDATE clip_playback_details SET content_offset_ns=0,source_end_ns=NULL WHERE clip_id=7");
        check(clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error)==library::SampleSettingsProblem::None,
              "save unwarped pitched-up sample defaults without explicit source_end_ns");
        auto recalled=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());
        if(!recalled.edit.ok)std::printf("pitch recall: %s\n",recalled.edit.error.c_str());
        check(recalled.edit.ok && clip_edit::commitMaterial(*target.store,recalled).ok &&
                  target.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64()==500000000,
              "pitched-up unwarped defaults recall at 0.5 s rather than 1.0 s with trailing silence");
    }
    {
        // Version 2 of the default: the clip's own Warp controls and 1.1.1 position
        // travel with an unwarped pitched-down clip, which still recalls at its pitched length.
        Project source,target;original(source);
        source.store->db().exec("UPDATE audio_clips SET transpose_semis=-12 WHERE clip_id=7;"
                                "UPDATE clips SET content_offset_ticks=13837824,length_ns=800000000,fade_in_ticks=0,fade_out_ticks=0 WHERE id=7;"
                                "UPDATE clip_playback_details SET content_offset_ns=1200000000,source_end_ns=2000000000,"
                                "in_begin_ns=NULL,in_end_ns=NULL,out_begin_ns=NULL,out_end_ns=NULL WHERE clip_id=7");
        const WarpRow row{16,1,50,30.5,120.25,7.5,33.125,32,5};
        putWarpRow(*source.store,7,row);
        source.store->db().exec("INSERT INTO clip_beat_origins(clip_id,origin_ticks) VALUES(7,"+std::to_string(q)+")");
        const auto saved=clip_edit::saveSampleDefaults(*source.store,7,48000,*index,error);
        if(saved!=library::SampleSettingsProblem::None)std::printf("pitch warp save: %s\n",error.c_str());
        check(saved==library::SampleSettingsProblem::None,"save an unwarped pitched-down default with its own Warp controls and 1.1.1 position");
        auto recalled=clip_edit::prepareImportAudio(*target.store,target.options(source.source()),48000,index.get());
        if(!recalled.edit.ok)std::printf("pitch warp recall: %s\n",recalled.edit.error.c_str());
        check(recalled.edit.ok && clip_edit::commitMaterial(*target.store,recalled).ok &&
                  target.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=7").getInt64()==800000000 && hasWarpRow(*target.store,7,row) &&
                  target.store->db().execAndGet("SELECT count(*) FROM clip_beat_origins WHERE clip_id=7 AND origin_ticks="+std::to_string(q)).getInt()==1,
              "a pitched-down version 2 default recalls its pitched length, its Warp controls and its 1.1.1 position");
        if(recalled.edit.ok) {
            const auto expected=render(*source.store,48000,Precision::Float64,38400);
            const auto actual=render(*target.store,48000,Precision::Float64,38400);
            check(expected==actual && std::any_of(actual.begin(),actual.end(),[](double x){return x!=0;}),
                  "the recalled pitched-down clip with its Warp controls plays the saved clip's PCM");
        }
    }
}
}
int main(){try{ordinary();warped();envelopeDefaults();sessionRamDefaults();warpValuesTravel();warpWithRefusals();unwarpedTransposed();loopsAndMarkers();pinnedEndAndSignedTrim();signedTrimRounding();guards();atomicRecall();}catch(const std::exception& e){++failures;std::printf("EXCEPTION: %s\n",e.what());}std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;}
