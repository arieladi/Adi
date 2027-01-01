// SPDX-License-Identifier: AGPL-3.0-or-later
#include "test_groups.hpp"
#include "replace_operator_new.hpp"
#include "temp_directory.hpp"
#include "clip_modulation_fixture.hpp"
#include "adi/groove.hpp"
#include "adi/groove_edit.hpp"
#include "groove_fixture.hpp"
#include "adi/blob.hpp"
#include "adi/engine/clip_modulation.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_timing_cache.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/session.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/warp_onset_cache.hpp"
#include "adi/engine/warp_projection.hpp"
#include "adi/engine/warp_clip_player.hpp"
#include "adi/engine/warp_r3_pages.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/clip_commands.hpp"
#include "adi/material_commands.hpp"
#include "adi/digest.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/edit_plan.hpp"
#include "adi/textproj_store.hpp"
#include "adi/textproj.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <new>
#include <numbers>
#include <stop_token>
#include <string_view>
#include <thread>
namespace {std::atomic<unsigned> callbackAllocations{0};}
void adi::test::countReplacedNew() noexcept{if(adi::audio::onAudioThread)++callbackAllocations;}
namespace {
using namespace adi;using namespace adi::engine;constexpr std::int64_t q=textproj::kPPQ;
constexpr auto workerDeadlockGuard = std::chrono::seconds(60);
int checks=0,failures=0;
void check(bool ok,const char* text){++checks;if(!ok){++failures;std::printf("FAIL %s\n",text);}}

void waitForWarpPages(Session& session) {
    auto* clips = session.clips();
    if (!clips) throw std::runtime_error("warped project has no clip playback");
    if (clips->prime(workerDeadlockGuard)) return;
    if (const auto problems = clips->decodeProblems(); !problems.empty())
        throw std::runtime_error("prepare warped PCM pages: " + problems.front());
    throw std::runtime_error("warped PCM page readiness deadline expired");
}

struct Fixture {
    test::TempDirectory temporary{"warp_playback","project"};std::unique_ptr<Store> store;Session session;
    explicit Fixture(std::uint32_t sourceRate=48000) {
        StoreError error{};store=Store::createEmpty(temporary.path()/"song.adi",error);if(!store)throw std::runtime_error(toString(error));
        const auto frames=sourceRate/4;std::vector<float> input(static_cast<std::size_t>(frames)*2);
        for(std::uint32_t frame=0;frame<frames;++frame)for(std::size_t channel=0;channel<2;++channel)
            input[static_cast<std::size_t>(frame)*2+channel]=static_cast<float>(0.25*std::sin(2*std::numbers::pi*(channel==0?440:660)*frame/sourceRate));
        {audio::WavWriter writer(temporary.path()/"source.wav",sourceRate,2,audio::WavFormat::Float32);writer.write(input.data(),frames);writer.close();}
        auto& db=store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Warp'),(9,'master','Main');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'warp-source','source.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'audio',0,5765760)");
        {SQLite::Statement row(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode) VALUES(7,1,?,1,'complex')");row.bind(1,frames);row.exec();}
        const auto markers=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{frames,q}},frames);
        {SQLite::Statement row(db,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");row.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size()));row.exec();}
        db.exec("INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns) VALUES(7,0,250000000,0,250000000)");
    }
    void load(Precision width) {
        SessionSpec spec{2,48000,1024};spec.precision=width;session.graph().setFadeFrames(0);
        if(!session.load(*store,{},spec))throw std::runtime_error(session.error());
        session.transport().locate(0);session.transport().play();
    }
    std::vector<double> render(std::size_t frames,Precision width) { return renderSession(session,frames,width); }
    static std::vector<double> renderSession(Session& session,std::size_t frames,Precision width) {
        std::vector<double> result(frames*2);std::array<float,2048> narrow{};std::array<double,2048> wide{};
        float* out[]={narrow.data(),narrow.data()+1024};double* out64[]={wide.data(),wide.data()+1024};
        // Compare Arrangement frames at their compensated output positions,
        // including when a seek or play starts the source delay pipeline.
        const auto* graph=session.graph().currentGraph();
        const auto delay=graph?graph->latencySamples():0;
        const auto preroll=static_cast<std::size_t>(std::max<std::int64_t>(0,delay-session.transport().streamedFrames()));
        const auto rawFrames=frames+preroll;
        for(std::size_t first=0;first<rawFrames;) {
            const auto count=static_cast<std::int32_t>(std::min<std::size_t>(1024,rawFrames-first));
            waitForWarpPages(session);
            AudioIo io;io.frames=count;io.numOut=2;if(width==Precision::Float64)io.out64=out64;else io.out=out;
            {audio::CallbackScope scope;session.process(io);}
            for(std::size_t channel=0;channel<2;++channel)for(std::int32_t frame=0;frame<count;++frame) {
                const auto position=first+static_cast<std::size_t>(frame);
                if(position>=preroll)
                    result[(position-preroll)*2+channel]=width==Precision::Float64?wide[channel*1024+static_cast<std::size_t>(frame)]:narrow[channel*1024+static_cast<std::size_t>(frame)];
            }
            first+=static_cast<std::size_t>(count);
        }
        return result;
    }
};
// SC-217. Use identical media, tempo and Warp settings for the dry reference.
// A quarter note here lasts 24,000 frames but occupies 12,000 source frames.
void audioClipModulation() {
    const auto render=[](const char* lane,const char* domain,double first,double last,
                         bool linked=true,bool warped=true,bool repeat=false,
                         const char* mode="beats",bool irregular=false) {
        Fixture f;
        auto& db=f.store->db();
        test::applyClipModulation(db);
        SQLite::Statement update(db,"UPDATE audio_clips SET warp_mode=?");
        update.bind(1,mode);update.exec();
        if(irregular) {
            const auto map=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{4000,q/4},{12000,q}},12000);
            SQLite::Statement pin(db,"UPDATE audio_clips SET warp_markers=?");
            pin.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));pin.exec();
        }
        db.exec("UPDATE clips SET gain_db=-6,loop_enabled=1,loop_start_ticks=0,"
                "loop_len_ticks=5765760,length_ticks=11531520");
        if(!warped)db.exec("UPDATE audio_clips SET warp_enabled=0;UPDATE clips SET loop_enabled=0");
        if(lane) {
            const std::array<AutomationPoint,2> points{{{0,first,0,1,0,0,1},{2*q,last,0,1,0,0,2}}};
            const auto data=writeStream<AutomationPoint>(FourCC::Automation,points);
            SQLite::Statement row(db,"INSERT INTO clip_modulation(id,clip_id,lane,domain,data,linked,"
                "loop_enabled,end_ticks,loop_len_ticks) VALUES(1,7,?,?,?,?,?,11531520,2882880)");
            row.bind(1,lane);row.bind(2,domain);
            row.bind(3,data.data(),static_cast<int>(data.size()));
            row.bind(4,linked?1:0);row.bind(5,repeat?1:0);row.exec();
        }
        f.load(Precision::Float64);
        return f.render(warped?48000u:12000u,Precision::Float64);
    };
    const auto dry=render(nullptr,nullptr,0,0);
    const auto linked=render("gain","ratio",1,0);
    const auto unlinked=render("gain","ratio",1,0,false);
    const auto ownLoop=render("gain","ratio",1,0,false,true,true);
    const auto follows=[&](const auto& samples,std::size_t period) {
        double error=0;
        for(std::size_t i=0;i<48000;++i) {
            const auto factor=1.-static_cast<double>(i%period)/48000.;
            error=std::max(error,std::abs(samples[2*i]-dry[2*i]*factor));
        }
        return error<1e-6;
    };
    check(follows(linked,24000),"SC-217: Gain multiplies the clip level and repeats with the warped clip");
    check(follows(unlinked,48000),"SC-217: an unlinked one-shot fade spans two audio laps");
    check(follows(ownLoop,12000),"SC-217: the independent loop repeats twice per clip lap");
    const auto shifted=render("sample_offset","sixteenths",1,1);
    check(std::equal(shifted.begin(),shifted.begin()+8000,dry.begin()+12000) && shifted!=dry,
          "SC-217: positive Sample Offset reads a sixteenth ahead in Beats");
    const auto marked=render(nullptr,nullptr,0,0,true,true,false,"beats",true);
    const auto displaced=render("sample_offset","sixteenths",1,1,true,true,false,"beats",true);
    check(std::equal(displaced.begin(),displaced.begin()+8000,marked.begin()+12000),
          "SC-217: the same offset follows the moved Warp marker at a quarter beat");
    const auto octave=render("transpose","semitones",12,12);
    int rises=0;
    for(std::size_t i=1000;i<5800;++i)
        if(octave[2*i]<=0 && octave[2*i+2]>0)++rises;
    check(rises>=87 && rises<=89,"SC-217: a 440 Hz tone plays at 880 Hz with a +12 st envelope");
    for(const auto* mode:{"tones","complex","complexPro"}) {
        const auto pitch=render("transpose","semitones",12,12,true,true,false,mode);
        int crossings=0;
        for(std::size_t i=9600;i<19200;++i)
            if(pitch[2*i]<=0 && pitch[2*i+2]>0)++crossings;
        if(std::abs(crossings-176)>6)std::printf("%s octave crossings: %d\n",mode,crossings);
        check(std::abs(crossings-176)<=6,"SC-217: worker Warp voices play the modulated pitch");
    }
    // These placements fall outside the streaming R3 clock or pitch limits.
    // Change pitch halfway through the clip to rule out a fixed shift on load.
    const auto preparedPitch = [&](const char* mode, int reverse, int semis, int bpm) {
        Fixture f;
        auto& db = f.store->db();
        test::applyClipModulation(db);
        SQLite::Statement config(db,"UPDATE audio_clips SET warp_mode=?,reverse=?,transpose_semis=?");
        config.bind(1,mode); config.bind(2,reverse); config.bind(3,semis); config.exec();
        db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,"+std::to_string(bpm)+")");
        clip_mod::Envelope lane;
        lane.end = lane.length = q;
        lane.points = {{0,0,0,1,0,0,1},{q/2-1,0,0,1,0,0,2},{q/2,12,0,1,0,0,3},{q,12,0,1,0,0,4}};
        OpRequest edit;
        edit.opType = "audioClip.setEnvelope";
        edit.payload = clip_mod::edit(7,clip_mod::Transpose,lane);
        check(OpJournal(*f.store).commit(edit).ok,"SC-217: store a changing pitch envelope for prepared playback");
        const auto frames = static_cast<std::size_t>(48000 * 60 / bpm);
        f.load(Precision::Float64);
        const auto pcm = f.render(frames,Precision::Float64);
        const auto crossings = [&](std::size_t start) {
            int count = 0;
            for (auto i = start; i < start + 4800; ++i)
                if (pcm[2*i] <= 0 && pcm[2*i+2] > 0) ++count;
            return count;
        };
        const int low = crossings(3600), high = crossings(frames/2 + 3600);
        const auto expected = 44. * std::exp2(static_cast<double>(semis)/12.);
        std::printf("Prepared %s reverse %d pitch %d bpm %d: %d then %d crossings\n",mode,reverse,semis,bpm,low,high);
        check(std::abs(low-expected) < 6. && std::abs(high-2.*expected) < 9.,
              "SC-217: prepared Warp changes pitch at the envelope step on the playback clock");
    };
    for (const char* mode : {"tones","complex","complexPro"}) preparedPitch(mode,1,0,120);
    preparedPitch("complex",0,14,120);
    preparedPitch("complex",0,0,80);
    const WarpArrangementClock clock(std::span<const rows::TempoEvent>{},48000.);
    clip_mod::Lanes controls;
    controls[clip_mod::Transpose].points={{0,0,0,1,0,0,1},{q,12,0,1,0,0,2}};
    const ClipModulation clamped(clock,controls,0,0,0,0,42);
    check(std::abs(clamped.pitch(q)-std::sqrt(2.))<1e-9,
          "SC-217: modulation adds to 42 st and clips the sum at 48 st");
    const ClipModulation ramp(clock,controls,0,0,0,0,0);
    check(std::abs(ramp.meanPitch(0,q)-1./std::log(2.))<1e-9,
          "SC-217: a linear pitch ramp advances by the integral of its rate");
    const auto raw=render(nullptr,nullptr,0,0,true,false);
    check(render("gain","ratio",0,0,true,false)==raw && render("transpose","semitones",12,12,true,false)==raw,
          "SC-217: Warp off bypasses saved Gain and Transposition");
    {
        const auto preparedFormantRatio = [](double formantsPercent) {
            Fixture f;
            constexpr std::uint32_t vowelFrames = 24000;
            std::vector<float> vowel(static_cast<std::size_t>(vowelFrames) * 2);
            for (std::uint32_t frame = 0; frame < vowelFrames; ++frame) {
                double sample = 0;
                for (int harmonic = 1; harmonic <= 30; ++harmonic) {
                    const double hz = harmonic * 100.0;
                    const double band = (hz - 1000.0) / 320.0;
                    sample += 0.07 * std::exp(-band * band) *
                        std::sin(2 * std::numbers::pi * hz * frame / 48000.0);
                }
                vowel[static_cast<std::size_t>(frame) * 2] = static_cast<float>(sample);
                vowel[static_cast<std::size_t>(frame) * 2 + 1] = static_cast<float>(sample);
            }
            {
                audio::WavWriter writer(f.temporary.path() / "source.wav", 48000, 2, audio::WavFormat::Float32);
                writer.write(vowel.data(), vowelFrames);
                writer.close();
            }
            auto& db = f.store->db();
            test::applyClipModulation(db);
            const auto map = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {vowelFrames, q}}, vowelFrames);
            SQLite::Statement clip(db, "UPDATE audio_clips SET src_len_frames=?,warp_mode='complexPro',reverse=1,warp_markers=? WHERE clip_id=7");
            clip.bind(1, static_cast<std::int64_t>(vowelFrames));
            clip.bind(2, map.bytes.data(), static_cast<int>(map.bytes.size()));
            clip.exec();
            db.exec("UPDATE clip_playback_details SET source_end_ns=500000000,loop_end_ns=500000000 WHERE clip_id=7");
            SQLite::Statement settings(db, "INSERT INTO clip_warp_settings(clip_id,formants) VALUES(7,?)");
            settings.bind(1, formantsPercent);
            settings.exec();
            const std::array<AutomationPoint, 2> pts{{{0, 12.0, 0.f, 0, 0, 0, 1}, {q, 12.0, 0.f, 0, 0, 0, 2}}};
            const auto blob = writeStream<AutomationPoint>(FourCC::Automation, pts);
            SQLite::Statement mod(db, "INSERT INTO clip_modulation(id,clip_id,lane,domain,data,linked,loop_enabled,end_ticks,loop_len_ticks) "
                                      "VALUES(1,7,'transpose','semitones',?,1,0,5765760,5765760)");
            mod.bind(1, blob.data(), static_cast<int>(blob.size()));
            mod.exec();
            f.load(Precision::Float64);
            const auto pcm = f.render(vowelFrames, Precision::Float64);
            const auto bandPower = [&](double low) {
                double total = 0;
                for (int harmonic = 0; harmonic < 3; ++harmonic) {
                    const double step = 2 * std::numbers::pi * (low + harmonic * 200.0) / 48000.0;
                    double re = 0, im = 0;
                    for (std::size_t i = 4000; i + 4000 < vowelFrames; ++i) {
                        re += pcm[i * 2] * std::cos(step * static_cast<double>(i));
                        im += pcm[i * 2] * std::sin(step * static_cast<double>(i));
                    }
                    total += re * re + im * im;
                }
                return total;
            };
            return bandPower(800.0) / bandPower(1800.0);
        };
        check(preparedFormantRatio(100.0) > preparedFormantRatio(0.0) * 5.0,
              "SC-217: prepared Complex Pro post-stretcher honors clip Formants during Transpose modulation");
    }
}
void beatsPreserveBarFadeRender() {
    Fixture f;
    auto& db = f.store->db();
    db.exec("UPDATE audio_clips SET warp_mode='beats';"
            "INSERT INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope) VALUES(7,1,0,10);"
            "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,3,4)");
    auto model = rows::readModel(*f.store);
    auto& row = model.clips.front();
    auto& audioRow = model.audioClips.front();
    row.lengthTicks = 4*q;
    audioRow.warpMarkers = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{12000,4*q}}},12000).bytes;
    model.media.front().channels = 2;
    model.media.front().hashBlake3 = media::blake3File(f.temporary.path()/"source.wav").hex;
    const auto render = [&](int local) {
        if (local) { row.signatureNumerator=local; row.signatureDenominator=4; }
        const auto out = f.temporary.path()/("fades-"+std::to_string(local)+".wav");
        renderClipFadesIntoAudio(*f.store,model,row,audioRow,f.temporary.path()/"source.wav",out,48000);
        audio::WavReader reader(out);
        const auto frames = static_cast<std::uint32_t>(reader.frames());
        std::vector<float> pcm(static_cast<std::size_t>(frames)*2);
        if (reader.read(pcm.data(),frames)!=frames) throw std::runtime_error("read the rendered clip");
        return pcm;
    };
    const auto inherited = render(0);
    const auto three = render(3);
    check(!three.empty() && three != render(4) && inherited == three,
          "SC-211: writing fades uses the song's 3/4 bar when the clip has no meter");
}
void renderClipFadesKeepsModulationAndGroove() {
    {
        Fixture f;
        auto& db = f.store->db();
        test::applyClipModulation(db);
        db.exec("UPDATE audio_clips SET warp_mode='beats'");
        const auto src = f.temporary.path() / "source.wav";
        auto model = rows::readModel(*f.store);
        model.media.front().channels = 2;
        model.media.front().hashBlake3 = media::blake3File(src).hex;
        const auto render = [&](const char* name) {
            const auto out = f.temporary.path() / name;
            renderClipFadesIntoAudio(*f.store, model, model.clips.front(), model.audioClips.front(), src, out, 48000);
            audio::WavReader reader(out);
            const auto frames = static_cast<std::uint32_t>(reader.frames());
            std::vector<float> pcm(static_cast<std::size_t>(frames) * 2);
            if (reader.read(pcm.data(), frames) != frames) throw std::runtime_error("read modulated fade render");
            return pcm;
        };
        const auto plain = render("fade-plain.wav");
        clip_mod::Envelope gain;
        gain.end = gain.length = q;
        gain.points = {{0, 0.5, 0, 1, 0, 0, 1}, {q, 0.5, 0, 1, 0, 0, 2}};
        OpRequest edit;
        edit.opType = "audioClip.setEnvelope";
        edit.payload = clip_mod::edit(7, clip_mod::Gain, gain);
        if (!OpJournal(*f.store).commit(edit).ok) throw std::runtime_error("commit clip gain modulation");
        const auto modulated = render("fade-modulated.wav");
        double maxError = 0.0;
        for (std::size_t i = 0; i < plain.size() && i < modulated.size(); ++i)
            maxError = std::max(maxError, std::abs(static_cast<double>(modulated[i]) - static_cast<double>(plain[i]) * 0.5));
        check(!plain.empty() && modulated.size() == plain.size() && modulated != plain && maxError < 1e-5,
              "writing fades into audio preserves clip modulation envelopes");
    }
    {
        Fixture f;
        auto& db = f.store->db();
        test::applyGrooves(db);
        db.exec("UPDATE audio_clips SET warp_mode='re-pitch';"
                "UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,length_ticks=11531520");
        OpRequest add;
        add.opType = "groove.set";
        add.payload = groove::edit(1, groove::swings().at(-5));
        if (!OpJournal(*f.store).commit(add).ok) throw std::runtime_error("add audio groove for fade render");
        db.exec("INSERT INTO clip_grooves VALUES(7,1);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
                "VALUES(1,'track',9,'grooveAmount','real','%',0,130)");
        const std::array<AutomationPoint, 2> amounts{{{q / 4, 100., 0, 1, 0, 0, 1}, {3 * q / 4, 0., 0, 1, 0, 0, 2}}};
        const auto lane = writeStream<AutomationPoint>(FourCC::Automation, amounts, 1, StreamFlags::SortedByTime);
        if (!f.store->putAutomationData(1, std::nullopt, lane)) throw std::runtime_error("store groove amount lane");
        const auto src = f.temporary.path() / "source.wav";
        auto model = rows::readModel(*f.store);
        model.media.front().channels = 2;
        model.media.front().hashBlake3 = media::blake3File(src).hex;
        const auto render = [&](const char* name) {
            const auto out = f.temporary.path() / name;
            renderClipFadesIntoAudio(*f.store, model, model.clips.front(), model.audioClips.front(), src, out, 48000);
            audio::WavReader reader(out);
            const auto frames = static_cast<std::uint32_t>(reader.frames());
            std::vector<float> pcm(static_cast<std::size_t>(frames) * 2);
            if (reader.read(pcm.data(), frames) != frames) throw std::runtime_error("read grooved fade render");
            return pcm;
        };
        const auto grooved = render("fade-grooved.wav");
        f.load(Precision::Float32);
        const auto live = f.render(48000, Precision::Float32);
        db.exec("DELETE FROM clip_grooves");
        const auto straight = render("fade-straight.wav");
        double maxError = 0.0;
        for (std::size_t i = 0; i < grooved.size() && i < live.size(); ++i)
            maxError = std::max(maxError, std::abs(static_cast<double>(grooved[i]) - live[i]));
        check(grooved.size() == live.size() && grooved != straight && maxError < 1e-5,
              "writing fades into audio preserves assigned grooves and Main groove automation");
    }
    {
        Fixture f;
        auto& db = f.store->db();
        test::applyClipModulation(db);
        test::applyGrooves(db);
        const auto src = f.temporary.path() / "source.wav";
        const auto digest = media::blake3File(src);
        {
            SQLite::Statement mediaUpdate(db,
                "UPDATE media_files SET hash_blake3=?,orig_name='source.wav',sample_rate=48000,channels=2,frames=12000 WHERE id=1");
            mediaUpdate.bind(1, digest.hex);
            mediaUpdate.exec();
        }
        db.exec("UPDATE audio_clips SET warp_mode='beats';"
                "UPDATE clips SET fade_in_ticks=1441440 WHERE id=7");
        OpRequest addGroove;
        addGroove.opType = "groove.set";
        addGroove.payload = groove::edit(1, groove::swings().at(-5));
        if (!OpJournal(*f.store).commit(addGroove).ok) throw std::runtime_error("add groove for flatten cleanup");
        db.exec("INSERT INTO clip_grooves VALUES(7,1)");
        clip_mod::Envelope gain;
        gain.end = gain.length = q;
        gain.points = {{0, 0.5, 0, 1, 0, 0, 1}, {q, 0.5, 0, 1, 0, 0, 2}};
        OpRequest addMod;
        addMod.opType = "audioClip.setEnvelope";
        addMod.payload = clip_mod::edit(7, clip_mod::Gain, gain);
        if (!OpJournal(*f.store).commit(addMod).ok) throw std::runtime_error("add clip modulation for flatten cleanup");
        clip_edit::WriteFadesOptions flatten;
        flatten.clipId = 7;
        flatten.mediaId = 2;
        flatten.importedUtc = 1'700'000'000'000'000;
        flatten.flattenAtSampleRate = 48000;
        auto prepared = clip_edit::prepareWriteFadesIntoAudio(*f.store, flatten);
        check(prepared.edit.ok, ("prepare flattened fades: " + prepared.edit.error).c_str());
        if (prepared.edit.ok) {
            const auto committed = clip_edit::commitMaterial(*f.store, prepared);
            check(committed.ok, ("commit flattened fades: " + committed.error).c_str());
            check(db.execAndGet("SELECT count(*) FROM clip_modulation WHERE clip_id=7").getInt() == 0 &&
                      db.execAndGet("SELECT count(*) FROM clip_grooves WHERE clip_id=7").getInt() == 0,
                  "flattening fades clears baked clip modulation and groove rows");
            History history(*f.store);
            check(history.undo().ok &&
                      db.execAndGet("SELECT count(*) FROM clip_modulation WHERE clip_id=7").getInt() == 1 &&
                      db.execAndGet("SELECT count(*) FROM clip_grooves WHERE clip_id=7").getInt() == 1,
                  "undoing flattened fades restores clip modulation and groove rows");
        }
    }
}
// Step test c of 1.30 for the ear: settings made with the Clip View's op in
// a new song play the same after the song is closed and opened again, and
// Undo and Redo after the reopen bring back exactly what was heard.
void warpSettingsPlayAfterReopen() {
    struct Case { const char* mode; int transpose; std::vector<Payload> edits; };
    const std::array<Case,4> cases{{
        {"beats",0,{{{"preserve",16},{"loop_mode",0}},{{"transient_envelope",15}}}},
        {"tones",0,{{{"tones_grain",80}}}},
        {"texture",0,{{{"texture_grain",32.5}},{{"fluctuation",70},{"seed",9}}}},
        {"complexPro",7,{{{"formants",0}},{{"envelope",200}}}},
    }};
    for(const auto& c:cases) {
        const std::string label=std::string("SC-211 ")+c.mode;
        const auto ok=[&](bool condition,const char* what){check(condition,(label+": "+what).c_str());};
        Fixture f;
        const auto file=f.temporary.path()/"song.adi";
        {
            SQLite::Statement mode(f.store->db(),"UPDATE audio_clips SET warp_mode=?,transpose_semis=? WHERE clip_id=7");
            mode.bind(1,c.mode);mode.bind(2,static_cast<double>(c.transpose));mode.exec();
        }
        const auto hear=[&](Store& store) {
            Session session;
            SessionSpec spec{2,48000,1024};spec.precision=Precision::Float32;session.graph().setFadeFrames(0);
            if(!session.load(store,{},spec))throw std::runtime_error(session.error());
            session.transport().locate(0);session.transport().play();
            auto pcm=Fixture::renderSession(session,22000,Precision::Float32);
            ok(session.problems().empty() && session.clips()->underrunSamples()==0,"the clip plays without gaps");
            return pcm;
        };
        const auto plain=hear(*f.store);
        for(const auto& edit:c.edits) {
            OpRequest request;request.opType="audioClip.setWarpSettings";request.payload={{"id",7},{"settings",edit}};
            ok(OpJournal(*f.store).commit(request).ok,"the Clip View's edit commits");
        }
        const auto heard=hear(*f.store);
        const auto saved=readClipWarpSettings(f.store->db());
        ok(heard!=plain,"the settings change what is heard");
        ok(f.store->close(),"the song closes");
        f.store.reset();
        StoreError error{};
        f.store=Store::open(file,error);
        ok(f.store && error==StoreError::Ok && !f.store->readOnly() && !f.store->upgradedFromMinor(),
              "the song opens again for writing");
        if(!f.store)return;
        ok(readClipWarpSettings(f.store->db())==saved && hear(*f.store)==heard,
              "after reopening the settings are intact and play the same");
        History history(*f.store);
        bool undone=true;
        for(std::size_t i=0;i<c.edits.size();++i)undone=undone && history.undo().ok;
        ok(undone && readClipWarpSettings(f.store->db()).empty() && hear(*f.store)==plain,
              "Undo after reopening returns to the defaults as they were heard");
        bool redone=true;
        for(std::size_t i=0;i<c.edits.size();++i)redone=redone && history.redo().ok;
        ok(redone && readClipWarpSettings(f.store->db())==saved && hear(*f.store)==heard,
              "Redo plays the settings again");
    }
}
void clipWarpSettings() {
    beatsPreserveBarFadeRender();
    renderClipFadesKeepsModulationAndGroove();
    warpSettingsPlayAfterReopen();
    const auto hear=[](const char* mode, const char* fields, int pitch=7) {
        Fixture f;
        auto& db=f.store->db();
        db.exec(std::string("UPDATE audio_clips SET warp_mode='")+mode+"' WHERE clip_id=7");
        if (std::string_view(mode)=="complexPro") db.exec("UPDATE audio_clips SET transpose_semis="+std::to_string(pitch));
        if (fields) db.exec(std::string("INSERT INTO clip_warp_settings(clip_id) VALUES(7);"
                                        "UPDATE clip_warp_settings SET ")+fields);
        f.load(Precision::Float32);
        auto pcm=f.render(22000,Precision::Float32);
        check(f.session.problems().empty() && f.session.clips()->underrunSamples()==0,
              "SC-211: the stored warp settings play without gaps");
        return pcm;
    };
    Fixture controls;
    auto& db=controls.store->db();
    check(1000+controls.store->schemaMinor()>=kClipBeatOriginSchemaUserVersion && db.tableExists("clip_warp_settings"),
          "SC-211: a new song has the 1.30 Warp settings table, installed by no test");
    check(!controls.store->essentialExtensionProblem(1029).empty() &&
          controls.store->essentialExtensionProblem(1030).empty(),
          "SC-211: readers that ignore Warp settings cannot silently change the sound");
    const auto set=[&](Payload fields) {
        OpRequest request;
        request.opType="audioClip.setWarpSettings";
        request.payload={{"id",7},{"settings",std::move(fields)}};
        return OpJournal(*controls.store).commit(request).ok;
    };
    const auto saved=[&](const char* sql){ return db.execAndGet(sql).getInt(); };
    check(set({{"tones_grain",65},{"formants",50}}) && set({{"preserve",8},{"loop_mode",1}}) &&
          saved("SELECT count(*) FROM clip_warp_settings WHERE preserve=8 AND tones_grain=65 AND formants=50")==1,
          "SC-211: edits to one mode retain the other modes' values");
    check(!set({{"preserve",3}}) && !set({{"seed",-1}}) && !set({{"clip_id",8}}),
          "SC-211: refuse unsupported values and ownership changes");
    check(History(*controls.store).undo().ok &&
          saved("SELECT preserve IS NULL AND tones_grain=65 FROM clip_warp_settings")==1,
          "SC-211: undo one mode to defaults");
    check(History(*controls.store).undo().ok && saved("SELECT count(*) FROM clip_warp_settings")==0 &&
          History(*controls.store).redo().ok && saved("SELECT formants FROM clip_warp_settings")==50,
          "SC-211: Undo removes the first settings row and Redo restores it");
    const auto beats=hear("beats",nullptr);
    check(hear("beats","preserve=16,loop_mode=0,transient_envelope=15")!=beats,
          "SC-211: Beats reads the clip's grid, loop and transient envelope");
    check(hear("beats","preserve=16,loop_mode=0")!=hear("beats","preserve=8,loop_mode=0"),
          "SC-211: grid divisions move the Beats slice boundaries");
    check(hear("tones","tones_grain=80")!=hear("tones",nullptr),
          "SC-211: crossing the Tones grain threshold changes the stretch window");
    check(hear("complexPro","formants=0")!=hear("complexPro",nullptr),
          "SC-211: a transposed Complex Pro clip can let the formants move with pitch");
    const auto high=hear("complexPro","formants=0",48);
    check(std::ranges::any_of(high,[](double v){return std::abs(v)>1e-5;}),
          "SC-211: +48 semitones with Formants at zero remains audible");
    const auto texture=hear("texture","texture_grain=12,fluctuation=80,seed=71");
    check(hear("texture",nullptr)!=texture,"SC-211: Texture uses the clip's grain and fluctuation");
    check(hear("texture","texture_grain=12,fluctuation=80,seed=71")==texture,
          "SC-211: the same stored seed repeats exactly");
    check(hear("texture","texture_grain=12,fluctuation=80,seed=72")!=texture,
          "SC-211: a different Texture seed changes the grains");
}
void modesAndLoops() {
    for(const auto width:{Precision::Float32,Precision::Float64})for(const auto* mode:{"beats","tones","texture","re-pitch","complex","complexPro"}) {
        Fixture f;
        {SQLite::Statement row(f.store->db(),"UPDATE audio_clips SET warp_mode=?");row.bind(1,mode);row.exec();}
        if(std::string_view(mode)=="re-pitch")
            f.store->db().exec("UPDATE audio_clips SET transpose_semis=7 WHERE clip_id=7");
        f.load(width);const auto output=f.render(26000,width);
        if(!f.session.problems().empty())std::printf("mode %s: %s\n",mode,f.session.problems().front().c_str());
        check(f.session.problems().empty(),"actual Session loads every stored warp mode at either native precision");
        if(std::string_view(mode)=="re-pitch")
            check(f.store->db().execAndGet("SELECT transpose_semis FROM audio_clips WHERE clip_id=7").getDouble()==7,
                  "Re-Pitch plays without discarding transposition stored for the other modes");
        double power=0;bool finite=true;
        for(std::size_t frame=18000;frame<22000;++frame){power+=output[frame*2]*output[frame*2];finite=finite && std::isfinite(output[frame*2]);}
        check(finite && power>1,"heard warped PCM continues beyond the old unwarped source-end pin");
        check(std::all_of(output.begin()+48000,output.end(),[](double value){return value==0;}) &&
              f.session.clips()->underrunSamples()==0,"warped clip ends at its projected timeline boundary without underruns");
        f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,length_ticks=11531520");
        check(f.session.refresh(*f.store),"refresh a source musical loop on a warped clip");
        f.session.transport().locate(0);const auto looped=f.render(48000,width);
        check(std::equal(looped.begin(),looped.begin()+48000,looped.begin()+48000),"warped loop uses musical bounds rather than old physical loop pins");
    }
}
std::array<float,2048> hearWarpHead(Session& session) {
    session.transport().locate(0);session.transport().play();
    waitForWarpPages(session);
    std::array<float,2048> samples{};
    float* channels[]={samples.data(),samples.data()+1024};
    AudioIo io;io.frames=1024;io.numOut=2;io.out=channels;
    {audio::CallbackScope scope;session.process(io);}
    return samples;
}
class BeatsOnsetAnalysisProbe {
public:
    explicit BeatsOnsetAnalysisProbe(const std::filesystem::path& source) {
        setWarpOnsetAnalysisHookForTest([this, source](const std::filesystem::path& queuedSource) {
            std::error_code error;
            if (!std::filesystem::equivalent(source, queuedSource, error)) return;
            std::unique_lock lock(mutex_);
            if (++count_ == 1) {
                // A bounded guard if a future load waits for the analysis to finish.
                timedOut_ = !release_.wait_for(lock, workerDeadlockGuard, [this] { return ownerReturned_; });
            }
        });
    }
    ~BeatsOnsetAnalysisProbe() {
        ownerReturned();
        setWarpOnsetAnalysisHookForTest({});
    }
    void ownerReturned() {
        const std::lock_guard lock(mutex_);
        ownerReturned_ = true;
        release_.notify_one();
    }
    bool coldLoadReturned() {
        const std::lock_guard lock(mutex_);
        return count_ == 1 && !timedOut_;
    }
    unsigned count() {
        const std::lock_guard lock(mutex_);
        return count_;
    }
private:
    std::mutex mutex_;
    std::condition_variable release_;
    unsigned count_ = 0;
    bool ownerReturned_ = false;
    bool timedOut_ = false;
};
void longWarpResponse() {
    constexpr std::uint32_t rate=48000,seconds=180,frames=rate*seconds;
    constexpr std::int64_t length=q*400; // stretch 180 source seconds to 200 at 120 BPM
    using Clock=std::chrono::steady_clock;
    test::TempDirectory temporary{"warp_playback","long_beats"};
    const auto project=temporary.path()/"long.adi";
    const auto source=temporary.path()/"source.wav";
    std::vector<float> burst(rate*2);
    for(std::uint32_t frame=0;frame<rate;++frame) {
        // Distinct onsets over the whole sample give Beats material to align.
        const double envelope=(frame%(rate/2))<rate/8?0.25:0.0;
        burst[2*frame]=static_cast<float>(envelope*std::sin(2*std::numbers::pi*440*frame/rate));
        burst[2*frame+1]=static_cast<float>(envelope*std::sin(2*std::numbers::pi*660*frame/rate));
    }
    {
        audio::WavWriter writer(source,rate,2,audio::WavFormat::Float32);
        // The cold request must miss even if a previous test left a cache.
        const auto stamp=static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());
        for(std::size_t sample=0;sample<8;++sample)
            burst[burst.size()-1-sample]=static_cast<float>((stamp>>(8*sample))&255u)/65536.0f;
        for(std::uint32_t second=0;second<seconds;++second)writer.write(burst.data(),rate);
        writer.close();
    }
    const auto digest=media::blake3File(source);
    if(!digest)throw std::runtime_error("hash long warp fixture");
    StoreError error{};
    auto store=Store::createEmpty(project,error);
    if(!store)throw std::runtime_error(toString(error));
    {
        auto& db=store->db();
        db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Warp'),(2,'audio','Other'),(9,'master','Main')");
        SQLite::Statement media(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                                   "VALUES(1,?,'source.wav','wav',48000,2,?)");
        media.bind(1,digest.hex);media.bind(2,frames);media.exec();
        SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'audio',0,?)");
        clip.bind(1,length);clip.exec();
        const auto markers=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{frames,length}},frames);
        SQLite::Statement audio(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                                   "VALUES(7,1,?,1,'beats',?)");
        audio.bind(1,frames);audio.bind(2,markers.bytes.data(),static_cast<int>(markers.bytes.size()));audio.exec();
    }
    const auto elapsed=[](Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();};
    const auto load=[&](Session& session) {
        session.graph().setFadeFrames(0);
        if(!session.load(*store,{},SessionSpec{2,rate,1024}))throw std::runtime_error(session.error());
    };
    double coldOwner=0,coldReady=0,renameOwner=0,renameReady=0;
    std::array<float,2048> original{};
    BeatsOnsetAnalysisProbe analysis(source);
    {
        Session session;
        const auto start=Clock::now();
        load(session);coldOwner=elapsed(start);
        analysis.ownerReturned();
        std::stop_source cancelled;
        cancelled.request_stop();
        check(!session.clips()->waitForWarp(cancelled.get_token()),"an offline caller can cancel its Warp wait");
        original=hearWarpHead(session);coldReady=elapsed(start);
        check(std::any_of(original.begin(),original.end(),[](float sample){return std::abs(sample)>0.01f;}),
              "long warped PCM is audible after cold preparation");
        check(analysis.coldLoadReturned(),"cold Warp load returns on the owner before the Beats onset analysis finishes");
        OpRequest rename;rename.opType="track.rename";rename.payload={{"id",2},{"name","Renamed"}};
        const auto edit=Clock::now();
        if(!OpJournal(*store).commit(rename).ok || !session.refresh(*store))throw std::runtime_error("rename in warped song");
        renameOwner=elapsed(edit);
        const auto renamed=hearWarpHead(session);renameReady=elapsed(edit);
        check(renamed==original,"unrelated rename preserves the prepared warped PCM");
        check(analysis.count()==1,"an unrelated edit reuses the cached Beats onset analysis");
    }
    store.reset();
    const auto reopen=Clock::now();
    store=Store::open(project,error);
    if(!store)throw std::runtime_error(toString(error));
    Session reopened;
    load(reopened);const auto reopenOwner=elapsed(reopen);
    const auto reopenedPcm=hearWarpHead(reopened);const auto reopenReady=elapsed(reopen);
    check(reopenedPcm==original,"reopening the project preserves the prepared warped PCM");
    check(analysis.count()==1,"a reopened project reuses the cached Beats onset analysis");
    std::printf("SC-194 three-minute stereo Beats, owner/first PCM ms: cold %.2f/%.2f, rename %.2f/%.2f, reopen %.2f/%.2f\n",
                coldOwner,coldReady,renameOwner,renameReady,reopenOwner,reopenReady);
}

void sharedBeatsOnsets() {
    constexpr std::uint32_t sourceRate = audio::kWarpAnalysisRate;
    constexpr std::uint32_t sourceFrames = 12000;
    constexpr std::uint64_t start = 1100, window = 8000, sharedOnset = 2200;
    test::TempDirectory temporary{"warp_playback", "shared_beats"};
    audio::WarpRenderPlan plan;
    plan.source = temporary.path() / "source.wav";
    plan.workFolder = temporary.path() / "work";
    plan.sourceStart = start;
    plan.sourceFrames = window;
    plan.outputRate = 48000;
    plan.anchors = {{0, 0}, {window, 24000}};
    plan.transientLoop = audio::TransientLoop::Off;
    std::vector<float> input(sourceFrames, 0.04f);
    std::fill(input.begin() + 5000, input.begin() + 5300, 0.5f);
    {
        audio::WavWriter writer(plan.source, sourceRate, 1, audio::WavFormat::Float32);
        writer.write(input.data(), sourceFrames);
        writer.close();
    }
    const auto hash = media::blake3File(plan.source);
    if (!hash) throw std::runtime_error("hash shared Beats onset fixture");
    const media::AnalysisIdentity identity{hash.hex, sourceRate, 1, sourceFrames};
    auto& analysis = media::defaultAnalysisCache();
    const auto wait = [](const std::shared_ptr<const audio::WarpTask>& task) {
        if (!task) throw std::runtime_error("request prepared Beats PCM");
        const auto deadline = std::chrono::steady_clock::now() + workerDeadlockGuard;
        for (;;) {
            if (auto result = task->result()) {
                if (!*result) throw std::runtime_error("prepare Beats PCM: " + result->detail);
                return result;
            }
            if (std::chrono::steady_clock::now() >= deadline)
                throw std::runtime_error("prepared Beats PCM result deadline expired");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto pcm = [](const audio::WarpResult& result) {
        audio::WavReader reader(result.prepared->file);
        const auto frames = static_cast<std::uint32_t>(reader.frames());
        std::vector<float> values(frames);
        if (reader.read(values.data(), frames) != frames) throw std::runtime_error("read prepared Beats PCM");
        return values;
    };

    const audio::WarpTimingSettings settings{4, 61};
    const auto normalTask = audio::requestWarp(plan);
    const auto normal = wait(normalTask);
    const auto coldTask = audio::requestWarp(plan, settings);
    const auto cold = wait(coldTask);
    const auto legacyPcm = pcm(*cold);
    check(legacyPcm == pcm(*normal), "cache-aware Beats falls back to the incumbent after a miss");

    audio::WarpTimingAnalysis cached;
    cached.onsets = {{start - 90, .5f, -10.0f}, {start + sharedOnset, .5f, -10.0f},
                     {start + window + 90, .5f, -10.0f}};
    std::string diagnostic;
    check(audio::storeWarpTiming(analysis, identity, settings, cached, diagnostic) == media::AnalysisCacheProblem::None,
          "publish a shared onset map after the fallback render is already cached");
    const auto warmTask = audio::requestWarp(plan, settings);
    const auto warm = wait(warmTask);
    const auto measured = pcm(*warm);
    auto explicitPlan = plan;
    explicitPlan.transients = {sharedOnset};
    const auto explicitTask = audio::requestWarp(explicitPlan, settings);
    check(warmTask != coldTask && measured != legacyPcm && measured == pcm(*wait(explicitTask)),
          "live shared onset replaces the fallback and respects the source crop and resampling");
    double peakDifference = 0;
    for (std::size_t i = 0; i < std::min(measured.size(), legacyPcm.size()); ++i)
        peakDifference = std::max(peakDifference, std::abs(static_cast<double>(measured[i]) - legacyPcm[i]));
    std::printf("Shared Beats onset: peak PCM difference from the fallback %.6f, %zu frames\n",
                peakDifference, measured.size());
    check(audio::requestWarp(plan) == normalTask && audio::requestWarp(explicitPlan) == explicitTask,
          "one-argument and explicit-onset task memoization remain unchanged");
    check(pcm(*wait(audio::requestWarp(plan, {4, 62}))) == legacyPcm,
          "another sensitivity cannot borrow the cached onset map");

    cached.onsets.erase(cached.onsets.begin() + 1);
    check(audio::storeWarpTiming(analysis, identity, settings, cached, diagnostic) == media::AnalysisCacheProblem::None,
          "replace the shared onset map with a window containing no attacks");
    explicitPlan.transients = {0};
    const auto withoutInterior = pcm(*wait(audio::requestWarp(plan, settings)));
    check(withoutInterior != legacyPcm && withoutInterior != measured &&
          withoutInterior == pcm(*wait(audio::requestWarp(explicitPlan))),
          "a known empty onset window stays empty and invalidates prior prepared PCM");
}

void sourceRatesAndTempoBoundary() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f(44100);f.load(width);const auto output=f.render(24000,width);
        double power=0;for(const auto value:output)power+=value*value;
        check(f.session.problems().empty() && power>1 && f.session.clips()->underrunSamples()==0,"actual project warp converts source-rate audio before native output playback");
        // Tempo changes halfway through a bar must split a warp interval.
        f.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(2882880,60)");
        check(f.session.refresh(*f.store),"tempo edit rebuilds a prepared warp generation");
        f.session.transport().locate(0);const auto changed=f.render(38000,width);power=0;
        for(std::size_t frame=29000;frame<33000;++frame)power+=changed[frame*2]*changed[frame*2];
        check(power>1 && std::all_of(changed.begin()+72000,changed.end(),[](double value){return value==0;}),"project tempo inside a warp interval changes heard duration from 24000 to 36000 frames");
    }
    TempoMap tempo;tempo.events={{0,120,0},{q/2,60,0}};
    const std::vector<WarpMarker> map={{0,0},{12000,q}};
    const auto anchors=projectWarpAnchors(map,tempo,0,48000);
    check(anchors==std::vector<audio::WarpAnchor>{{0,0},{6000,12000},{12000,36000}},"tempo projection inserts its exact interior anchor instead of flattening a bar");
    check(warpSourceSamples(tempo,-q,q,48000)==24000 && warpSourceSamples(tempo,-q,2*q,48000)==60000,"trimmed source clock extends the initial tempo before the project origin");
}
void rampProjection() {
    const TempoMap tempo{{{0,90,1}, {q,210,0}}};
    const std::vector<WarpMarker> markers{{0,0},{12000,q}};
    const auto projected = projectWarpAnchors(markers,tempo,0,48000);
    check(projected.size() > 3 && projected.front() == audio::WarpAnchor{0,0} &&
              projected.back() == audio::WarpAnchor{12000,20335} &&
              std::find(projected.begin(), projected.end(), audio::WarpAnchor{6000,12260}) != projected.end(),
          "warp projection retains its endpoints and anchors the ramp midpoint to the integrated sample");
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Fixture f;
        f.store->db().exec("UPDATE audio_clips SET warp_mode='re-pitch'; DELETE FROM tempo_map;"
                           "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,90,1),(5765760,210,0)");
        f.load(width);
        const auto output = f.render(21000,width);
        double power = 0;
        for (std::size_t sample=19000; sample<20000; ++sample) power += output[sample*2]*output[sample*2];
        check(f.session.problems().empty() && f.session.clips()->underrunSamples()==0 && power>1 &&
              std::all_of(output.begin()+40670,output.end(),[](double value){return value==0;}),
              "real warped audio plays to the integrated end of the ramp and stops on that sample");
    }
}
void unwarpedPitch() {
    for(const double semitones:{12.0,-0.5}) {
        Fixture fixture;
        auto& db=fixture.store->db();
        db.exec("UPDATE audio_clips SET warp_enabled=0");
        if(semitones<0)
            db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=340000000 WHERE id=7");
        OpRequest request;
        request.opType="audioClip.setTranspose";
        request.payload={{"id",7},{"semitones",semitones}};
        const auto before=digestProject(*fixture.store).text;
        const auto edit=OpJournal(*fixture.store).commit(request);
        check(edit.ok,"an audio clip can store a pitch edit independently of Warp");
        if(edit.ok) {
            const auto after=digestProject(*fixture.store).text;
            History history(*fixture.store);
            check(history.undo().ok && digestProject(*fixture.store).text==before &&
                  history.redo().ok && digestProject(*fixture.store).text==after,
                  "pitch edit undo and redo preserve other clip rows exactly");
        } else {
            SQLite::Statement row(db,"UPDATE audio_clips SET transpose_semis=? WHERE clip_id=7");
            row.bind(1,semitones);row.exec();
        }
        fixture.load(Precision::Float32);
        const auto output=fixture.render(16000,Precision::Float32);
        const auto speed=std::exp2(semitones/12);
        double error=0;
        for(std::size_t frame=1024;frame<5120;++frame) {
            const auto expected=0.25*std::sin(2*std::numbers::pi*440*static_cast<double>(frame)*speed/48000);
            const auto difference=output[frame*2]-expected;
            error+=difference*difference;
        }
        check(fixture.session.problems().empty() && error/4096<0.00005,
              "an unwarped sample plays audibly at the requested octave or fractional pitch");
        const auto tail=static_cast<std::size_t>(std::ceil(12000/speed))+2;
        check(std::all_of(output.begin()+static_cast<std::ptrdiff_t>(tail*2),output.end(),[](double value){return value==0;}) &&
                  fixture.session.clips()->underrunSamples()==0,
              "unwarped pitch plays to the resampled source end without callback underruns");
    }
}
void compressedPitchAndRecordingWarp() {
    Fixture fixture;
    auto& db=fixture.store->db();
    const auto assets=std::filesystem::path(__FILE__).parent_path()/"fixtures"/"decode";
    std::filesystem::copy_file(assets/"tone16.flac",fixture.temporary.path()/"source.flac");
    db.exec("UPDATE media_files SET rel_path='source.flac',format='flac' WHERE id=1;"
            "UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=300000000 WHERE id=7;"
            "UPDATE audio_clips SET warp_enabled=0,src_len_frames=9600,transpose_semis=12 WHERE clip_id=7");
    fixture.load(Precision::Float32);
    const auto compressed=fixture.render(8000,Precision::Float32);
    audio::WavReader reference(assets/"src16.wav");
    std::vector<float> source(19200);
    check(reference.read(source.data(),9600)==9600,"load the lossless FLAC fixture's original PCM");
    double error=0.;
    for(std::size_t i=1000;i<4000;++i) {
        const auto difference=compressed[i*2]-source[i*4];
        error+=difference*difference;
    }
    check(fixture.session.problems().empty() && error/3000<0.00005 &&
          std::all_of(compressed.begin()+9600,compressed.end(),[](double value){return value==0;}),
          "octave transpose works with a progressive FLAC on an absolute clip clock");

    Fixture take;
    auto& takeDb=take.store->db();
    takeDb.exec("UPDATE audio_clips SET warp_mode='beats'");
    const auto identity=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{12000,q/2}},12000);
    SQLite::Statement row(takeDb,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");
    row.bind(1,identity.bytes.data(),static_cast<int>(identity.bytes.size()));row.exec();
    take.load(Precision::Float32);
    const auto original=take.render(14000,Precision::Float32);
    takeDb.exec("UPDATE audio_clips SET transpose_semis=12 WHERE clip_id=7");
    check(take.session.refresh(*take.store),"refresh a take whose direct Warp path now needs pitching");
    take.session.transport().locate(0);
    const auto pitched=take.render(14000,Precision::Float32);
    const auto crossings=[](const auto& signal) {
        int count=0;
        for(std::size_t i=1024;i<5120;++i)if(signal[(i-1)*2]<=0. && signal[i*2]>0.)++count;
        return count;
    };
    check(take.session.problems().empty() && crossings(pitched)>crossings(original)*3/2 &&
          std::all_of(pitched.begin()+24000,pitched.end(),[](double value){return value==0;}),
          "pitch takes Beats Warp out of its identity path while preserving the take's duration");
}
void modelAndRefusals() {
    Fixture f;const auto model=rows::readModel(*f.store);
    check(model.audioClips.size()==1 && model.audioClips[0].warpMarkers &&
          audio::readWarpMap(*model.audioClips[0].warpMarkers,12000),"coherent native rows carry the stored marker bytes into playback");
    f.store->db().exec("UPDATE audio_clips SET warp_markers=X''");auto empty=rows::readModel(*f.store);
    check(empty.audioClips[0].warpMarkers && empty.audioClips[0].warpMarkers->empty(),"empty warp BLOB stays distinct from SQL NULL");
    f.load(Precision::Float32);
    const auto silent=f.render(1024,Precision::Float32);
    check(!f.session.problems().empty() && std::all_of(silent.begin(),silent.end(),[](double value){return value==0;}),"malformed stored warp data reports a named problem");
}
void workerFailure() {
    Fixture f;
    f.store->db().exec("UPDATE audio_clips SET warp_mode='complexPro',formant_shift=48");
    f.load(Precision::Float32);
    check(!f.session.clips()->waitForWarp(),"offline Warp wait refuses a failed render");
    constexpr std::string_view diagnostic = "clips#7: invalid warp source, rate, pitch or anchor count";
    const auto problems = f.session.clips()->decodeProblems();
    check(problems.size() == 1 && problems.front().find(diagnostic) != std::string::npos,
          "the Warp worker keeps the failed clip's diagnostic");
    f.session.tick(0);
    check(f.session.clipPlaybackUnavailable(7) && !f.session.clips()->mediaUnavailable(7) &&
              std::ranges::any_of(f.session.problems(), [diagnostic](const auto& problem) {
                  return problem.find(diagnostic) != std::string::npos;
              }), "SC-151: the owner reports a terminal Warp failure on the clip and in the problem list");
}
void replacementSourceInvalidatesWarp() {
    Fixture f;
    f.store->db().exec("UPDATE audio_clips SET warp_mode='re-pitch'");
    f.load(Precision::Float32);
    const auto original=hearWarpHead(f.session);
    check(std::any_of(original.begin(),original.end(),[](float sample){return std::abs(sample)>0.01f;}),
          "the first Warp recipe reads audible source bytes");
    const auto source=f.temporary.path()/"source.wav";
    const auto bytes=std::filesystem::file_size(source);
    const auto modified=std::filesystem::last_write_time(source);
    {
        const std::vector<float> silence(12000*2);
        audio::WavWriter writer(source,48000,2,audio::WavFormat::Float32);
        writer.write(silence.data(),12000);writer.close();
    }
    std::filesystem::last_write_time(source,modified+std::chrono::seconds(10));
    check(std::filesystem::file_size(source)==bytes,"source replacement keeps the same WAV dimensions and size");
    check(f.session.refresh(*f.store),"refresh the same Warp recipe on a changed source");
    const auto replaced=hearWarpHead(f.session);
    check(f.session.problems().empty() && f.session.clips()->readErrors()==0 &&
              std::all_of(replaced.begin(),replaced.end(),[](float sample){return sample==0.0f;}),
          "changed bytes at the same media path invalidate the old Warp result");
}
void trimmedMusicalOffset() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;f.load(width);const auto complete=f.render(24000,width);
        // A prior unwarped physical pin must not override the new source
        // musical offset. Both clocks intentionally disagree in this row.
        f.store->db().exec("UPDATE clips SET content_offset_ticks=1441440,length_ticks=4324320");
        check(f.session.refresh(*f.store),"refresh a trimmed warped source with an old physical offset pin");
        f.session.transport().locate(0);const auto trimmed=f.render(20000,width);
        check(f.session.problems().empty() && std::equal(trimmed.begin(),trimmed.begin()+36000,complete.begin()+12000) &&
              std::all_of(trimmed.begin()+36000,trimmed.end(),[](double value){return value==0;}),
              "heard trimmed Warp audio uses the musical source offset and ignores its old nanosecond pin");
    }
}
bool applyEdit(Fixture& fixture,const clip_edit::PreparedEdit& edit,const char* label) {
    if(!edit.ok){std::printf("%s: %s\n",label,edit.error.c_str());check(false,label);return false;}
    const auto committed=clip_edit::commitPrepared(*fixture.store,edit);
    if(!committed.ok)std::printf("%s: %s\n",label,committed.error.c_str());
    check(committed.ok,label);return committed.ok;
}
void audioClipEnvelopeHistory() {
    Fixture f;
    auto& store=*f.store;
    auto& db=store.db();
    test::applyClipModulation(db);
    check(!store.essentialExtensionProblem(1034).empty() && store.essentialExtensionProblem(1035).empty(),
          "SC-217: the staged stream needs an envelope-aware reader");
    clip_mod::Envelope lane;
    lane.linked=false;lane.loop=true;lane.length=q/2;lane.end=q;
    lane.points={{0,1,0,1,0,0,1},{q/2,.25,0,1,0,0,2}};
    const auto save=[&] {
        OpRequest edit;
        edit.opType="audioClip.setEnvelope";
        edit.payload=clip_mod::edit(7,clip_mod::Gain,lane);
        return OpJournal(store).commit(edit).ok;
    };
    check(save(),"SC-217: set Gain through the same operation as the editor");
    const auto saved=[&](std::int64_t id){return clip_mod::read(db,id)[id][clip_mod::Gain];};
    const auto before=saved(7);
    check(!before.linked && before.loop && before.length==q/2 && before.points.size()==2,
          "SC-217: store a loop independent of the sample length");
    if(before.points.size()!=2)return;
    lane.points[0].value=1.01;
    check(!save() && saved(7).points.front().value==1,"SC-217: Gain cannot boost the underlying level");
    lane=before;
    lane.points[0].value=.75;
    check(save() && saved(7).points.front().value==.75,"SC-217: update an existing envelope");
    History history(store);
    check(history.undo().ok && saved(7).points.front().value==1 && history.redo().ok &&
          saved(7).points.front().value==.75,"SC-217: envelope values round-trip through Undo and Redo");
    if(applyEdit(f,clip_edit::prepareDuplicate(store,7,17,1,{0,2*q},48000),"SC-217: duplicate a modulated audio clip")) {
        const auto copy=saved(17);
        check(copy.id!=before.id && copy.points.size()==2 && copy.points.back().value==.25 &&
              history.undo().ok && saved(17).points.empty(),"SC-217: the duplicate owns a separate stream");
    }
    lane.points.clear();
    check(save() && saved(7).points.empty() && history.undo().ok && saved(7).id==before.id,
          "SC-217: clearing and undoing an envelope restores its row");
}
void grooveLoopEdges() {
    const WarpArrangementClock clock(std::span<const rows::TempoEvent>{},48000);
    const std::vector<WarpMarker> first{{0,0},{12000,q/2},{24000,q}};
    const std::vector<WarpMarker> longer{{0,0},{18000,q/2},{24000,q}};
    audio::WarpRenderPlan plan;
    plan.sourceFrames=24000;
    plan.mode=audio::WarpMode::RePitch;
    WarpClipPlayer player(clock,plan,first,48000,1,0,q,0,q/2,false,nullptr,{{2,longer},{3,first}});
    const auto peak=player.sourceFrameAt(35999);
    bool covered=false;
    player.sourceRanges(0,47999,[&](audio::WarpSourceRange range) {
        if (static_cast<double>(range.first)<=peak && peak<static_cast<double>(range.last)) covered=true;
    });
    check(peak>17990 && covered,"DF-W83: prefetch includes the wider third lap of a four-lap block");

    // Only the extended source interval contains signal. Looping the first
    // physical source window forever cannot reproduce this second attack.
    plan.mode=audio::WarpMode::Complex;
    WarpR3Pages pages(plan,48000,1,first,clock,0,q,0,q/2,24000,nullptr,
                      WarpR3Pages::InputClock::Source,{{1,longer}});
    const WarpR3Source reader{nullptr,[](void*,std::uint64_t start,float* output,std::uint32_t count) {
        for (std::uint32_t i=0;i<count;++i) {
            const auto n=start+i;
            output[i]=n>=13000 && n<17000 ? static_cast<float>(0.25*std::sin(0.07*static_cast<double>(n))) : 0.f;
        }
    }};
    std::vector<float> pcm(24000);
    check(pages.render(0,24000,pcm.data(),reader) &&
          std::any_of(pcm.begin()+12000,pcm.end(),[](float x){return std::abs(x)>0.01f;}),
          "DF-W83: R3 reads audio past the first lap's physical loop end when that end moves");
}

void grooveLoopModes() {
    const auto render=[](const char* mode,int reverse,int pitch,double first,double second) {
        Fixture f;
        auto& db=f.store->db();
        test::applyGrooves(db);
        db.exec("UPDATE clips SET pos_ticks=720720,loop_enabled=1,loop_start_ticks=0,"
                "loop_len_ticks=5765760,length_ticks=11531520;"
                "INSERT INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope) VALUES(7,16,0,10)");
        SQLite::Statement config(db,"UPDATE audio_clips SET warp_mode=?,reverse=?,transpose_semis=?");
        config.bind(1,mode); config.bind(2,reverse); config.bind(3,pitch); config.exec();
        OpRequest add;
        add.opType="groove.set";
        add.payload=groove::edit(1,groove::swings().at(-5));
        if (!OpJournal(*f.store).commit(add).ok) throw std::runtime_error("add loop groove");
        db.exec("INSERT INTO clip_grooves VALUES(7,1);"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
                "VALUES(1,'track',9,'grooveAmount','real','%',0,130)");
        const std::array<AutomationPoint,2> amounts{{{7*q/8,first,0,1,0,0,1},{9*q/8,second,0,1,0,0,2}}};
        const auto lane=writeStream<AutomationPoint>(FourCC::Automation,amounts,1,StreamFlags::SortedByTime);
        if (!f.store->putAutomationData(1,std::nullopt,lane)) throw std::runtime_error("loop amount lane");
        f.load(Precision::Float64);
        return f.render(51000,Precision::Float64);
    };
    const auto compare=[&](const char* mode,int reverse,int pitch,const char* label) {
        try {
            const auto varied=render(mode,reverse,pitch,100,0);
            const auto straight=render(mode,reverse,pitch,0,0);
            // Compare inside lap two to avoid any automatic boundary fades.
            check(!std::equal(varied.begin()+8000,varied.begin()+52000,straight.begin()+8000) &&
                   std::equal(varied.begin()+56000,varied.begin()+100000,straight.begin()+56000),label);
        } catch (const std::exception& e) {
            std::printf("%s\n",e.what());
            check(false,label);
        }
    };
    compare("beats",0,0,"DF-W83: Beats Preserve grid slices follow the current lap");
    compare("complex",1,0,"DF-W83: reversed loops use the second lap's prepared media");
    compare("complexPro",0,15,"DF-W83: high transposition switches prepared media at the placed loop edge");
    for (const auto* mode:{"tones","complex","complexPro"}) {
        // At double duration the first lap just fits R3. Swinging the
        // second lap stretches one interval beyond the realtime limit.
        try {
            const auto output=render(mode,0,0,0,100);
            check(std::any_of(output.begin()+68000,output.end(),[](double x){return std::abs(x)>0.01;}),
                  "DF-W83: later out-of-range R3 laps play through the prepared fallback");
        } catch (const std::exception& e) {
            std::printf("%s: %s\n",mode,e.what());
            check(false,"DF-W83: check R3 ratios beyond lap zero before playback");
        }
    }
}
void grooveAudio() {
    grooveLoopEdges();
    grooveLoopModes();
    const auto render = [](bool assign, bool written, bool warp, bool sparse = false, bool varying = false, bool loop = false) {
        Fixture f;
        auto& db = f.store->db();
        test::applyGrooves(db);
        db.exec("UPDATE audio_clips SET warp_mode='re-pitch'");
        if (!warp) db.exec("UPDATE audio_clips SET warp_enabled=0");
        if (loop) db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,length_ticks=11531520");
        const auto& swing = groove::swings().at(-5);
        const auto odd = written ? swing.notes.back().start_ticks : q/4;
        const auto map = audio::writeWarpMap(sparse ? std::vector<WarpMarker>{{0,0},{12000,q}} :
            std::vector<WarpMarker>{{0,0},{3000,odd},{6000,q/2},{9000,varying ? 3*q/4 : q/2+odd},{12000,q}},12000);
        SQLite::Statement update(db,"UPDATE audio_clips SET warp_markers=?");
        update.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));
        update.exec();
        if (assign) {
            OpRequest add;
            add.opType = "groove.set";
            add.payload = groove::edit(1,swing);
            if (!OpJournal(*f.store).commit(add).ok) throw std::runtime_error("add audio groove");
            db.exec("INSERT INTO clip_grooves VALUES(7,1)");
            if (varying) {
                db.exec("INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
                        "VALUES(1,'track',9,'grooveAmount','real','%',0,130)");
                const std::array<AutomationPoint,2> amounts{{{q/4,100.,0,1,0,0,1},{3*q/4,0.,0,1,0,0,2}}};
                const auto lane = writeStream<AutomationPoint>(FourCC::Automation,amounts,1,StreamFlags::SortedByTime);
                if (!f.store->putAutomationData(1,std::nullopt,lane)) throw std::runtime_error("audio amount lane");
            }
        }
        const auto before = db.execAndGet("SELECT hex(warp_markers) FROM audio_clips").getString();
        f.load(Precision::Float64);
        const auto output = f.render(loop ? 48000 : 24000,Precision::Float64);
        check(db.execAndGet("SELECT hex(warp_markers) FROM audio_clips").getString() == before,
              "SC-240: audition preserves authored Warp markers");
        if (assign && warp) {
            const auto edit = clip_edit::prepareCommitGroove(*f.store,7,48000);
            check(edit.ok && clip_edit::commitPrepared(*f.store,edit).ok && groove::read(db).assignments.empty(),
                  "SC-240: audio Commit assigns None");
            const auto audioRows = rows::readModel(*f.store).audioClips;
            const auto changed = audio::readWarpMap(*audioRows.at(0).warpMarkers,12000);
            check(changed && changed.markers.size()==5 && changed.markers[1].tick==swing.notes.back().start_ticks &&
                  History(*f.store).undo().ok && groove::read(db).forClip(7) &&
                  db.execAndGet("SELECT hex(warp_markers) FROM audio_clips").getString()==before,
                  "SC-240: audio Commit writes heard anchors and Undo restores both");
        }
        return output;
    };
    const auto straight = render(false,false,true);
    const auto expected = render(false,true,true);
    const auto heard = render(true,false,true);
    check(straight != expected && expected == heard,
          "SC-240: a live groove sounds like moving the two offbeat Warp markers");
    check(render(true,false,true,true)==expected, "SC-240: a two-anchor source gains offbeat Warp markers");
    const auto firstOnly = render(false,true,true,false,true);
    check(firstOnly != straight && firstOnly != expected && render(true,false,true,false,true) == firstOnly &&
          render(true,false,true,true,true) == firstOnly,
          "DF-W83: Main moves the first offbeat only, with authored or generated Warp markers");
    auto twoPasses = render(false,true,true,false,true,true);
    const auto bothStraight = render(false,false,true,false,false,true);
    std::copy(bothStraight.begin()+48000,bothStraight.end(),twoPasses.begin()+48000);
    check(render(true,false,true,false,true,true) == twoPasses,
          "DF-W83: an audio repeat reads Main at its own tick and the second lap stays straight");
    check(render(true,false,false) == render(false,false,false),
          "SC-240: Warp off bypasses the assignment");
}
void trimAtWarpMarker() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;const auto markers=audio::writeWarpMap(std::vector<WarpMarker>{{0,0},{6000,q/2},{12000,q}},12000);
        SQLite::Statement marker(f.store->db(),"UPDATE audio_clips SET warp_markers=? WHERE clip_id=7");
        marker.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size()));marker.exec();
        const auto before=digestProject(*f.store).text;f.load(width);const auto original=f.render(26000,width);
        const std::array<std::int64_t,1> tracks{1};edit_plan::Options options;options.policy.automationFollowsClips=false;
        const auto trim=edit_plan::prepareTrim(*f.store,
            edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,2*q}),{7,{0,q/2}},options);
        if(!applyEdit(f,trim,"left trim exactly at a stored warp marker"))return;
        check(f.session.refresh(*f.store),"refresh a marker-aligned anchored Warp trim");
        f.session.transport().locate(0);const auto actual=f.render(26000,width);
        bool exact=actual.size()==52000 && original.size()==52000;
        if(exact)for(std::size_t i=0;i<actual.size();++i)exact=exact && actual[i]==(i<24000?0:original[i]);
        check(f.session.problems().empty() && exact &&
                  f.store->db().execAndGet("SELECT content_offset_ticks FROM clips WHERE id=7").getInt64()==q/2,
              "Warp trim retains original anchored marker timing and native-width samples");
        check(History(*f.store).undo().ok && digestProject(*f.store).text==before,
              "Warp trim undo restores exact original rows and optional-domain absence");
    }
}
void extendWarpWithStalePhysicalPin() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;f.load(width);const auto original=f.render(26000,width);
        // Stored old ns pins are legal but ignored by Warp playback. This is
        // the same source after an earlier musical trim/move.
        f.store->db().exec("UPDATE clips SET pos_ticks=2882880,length_ticks=2882880,content_offset_ticks=2882880");
        const auto before=digestProject(*f.store).text;const std::array<std::int64_t,1> tracks{1};
        edit_plan::Options options;options.policy.automationFollowsClips=false;
        const auto trim=edit_plan::prepareTrim(*f.store,
            edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,2*q}),{7,{0,0}},options);
        if(!applyEdit(f,trim,"extend Warp to source zero despite a stale physical pin"))return;
        check(f.store->db().execAndGet("SELECT count(*) FROM clips WHERE pos_ticks=0 AND length_ticks=5765760 AND content_offset_ticks=0").getInt()==1 &&
                  f.store->db().execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=7").getInt64()==0,
              "Warp extension restores full musical bounds without rewriting ignored physical metadata");
        check(f.session.refresh(*f.store),"refresh an extended Warp clip with a stale physical pin");
        f.session.transport().locate(0);const auto actual=f.render(26000,width);
        check(f.session.problems().empty() && actual==original,"extended Warp renders the complete original native-width PCM");
        check(History(*f.store).undo().ok && digestProject(*f.store).text==before,
              "stale-pin Warp extension undoes exact source clocks and geometry");
    }
}
void warpedEditsKeepHeardFades() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;auto& db=f.store->db();
        db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,length_ticks=11531520,fade_in_ticks=8648640,fade_out_ticks=8648640,fade_in_curve=2,fade_out_curve=4");
        db.exec("UPDATE clip_playback_details SET in_tension=0.35,out_tension=-0.4");
        db.exec("ALTER TABLE clip_warp_fade_domains ADD COLUMN future_blob BLOB NOT NULL DEFAULT X'00FF01'");
        db.exec("INSERT INTO clip_warp_settings(clip_id,preserve,seed) VALUES(7,16,51)");
        f.load(width);const auto original=f.render(50000,width);const auto before=digestProject(*f.store).text;
        if(!applyEdit(f,clip_edit::prepareSplit(*f.store,7,17,{0,q/2},48000),"split a warped loop inside overlapping fades"))return;
        check(db.execAndGet("SELECT count(*) FROM clip_warp_settings WHERE seed=51 AND preserve=16").getInt()==2,
              "SC-211: a split copies the original clip's warp settings to both sides");
        check(db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains WHERE in_begin_ticks=0 AND in_end_ticks=8648640 AND out_begin_ticks=2882880 AND out_end_ticks=11531520 AND hex(future_blob)='00FF01'").getInt()==2,
              "both split pieces retain the original source musical fade domains and future bytes");
        check(f.session.refresh(*f.store),"refresh after Warp split");f.session.transport().locate(0);
        check(f.session.problems().empty() && f.render(50000,width)==original,"Warp split preserves every heard sample through overlapping fades and source-loop wrapping");
        if(!applyEdit(f,clip_edit::prepareSplit(*f.store,17,18,{0,3*q/4},48000),"split an already retained Warp fade again"))return;
        check(f.session.refresh(*f.store),"refresh after repeated Warp split");f.session.transport().locate(0);
        check(f.session.problems().empty() && f.render(50000,width)==original,"repeated split retains the first fade's shape and unrolled clock exactly");
        const auto after=digestProject(*f.store).text;History history(*f.store);
        check(history.undo().ok && history.undo().ok && digestProject(*f.store).text==before,"undo both Warp splits restores exact rows and absent domain metadata");
        check(history.redo().ok && history.redo().ok && digestProject(*f.store).text==after,"redo restores literal Warp maps, retained fades and source offsets");
        const auto copy=clip_edit::copyClip(*f.store,18,48000);
        check(copy.ok,"copy a trimmed warped loop with retained fades");
        if(!applyEdit(f,clip_edit::preparePaste(*f.store,copy,27,1,{0,4*q},48000),"paste warped material at a new musical position"))return;
        check(db.execAndGet("SELECT hex(warp_markers) FROM audio_clips WHERE clip_id=27").getString()==db.execAndGet("SELECT hex(warp_markers) FROM audio_clips WHERE clip_id=18").getString() &&
              db.execAndGet("SELECT out_end_ticks FROM clip_warp_fade_domains WHERE clip_id=27").getInt64()==2*q,
              "paste preserves the map byte-for-byte and remaps the full typed fade child to the new clip");
        const auto beforeHandle=digestProject(*f.store).text;
        OpRequest handle;handle.opType="clip.setFades";handle.payload={{"id",18},{"out",{{"ticks",q/8},{"tension",0.2}}}};
        check(OpJournal(*f.store).commit(handle).ok && db.execAndGet("SELECT out_begin_ticks IS NULL AND in_begin_ticks=0 FROM clip_warp_fade_domains WHERE clip_id=18").getInt()!=0,
              "a Warp fade handle replaces only its chosen side's retained domain");
        check(history.undo().ok && digestProject(*f.store).text==beforeHandle,"handle undo restores all retained domains and future bytes exactly");
    }
}
void preparedLapRetainedFades() {
    Fixture f;
    auto& db = f.store->db();
    test::applyGrooves(db);
    db.exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,"
            "length_ticks=11531520,fade_in_ticks=8648640,fade_out_ticks=8648640,fade_in_curve=2,fade_out_curve=4;"
            "UPDATE audio_clips SET warp_mode='complex',reverse=1 WHERE clip_id=7");
    OpRequest add;
    add.opType = "groove.set";
    add.payload = groove::edit(1, groove::swings().at(-5));
    if (!OpJournal(*f.store).commit(add).ok) throw std::runtime_error("add prepared-lap groove");
    db.exec("INSERT INTO clip_grooves VALUES(7,1);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value) "
            "VALUES(1,'track',9,'grooveAmount','real','%',0,130)");
    const std::array<AutomationPoint, 2> amounts{{{7 * q / 8, 100., 0, 1, 0, 0, 1}, {9 * q / 8, 0., 0, 1, 0, 0, 2}}};
    const auto lane = writeStream<AutomationPoint>(FourCC::Automation, amounts, 1, StreamFlags::SortedByTime);
    if (!f.store->putAutomationData(1, std::nullopt, lane)) throw std::runtime_error("store prepared-lap groove lane");
    f.load(Precision::Float64);
    const auto original = f.render(48000, Precision::Float64);
    if (!applyEdit(f, clip_edit::prepareSplit(*f.store, 7, 17, {0, q / 2}, 48000),
                   "split a grooved reversed loop inside overlapping fades"))
        return;
    check(f.session.refresh(*f.store), "refresh after grooved prepared-lap split");
    f.session.transport().locate(0);
    const auto afterSplit = f.render(48000, Precision::Float64);
    const bool audibleRightHalf = std::any_of(afterSplit.begin() + 24000, afterSplit.begin() + 26000,
                                              [](double sample) { return std::abs(sample) > 0.01; });
    check(f.session.problems().empty() && audibleRightHalf && afterSplit == original,
          "splitting a grooved prepared-lap clip keeps its retained fade clock offset");
}
void warpFadeProjectionAndSharing() {
    Fixture f;auto& db=f.store->db();
    db.exec("INSERT INTO clip_warp_fade_domains VALUES(7,0,100,200,300)");
    auto old=SnapshotBuilder::fromStore(*f.store);
    constexpr std::array<const char*,4> columns={"in_begin_ticks","in_end_ticks","out_begin_ticks","out_end_ticks"};
    for(std::size_t field=0;field<4;++field) {
        db.exec(std::string("UPDATE clip_warp_fade_domains SET ")+columns[field]+"="+columns[field]+"+1");
        auto next=SnapshotBuilder::fromStore(*f.store,*old);const auto model=rows::readModel(*f.store);
        check(next->tracks[0]->clips[0]!=old->tracks[0]->clips[0] && next->tracks[0]->clips[0]->fadeClockTicks[field]==model.clips[0].fadeClockTicks[field] &&
              next->tracks[0]->clips[0]->fadeClockTicks[field]!=old->tracks[0]->clips[0]->fadeClockTicks[field],"each musical Warp fade coordinate participates in coherent projection and structural sharing");
        old=std::move(next);
    }
    check(SnapshotBuilder::fromStore(*f.store,*old)->tracks[0]==old->tracks[0],"unchanged Warp fade metadata shares its complete track");
    const auto text=textproj::projectStore(*f.store).text;
    check(text.find("fadeInBeginTicks 1")!=std::string::npos && text.find("fadeOutEndTicks 301")!=std::string::npos,"text projection retains source musical domains including explicit zero/absence distinctions");
    bool incomplete=false,backwards=false;
    try{db.exec("UPDATE clip_warp_fade_domains SET in_end_ticks=NULL");}catch(const std::exception&){incomplete=true;}
    try{db.exec("UPDATE clip_warp_fade_domains SET out_end_ticks=out_begin_ticks");}catch(const std::exception&){backwards=true;}
    check(incomplete && backwards,"schema refuses partial or nonincreasing musical fade pairs");
}
void warpFadesAcrossTempoAndLinearSplit() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(2882880,60)");
        db.exec("UPDATE clips SET time_base=1,pos_ticks=NULL,length_ticks=NULL,pos_ns=0,length_ns=750000000,fade_in_ticks=4324320,fade_out_ticks=4324320");
        f.load(width);const auto original=f.render(38000,width);const auto before=digestProject(*f.store).text;
        if(!applyEdit(f,clip_edit::prepareSplit(*f.store,7,17,{1,500000000},48000),"split linear placement inside a warped fade after a tempo junction"))return;
        check(f.session.refresh(*f.store),"refresh a split linear Warp placement");f.session.transport().locate(0);
        check(f.session.problems().empty() && f.render(38000,width)==original,"linear Warp split preserves heard fades across the project's tempo junction");
        check(History(*f.store).undo().ok && digestProject(*f.store).text==before,"undo linear Warp split restores exact source clocks and placement domain");
        const auto range=clip_edit::copyRange(*f.store,{{1},{0,q/4},{0,3*q/4}},48000);
        check(range.ok && range.images.size()==1,"copy a partial Warp range through both fades");
        const auto deletion=clip_edit::prepareDeleteRange(*f.store,{{1},{0,q/4},{0,3*q/4}},48000);
        if(!applyEdit(f,deletion,"delete a partial Warp range with retained edges"))return;
        check(db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains").getInt()==2 && History(*f.store).undo().ok && digestProject(*f.store).text==before,
              "range deletion captures both edge domains and undoes without losing the original fade");
    }
}
void beatsTransposeModulationAcrossTempo() {
    constexpr std::uint32_t rate = 48000;
    constexpr std::uint32_t sourceFrames = 48000;
    std::vector<float> rampPcm(sourceFrames);
    for (std::uint32_t i = 0; i < sourceFrames; ++i)
        rampPcm[i] = static_cast<float>(i + 1) / static_cast<float>(sourceFrames);

    for (const bool ramp : {false, true}) {
        const std::vector<rows::TempoEvent> events = ramp
            ? std::vector<rows::TempoEvent>{{0, 60.0, 1}, {q, 240.0, 0}}
            : std::vector<rows::TempoEvent>{{0, 90.0, 0}, {q / 2, 200.0, 0}};
        const WarpArrangementClock tempo(events, static_cast<double>(rate));
        clip_mod::Lanes lanes{};
        lanes[clip_mod::Transpose].end = q;
        lanes[clip_mod::Transpose].points = {{0, 12.0, 0.f, 0, 0, 0, 1}, {q / 2, -12.0, 0.f, 0, 0, 0, 2}};
        const ClipModulation modulation(tempo, lanes, 0.0, 0.0, 0.0, 0.0, 0.0);
        audio::WarpRenderPlan plan;
        plan.mode = audio::WarpMode::Beats;
        plan.sourceFrames = sourceFrames;
        plan.outputRate = rate;
        plan.transientLoop = audio::TransientLoop::Off;
        plan.transients = {0};
        WarpClipPlayer player(tempo, plan, {{0, 0}, {static_cast<std::int64_t>(sourceFrames), q}},
                              rate, 1, 0.0, static_cast<double>(q), 0.0, 0.0, false, &modulation);
        check(player.ready(), "Beats player with explicit origin prepares synchronously");
        const auto mid = static_cast<std::int64_t>(std::llround(tempo.frameAtTick(static_cast<double>(q / 2))));
        std::vector<audio::WarpSourceRange> ranges;
        player.sourceRanges(mid, mid + 511, [&](audio::WarpSourceRange range) {
            if (range.first < range.last) ranges.push_back(range);
        });
        check(!ranges.empty(),
              ramp ? "Beats sourceRanges stays non-empty across a tempo ramp and downward Transpose step"
                   : "Beats sourceRanges stays non-empty across a tempo step and downward Transpose step");
        struct Reader {
            const std::vector<float>& pcm;
            const std::vector<audio::WarpSourceRange>& allowed;
            bool missed = false;
            static float sample(void* context, std::int64_t frame, std::uint16_t) noexcept {
                auto& self = *static_cast<Reader*>(context);
                const bool covered = std::any_of(self.allowed.begin(), self.allowed.end(),
                    [frame](audio::WarpSourceRange r) { return frame >= r.first && frame < r.last; });
                if (!covered) self.missed = true;
                return frame >= 0 && static_cast<std::size_t>(frame) < self.pcm.size()
                    ? self.pcm[static_cast<std::size_t>(frame)] : 0.0f;
            }
        } reader{rampPcm, ranges, false};
        float firstSample = 0.0f, previous = -1.0f, lastSample = 0.0f;
        bool monotone = true;
        for (auto frame = mid; frame <= mid + 511; ++frame) {
            std::array<float, 1> out{};
            check(player.renderFrame(frame, {&reader, Reader::sample}, out),
                  "Beats renderFrame succeeds across tempo change with Transpose modulation");
            if (frame == mid) firstSample = out[0];
            else if (out[0] < previous) monotone = false;
            previous = lastSample = out[0];
        }
        check(monotone && lastSample > firstSample && !reader.missed,
              ramp ? "Beats with Transpose modulation advances forward and stays inside planned pages on a tempo ramp"
                   : "Beats with Transpose modulation advances forward and stays inside planned pages on a tempo step");
    }

    test::TempDirectory temporary{"warp_playback", "beats_mod_tempo"};
    StoreError error{};
    auto store = Store::createEmpty(temporary.path() / "song.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    std::vector<float> stereo(static_cast<std::size_t>(sourceFrames) * 2);
    for (std::uint32_t i = 0; i < sourceFrames; ++i)
        stereo[static_cast<std::size_t>(i) * 2] = stereo[static_cast<std::size_t>(i) * 2 + 1] = rampPcm[i];
    {
        audio::WavWriter writer(temporary.path() / "ramp.wav", rate, 2, audio::WavFormat::Float32);
        writer.write(stereo.data(), sourceFrames);
        writer.close();
    }
    auto& db = store->db();
    test::applyClipModulation(db);
    db.exec("DELETE FROM tempo_map;"
            "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,90,0),(2882880,200,0);"
            "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Beats'),(9,'master','Main');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'beats-mod-tempo','ramp.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'audio',0,5765760);");
    const auto markers = audio::writeWarpMap(std::vector<WarpMarker>{{0, 0}, {static_cast<std::int64_t>(sourceFrames), q}}, sourceFrames);
    {
        SQLite::Statement clipRow(db, "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                                      "VALUES(7,1,?,1,'beats',?)");
        clipRow.bind(1, static_cast<std::int64_t>(sourceFrames));
        clipRow.bind(2, markers.bytes.data(), static_cast<int>(markers.bytes.size()));
        clipRow.exec();
    }
    db.exec("INSERT INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope) VALUES(7,1,0,100)");
    const std::array<AutomationPoint, 2> points{{{0, 12.0, 0.f, 0, 0, 0, 1}, {q / 2, -12.0, 0.f, 0, 0, 0, 2}}};
    const auto blob = writeStream<AutomationPoint>(FourCC::Automation, points);
    {
        SQLite::Statement modRow(db, "INSERT INTO clip_modulation(id,clip_id,lane,domain,data,linked,loop_enabled,end_ticks,loop_len_ticks) "
                                     "VALUES(1,7,'transpose','semitones',?,1,0,5765760,5765760)");
        modRow.bind(1, blob.data(), static_cast<int>(blob.size()));
        modRow.exec();
    }
    Session session;
    SessionSpec spec{2, static_cast<double>(rate), 1024};
    spec.precision = Precision::Float32;
    spec.synchronousClipReads = true;
    session.graph().setFadeFrames(0);
    if (!session.load(*store, {}, spec)) throw std::runtime_error(session.error());
    session.transport().locate(0);
    session.transport().play();
    const auto rendered = Fixture::renderSession(session, 18432, Precision::Float32);
    double postStepPeak = 0.0;
    for (std::size_t frame = 16384; frame < 17408; ++frame)
        postStepPeak = std::max(postStepPeak, std::abs(rendered[frame * 2]));
    check(session.clips()->underrunSamples() == 0 && session.clips()->readErrors() == 0 && postStepPeak > 0.2,
          "synchronous Beats export plays audibly without underruns across a tempo step and Transpose modulation");
}
}
int main(int argc,char** argv) {
    try {
        test::TempDirectory home{"warp_playback","cache"};
#if defined(_WIN32)
        if(_wputenv_s(L"ADI_HOME",home.path().c_str())!=0)throw std::runtime_error("set Warp playback app data");
#else
        if(setenv("ADI_HOME",home.path().c_str(),1)!=0)throw std::runtime_error("set Warp playback app data");
#endif
        if(argc==2 && std::string_view(argv[1])=="--settings-only")clipWarpSettings();
        else if(argc==2 && std::string_view(argv[1])=="--long-warp-speed-only")longWarpResponse();
        else if(argc==2 && std::string_view(argv[1])=="--groove-only")grooveAudio();
        else if(argc==2 && std::string_view(argv[1])=="--clip-modulation-only"){audioClipModulation();audioClipEnvelopeHistory();}
        else {
            test::Groups groups(argc, argv, checks);
            groups.run("clips", "clipWarpSettings", clipWarpSettings);
            groups.run("modes", "grooveAudio", grooveAudio);
            groups.run("long", "audioClipModulation", audioClipModulation);
            groups.run("long", "audioClipEnvelopeHistory", audioClipEnvelopeHistory);
            groups.run("modes", "modesAndLoops", modesAndLoops);
            groups.run("long", "longWarpResponse", longWarpResponse);
            groups.run("modes", "sharedBeatsOnsets", sharedBeatsOnsets);
            groups.run("modes", "sourceRatesAndTempoBoundary", sourceRatesAndTempoBoundary);
            groups.run("modes", "rampProjection", rampProjection);
            groups.run("modes", "beatsTransposeModulationAcrossTempo", beatsTransposeModulationAcrossTempo);
            groups.run("clips", "modelAndRefusals", modelAndRefusals);
            groups.run("clips", "workerFailure", workerFailure);
            groups.run("clips", "replacementSourceInvalidatesWarp", replacementSourceInvalidatesWarp);
            groups.run("edits", "unwarpedPitch", unwarpedPitch);
            groups.run("edits", "compressedPitchAndRecordingWarp", compressedPitchAndRecordingWarp);
            groups.run("edits", "trimmedMusicalOffset", trimmedMusicalOffset);
            groups.run("edits", "trimAtWarpMarker", trimAtWarpMarker);
            groups.run("edits", "extendWarpWithStalePhysicalPin", extendWarpWithStalePhysicalPin);
            groups.run("edits", "warpedEditsKeepHeardFades", warpedEditsKeepHeardFades);
            groups.run("edits", "preparedLapRetainedFades", preparedLapRetainedFades);
            groups.run("edits", "warpFadeProjectionAndSharing", warpFadeProjectionAndSharing);
            groups.run("edits", "warpFadesAcrossTempoAndLinearSplit", warpFadesAcrossTempoAndLinearSplit);
            if (!groups.complete()) return 2;
        }
    } catch(const std::exception& error){check(false,error.what());}
    check(callbackAllocations.load()==0 && audio::callbackFileIo.load()==0,
          "actual warped audio callback allocates nothing and performs no file I/O");
    std::printf("%d checks, %d failures\n",checks,failures);
    return failures?1:0;
}
